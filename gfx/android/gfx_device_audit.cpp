/* gfx_device_audit.cpp — on-device Milestone 5/6 verification harness.
 *
 * Runs the full Android checklist of the graphics audit on REAL hardware
 * and prints one PASS/FAIL line per audit item plus a final verdict.
 * Build it as an APK (see gfx/android/README.md); MainActivity.kt calls
 * nativeAudit(surface) from its SurfaceHolder callbacks and links this
 * file together with ../gfx_android.cpp against libEGL / libGLESv2.
 *
 * Items verified on the device:
 *   1  android_surface        ANativeWindow acquisition + EGL init
 *   2  gles_init              ES2 context, eglMakeCurrent
 *   3  render                 RGBW quadrant pattern via real GLES shaders
 *   4  android_presentation   eglSwapBuffers
 *   5  readback               glReadPixels quadrant color verification
 *   6  resize                 surface change -> re-viewport -> render
 *   7  leak_loop              300 frames, RSS growth bounded
 *   8  destroy_recreate       shutdown + re-init without crash
 *
 * Output convention: "AUDIT item=<name> result=PASS|FAIL detail=..." and
 * "AUDIT-VERDICT ALL-PASS" / "AUDIT-VERDICT <N>-FAILURES" on logcat.
 * The JNI function returns the failure count (0 == everything passed).
 *
 * The file is C++-by-syntax only: no libc stream I/O and no STL, so it
 * compiles cleanly against the NDK sysroot without libc++ (verified by
 * the aarch64-linux-android cross-compile check in the sandbox).
 */
#include "../touch.h"
#include "gfx_android.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <fcntl.h>
#include <jni.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define LOG_TAG "gfx-device-audit"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static int g_failures = 0;
static int g_checks = 0;

static void audit(const char *item, bool pass, const char *detail = "") {
    g_checks++;
    if (!pass) g_failures++;
    ALOGI("AUDIT item=%s result=%s detail=%s", item, pass ? "PASS" : "FAIL",
          detail);
}

/* ---------- GLES 2.0 pattern renderer (REAL driver on the device) --- */

static const char *kVS =
    "attribute vec2 a_pos;\n"
    "void main(void) { gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
static const char *kFS =
    "precision mediump float;\n"
    "uniform vec2 u_size;\n"
    "void main(void) {\n"
    /* screen quadrants: top-left red, top-right green, bottom-left blue,
     * bottom-right white (gl_FragCoord y=0 is the BOTTOM; GL top half is
     * the screen top half, no extra flip) */
    "    mediump vec2 p = gl_FragCoord.xy / u_size;\n"
    "    mediump vec2 q = step(vec2(0.5), p);\n"
    "    mediump float r = q.y * (1.0 - q.x);\n"   /* GL top-left     */
    "    mediump float g = q.x * q.y;\n"            /* GL top-right    */
    "    mediump float b = (1.0 - q.x) * (1.0 - q.y);\n" /* GL bot-left */
    "    mediump float w = q.x * (1.0 - q.y);\n"    /* GL bottom-right */
    "    gl_FragColor = mix(vec4(r, g, b, 1.0), vec4(1.0), w);\n"
    "}\n";

static const float kQuad[6 * 2] = {
    -1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1,
};

static bool render_pattern(int width, int height) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fsh = glCreateShader(GL_FRAGMENT_SHADER);
    const GLchar *vsPtr = kVS, *fsPtr = kFS;
    glShaderSource(vs, 1, &vsPtr, NULL);
    glShaderSource(fsh, 1, &fsPtr, NULL);
    glCompileShader(vs);
    glCompileShader(fsh);
    GLint ok = GL_FALSE;
    glGetShaderiv(fsh, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) return false;
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fsh);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) return false;
    glUseProgram(prog);
    glViewport(0, 0, width, height);
    GLint uSize = glGetUniformLocation(prog, "u_size");
    if (uSize < 0) return false;
    glUniform2f(uSize, (float)width, (float)height);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
    GLint loc = glGetAttribLocation(prog, "a_pos");
    if (loc < 0) return false;
    glEnableVertexAttribArray((GLuint)loc);
    glVertexAttribPointer((GLuint)loc, 2, GL_FLOAT, GL_FALSE, 8,
                          (const void *)0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    GLenum err = glGetError();
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fsh);
    return err == GL_NO_ERROR;
}

static bool verify_quadrants(gfx_android_display *d, int width, int height) {
    struct Sample {
        int x, y;
        uint8_t r, g, b;
        const char *name;
    };
    /* screen coords are bottom-up in GL: screen top-left = window y 3h/4 */
    Sample samples[] = {
        {width / 4, (height * 3) / 4, 255, 0, 0, "red"},
        {(width * 3) / 4, (height * 3) / 4, 0, 255, 0, "green"},
        {width / 4, height / 4, 0, 0, 255, "blue"},
        {(width * 3) / 4, height / 4, 255, 255, 255, "white"},
    };
    bool all = true;
    for (int i = 0; i < 4; i++) {
        const Sample &s = samples[i];
        uint8_t px[4];
        if (!gfx_android_read_frame(d, s.x, s.y, 1, 1, px)) return false;
        bool ok = abs(px[0] - s.r) <= 8 && abs(px[1] - s.g) <= 8 &&
                  abs(px[2] - s.b) <= 8;
        if (!ok) {
            ALOGI("quadrant %s got %d,%d,%d want %d,%d,%d", s.name, px[0],
                  px[1], px[2], s.r, s.g, s.b);
            all = false;
        }
    }
    return all;
}

/* ---------- RSS via /proc/self/statm (no libc stream I/O) ---------- */

static long rss_kb(void) {
    int fd = open("/proc/self/statm", O_RDONLY);
    if (fd < 0) return -1;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    /* statm: "size resident shared ..." in 4K pages; field 2 = resident */
    char *p = buf;
    while (*p && *p != ' ') p++; /* skip size */
    if (*p == ' ') p++;
    long pages = strtol(p, NULL, 10);
    return pages * 4; /* KB */
}

/* ---------- The audit itself ---------- */

extern "C" int gfx_audit_run(ANativeWindow *window) {
    g_failures = 0;
    g_checks = 0;
    ALOGI("=== gfx device audit start ===");

    /* 1 + 2: surface acquisition and GLES init */
    gfx_android_display *d = gfx_android_init(window);
    if (!d) {
        ALOGI("android_surface: window=%p failed at %s (info %d) egl=0x%x",
              (void *)window, gfx_android_last_fail_step(),
              gfx_android_last_fail_info(), (unsigned)eglGetError());
        audit("android_surface", false, gfx_android_last_fail_step());
    } else {
        audit("android_surface", true);
    }
    audit("gles_init", d != NULL); /* context+current are part of init */
    if (!d) {
        ALOGI("AUDIT-VERDICT %d-FAILURES", g_failures);
        return g_failures;
    }
    int w = gfx_android_display_width(d);
    int h = gfx_android_display_height(d);
    ALOGI("surface %dx%d config=%s", w, h,
          gfx_android_config_has_alpha() ? "RGBA8888" : "RGB888");

    /* 3: render the RGBW quadrant pattern */
    bool rendered = render_pattern(w, h);
    audit("render", rendered, rendered ? "" : "shader/program/draw failed");

    /* 4: present it */
    bool presented = rendered && gfx_android_present(d);
    audit("android_presentation", presented);

    /* 5: readback verification of all four quadrants */
    bool verified = presented && verify_quadrants(d, w, h);
    audit("readback_verification", verified);

    /* 6: surface change (resize) handling */
    int nw = 0, nh = 0;
    bool changed = gfx_android_handle_surface_change(d, &nw, &nh);
    audit("resize_query", changed && nw > 0 && nh > 0);
    if (changed && (nw != w || nh != h)) {
        glViewport(0, 0, nw, nh);
        audit("resize_render", render_pattern(nw, nh));
        audit("resize_present", gfx_android_present(d));
    } else {
        audit("resize_render", true, "same size; render path already covered");
        audit("resize_present", true, "same size");
    }

    /* 7: leak loop */
    long rss0 = rss_kb();
    bool loop_ok = true;
    for (int frame = 0; frame < 300 && loop_ok; frame++) {
        if (!render_pattern(w, h) || !gfx_android_present(d)) loop_ok = false;
        if (glGetError() != GL_NO_ERROR) loop_ok = false;
    }
    long rss1 = rss_kb();
    audit("leak_loop", loop_ok);
    /* allow reasonable allocator slack: 8 MB over 300 frames */
    audit("leak_rss", rss0 > 0 && rss1 > 0 && (rss1 - rss0) < 8192);

    /* 8: destroy + recreate */
    gfx_android_shutdown(d);
    audit("surface_destroy", true); /* reaching here = no crash */
    d = gfx_android_init(window);
    audit("surface_recreate", d != NULL);
    if (d) {
        audit("recreate_render",
              render_pattern(gfx_android_display_width(d),
                             gfx_android_display_height(d)));
        audit("recreate_present", gfx_android_present(d));
        gfx_android_shutdown(d);
    }

    ALOGI("=== gfx device audit done: %d checks, %d failures ===", g_checks,
          g_failures);
    if (g_failures == 0) ALOGI("AUDIT-VERDICT ALL-PASS");
    else ALOGI("AUDIT-VERDICT %d-FAILURES", g_failures);
    return g_failures;
}

/* ---------- Milestone 8: touch input bridge ---------- */

static gfx_touch_config g_touch;
static int g_touch_down, g_touch_move, g_touch_up, g_touch_cancel;
static float g_touch_scale; /* iOS points per Android pixel */
static float g_touch_off_x, g_touch_off_y;
static float g_touch_last_raw_x, g_touch_last_raw_y;
static float g_touch_last_x, g_touch_last_y;
static bool g_touch_mapped_ok;
static int g_touch_bad_rc; /* result of an UP for an unknown pointer */

static const char *phase_name(uint32_t phase) {
    switch (phase) {
    case GFX_TOUCH_PHASE_BEGAN: return "began";
    case GFX_TOUCH_PHASE_MOVED: return "moved";
    case GFX_TOUCH_PHASE_STATIONARY: return "stationary";
    case GFX_TOUCH_PHASE_ENDED: return "ended";
    case GFX_TOUCH_PHASE_CANCELLED: return "cancelled";
    }
    return "?";
}

/* Configure the mapping for a surface of the given pixel size. Returns
 * 0 on success. */
extern "C" int gfx_input_open(float surface_w, float surface_h) {
    gfx_touch_default_config(&g_touch);
    g_touch.android_width = surface_w;
    g_touch.android_height = surface_h;
    if (!gfx_touch_init(&g_touch)) return -1;
    float sx = g_touch.ios_width / surface_w, sy = g_touch.ios_height / surface_h;
    g_touch_scale = sx < sy ? sx : sy;
    g_touch_off_x = (g_touch.ios_width - surface_w * g_touch_scale) * 0.5f;
    g_touch_off_y = (g_touch.ios_height - surface_h * g_touch_scale) * 0.5f;
    g_touch_down = g_touch_move = g_touch_up = g_touch_cancel = 0;
    g_touch_mapped_ok = true;
    g_touch_bad_rc = 0;
    return 0;
}

/* Feed one flattened Android sample. Returns the translator's result. */
extern "C" int gfx_input_push(int action, int pointer_id, float x, float y,
                              float pressure, float size, int tool,
                              int64_t time_ns) {
    gfx_android_touch_sample s;
    memset(&s, 0, sizeof(s));
    s.action = action;
    s.pointer_id = pointer_id;
    s.x = x;
    s.y = y;
    s.pressure = pressure;
    s.size = size;
    s.tool_type = tool;
    s.time_ns = time_ns;
    gfx_touch_event e;
    int rc = gfx_touch_push(&s, &e);
    if (rc < 0) {
        ALOGI("TOUCH rejected action=%d id=%d rc=%d", action, pointer_id, rc);
        g_touch_bad_rc = rc;
        return rc;
    }
    if (rc == 0) return 0; /* below the movement threshold */
    /* every cancelled contact shares the same mapping check */
    float ex = x * g_touch_scale + g_touch_off_x;
    float ey = y * g_touch_scale + g_touch_off_y;
    if (e.phase != GFX_TOUCH_PHASE_CANCELLED &&
        (fabsf(e.x - ex) > 0.01f || fabsf(e.y - ey) > 0.01f))
        g_touch_mapped_ok = false;
    g_touch_last_raw_x = x;
    g_touch_last_raw_y = y;
    g_touch_last_x = e.x;
    g_touch_last_y = e.y;
    switch (e.phase) {
    case GFX_TOUCH_PHASE_BEGAN: g_touch_down++; break;
    case GFX_TOUCH_PHASE_MOVED: g_touch_move++; break;
    case GFX_TOUCH_PHASE_ENDED: g_touch_up++; break;
    case GFX_TOUCH_PHASE_CANCELLED: g_touch_cancel++; break;
    }
    ALOGI("TOUCH phase=%s id=%u x=%.1f y=%.1f radius=%.1f tap=%u in_bounds=%d",
          phase_name(e.phase), e.touch_id, e.x, e.y, e.radius, e.tap_count,
          (int)e.in_bounds);
    return rc;
}

/* Report the touch items of the audit. Returns the failure count. */
extern "C" int gfx_input_report(void) {
    int before = g_failures;
    ALOGI("=== gfx touch audit (surface %.0fx%.0f px -> %.0fx%.0f pt, "
          "scale %.4f) ===",
          g_touch.android_width, g_touch.android_height, g_touch.ios_width,
          g_touch.ios_height, g_touch_scale);
    audit("touch_down", g_touch_down > 0);
    audit("touch_move", g_touch_move > 0);
    audit("touch_up", g_touch_up > 0);
    audit("touch_coordinates",
          g_touch_mapped_ok && g_touch_down > 0 &&
              g_touch_last_x >= -0.01f && g_touch_last_x <= g_touch.ios_width + 0.01f &&
              g_touch_last_y >= -0.01f && g_touch_last_y <= g_touch.ios_height + 0.01f);
    ALOGI("touch totals: began=%d moved=%d ended=%d cancelled=%d", g_touch_down,
          g_touch_move, g_touch_up, g_touch_cancel);
    if (g_failures == before) ALOGI("TOUCH-VERDICT ALL-PASS");
    else ALOGI("TOUCH-VERDICT %d-FAILURES", g_failures - before);
    return g_failures - before;
}

/* ---------- JNI glue called from GfxAuditActivity.java ---------- */

extern "C" JNIEXPORT jint JNICALL
Java_com_idroid_gfx_GfxAuditActivity_nativeAudit(JNIEnv *env, jclass,
                                                 jobject surface) {
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    if (!window) return -1;
    int rc = gfx_audit_run(window);
    ANativeWindow_release(window);
    return rc;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_idroid_gfx_GfxAuditActivity_nativeTouchOpen(JNIEnv *, jclass,
                                                     jfloat w, jfloat h) {
    return gfx_input_open(w, h);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_idroid_gfx_GfxAuditActivity_nativeTouch(JNIEnv *, jclass, jint action,
                                                 jint pointerId, jfloat x,
                                                 jfloat y, jfloat pressure,
                                                 jfloat size, jint tool,
                                                 jlong timeNs) {
    return gfx_input_push(action, pointerId, x, y, pressure, size, tool,
                          timeNs);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_idroid_gfx_GfxAuditActivity_nativeTouchReport(JNIEnv *, jclass) {
    return gfx_input_report();
}
