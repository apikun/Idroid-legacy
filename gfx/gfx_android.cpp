/* gfx_android.cpp — Android Surface bridge (EGL + ANativeWindow).
 *
 * Builds only for Android (NDK or AOSP headers: <android/native_window.h>,
 * <EGL/egl.h>, <EGL/eglext.h>).
 *
 * STATUS: PASS on the Android emulator only (Android 10 x86 image,
 * software CPU and SwiftShader GL; see docs/TEST-REPORT-GRAPHICS.md).
 * NOT TESTED on a physical ARM64 device.
 *
 * It implements the glue the audit's "Android Surface Integration" and
 * "Android presentation" items need:
 *
 *   gfx_android_surface_from_window  ANativeWindow -> gfx_surface wrapper
 *   gfx_android_init                 EGL context with GLES 2.0
 *   gfx_android_present              eglSwapBuffers presentation
 *   gfx_android_handle_surface_change  resize/destroy callbacks
 *
 * Every entry point is defensive: surface destruction and EGL loss return
 * errors instead of touching freed storage, matching the gfx module's
 * lifecycle rules.
 */
#ifdef __ANDROID__

#include "gfx_android.h"

/* The device path uses the REAL GLES driver — our software subset
 * (gles2.h) is intentionally NOT included here to avoid symbol clashes
 * with the platform headers. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>
#include <stdlib.h>

/* The bridge is built with -DANDROID_STL=none (no libc++): no new/
 * delete, no STL. calloc zero-initializes every field, which is also
 * what makes the early-goto cleanup path safe: EGL_NO_DISPLAY,
 * EGL_NO_SURFACE and EGL_NO_CONTEXT are all 0 in EGL. */

struct gfx_android_display {
    EGLDisplay display;
    EGLConfig config;
    EGLContext context;
    EGLSurface surface;
    ANativeWindow *window;
    int width, height;
    bool ok;
};

/* Last EGL call gfx_android_init failed in, for diagnostics. */
static const char *g_fail_step;
static int g_fail_info; /* e.g. the number of matching configs */
static bool g_config_has_alpha; /* RGBA 8/8/8/8, else the RGB 8/8/8 fallback */

const char *gfx_android_last_fail_step(void) {
    return g_fail_step;
}

int gfx_android_last_fail_info(void) {
    return g_fail_info;
}

int gfx_android_config_has_alpha(void) {
    return g_config_has_alpha;
}

static const EGLint kCtxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
static const EGLint kCfgAttribs[] = {
    EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_NONE};
static const EGLint kCfgAttribsNoAlpha[] = {
    EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};

struct gfx_android_display *gfx_android_init(ANativeWindow *window) {
    if (!window) return NULL;
    EGLint n = 0; /* declared up front: goto must not skip an initializer */
    struct gfx_android_display *d =
        (struct gfx_android_display *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->window = window;
    ANativeWindow_acquire(window);
    g_fail_step = "eglGetDisplay";
    d->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (d->display == EGL_NO_DISPLAY) goto fail;
    g_fail_step = "eglInitialize";
    if (!eglInitialize(d->display, NULL, NULL)) goto fail;
    g_fail_step = "eglChooseConfig";
    if (!eglChooseConfig(d->display, kCfgAttribs, &d->config, 1, &n) || n != 1) {
        /* RGBA 8/8/8/8 is the usual window format; fall back to a
         * config without alpha for drivers that expose none. */
        g_fail_info = n;
        n = 0;
        if (!eglChooseConfig(d->display, kCfgAttribsNoAlpha, &d->config, 1,
                             &n) ||
            n != 1)
            goto fail;
        g_config_has_alpha = false;
    } else {
        g_config_has_alpha = true;
    }
    g_fail_step = "eglCreateWindowSurface";
    d->surface = eglCreateWindowSurface(d->display, d->config,
                                        (EGLNativeWindowType)window, NULL);
    if (d->surface == EGL_NO_SURFACE) goto fail;
    g_fail_step = "eglCreateContext";
    d->context = eglCreateContext(d->display, d->config, EGL_NO_CONTEXT,
                                  kCtxAttribs);
    if (d->context == EGL_NO_CONTEXT) goto fail;
    g_fail_step = "eglMakeCurrent";
    if (!eglMakeCurrent(d->display, d->surface, d->surface, d->context))
        goto fail;
    g_fail_step = NULL;
    eglQuerySurface(d->display, d->surface, EGL_WIDTH, &d->width);
    eglQuerySurface(d->display, d->surface, EGL_HEIGHT, &d->height);
    d->ok = true;
    return d;
fail:
    gfx_android_shutdown(d);
    return NULL;
}

void gfx_android_shutdown(struct gfx_android_display *d) {
    if (!d) return;
    if (d->display != EGL_NO_DISPLAY) {
        eglMakeCurrent(d->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        if (d->context != EGL_NO_CONTEXT)
            eglDestroyContext(d->display, d->context);
        if (d->surface != EGL_NO_SURFACE)
            eglDestroySurface(d->display, d->surface);
        eglTerminate(d->display);
    }
    if (d->window) ANativeWindow_release(d->window);
    free(d);
}

/* Presentation on the device: real eglSwapBuffers. The gfx module's
 * double-buffered fb swap is NOT used on this path — EGL owns the
 * buffer queue (its own double/triple buffering, which is what prevents
 * tearing on real hardware). */
bool gfx_android_present(struct gfx_android_display *d) {
    if (!d || !d->ok) return false;
    return eglSwapBuffers(d->display, d->surface) == EGL_TRUE;
}

/* Surface changes (rotation, resize): query new dimensions; the caller
 * re-runs renderbufferStorage:fromDrawable with the new size, exactly
 * like CAEAGLLayer on iOS. */
bool gfx_android_handle_surface_change(struct gfx_android_display *d,
                                       int *out_w, int *out_h) {
    if (!d || !d->ok) return false;
    EGLint w = 0, h = 0;
    if (!eglQuerySurface(d->display, d->surface, EGL_WIDTH, &w) ||
        !eglQuerySurface(d->display, d->surface, EGL_HEIGHT, &h))
        return false;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return true;
}

/* Framebuffer readback of the presented frame for on-device self-tests:
 * glReadPixels of the current back buffer. */
bool gfx_android_read_frame(struct gfx_android_display *d, int x, int y,
                            int w, int h, uint8_t *out_rgba) {
    if (!d || !d->ok || !out_rgba) return false;
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out_rgba);
    return glGetError() == GL_NO_ERROR;
}

int gfx_android_display_width(const struct gfx_android_display *d) {
    return d ? d->width : 0;
}

int gfx_android_display_height(const struct gfx_android_display *d) {
    return d ? d->height : 0;
}

#else

/* Non-Android builds: translation unit intentionally empty. The Android
 * path is built and run only by the audit APK (gfx/android/). */
typedef int gfx_android_not_compiled_placeholder;

#endif /* __ANDROID__ */
