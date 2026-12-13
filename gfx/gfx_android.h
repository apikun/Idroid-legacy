/* gfx_android.h — Android Surface bridge API (EGL + ANativeWindow).
 *
 * Compiled only for Android builds (__ANDROID__). The on-device audit
 * harness (android/gfx_device_audit.cpp) drives these entry points to run
 * the Milestone 5/6 verification checklist on real hardware.
 *
 * STATUS: PASS on the Android emulator (Android 10 x86 image, software
 * CPU and SwiftShader GL; docs/TEST-REPORT-GRAPHICS.md §7). NOT TESTED on
 * a physical ARM64 device. */
#ifndef GFX_ANDROID_H
#define GFX_ANDROID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ANativeWindow;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gfx_android_display gfx_android_display;

/* EGL init: display/config/context + window surface for `window`.
 * Returns NULL on failure (and cleans up internally). */
gfx_android_display *gfx_android_init(struct ANativeWindow *window);
void gfx_android_shutdown(gfx_android_display *d);
/* Name of the EGL call the last gfx_android_init failed in, NULL if none. */
const char *gfx_android_last_fail_step(void);
/* Extra detail for that failure (0 when there is none). */
int gfx_android_last_fail_info(void);
/* Non-zero when the display uses an RGBA 8/8/8/8 config (else RGB 8/8/8). */
int gfx_android_config_has_alpha(void);

/* Real presentation: eglSwapBuffers. False on EGL loss / dead surface. */
bool gfx_android_present(gfx_android_display *d);

/* Surface changes (rotation/resize): query current dimensions. The
 * caller re-runs renderbufferStorage:fromDrawable with the new size. */
bool gfx_android_handle_surface_change(gfx_android_display *d, int *out_w,
                                       int *out_h);

/* On-device self-test readback of the current back buffer. */
bool gfx_android_read_frame(gfx_android_display *d, int x, int y, int w,
                            int h, uint8_t *out_rgba);

int gfx_android_display_width(const gfx_android_display *d);
int gfx_android_display_height(const gfx_android_display *d);

#ifdef __cplusplus
}
#endif
#endif /* GFX_ANDROID_H */
