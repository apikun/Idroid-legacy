/* ca.cpp — CoreAnimation-compatible layer tree and software compositor. */
#include "ca.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

static void zorder_children(const ca_layer *l,
                            std::vector<ca_layer *> &out);

struct ca_layer {
    int rc = 1;
    float pos_x = 0, pos_y = 0;
    int bounds_w = 0, bounds_h = 0;
    float anchor_x = 0.5f, anchor_y = 0.5f;
    float z = 0;
    float opacity = 1;
    bool hidden = false;
    uint8_t bg[4] = {0, 0, 0, 0};
    iosurface *contents = NULL; /* retained */
    ca_affine xform = {1, 0, 0, 1, 0, 0};
    ca_layer *parent = NULL;
    std::vector<ca_layer *> sublayers; /* insertion order */
};

static size_t g_live_layers = 0;

ca_layer *ca_layer_create(void) {
    g_live_layers++;
    return new ca_layer();
}
ca_layer *ca_layer_retain(ca_layer *l) {
    if (!l) return NULL;
    l->rc++;
    return l;
}
void ca_layer_release(ca_layer *l) {
    if (!l) return;
    if (--l->rc == 0) {
        for (ca_layer *s : l->sublayers) {
            s->parent = NULL;
            ca_layer_release(s);
        }
        if (l->contents) iosurface_release(l->contents);
        g_live_layers--;
        delete l;
    }
}
size_t ca_live_layer_count(void) { return g_live_layers; }

bool ca_layer_add_sublayer(ca_layer *parent, ca_layer *child) {
    if (!parent || !child) return false;
    if (parent == child) return false;
    /* cycle check: making `parent` an ancestor of `child` would create a
     * cycle iff `child` is already in parent's ancestry */
    for (ca_layer *a = parent; a; a = a->parent)
        if (a == child) return false;
    if (child->parent) {
        for (size_t i = 0; i < child->parent->sublayers.size(); i++)
            if (child->parent->sublayers[i] == child) {
                child->parent->sublayers.erase(
                    child->parent->sublayers.begin() + i);
                break;
            }
    }
    child->parent = parent;
    parent->sublayers.push_back(ca_layer_retain(child));
    return true;
}
bool ca_layer_remove_from_superlayer(ca_layer *child) {
    if (!child || !child->parent) return false;
    ca_layer *p = child->parent;
    for (size_t i = 0; i < p->sublayers.size(); i++) {
        if (p->sublayers[i] == child) {
            p->sublayers.erase(p->sublayers.begin() + i);
            child->parent = NULL;
            ca_layer_release(child); /* the tree's reference */
            return true;
        }
    }
    return false;
}
ca_layer *ca_layer_parent(const ca_layer *l) { return l ? l->parent : NULL; }
int ca_layer_sublayer_count(const ca_layer *l) {
    return l ? (int)l->sublayers.size() : 0;
}
/* Sublayer accessor reflects the z-ordered listing used by the compositor */
ca_layer *ca_layer_sublayer(const ca_layer *l, int index) {
    if (!l || index < 0 || index >= (int)l->sublayers.size()) return NULL;
    std::vector<ca_layer *> ordered;
    zorder_children(l, ordered);
    return ordered[(size_t)index];
}

bool ca_layer_set_position(ca_layer *l, float x, float y) {
    if (!l || !std::isfinite(x) || !std::isfinite(y)) return false;
    l->pos_x = x;
    l->pos_y = y;
    return true;
}
float ca_layer_position_x(const ca_layer *l) { return l ? l->pos_x : 0; }
float ca_layer_position_y(const ca_layer *l) { return l ? l->pos_y : 0; }
bool ca_layer_set_bounds(ca_layer *l, int w, int h) {
    if (!l || w < 0 || h < 0 || w > 16384 || h > 16384) return false;
    l->bounds_w = w;
    l->bounds_h = h;
    return true;
}
int ca_layer_bounds_width(const ca_layer *l) { return l ? l->bounds_w : 0; }
int ca_layer_bounds_height(const ca_layer *l) { return l ? l->bounds_h : 0; }
bool ca_layer_set_anchor_point(ca_layer *l, float ax, float ay) {
    if (!l || ax < 0 || ax > 1 || ay < 0 || ay > 1) return false;
    l->anchor_x = ax;
    l->anchor_y = ay;
    return true;
}
bool ca_layer_set_zposition(ca_layer *l, float z) {
    if (!l || !std::isfinite(z)) return false;
    l->z = z;
    return true;
}
float ca_layer_zposition(const ca_layer *l) { return l ? l->z : 0; }
bool ca_layer_set_opacity(ca_layer *l, float opacity) {
    if (!l || !std::isfinite(opacity)) return false;
    l->opacity = std::min(1.f, std::max(0.f, opacity));
    return true;
}
float ca_layer_opacity(const ca_layer *l) { return l ? l->opacity : 1; }
bool ca_layer_set_hidden(ca_layer *l, bool hidden) {
    if (!l) return false;
    l->hidden = hidden;
    return true;
}
bool ca_layer_is_hidden(const ca_layer *l) { return l ? l->hidden : false; }
bool ca_layer_set_background_color(ca_layer *l, uint8_t r, uint8_t g,
                                   uint8_t b, uint8_t a) {
    if (!l) return false;
    l->bg[0] = r;
    l->bg[1] = g;
    l->bg[2] = b;
    l->bg[3] = a;
    return true;
}
bool ca_layer_set_contents_iosurface(ca_layer *l, iosurface *io) {
    if (!l) return false;
    if (l->contents) iosurface_release(l->contents);
    l->contents = io ? iosurface_retain(io) : NULL;
    return true;
}
bool ca_layer_set_transform(ca_layer *l, const ca_affine *m) {
    if (!l || !m) return false;
    if (!std::isfinite(m->a) || !std::isfinite(m->b) || !std::isfinite(m->c) ||
        !std::isfinite(m->d) || !std::isfinite(m->tx) || !std::isfinite(m->ty))
        return false;
    l->xform = *m;
    return true;
}

/* z-ordered sibling snapshot: (layer, insertion index) sorted by z then index */
static void zorder_children(const ca_layer *l,
                            std::vector<ca_layer *> &out) {
    std::vector<std::pair<float, size_t>> order;
    for (size_t i = 0; i < l->sublayers.size(); i++)
        order.push_back({l->sublayers[i]->z, i});
    std::stable_sort(order.begin(), order.end(),
                     [](const std::pair<float, size_t> &x,
                        const std::pair<float, size_t> &y) {
                         if (x.first != y.first) return x.first < y.first;
                         return x.second < y.second;
                     });
    out.clear();
    for (const auto &o : order) out.push_back(l->sublayers[o.second]);
}

static void decode_px(gfx_pixel_format fmt, const uint8_t *src, float *rgba) {
    switch (fmt) {
    case GFX_PF_RGBA8888:
        rgba[0] = src[0] / 255.f; rgba[1] = src[1] / 255.f;
        rgba[2] = src[2] / 255.f; rgba[3] = src[3] / 255.f;
        break;
    case GFX_PF_BGRA8888:
        rgba[2] = src[0] / 255.f; rgba[1] = src[1] / 255.f;
        rgba[0] = src[2] / 255.f; rgba[3] = src[3] / 255.f;
        break;
    case GFX_PF_RGB565: {
        uint16_t v = (uint16_t)(src[0] | (src[1] << 8));
        rgba[0] = (((v >> 11) & 0x1f) << 3) / 255.f;
        rgba[1] = (((v >> 5) & 0x3f) << 2) / 255.f;
        rgba[2] = ((v & 0x1f) << 3) / 255.f;
        rgba[3] = 1.f;
        break;
    }
    }
}
static void encode_px(gfx_pixel_format fmt, uint8_t *dst, const float *rgba) {
    auto q = [&](float v) {
        return (uint8_t)std::min(255.f, std::max(0.f, v * 255.f + 0.5f));
    };
    switch (fmt) {
    case GFX_PF_RGBA8888:
        dst[0] = q(rgba[0]); dst[1] = q(rgba[1]);
        dst[2] = q(rgba[2]); dst[3] = q(rgba[3]);
        break;
    case GFX_PF_BGRA8888:
        dst[0] = q(rgba[2]); dst[1] = q(rgba[1]);
        dst[2] = q(rgba[0]); dst[3] = q(rgba[3]);
        break;
    case GFX_PF_RGB565: {
        uint16_t v = (uint16_t)((((uint8_t)(rgba[0] * 31.f + .5f)) << 11) |
                                (((uint8_t)(rgba[1] * 63.f + .5f)) << 5) |
                                ((uint8_t)(rgba[2] * 31.f + .5f)));
        dst[0] = (uint8_t)(v & 0xff);
        dst[1] = (uint8_t)(v >> 8);
        break;
    }
    }
}

struct CompCtx {
    gfx_surface *dst;
    int w, h, bpp, stride;
    gfx_pixel_format fmt;
    uint8_t *base;
};

static void composite_one(ca_layer *l, const ca_affine &parent_map,
                          CompCtx &ctx) {
    if (l->hidden) return;
    /* absolute mapping: layer-local (u,v) -> dst pixels.
     * CA semantics: the transform is applied about the anchor point and
     * the anchor lands on `position`:
     *   p = origin + R*(local - anchor*bounds) + anchor*bounds
     *   origin = position - anchor*bounds (untransformed frame origin) */
    ca_affine m = l->xform;
    float ox = l->pos_x - l->anchor_x * l->bounds_w;
    float oy = l->pos_y - l->anchor_y * l->bounds_h;
    float axl = l->anchor_x * l->bounds_w; /* anchor in local coords */
    float ayl = l->anchor_y * l->bounds_h;
    ca_affine abs;
    abs.a = parent_map.a * m.a + parent_map.b * m.c;
    abs.b = parent_map.a * m.b + parent_map.b * m.d;
    abs.c = parent_map.c * m.a + parent_map.d * m.c;
    abs.d = parent_map.c * m.b + parent_map.d * m.d;
    float ax_out = m.a * axl + m.b * ayl; /* transformed anchor (local) */
    float ay_out = m.c * axl + m.d * ayl;
    float tx = ox + axl - ax_out;
    float ty = oy + ayl - ay_out;
    abs.tx = parent_map.a * tx + parent_map.b * ty + parent_map.tx;
    abs.ty = parent_map.c * tx + parent_map.d * ty + parent_map.ty;

    /* destination rect: inverse-map the four corners, take bbox */
    float corners[4][2] = {{0, 0}, {(float)l->bounds_w, 0},
                           {(float)l->bounds_w, (float)l->bounds_h},
                           {0, (float)l->bounds_h}};
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    for (auto &c : corners) {
        float px = abs.a * c[0] + abs.b * c[1] + abs.tx;
        float py = abs.c * c[0] + abs.d * c[1] + abs.ty;
        minx = std::min(minx, px);
        miny = std::min(miny, py);
        maxx = std::max(maxx, px);
        maxy = std::max(maxy, py);
    }
    int x0 = std::max((int)std::floor(minx), 0);
    int y0 = std::max((int)std::floor(miny), 0);
    int x1 = std::min((int)std::ceil(maxx), ctx.w - 1);
    int y1 = std::min((int)std::ceil(maxy), ctx.h - 1);

    /* inverse affine for sampling */
    float det = abs.a * abs.d - abs.b * abs.c;
    bool has_inverse = det != 0;
    float ia = abs.d / det, ib = -abs.b / det, ic = -abs.c / det, idd = abs.a / det;

    iosurface *io = l->contents;
    gfx_surface *io_surf = io ? iosurface_surface(io) : NULL;
    uint8_t *io_base = io_surf ? (uint8_t *)gfx_surface_base(io_surf) : NULL;
    int io_w = io_surf ? gfx_surface_width(io_surf) : 0;
    int io_h = io_surf ? gfx_surface_height(io_surf) : 0;
    int io_stride = io_surf ? gfx_surface_stride_bytes(io_surf) : 0;
    gfx_pixel_format io_fmt = io_surf ? gfx_surface_format(io_surf) : GFX_PF_RGBA8888;

    float opacity = l->opacity;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            /* layer-local coordinates of dst pixel center */
            float u = 0, v = 0;
            if (has_inverse) {
                float dx = (x + 0.5f) - abs.tx;
                float dy = (y + 0.5f) - abs.ty;
                u = ia * dx + ib * dy;
                v = ic * dx + idd * dy;
            }
            if (u < 0 || v < 0 || u >= l->bounds_w || v >= l->bounds_h)
                continue; /* outside this layer's bounds */
            float src[4];
            if (io_base && io_w > 0 && io_h > 0) {
                /* nearest-neighbor contents sampling over the bounds */
                int tx = (int)(u / l->bounds_w * io_w);
                int ty = (int)(v / l->bounds_h * io_h);
                tx = std::min(std::max(tx, 0), io_w - 1);
                ty = std::min(std::max(ty, 0), io_h - 1);
                decode_px(io_fmt, io_base + (size_t)ty * io_stride + tx * 4, src);
            } else {
                src[0] = l->bg[0] / 255.f;
                src[1] = l->bg[1] / 255.f;
                src[2] = l->bg[2] / 255.f;
                src[3] = l->bg[3] / 255.f;
            }
            float alpha = src[3] * opacity;
            if (alpha <= 0) continue;
            uint8_t *dst =
                ctx.base + (size_t)y * ctx.stride + (size_t)x * ctx.bpp;
            float bg[4];
            decode_px(ctx.fmt, dst, bg);
            float out[4];
            for (int i = 0; i < 4; i++)
                out[i] = src[i] * alpha + bg[i] * (1.f - alpha);
            out[3] = alpha + bg[3] * (1.f - alpha);
            encode_px(ctx.fmt, dst, out);
        }
    }
    if (io_surf) gfx_surface_release(io_surf);

    /* children composite on top, z-ordered */
    std::vector<ca_layer *> kids;
    zorder_children(l, kids);
    for (ca_layer *k : kids) composite_one(k, abs, ctx);
}

bool ca_composite(ca_layer *root, gfx_surface *dst) {
    if (!root || !dst || !gfx_surface_base(dst)) return false;
    CompCtx ctx;
    ctx.dst = dst;
    ctx.w = gfx_surface_width(dst);
    ctx.h = gfx_surface_height(dst);
    ctx.fmt = gfx_surface_format(dst);
    ctx.bpp = gfx_format_bpp(ctx.fmt) / 8;
    ctx.stride = gfx_surface_stride_bytes(dst);
    ctx.base = (uint8_t *)gfx_surface_base(dst);
    ca_affine identity = {1, 0, 0, 1, 0, 0};
    if (root->hidden) return true; /* hidden tree draws nothing */
    composite_one(root, identity, ctx);
    return true;
}
