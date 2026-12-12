/* eagl.h — EAGL / CAEAGLLayer compatibility API (subset).
 *
 * Models the iOS 7 EAGL surface used by clients:
 *   - EAGLContext initWithAPI:        eagl_context_create
 *   - +setCurrentContext / currentContext
 *   - CAEAGLLayer drawable storage    eagl_drawable_*
 *   - renderbufferStorage:fromDrawable:
 *   - presentRenderbuffer:
 *
 * Honest scope (see docs/TEST-REPORT-GRAPHICS.md): ES1 contexts are refused;
 * ES3 is accepted but runs the ES2-semantics software subset; sharegroups
 * carry identity only (cross-context GL object sharing is NOT implemented);
 * the drawable is double-buffered and presents by pointer flip.
 */
#ifndef GFX_EAGL_H
#define GFX_EAGL_H

#include "gfx.h"
#include "gles2.h" /* GLuint for the GL-facing renderbuffer calls */

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    kEAGLRenderingAPIOpenGLES1 = 1,
    kEAGLRenderingAPIOpenGLES2 = 2,
    kEAGLRenderingAPIOpenGLES3 = 3,
} eagl_api;

typedef struct eagl_context eagl_context;
typedef struct eagl_sharegroup eagl_sharegroup;
typedef struct eagl_drawable eagl_drawable;

/* context */
eagl_context *eagl_context_create(eagl_api api);
eagl_context *eagl_context_create_in_sharegroup(eagl_api api,
                                                eagl_sharegroup *sg);
bool eagl_context_destroy(eagl_context *ctx);
int eagl_context_api(const eagl_context *ctx);
bool eagl_set_current_context(eagl_context *ctx);
eagl_context *eagl_get_current_context(void);
eagl_sharegroup *eagl_context_sharegroup(const eagl_context *ctx);
size_t eagl_context_live_objects(const eagl_context *ctx);
void *eagl_context_gl(const eagl_context *ctx); /* gles2_context escape hatch */

/* drawable (CAEAGLLayer backing store; double-buffered) */
eagl_drawable *eagl_drawable_create(int width, int height,
                                    gfx_pixel_format fmt);
void eagl_drawable_retain(eagl_drawable *d);
void eagl_drawable_release(eagl_drawable *d);
/* After a resize the caller must re-run
 * eagl_renderbuffer_storage_from_drawable (like CAEAGLLayer on iOS). */
bool eagl_drawable_resize(eagl_drawable *d, int width, int height);
int eagl_drawable_width(const eagl_drawable *d);
int eagl_drawable_height(const eagl_drawable *d);
gfx_pixel_format eagl_drawable_format(const eagl_drawable *d);
const char *eagl_drawable_color_format_name(const eagl_drawable *d);
uint64_t eagl_drawable_frame_count(const eagl_drawable *d);
gfx_framebuffer *eagl_drawable_framebuffer(const eagl_drawable *d);

/* GL-facing operations (EAGL semantics: context must be current) */
bool eagl_renderbuffer_storage_from_drawable(eagl_context *ctx,
                                             GLuint renderbuffer,
                                             eagl_drawable *drawable);
bool eagl_present_renderbuffer(eagl_context *ctx, GLuint renderbuffer);

#ifdef __cplusplus
}
#endif
#endif /* GFX_EAGL_H */
