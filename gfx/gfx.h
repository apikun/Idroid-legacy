/* gfx — iDroid Legacy graphics compatibility layer (Framebuffer + GLES + EAGL).
 *
 * A portable C-API module with a software reference GLES 2.0 backend:
 *   - gfx_*   : surfaces, framebuffer (formats, stride, pixel ops, swap, rotation)
 *   - gl*     : GLES 2.0 subset (software rasterizer + GLSL ES 1.00 subset)
 *   - eagl_*  : EAGL context / drawable compatibility (renderbufferStorage,
 *               presentRenderbuffer, sharegroups, resource lifecycle)
 *
 * Scope is documented honestly in gfx/README.md and docs/TEST-REPORT-GRAPHICS.md:
 * the software backend renders real pixels (verified by pixel tests); full GLSL,
 * mipmapping, line/point primitives and a real Android display path are NOT
 * implemented. The Android bridge lives in gfx_android.cpp and is compiled only
 * for Android builds; it passes the audit APK on the Android emulator and is
 * NOT TESTED on a physical device.
 */
#ifndef GFX_GFX_H
#define GFX_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Memory: all module allocations go through the counting allocator.   */
/* gfx_live_allocations() lets tests prove there is no resource leak.  */
/* ------------------------------------------------------------------ */

size_t gfx_live_allocations(void);

/* ------------------------------------------------------------------ */
/* Pixel formats                                                       */
/* ------------------------------------------------------------------ */

typedef enum gfx_pixel_format {
    GFX_PF_RGBA8888 = 0, /* bytes in memory: R,G,B,A                      */
    GFX_PF_BGRA8888 = 1, /* bytes in memory: B,G,R,A (iOS kEAGLColorFormatRGBA8
                            and Android HAL the same way)                  */
    GFX_PF_RGB565   = 2, /* little-endian u16: rrrrrggg gggbbbbb          */
} gfx_pixel_format;

int gfx_format_bpp(gfx_pixel_format fmt);        /* bits per pixel        */
const char *gfx_format_name(gfx_pixel_format fmt);
bool gfx_format_supported(gfx_pixel_format fmt);

/* ------------------------------------------------------------------ */
/* Surface: a reference-counted pixel buffer with stride alignment.    */
/* This is also what the Android bridge wraps ANativeWindow into.      */
/* ------------------------------------------------------------------ */

typedef struct gfx_surface gfx_surface;

/* stride_alignment_bytes 0 selects the default (64). */
gfx_surface *gfx_surface_create(int width, int height, gfx_pixel_format fmt,
                                int stride_alignment_bytes);
gfx_surface *gfx_surface_retain(gfx_surface *s);
void gfx_surface_release(gfx_surface *s);
/* Reallocate to new dimensions (contents become undefined). Returns false
 * on bad arguments or if the surface was not resized. */
bool gfx_surface_resize(gfx_surface *s, int width, int height);
int gfx_surface_width(const gfx_surface *s);
int gfx_surface_height(const gfx_surface *s);
gfx_pixel_format gfx_surface_format(const gfx_surface *s);
int gfx_surface_stride_bytes(const gfx_surface *s); /* bytes per row      */
size_t gfx_surface_size_bytes(const gfx_surface *s);
void *gfx_surface_base(gfx_surface *s);
int gfx_surface_refcount(const gfx_surface *s);

/* ------------------------------------------------------------------ */
/* Framebuffer: double-buffered display target with logical rotation   */
/* and viewport. Rendering goes to the back buffer; gfx_fb_swap makes  */
/* it visible (pointer flip — the front buffer always holds a whole,   */
/* complete frame, so no torn/partial frame is ever observable).       */
/* ------------------------------------------------------------------ */

typedef struct gfx_framebuffer gfx_framebuffer;

typedef enum gfx_rotation {
    GFX_ROT_0   = 0,
    GFX_ROT_90  = 1, /* logical (x,y) -> physical (H-1-y, x)            */
    GFX_ROT_180 = 2,
    GFX_ROT_270 = 3,
} gfx_rotation;

typedef struct gfx_rect { int x, y, w, h; } gfx_rect;

gfx_framebuffer *gfx_fb_create(int width, int height, gfx_pixel_format fmt);
void gfx_fb_destroy(gfx_framebuffer *fb);
/* Resolution change: reallocates both buffers, resets viewport to full. */
bool gfx_fb_resize(gfx_framebuffer *fb, int width, int height);
int gfx_fb_width(const gfx_framebuffer *fb);
int gfx_fb_height(const gfx_framebuffer *fb);
gfx_pixel_format gfx_fb_format(const gfx_framebuffer *fb);

/* Pixel writes go to the back buffer in logical coordinates (rotation is
 * applied by the reader, see gfx_fb_read_pixel). All are bounds-checked
 * and return false instead of corrupting memory on out-of-range input.  */
bool gfx_fb_clear(gfx_framebuffer *fb, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
bool gfx_fb_put_pixel(gfx_framebuffer *fb, int x, int y,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a);
bool gfx_fb_read_pixel(const gfx_framebuffer *fb, int x, int y,
                       uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *a);
/* Blit a foreign buffer into the back buffer, converting formats.
 * Clipped to the framebuffer; returns false only on null/zero-size input. */
bool gfx_fb_blit_rect(gfx_framebuffer *fb, int dst_x, int dst_y,
                      int w, int h, const void *src,
                      int src_stride_bytes, gfx_pixel_format src_fmt);
/* Four quadrants: top-left red, top-right green, bottom-left blue,
 * bottom-right white — the audit test pattern. */
void gfx_fb_render_test_pattern(gfx_framebuffer *fb);

bool gfx_fb_set_rotation(gfx_framebuffer *fb, gfx_rotation rot);
gfx_rotation gfx_fb_get_rotation(const gfx_framebuffer *fb);
/* Viewport in logical coordinates; clamped to the surface. */
bool gfx_fb_set_viewport(gfx_framebuffer *fb, gfx_rect vp);
gfx_rect gfx_fb_get_viewport(const gfx_framebuffer *fb);

/* Present: flips back/front. Returns false if fb is NULL. */
bool gfx_fb_swap(gfx_framebuffer *fb);
/* The presented (front) buffer, retained — caller releases. */
gfx_surface *gfx_fb_front(const gfx_framebuffer *fb);
/* The current back (render) target — BORROWED: valid until the next
 * swap, resize or destroy. Used by the EAGL renderbuffer bridge. */
gfx_surface *gfx_fb_back_surface(const gfx_framebuffer *fb);
/* True if s is one of this framebuffer's two surfaces. */
bool gfx_fb_owns_surface(const gfx_framebuffer *fb, const gfx_surface *s);
/* Bumped on every resize; lets renderbuffer bridges detect stale storage. */
uint64_t gfx_fb_generation(const gfx_framebuffer *fb);
/* Monotonic count of successful swaps. */
uint64_t gfx_fb_frame_count(const gfx_framebuffer *fb);

#ifdef __cplusplus
}
#endif
#endif /* GFX_GFX_H */
