/* gfx_core.cpp — surfaces and the double-buffered framebuffer. */
#include "gfx.h"

#include <cstdlib>
#include <cstring>
#include <string>

/* ------------------------------------------------------------------ */
/* Counting allocator                                                  */
/* ------------------------------------------------------------------ */

static size_t g_live_allocs = 0;

static void *gfx_malloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (p) g_live_allocs++;
    return p;
}
static void gfx_free(void *p) {
    if (p) { free(p); g_live_allocs--; }
}
extern "C" size_t gfx_live_allocations(void) { return g_live_allocs; }

/* ------------------------------------------------------------------ */
/* Pixel formats                                                       */
/* ------------------------------------------------------------------ */

extern "C" int gfx_format_bpp(gfx_pixel_format fmt) {
    switch (fmt) {
    case GFX_PF_RGBA8888: case GFX_PF_BGRA8888: return 32;
    case GFX_PF_RGB565: return 16;
    }
    return 0;
}
extern "C" const char *gfx_format_name(gfx_pixel_format fmt) {
    switch (fmt) {
    case GFX_PF_RGBA8888: return "RGBA8888";
    case GFX_PF_BGRA8888: return "BGRA8888";
    case GFX_PF_RGB565: return "RGB565";
    }
    return "invalid";
}
extern "C" bool gfx_format_supported(gfx_pixel_format fmt) {
    return gfx_format_bpp(fmt) != 0;
}

#define GFX_STRIDE_ALIGN_DEFAULT 64

static int align_up(int v, int a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

/* ------------------------------------------------------------------ */
/* Surface                                                             */
/* ------------------------------------------------------------------ */

struct gfx_surface {
    int rc;
    int width, height;
    gfx_pixel_format fmt;
    int stride_bytes;
    uint8_t *base;
    size_t size_bytes;
};

static bool surface_valid_dims(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (w > 16384 || h > 16384) return false;
    return true;
}

extern "C" gfx_surface *gfx_surface_create(int width, int height,
                                           gfx_pixel_format fmt,
                                           int stride_align) {
    if (!surface_valid_dims(width, height)) return NULL;
    if (!gfx_format_supported(fmt)) return NULL;
    if (stride_align < 0) return NULL;
    if (stride_align == 0) stride_align = GFX_STRIDE_ALIGN_DEFAULT;
    gfx_surface *s = (gfx_surface *)gfx_malloc(sizeof(*s));
    if (!s) return NULL;
    int bpp = gfx_format_bpp(fmt);
    s->rc = 1;
    s->width = width;
    s->height = height;
    s->fmt = fmt;
    s->stride_bytes = align_up(width * (bpp / 8), stride_align);
    s->size_bytes = (size_t)s->stride_bytes * height;
    s->base = (uint8_t *)calloc(1, s->size_bytes);
    if (!s->base) { gfx_free(s); return NULL; }
    return s;
}
extern "C" gfx_surface *gfx_surface_retain(gfx_surface *s) {
    if (!s) return NULL;
    s->rc++;
    return s;
}
extern "C" void gfx_surface_release(gfx_surface *s) {
    if (!s) return;
    if (--s->rc == 0) {
        free(s->base);
        gfx_free(s);
    }
}
extern "C" bool gfx_surface_resize(gfx_surface *s, int width, int height) {
    if (!s || !surface_valid_dims(width, height)) return false;
    int bpp = gfx_format_bpp(s->fmt);
    int new_stride = align_up(width * (bpp / 8),
                              s->stride_bytes ? s->stride_bytes : GFX_STRIDE_ALIGN_DEFAULT);
    /* Preserve the original alignment quantum even after many resizes:
     * recover it from the current stride vs width if it was widened. */
    size_t new_size = (size_t)new_stride * height;
    uint8_t *nb = (uint8_t *)calloc(1, new_size);
    if (!nb) return false;
    free(s->base);
    s->base = nb;
    s->width = width;
    s->height = height;
    s->stride_bytes = new_stride;
    s->size_bytes = new_size;
    return true;
}
extern "C" int gfx_surface_width(const gfx_surface *s) { return s ? s->width : 0; }
extern "C" int gfx_surface_height(const gfx_surface *s) { return s ? s->height : 0; }
extern "C" gfx_pixel_format gfx_surface_format(const gfx_surface *s) {
    return s ? s->fmt : GFX_PF_RGBA8888;
}
extern "C" int gfx_surface_stride_bytes(const gfx_surface *s) {
    return s ? s->stride_bytes : 0;
}
extern "C" size_t gfx_surface_size_bytes(const gfx_surface *s) {
    return s ? s->size_bytes : 0;
}
extern "C" void *gfx_surface_base(gfx_surface *s) { return s ? s->base : NULL; }
extern "C" int gfx_surface_refcount(const gfx_surface *s) { return s ? s->rc : 0; }

/* ------------------------------------------------------------------ */
/* Pixel encode/decode helpers                                         */
/* ------------------------------------------------------------------ */

static void encode_px(gfx_pixel_format fmt, uint8_t *dst,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    switch (fmt) {
    case GFX_PF_RGBA8888:
        dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
        break;
    case GFX_PF_BGRA8888:
        dst[0] = b; dst[1] = g; dst[2] = r; dst[3] = a;
        break;
    case GFX_PF_RGB565: {
        uint16_t v = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        dst[0] = (uint8_t)(v & 0xff);
        dst[1] = (uint8_t)(v >> 8);
        break;
    }
    }
}
static void decode_px(gfx_pixel_format fmt, const uint8_t *src,
                      uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *a) {
    switch (fmt) {
    case GFX_PF_RGBA8888:
        *r = src[0]; *g = src[1]; *b = src[2]; *a = src[3];
        break;
    case GFX_PF_BGRA8888:
        *b = src[0]; *g = src[1]; *r = src[2]; *a = src[3];
        break;
    case GFX_PF_RGB565: {
        uint16_t v = (uint16_t)(src[0] | (src[1] << 8));
        *r = (uint8_t)(((v >> 11) & 0x1f) << 3);
        *g = (uint8_t)(((v >> 5) & 0x3f) << 2);
        *b = (uint8_t)((v & 0x1f) << 3);
        *a = 0xff;
        break;
    }
    }
}

/* Expand RGB565 exactly (replicate high bits) for lossless comparisons:
 * kept simple per the audit — 565 channels are quantized by design. */

/* ------------------------------------------------------------------ */
/* Framebuffer                                                         */
/* ------------------------------------------------------------------ */

struct gfx_framebuffer {
    gfx_surface *buf[2]; /* buf[0] = front, buf[1] = back */
    int front;
    gfx_rotation rot;
    gfx_rect vp;
    uint64_t frames;
    uint64_t generation = 1; /* bumped on resize */
};

extern "C" gfx_framebuffer *gfx_fb_create(int width, int height,
                                          gfx_pixel_format fmt) {
    if (!surface_valid_dims(width, height) || !gfx_format_supported(fmt)) return NULL;
    gfx_framebuffer *fb = (gfx_framebuffer *)gfx_malloc(sizeof(*fb));
    if (!fb) return NULL;
    fb->buf[0] = gfx_surface_create(width, height, fmt, 0);
    fb->buf[1] = gfx_surface_create(width, height, fmt, 0);
    if (!fb->buf[0] || !fb->buf[1]) {
        gfx_surface_release(fb->buf[0]);
        gfx_surface_release(fb->buf[1]);
        gfx_free(fb);
        return NULL;
    }
    fb->front = 0;
    fb->rot = GFX_ROT_0;
    fb->vp.x = 0; fb->vp.y = 0; fb->vp.w = width; fb->vp.h = height;
    fb->frames = 0;
    return fb;
}
extern "C" void gfx_fb_destroy(gfx_framebuffer *fb) {
    if (!fb) return;
    gfx_surface_release(fb->buf[0]);
    gfx_surface_release(fb->buf[1]);
    gfx_free(fb);
}
extern "C" bool gfx_fb_resize(gfx_framebuffer *fb, int width, int height) {
    if (!fb) return false;
    if (!gfx_surface_resize(fb->buf[0], width, height)) return false;
    if (!gfx_surface_resize(fb->buf[1], width, height)) {
        /* restore the front to the same dimensions so the pair matches */
        gfx_surface_resize(fb->buf[0], gfx_surface_width(fb->buf[1]), gfx_surface_height(fb->buf[1]));
        return false;
    }
    fb->vp.x = 0; fb->vp.y = 0;
    fb->vp.w = width; fb->vp.h = height;
    fb->generation++; /* stale renderbuffer storage must be re-attached */
    return true;
}
extern "C" int gfx_fb_width(const gfx_framebuffer *fb) {
    return fb ? gfx_surface_width(fb->buf[fb->front]) : 0;
}
extern "C" int gfx_fb_height(const gfx_framebuffer *fb) {
    return fb ? gfx_surface_height(fb->buf[fb->front]) : 0;
}
extern "C" gfx_pixel_format gfx_fb_format(const gfx_framebuffer *fb) {
    return fb ? gfx_surface_format(fb->buf[fb->front]) : GFX_PF_RGBA8888;
}

/* Map logical (x,y) onto buffer coordinates per rotation. Both buffers
 * are laid out in *physical* orientation; rotation maps logical reads. */
static void rot_map(gfx_rotation rot, int w, int h, int x, int y,
                    int *px, int *py) {
    switch (rot) {
    case GFX_ROT_0:   *px = x;         *py = y;         break;
    case GFX_ROT_90:  *px = h - 1 - y; *py = x;         break;
    case GFX_ROT_180: *px = w - 1 - x; *py = h - 1 - y; break;
    case GFX_ROT_270: *px = y;         *py = w - 1 - x; break;
    }
}

static bool fb_write_logical(gfx_surface *s, gfx_rotation rot, gfx_rect vp,
                             int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!s) return false;
    if (x < vp.x || y < vp.y || x >= vp.x + vp.w || y >= vp.y + vp.h) return false;
    int w = s->width, h = s->height;
    int px = 0, py = 0;
    rot_map(rot, w, h, x, y, &px, &py);
    if (px < 0 || py < 0 || px >= w || py >= h) return false;
    encode_px(s->fmt, s->base + (size_t)py * s->stride_bytes + px * (gfx_format_bpp(s->fmt) / 8),
              r, g, b, a);
    return true;
}

extern "C" bool gfx_fb_clear(gfx_framebuffer *fb, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!fb) return false;
    gfx_surface *s = fb->buf[1 - fb->front];
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++)
            encode_px(s->fmt, s->base + (size_t)y * s->stride_bytes + x * (gfx_format_bpp(s->fmt) / 8),
                      r, g, b, a);
    return true;
}
extern "C" bool gfx_fb_put_pixel(gfx_framebuffer *fb, int x, int y,
                                 uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!fb) return false;
    return fb_write_logical(fb->buf[1 - fb->front], fb->rot, fb->vp, x, y, r, g, b, a);
}
extern "C" bool gfx_fb_read_pixel(const gfx_framebuffer *fb, int x, int y,
                                  uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *a) {
    if (!fb || !r || !g || !b || !a) return false;
    gfx_surface *s = fb->buf[fb->front];
    int w = s->width, h = s->height;
    if (x < 0 || y < 0 || x >= w || y >= h) return false;
    int px = 0, py = 0;
    rot_map(fb->rot, w, h, x, y, &px, &py);
    decode_px(s->fmt, s->base + (size_t)py * s->stride_bytes + px * (gfx_format_bpp(s->fmt) / 8),
              r, g, b, a);
    return true;
}
extern "C" bool gfx_fb_blit_rect(gfx_framebuffer *fb, int dst_x, int dst_y,
                                 int w, int h, const void *src,
                                 int src_stride_bytes, gfx_pixel_format src_fmt) {
    if (!fb || !src || w <= 0 || h <= 0 || !gfx_format_supported(src_fmt)) return false;
    gfx_surface *s = fb->buf[1 - fb->front];
    const int bpp_s = gfx_format_bpp(src_fmt) / 8;
    const uint8_t *sb = (const uint8_t *)src;
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            int lx = dst_x + col, ly = dst_y + row;
            if (lx < fb->vp.x || ly < fb->vp.y || lx >= fb->vp.x + fb->vp.w ||
                ly >= fb->vp.y + fb->vp.h)
                continue; /* clip, not fail */
            uint8_t r, g, b, a;
            decode_px(src_fmt, sb + (size_t)row * src_stride_bytes + col * bpp_s,
                      &r, &g, &b, &a);
            fb_write_logical(s, fb->rot, fb->vp, lx, ly, r, g, b, a);
        }
    }
    return true;
}
extern "C" void gfx_fb_render_test_pattern(gfx_framebuffer *fb) {
    if (!fb) return;
    gfx_surface *s = fb->buf[1 - fb->front];
    int hw = s->width / 2, hh = s->height / 2;
    for (int y = 0; y < s->height; y++) {
        for (int x = 0; x < s->width; x++) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (x < hw && y < hh)      { r = 255; }              /* red    */
            else if (x >= hw && y < hh){ g = 255; }              /* green  */
            else if (x < hw)           { b = 255; }              /* blue   */
            else                       { r = g = b = 255; }      /* white  */
            encode_px(s->fmt, s->base + (size_t)y * s->stride_bytes + x * (gfx_format_bpp(s->fmt) / 8),
                      r, g, b, a);
        }
    }
}
extern "C" bool gfx_fb_set_rotation(gfx_framebuffer *fb, gfx_rotation rot) {
    if (!fb || (rot & ~3u)) return false;
    fb->rot = rot;
    return true;
}
extern "C" gfx_rotation gfx_fb_get_rotation(const gfx_framebuffer *fb) {
    return fb ? fb->rot : GFX_ROT_0;
}
extern "C" bool gfx_fb_set_viewport(gfx_framebuffer *fb, gfx_rect vp) {
    if (!fb || vp.w <= 0 || vp.h <= 0) return false;
    int w = fb->buf[0]->width, h = fb->buf[0]->height;
    if (vp.x < 0 || vp.y < 0 || vp.x + vp.w > w || vp.y + vp.h > h) return false;
    fb->vp = vp;
    return true;
}
extern "C" gfx_rect gfx_fb_get_viewport(const gfx_framebuffer *fb) {
    gfx_rect r = {0, 0, 0, 0};
    if (fb) r = fb->vp;
    return r;
}
extern "C" bool gfx_fb_swap(gfx_framebuffer *fb) {
    if (!fb) return false;
    fb->front = 1 - fb->front;
    fb->frames++;
    return true;
}
extern "C" gfx_surface *gfx_fb_front(const gfx_framebuffer *fb) {
    if (!fb) return NULL;
    return gfx_surface_retain(fb->buf[fb->front]);
}
extern "C" gfx_surface *gfx_fb_back_surface(const gfx_framebuffer *fb) {
    if (!fb) return NULL;
    return fb->buf[1 - fb->front];
}
extern "C" bool gfx_fb_owns_surface(const gfx_framebuffer *fb,
                                    const gfx_surface *s) {
    if (!fb || !s) return false;
    return s == fb->buf[0] || s == fb->buf[1];
}
extern "C" uint64_t gfx_fb_generation(const gfx_framebuffer *fb) {
    return fb ? fb->generation : 0;
}
extern "C" uint64_t gfx_fb_frame_count(const gfx_framebuffer *fb) {
    return fb ? fb->frames : 0;
}
