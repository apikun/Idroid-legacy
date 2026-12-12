/* eagl.cpp — EAGL context / drawable compatibility (CAEAGLLayer model).
 *
 * API surface used by iOS 7-era clients:
 *   eagl_context_create(api)                 EAGLContext initWithAPI:
 *   eagl_set_current_context / get           +setCurrentContext / currentContext
 *   eagl_context_sharegroup                  sharegroup identity for checks
 *   eagl_drawable_create/resize/release      CAEAGLLayer backing store
 *   eagl_renderbuffer_storage_from_drawable  -renderbufferStorage:fromDrawable:
 *   eagl_present_renderbuffer                -presentRenderbuffer:
 *
 * Resource management: every context owns its GL objects; destroying the
 * context releases all of them (verified by eagl_context_live_objects and
 * gfx_live_allocations in the tests).
 */
#include "eagl.h"
#include "gles2.h"
#include "gles2_int.h"

#include <cstring>
#include <map>
#include <utility>
#include <vector>

using namespace gles2; /* the GLRenderbuffer object model */

/* ------------------------------------------------------------------ */
/* Contexts and current-context management                             */
/* ------------------------------------------------------------------ */

struct eagl_sharegroup {
    int rc = 1;
    /* In real EAGL a sharegroup shares GL object namespaces. The subset
     * keeps one gles2_context per EAGL context; cross-context object
     * sharing is NOT implemented — the sharegroup is identity metadata
     * (documented in eagl.h). */
    std::vector<void *> members;
};

struct eagl_context {
    int api;
    gles2_context *gl;
    eagl_sharegroup *sg;
    bool destroyed = false;
};

struct eagl_drawable {
    int rc = 1;
    gfx_framebuffer *fb;
    gfx_pixel_format fmt;
};

/* Registry of renderbuffer <-> drawable bindings. It exists so that
 * releasing a drawable (destroying its surfaces) can safely detach any
 * renderbuffer whose storage points into it — presentRenderbuffer after
 * that fails cleanly instead of touching freed memory. */
struct RBBinding {
    gfx_framebuffer *fb;
    gles2_context *ctx;
    GLuint rb;
};
static std::vector<RBBinding> g_rb_bindings;

static void rb_binding_remove(gles2_context *ctx, GLuint rb) {
    for (size_t i = 0; i < g_rb_bindings.size(); i++) {
        if (g_rb_bindings[i].ctx == ctx && g_rb_bindings[i].rb == rb) {
            g_rb_bindings.erase(g_rb_bindings.begin() + i);
            return;
        }
    }
}
static void rb_binding_detach_all(gfx_framebuffer *fb) {
    size_t i = 0;
    while (i < g_rb_bindings.size()) {
        if (g_rb_bindings[i].fb == fb) {
            auto it = g_rb_bindings[i].ctx->renderbuffers.find(g_rb_bindings[i].rb);
            if (it != g_rb_bindings[i].ctx->renderbuffers.end()) {
                it->second.attached = NULL;
                it->second.drawable_fb = NULL;
            }
            g_rb_bindings.erase(g_rb_bindings.begin() + i);
        } else {
            i++;
        }
    }
}

static eagl_context *g_current_eagl = NULL;
static std::vector<eagl_context *> g_live_contexts;

static bool ctx_is_live(eagl_context *ctx) {
    for (eagl_context *c : g_live_contexts)
        if (c == ctx) return true;
    return false;
}

extern "C" void eagl_set_current(eagl_context *ctx) { g_current_eagl = ctx; }

extern "C" eagl_context *eagl_context_create(eagl_api api) {
    return eagl_context_create_in_sharegroup(api, NULL);
}
extern "C" eagl_context *eagl_context_create_in_sharegroup(eagl_api api,
                                                           eagl_sharegroup *sg) {
    if (api != kEAGLRenderingAPIOpenGLES2 && api != kEAGLRenderingAPIOpenGLES3) {
        return NULL; /* kEAGLRenderingAPIOpenGLES1 has no implementation */
    }
    eagl_context *ctx = new eagl_context();
    ctx->api = (int)api;
    ctx->gl = gles2_context_create(2);
    if (!ctx->gl) {
        delete ctx;
        return NULL;
    }
    if (sg) {
        ctx->sg = sg;
        sg->rc++;
        sg->members.push_back(ctx->gl);
    } else {
        ctx->sg = new eagl_sharegroup();
        ctx->sg->members.push_back(ctx->gl);
    }
    g_live_contexts.push_back(ctx);
    return ctx;
}
extern "C" bool eagl_context_destroy(eagl_context *ctx) {
    if (!ctx || !ctx_is_live(ctx)) return false; /* stale/NULL handle */
    for (size_t i = 0; i < g_live_contexts.size(); i++) {
        if (g_live_contexts[i] == ctx) {
            g_live_contexts.erase(g_live_contexts.begin() + i);
            break;
        }
    }
    ctx->destroyed = true;
    for (size_t i = 0; i < ctx->sg->members.size(); i++) {
        if (ctx->sg->members[i] == ctx->gl) {
            ctx->sg->members.erase(ctx->sg->members.begin() + i);
            break;
        }
    }
    if (ctx->sg->rc > 1) {
        ctx->sg->rc--;
    } else {
        delete ctx->sg;
    }
    gles2_context_destroy(ctx->gl); /* frees every GL object this context owns */
    if (g_current_eagl == ctx) {
        g_current_eagl = NULL;
        gles2_make_current(NULL);
    }
    delete ctx;
    return true;
}
extern "C" int eagl_context_api(const eagl_context *ctx) {
    return ctx ? ctx->api : 0;
}
extern "C" bool eagl_set_current_context(eagl_context *ctx) {
    if (!ctx) {
        g_current_eagl = NULL;
        gles2_make_current(NULL);
        return true;
    }
    if (!ctx_is_live(ctx)) return false; /* stale handle: refuse, no crash */
    g_current_eagl = ctx;
    gles2_make_current(ctx->gl);
    return true;
}
extern "C" eagl_context *eagl_get_current_context(void) { return g_current_eagl; }

extern "C" eagl_sharegroup *eagl_context_sharegroup(const eagl_context *ctx) {
    return ctx ? ctx->sg : NULL;
}
extern "C" size_t eagl_context_live_objects(const eagl_context *ctx) {
    return ctx ? gles2_context_object_count(ctx->gl) : 0;
}
extern "C" void *eagl_context_gl(const eagl_context *ctx) {
    return ctx ? ctx->gl : NULL;
}

/* ------------------------------------------------------------------ */
/* Drawable (CAEAGLLayer backing store)                                */
/* ------------------------------------------------------------------ */

extern "C" eagl_drawable *eagl_drawable_create(int width, int height,
                                               gfx_pixel_format fmt) {
    if (width <= 0 || height <= 0 || !gfx_format_supported(fmt)) return NULL;
    eagl_drawable *d = new eagl_drawable();
    d->fb = gfx_fb_create(width, height, fmt);
    if (!d->fb) {
        delete d;
        return NULL;
    }
    d->fmt = fmt;
    return d;
}
extern "C" void eagl_drawable_retain(eagl_drawable *d) {
    if (d) d->rc++;
}
extern "C" void eagl_drawable_release(eagl_drawable *d) {
    if (!d) return;
    if (--d->rc == 0) {
        rb_binding_detach_all(d->fb);
        gfx_fb_destroy(d->fb);
        delete d;
    }
}
extern "C" bool eagl_drawable_resize(eagl_drawable *d, int width, int height) {
    if (!d || width <= 0 || height <= 0) return false;
    /* Any renderbuffer attached to the old back buffer now points at
     * freed storage; ownership checks in present will fail until the
     * caller re-runs renderbufferStorage:fromDrawable (iOS behaves the
     * same way: layer resize invalidates the backing store). */
    return gfx_fb_resize(d->fb, width, height);
}
extern "C" int eagl_drawable_width(const eagl_drawable *d) {
    return d ? gfx_fb_width(d->fb) : 0;
}
extern "C" int eagl_drawable_height(const eagl_drawable *d) {
    return d ? gfx_fb_height(d->fb) : 0;
}
extern "C" gfx_pixel_format eagl_drawable_format(const eagl_drawable *d) {
    return d ? d->fmt : GFX_PF_RGBA8888;
}
extern "C" uint64_t eagl_drawable_frame_count(const eagl_drawable *d) {
    return d ? gfx_fb_frame_count(d->fb) : 0;
}
extern "C" gfx_framebuffer *eagl_drawable_framebuffer(const eagl_drawable *d) {
    return d ? d->fb : NULL;
}
extern "C" const char *eagl_drawable_color_format_name(const eagl_drawable *d) {
    switch (d ? d->fmt : GFX_PF_RGBA8888) {
    case GFX_PF_RGBA8888: return "kEAGLColorFormatRGBA8";
    case GFX_PF_BGRA8888: return "kEAGLColorFormatBGRA8";
    case GFX_PF_RGB565: return "kEAGLColorFormatRGB565";
    }
    return "unknown";
}

/* ------------------------------------------------------------------ */
/* renderbufferStorage:fromDrawable / presentRenderbuffer:             */
/* ------------------------------------------------------------------ */

extern "C" bool eagl_renderbuffer_storage_from_drawable(
    eagl_context *ctx, GLuint renderbuffer, eagl_drawable *drawable) {
    if (!ctx || ctx->destroyed || !drawable) return false;
    if (eagl_get_current_context() != ctx) return false; /* must be current */
    gles2_context *gl = ctx->gl;
    auto it = gl->renderbuffers.find(renderbuffer);
    if (it == gl->renderbuffers.end()) return false;
    gfx_surface *back = gfx_fb_back_surface(drawable->fb);
    if (!back) return false;
    if (!gles2_rb_attach_surface(gl, renderbuffer, back)) return false;
    it->second.drawable_fb = drawable->fb;
    it->second.attached_generation = gfx_fb_generation(drawable->fb);
    rb_binding_remove(gl, renderbuffer);
    g_rb_bindings.push_back({drawable->fb, gl, renderbuffer});
    /* EAGL semantics: the drawable renderbuffer IS the color buffer of
     * the context's default framebuffer */
    gles2_context_set_default_surface(gl, back);
    return true;
}

extern "C" bool eagl_present_renderbuffer(eagl_context *ctx,
                                          GLuint renderbuffer) {
    if (!ctx || ctx->destroyed) return false;
    if (eagl_get_current_context() != ctx) return false;
    gles2_context *gl = ctx->gl;
    auto it = gl->renderbuffers.find(renderbuffer);
    if (it == gl->renderbuffers.end()) return false;
    GLRenderbuffer &rb = it->second;
    if (rb.attached == NULL || rb.drawable_fb == NULL) return false;
    gfx_framebuffer *fb = (gfx_framebuffer *)rb.drawable_fb;
    /* the storage must still belong to the drawable's current surfaces
     * AND predate any resize (a resize invalidates the backing store) */
    if (!gfx_fb_owns_surface(fb, rb.attached)) return false;
    if (rb.attached_generation != gfx_fb_generation(fb)) return false;
    if (!gfx_fb_swap(fb)) return false;
    /* re-attach to the NEW back buffer for the next frame */
    gfx_surface *back = gfx_fb_back_surface(fb);
    rb.attached = back;
    rb.w = gfx_surface_width(back);
    rb.h = gfx_surface_height(back);
    gles2_context_set_default_surface(gl, back);
    return true;
}
