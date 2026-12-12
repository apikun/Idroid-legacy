/* gles2_raster.cpp — primitive assembly, clipping, rasterization, blending.
 *
 * Window coordinates follow GL convention (origin bottom-left). The color
 * buffer row r therefore holds window y = h-1-r, which also makes the
 * EAGL present path correct without a flip (surface row 0 = top row).
 * Vertices outside the clip volume drop their whole triangle (documented
 * subset limit: no partial edge clipping). Varying interpolation is
 * perspective-correct. */
#include "gles2_int.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace gles2 {

void fb_dimensions(gles2_context &c, int &w, int &h, bool &has_depth,
                   float **depth_buf, uint8_t **color8, size_t *color_stride) {
    w = h = 0;
    has_depth = false;
    *depth_buf = NULL;
    *color8 = NULL;
    *color_stride = 0;
    if (c.cur_fbo == 0) {
        if (!c.default_surface) return;
        w = gfx_surface_width(c.default_surface);
        h = gfx_surface_height(c.default_surface);
        *color8 = (uint8_t *)gfx_surface_base(c.default_surface);
        *color_stride = (size_t)gfx_surface_stride_bytes(c.default_surface);
        has_depth = true;
        if (c.default_depth.size() != (size_t)w * h)
            c.default_depth.assign((size_t)w * h, 1.0f);
        *depth_buf = c.default_depth.data();
        return;
    }
    auto fit = c.framebuffers.find(c.cur_fbo);
    if (fit == c.framebuffers.end()) return;
    const GLFramebuffer &fb = fit->second;
    if (fb.color_rb) {
        auto rit = c.renderbuffers.find(fb.color_rb);
        if (rit == c.renderbuffers.end()) return;
        GLRenderbuffer &rb = rit->second;
        if (rb.attached) {
            w = gfx_surface_width(rb.attached);
            h = gfx_surface_height(rb.attached);
            *color8 = (uint8_t *)gfx_surface_base(rb.attached);
            *color_stride = (size_t)gfx_surface_stride_bytes(rb.attached);
        } else if (!rb.color.empty()) {
            w = rb.w;
            h = rb.h;
            *color8 = rb.color.data();
            *color_stride = (size_t)rb.w * 4;
        }
    } else if (fb.color_tex) {
        auto tit = c.textures.find(fb.color_tex);
        if (tit == c.textures.end()) return;
        GLTexture &t = tit->second;
        if (!t.rgba.empty()) {
            w = t.w;
            h = t.h;
            *color8 = t.rgba.data();
            *color_stride = (size_t)t.w * 4;
        }
    }
    if (fb.depth_rb) {
        auto rit = c.renderbuffers.find(fb.depth_rb);
        if (rit != c.renderbuffers.end() && rit->second.is_depth &&
            !rit->second.depth.empty()) {
            /* the depth buffer must cover the color area (ES2 rule) */
            if (w > 0 && h > 0 && rit->second.w >= w && rit->second.h >= h) {
                has_depth = true;
                *depth_buf = rit->second.depth.data();
            }
        }
    }
}

void fb_put(gles2_context &c, int x, int y, const float rgba[4]) {
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(c, w, h, has_depth, &depth, &color8, &stride);
    if (!color8 || x < 0 || y < 0 || x >= w || y >= h) return;
    uint8_t *dst = color8 + (size_t)(h - 1 - y) * stride + (size_t)x * 4;
    dst[0] = (uint8_t)std::min(255.f, std::max(0.f, rgba[0] * 255.f + 0.5f));
    dst[1] = (uint8_t)std::min(255.f, std::max(0.f, rgba[1] * 255.f + 0.5f));
    dst[2] = (uint8_t)std::min(255.f, std::max(0.f, rgba[2] * 255.f + 0.5f));
    dst[3] = (uint8_t)std::min(255.f, std::max(0.f, rgba[3] * 255.f + 0.5f));
}

bool fb_read(gles2_context &c, int x, int y, float rgba[4]) {
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(c, w, h, has_depth, &depth, &color8, &stride);
    if (!color8 || x < 0 || y < 0 || x >= w || y >= h) return false;
    const uint8_t *src = color8 + (size_t)(h - 1 - y) * stride + (size_t)x * 4;
    rgba[0] = src[0] / 255.f;
    rgba[1] = src[1] / 255.f;
    rgba[2] = src[2] / 255.f;
    rgba[3] = src[3] / 255.f;
    return true;
}

namespace {

struct RasterVert {
    float ndc[4];       /* clip / w */
    float screen[2];    /* window x,y */
    float zwin;         /* window depth 0..1 */
    float invw;
    std::vector<float> varyings;
};

float edge_fn(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

bool write_pixel(gles2_context &c, GLProgram &p, const RasterVert &v0,
                 const RasterVert &v1, const RasterVert &v2, float b0,
                 float b1, float b2, float px, float py, std::string &err) {
    /* perspective-correct varying interpolation */
    std::vector<float> var(p.varying_count, 0.f);
    float denom = b0 * v0.invw + b1 * v1.invw + b2 * v2.invw;
    if (denom == 0) denom = 1;
    for (int i = 0; i < p.varying_count; i++) {
        float acc = b0 * v0.varyings[(size_t)i] * v0.invw +
                    b1 * v1.varyings[(size_t)i] * v1.invw +
                    b2 * v2.varyings[(size_t)i] * v2.invw;
        var[(size_t)i] = acc / denom;
    }
    float z = b0 * v0.zwin + b1 * v1.zwin + b2 * v2.zwin;
    /* depth test (GL_LESS) */
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(c, w, h, has_depth, &depth, &color8, &stride);
    if (has_depth && depth && c.cap_depth) {
        float *dz = depth + (size_t)(h - 1 - (int)py) * w + (int)px;
        if (z >= *dz) return true; /* occluded; not an error */
        *dz = z;
    }
    float rgba[4];
    bool discarded = false;
    if (!fs_run(c, p, var.data(), px, py, z, rgba, &discarded, err))
        return false;
    if (discarded) return true;
    for (int i = 0; i < 4; i++)
        rgba[i] = std::min(1.f, std::max(0.f, rgba[i]));
    if (c.cap_blend) {
        float dst[4];
        int x = (int)px, y = (int)py;
        int w2, h2;
        bool hd2;
        float *d2;
        uint8_t *c8;
        size_t st2;
        fb_dimensions(c, w2, h2, hd2, &d2, &c8, &st2);
        const uint8_t *src =
            c8 + (size_t)(h2 - 1 - y) * st2 + (size_t)x * 4;
        for (int i = 0; i < 4; i++) dst[i] = src[i] / 255.f;
        auto factor = [&](GLenum f, int i) {
            switch (f) {
            case GL_ZERO: return 0.f;
            case GL_ONE: return 1.f;
            case GL_SRC_ALPHA: return rgba[3];
            case GL_ONE_MINUS_SRC_ALPHA: return 1.f - rgba[3];
            case GL_DST_ALPHA: return dst[3];
            case GL_ONE_MINUS_DST_ALPHA: return 1.f - dst[3];
            }
            return 1.f;
        };
        for (int i = 0; i < 4; i++)
            rgba[i] = rgba[i] * factor(c.blend_s, i) + dst[i] * factor(c.blend_d, i);
    }
    fb_put(c, (int)px, (int)py, rgba);
    return true;
}

} /* namespace */

bool draw(gles2_context &c, GLenum mode, GLint first, GLsizei count,
          const std::vector<GLuint> *indices, std::string &err) {
    if (c.cur_program == 0) {
        err = "no program in use";
        return false;
    }
    auto pit = c.programs.find(c.cur_program);
    if (pit == c.programs.end() || !pit->second.linked || !pit->second.link_data) {
        err = "program is not linked";
        return false;
    }
    GLProgram &p = pit->second;
    int w, h;
    bool has_depth;
    float *depth;
    uint8_t *color8;
    size_t stride;
    fb_dimensions(c, w, h, has_depth, &depth, &color8, &stride);
    if (!color8 || w <= 0 || h <= 0) {
        err = "no default framebuffer attached and no FBO bound";
        return false;
    }
    /* validate enabled attribute arrays cover the draw range */
    GLint max_index = 0;
    if (indices) {
        for (GLuint i : *indices) max_index = std::max(max_index, (GLint)i);
    } else {
        max_index = first + count - 1;
    }
    if (max_index < 0) return true; /* nothing to draw */
    LinkData &ld = *(LinkData *)p.link_data;
    for (const auto &ai : ld.attribs) {
        const VertexAttrib &a = c.attribs[ai.location];
        if (!a.enabled) continue;
        auto bit = c.buffers.find(a.buffer);
        if (bit == c.buffers.end()) {
            err = "vertex attribute buffer is missing";
            return false;
        }
        int comp_size = a.type == GL_FLOAT ? 4 : a.type == GL_FIXED ? 4 : 1;
        int row = a.stride ? a.stride : comp_size * a.size;
        size_t need = (size_t)max_index * row + (size_t)comp_size * a.size;
        if (need > bit->second.data.size()) {
            err = "vertex attribute buffer too small for the draw range";
            return false;
        }
    }
    int vp[4] = {0, 0, w, h};
    for (int i = 0; i < 4; i++)
        if (c.viewport[i] != 0 || i >= 2) vp[i] = c.viewport[i];
    if (vp[2] == 0) vp[2] = w;
    if (vp[3] == 0) vp[3] = h;

    auto run_vs = [&](int vertex_index, RasterVert &rv) -> bool {
        VSOut out;
        if (!vs_run(c, p, vertex_index, out, err)) return false;
        float cw = out.pos[3];
        if (cw == 0) cw = 1e-6f;
        if (cw < 0) return false; /* behind the eye: drop */
        rv.ndc[0] = out.pos[0] / cw;
        rv.ndc[1] = out.pos[1] / cw;
        rv.ndc[2] = out.pos[2] / cw;
        rv.ndc[3] = 1.f;
        if (rv.ndc[0] < -1.001f || rv.ndc[0] > 1.001f || rv.ndc[1] < -1.001f ||
            rv.ndc[1] > 1.001f || rv.ndc[2] < -1.001f || rv.ndc[2] > 1.001f)
            return false; /* clipped */
        rv.screen[0] = vp[0] + (rv.ndc[0] * 0.5f + 0.5f) * vp[2];
        rv.screen[1] = vp[1] + (rv.ndc[1] * 0.5f + 0.5f) * vp[3];
        rv.zwin = std::min(1.f, std::max(0.f, rv.ndc[2] * 0.5f + 0.5f));
        rv.invw = 1.f / cw;
        rv.varyings = std::move(out.varyings);
        return true;
    };

    auto draw_tri = [&](RasterVert &v0, RasterVert &v1, RasterVert &v2)
                        -> bool {
        /* area culling (winding-agnostic: the fill rule accepts either) */
        float area = edge_fn(v0.screen[0], v0.screen[1], v1.screen[0],
                             v1.screen[1], v2.screen[0], v2.screen[1]);
        if (area == 0) return true;
        int minx = std::max((int)std::floor(std::min({v0.screen[0], v1.screen[0], v2.screen[0]})), 0);
        int maxx = std::min((int)std::ceil(std::max({v0.screen[0], v1.screen[0], v2.screen[0]})), w - 1);
        int miny = std::max((int)std::floor(std::min({v0.screen[1], v1.screen[1], v2.screen[1]})), 0);
        int maxy = std::min((int)std::ceil(std::max({v0.screen[1], v1.screen[1], v2.screen[1]})), h - 1);
        if (minx > maxx || miny > maxy) return true;
        for (int y = miny; y <= maxy; y++) {
            for (int x = minx; x <= maxx; x++) {
                float px = x + 0.5f, py = y + 0.5f;
                float e0 = edge_fn(v1.screen[0], v1.screen[1], v2.screen[0],
                                   v2.screen[1], px, py);
                float e1 = edge_fn(v2.screen[0], v2.screen[1], v0.screen[0],
                                   v0.screen[1], px, py);
                float e2 = edge_fn(v0.screen[0], v0.screen[1], v1.screen[0],
                                   v1.screen[1], px, py);
                /* accept either winding; edges count as inside */
                float tol = 1e-7f;
                bool inside = (e0 >= -tol && e1 >= -tol && e2 >= -tol) ||
                              (e0 <= tol && e1 <= tol && e2 <= tol);
                if (!inside) continue;
                float b0 = e0 / area, b1 = e1 / area, b2 = e2 / area;
                b0 = std::min(1.f, std::max(0.f, b0));
                b1 = std::min(1.f, std::max(0.f, b1));
                b2 = std::min(1.f, std::max(0.f, b2));
                float s = b0 + b1 + b2;
                if (s > 0) { b0 /= s; b1 /= s; b2 /= s; }
                if (!write_pixel(c, p, v0, v1, v2, b0, b1, b2, px, py, err))
                    return false;
            }
        }
        return true;
    };

    if (indices) {
        std::map<int, RasterVert> cache;
        auto get = [&](int vi, RasterVert *&out) -> bool {
            auto it = cache.find(vi);
            if (it != cache.end()) { out = &it->second; return true; }
            RasterVert rv;
            if (!run_vs(vi, rv)) return false;
            cache[vi] = std::move(rv);
            out = &cache[vi];
            return true;
        };
        if (mode == GL_TRIANGLES) {
            for (GLsizei i = 0; i + 2 < count; i += 3) {
                RasterVert *a, *b, *cc;
                if (!get((*indices)[i], a) || !get((*indices)[i + 1], b) ||
                    !get((*indices)[i + 2], cc))
                    return false;
                if (!draw_tri(*a, *b, *cc)) return false;
                if (!err.empty()) return false;
            }
            return true;
        }
        if (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) {
            /* both modes reduce to (prev0, prev1, v); winding is irrelevant
             * to the fill rule */
            RasterVert *prev0 = NULL, *prev1 = NULL;
            for (GLsizei i = 0; i < count; i++) {
                RasterVert *v;
                if (!get((*indices)[i], v)) return false;
                if (i >= 2 && prev0 && prev1) {
                    if (!draw_tri(*prev0, *prev1, *v)) return false;
                    if (!err.empty()) return false;
                }
                prev0 = prev1;
                prev1 = v;
            }
            return true;
        }
        err = "primitive mode not supported by the subset";
        return false;
    }

    /* drawArrays path */
    if (mode == GL_TRIANGLES) {
        for (GLsizei i = 0; i + 2 < count; i += 3) {
            RasterVert v0, v1, v2;
            if (!run_vs(first + i, v0) || !run_vs(first + i + 1, v1) ||
                !run_vs(first + i + 2, v2))
                return false;
            if (!draw_tri(v0, v1, v2)) return false;
            if (!err.empty()) return false;
        }
        return true;
    }
    if (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) {
        RasterVert prev0, prev1;
        for (GLsizei i = 0; i < count; i++) {
            RasterVert v;
            if (!run_vs(first + i, v)) return false;
            if (i >= 2) {
                if (!draw_tri(prev0, prev1, v)) return false;
                if (!err.empty()) return false;
            }
            prev0 = std::move(prev1);
            prev1 = std::move(v);
        }
        return true;
    }
    if (mode == GL_POINTS) {
        for (GLsizei i = 0; i < count; i++) {
            RasterVert v;
            if (!run_vs(first + i, v)) return false;
            int px = (int)std::floor(v.screen[0]);
            int py = (int)std::floor(v.screen[1]);
            if (px < 0 || py < 0 || px >= w || py >= h) continue;
            RasterVert v1 = v, v2 = v;
            if (!write_pixel(c, p, v, v1, v2, 1.f, 0.f, 0.f, px + 0.5f,
                             py + 0.5f, err))
                return false;
            if (!err.empty()) return false;
        }
        return true;
    }
    err = "line primitives are not supported by the subset";
    return false;
}

} /* namespace gles2 */
