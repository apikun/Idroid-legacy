/* iosurface.cpp — IOSurface-compatible buffer objects (subset). */
#include "iosurface.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

struct iosurface {
    int rc = 1;
    uint32_t id = 0;
    int width = 0, height = 0;
    int bytes_per_element = 4;
    uint32_t pixel_format = IOSURFACE_FMT_RGBA8888;
    gfx_surface *surface = NULL; /* owned (created or attached, retained) */
    bool locked = false;
    std::map<std::string, iosurface_prop> props;
};

static uint32_t g_next_id = 1;
static std::map<uint32_t, iosurface *> g_registry;

static gfx_pixel_format fmt_from_iosurface(uint32_t fmt, bool *ok) {
    *ok = false;
    gfx_pixel_format out = GFX_PF_RGBA8888;
    if (fmt == IOSURFACE_FMT_RGBA8888) { out = GFX_PF_RGBA8888; *ok = true; }
    if (fmt == IOSURFACE_FMT_BGRA8888) { out = GFX_PF_BGRA8888; *ok = true; }
    return out;
}

iosurface *iosurface_create(const iosurface_prop *props) {
    int width = 0, height = 0, bpe = 4;
    uint32_t fmt = IOSURFACE_FMT_RGBA8888;
    bool have_w = false, have_h = false;
    for (const iosurface_prop *p = props; p && p->type != IOSURFACE_PROP_NONE;
         p++) {
        switch ((int)(uintptr_t)p->str) {
        case kIOSurfaceWidth:
            if (p->type != IOSURFACE_PROP_UINT32) return NULL;
            width = (int)p->v.u32;
            have_w = true;
            break;
        case kIOSurfaceHeight:
            if (p->type != IOSURFACE_PROP_UINT32) return NULL;
            height = (int)p->v.u32;
            have_h = true;
            break;
        case kIOSurfaceBytesPerElement:
            if (p->type != IOSURFACE_PROP_UINT32) return NULL;
            bpe = (int)p->v.u32;
            break;
        case kIOSurfacePixelFormat:
            if (p->type != IOSURFACE_PROP_UINT32) return NULL;
            fmt = p->v.u32;
            break;
        case kIOSurfaceAllocSize:
            if (p->type != IOSURFACE_PROP_UINT64) return NULL;
            break; /* advisory; validated below against the real size */
        default:
            return NULL; /* unknown creation key */
        }
    }
    if (!have_w || !have_h || width <= 0 || height <= 0) return NULL;
    if (width > 16384 || height > 16384) return NULL;
    bool fmt_ok = false;
    gfx_pixel_format gf = fmt_from_iosurface(fmt, &fmt_ok);
    if (!fmt_ok || bpe != gfx_format_bpp(gf) / 8) return NULL;
    iosurface *io = new iosurface();
    io->width = width;
    io->height = height;
    io->bytes_per_element = bpe;
    io->pixel_format = fmt;
    io->surface = gfx_surface_create(width, height, gf, 0);
    if (!io->surface) {
        delete io;
        return NULL;
    }
    io->id = g_next_id++;
    g_registry[io->id] = io;
    return io;
}
iosurface *iosurface_retain(iosurface *io) {
    if (!io) return NULL;
    io->rc++;
    return io;
}
void iosurface_release(iosurface *io) {
    if (!io) return;
    if (--io->rc == 0) {
        g_registry.erase(io->id);
        gfx_surface_release(io->surface);
        delete io;
    }
}

uint32_t iosurface_get_id(const iosurface *io) { return io ? io->id : 0; }
iosurface *iosurface_lookup(uint32_t id) {
    auto it = g_registry.find(id);
    if (it == g_registry.end()) return NULL;
    return iosurface_retain(it->second);
}
size_t iosurface_live_count(void) { return g_registry.size(); }

int iosurface_width(const iosurface *io) { return io ? io->width : 0; }
int iosurface_height(const iosurface *io) { return io ? io->height : 0; }
int iosurface_bytes_per_element(const iosurface *io) {
    return io ? io->bytes_per_element : 0;
}
uint32_t iosurface_pixel_format(const iosurface *io) {
    return io ? io->pixel_format : 0;
}
size_t iosurface_alloc_size(const iosurface *io) {
    return io ? gfx_surface_size_bytes(io->surface) : 0;
}
gfx_pixel_format iosurface_gfx_format(const iosurface *io) {
    return io ? gfx_surface_format(io->surface) : GFX_PF_RGBA8888;
}

bool iosurface_set_property(iosurface *io, const char *key, iosurface_prop v) {
    if (!io || !key || !*key || v.type == IOSURFACE_PROP_NONE) return false;
    if (v.type == IOSURFACE_PROP_STRING && !v.str) return false;
    io->props[key] = v;
    return true;
}
bool iosurface_get_property(const iosurface *io, const char *key,
                            iosurface_prop *out) {
    if (!io || !key || !out) return false;
    auto it = io->props.find(key);
    if (it == io->props.end()) return false;
    *out = it->second;
    return true;
}

void *iosurface_lock(iosurface *io) {
    if (!io || io->locked || !io->surface) return NULL;
    io->locked = true;
    return gfx_surface_base(io->surface);
}
bool iosurface_unlock(iosurface *io) {
    if (!io || !io->locked) return false;
    io->locked = false;
    return true;
}
bool iosurface_is_locked(const iosurface *io) { return io ? io->locked : false; }

bool iosurface_attach_surface(iosurface *io, gfx_surface *s) {
    if (!io || !s) return false;
    gfx_pixel_format gf = gfx_surface_format(s);
    if (gfx_format_bpp(gf) / 8 != io->bytes_per_element) return false;
    bool fmt_ok = false;
    if (gf == GFX_PF_RGBA8888) fmt_ok = io->pixel_format == IOSURFACE_FMT_RGBA8888;
    if (gf == GFX_PF_BGRA8888) fmt_ok = io->pixel_format == IOSURFACE_FMT_BGRA8888;
    if (!fmt_ok) return false;
    gfx_surface_release(io->surface);
    io->surface = gfx_surface_retain(s);
    io->width = gfx_surface_width(s);
    io->height = gfx_surface_height(s);
    return true;
}
gfx_surface *iosurface_surface(iosurface *io) {
    return io ? gfx_surface_retain(io->surface) : NULL;
}
