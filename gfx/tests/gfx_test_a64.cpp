/* gfx_test_a64.cpp — compact aarch64 build of the gfx audit suite.
 *
 * Same sources as the host suite, compiled as a static aarch64-musl binary
 * and executed under qemu-aarch64 (the ikernel execution model: real ARM64
 * guest code, no instruction emulation of guest logic). Exercises:
 * framebuffer formats/stride/pattern, GLES context + shader + program +
 * triangle render + pixel verification, EAGL drawable present, error
 * reporting, IOSurface + CoreAnimation compositing (M7 subset), and
 * allocation-balance cleanup. Exit code = failure count. */
#include "../ca.h"
#include "../eagl.h"
#include "../gfx.h"
#include "../gles2.h"
#include "../iosurface.h"
#include "../touch.h"
#include "../gles2_int.h"

#include <cmath>
#include <cstdio>
#include <cstring>

static int g_fail = 0;
static int g_checks = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        g_checks++;                                                     \
        if (!(cond)) {                                                  \
            g_fail++;                                                   \
            printf("FAIL %d  %s\n", __LINE__, #cond);                   \
        }                                                               \
    } while (0)

static bool px_eq(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t R,
                  uint8_t G, uint8_t B, uint8_t A, int tol = 3) {
    return std::abs(r - R) <= tol && std::abs(g - G) <= tol &&
           std::abs(b - B) <= tol && std::abs(a - A) <= tol;
}

static const char *kVS =
    "attribute vec4 a_position;\n"
    "attribute vec4 a_color;\n"
    "uniform mat4 u_mvp;\n"
    "varying vec4 v_color;\n"
    "void main(void) {\n"
    "    v_color = a_color;\n"
    "    gl_Position = u_mvp * a_position;\n"
    "}\n";
static const char *kFS =
    "precision mediump float;\n"
    "varying vec4 v_color;\n"
    "void main(void) {\n"
    "    gl_FragColor = v_color;\n"
    "}\n";
static const float kTriVerts[3 * 8] = {
    -0.5f, -0.5f, 0, 1, 1, 0, 0, 1,
    0.5f, -0.5f, 0, 1, 0, 1, 0, 1,
    0.0f, 0.5f, 0, 1, 0, 0, 1, 1,
};

int main(void) {
    size_t baseline = gfx_live_allocations();
    printf("gfx aarch64 test suite\n");

    /* [F] framebuffer: allocation, stride, formats, pattern */
    gfx_framebuffer *fb = gfx_fb_create(64, 64, GFX_PF_RGBA8888);
    CHECK(fb != NULL);
    gfx_surface *front = gfx_fb_front(fb);
    CHECK(gfx_surface_stride_bytes(front) == 256); /* 64*4 aligned 64 */
    gfx_surface_release(front);
    CHECK(!gfx_fb_put_pixel(fb, 64, 0, 255, 0, 0, 255)); /* bounds */
    CHECK(gfx_fb_put_pixel(fb, 63, 63, 1, 2, 3, 255));
    gfx_fb_swap(fb);
    uint8_t r, g, b, a;
    CHECK(gfx_fb_read_pixel(fb, 63, 63, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 1, 2, 3, 255));
    gfx_fb_render_test_pattern(fb);
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 4, 4, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 0, 0, 255));          /* red quadrant */
    CHECK(gfx_fb_read_pixel(fb, 60, 60, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 255, 255, 255));      /* white quadrant */
    gfx_fb_destroy(fb);

    /* BGRA8888 memory layout */
    fb = gfx_fb_create(8, 8, GFX_PF_BGRA8888);
    CHECK(gfx_fb_put_pixel(fb, 1, 1, 255, 128, 0, 255));
    gfx_fb_swap(fb);
    gfx_surface *sf = gfx_fb_front(fb);
    const uint8_t *base = (const uint8_t *)gfx_surface_base(sf);
    size_t off = (size_t)1 * gfx_surface_stride_bytes(sf) + 4;
    CHECK(base[off + 0] == 0 && base[off + 1] == 128 && base[off + 2] == 255);
    gfx_surface_release(sf);
    gfx_fb_destroy(fb);

    /* [A]/[B] EAGL contexts */
    CHECK(eagl_context_create(kEAGLRenderingAPIOpenGLES1) == NULL);
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    CHECK(ctx != NULL);
    CHECK(eagl_set_current_context(ctx));
    CHECK(eagl_get_current_context() == ctx);
    eagl_context *ctx2 = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    CHECK(eagl_set_current_context(ctx2));
    CHECK(eagl_get_current_context() == ctx2);
    CHECK(eagl_set_current_context(ctx));
    CHECK(eagl_context_live_objects(ctx) == 0);
    /* stale handle refused */
    CHECK(!eagl_set_current_context((eagl_context *)0x1234));

    /* [C]/[D]/[G] shader + program + triangle + drawable present */
    eagl_drawable *d = eagl_drawable_create(64, 64, GFX_PF_RGBA8888);
    CHECK(d != NULL);
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));

    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs, 1, &kVS, NULL);
    glShaderSource(fs, 1, &kFS, NULL);
    glCompileShader(vs);
    glCompileShader(fs);
    GLint ok = GL_FALSE;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    glUseProgram(prog);
    glViewport(0, 0, 64, 64);
    float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    glUniformMatrix4fv(glGetUniformLocation(prog, "u_mvp"), 1, GL_FALSE, ident);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTriVerts), kTriVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (const void *)16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(eagl_present_renderbuffer(ctx, rb));
    CHECK(eagl_drawable_frame_count(d) == 1);
    gfx_framebuffer *dfb = eagl_drawable_framebuffer(d);
    /* triangle interior (logical top-down (32,22) = window y 41): blue-ish */
    CHECK(gfx_fb_read_pixel(dfb, 32, 22, &r, &g, &b, &a));
    CHECK(b > 100 && r < 120 && g < 120);
    CHECK(gfx_fb_read_pixel(dfb, 2, 2, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 0, 0, 0, 255)); /* clear color outside */

    /* [H] errors */
    glEnable(0x1234);
    CHECK(glGetError() == GL_INVALID_ENUM);
    CHECK(glGetError() == GL_NO_ERROR);

    /* [E] cleanup: everything freed, allocations balanced */
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    glDeleteShader(vs); /* still attached: GL defers, program delete releases */
    glDeleteShader(fs);
    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    CHECK(eagl_context_live_objects(ctx) == 0);
    eagl_context_destroy(ctx);
    CHECK(eagl_context_live_objects(ctx2) == 0); /* isolation after destroy */
    eagl_context_destroy(ctx2);
    CHECK(gfx_live_allocations() == baseline);
    /* GL entry points without a context are safe */
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(1, 1, 1, 1);

    /* [M7] IOSurface + CoreAnimation compositing subset */
    {
        iosurface_prop props[] = {
            {IOSURFACE_PROP_UINT32, {16}, (const char *)(uintptr_t)kIOSurfaceWidth},
            {IOSURFACE_PROP_UINT32, {16}, (const char *)(uintptr_t)kIOSurfaceHeight},
            {IOSURFACE_PROP_UINT32, {4}, (const char *)(uintptr_t)kIOSurfaceBytesPerElement},
            {IOSURFACE_PROP_UINT32, {IOSURFACE_FMT_RGBA8888}, (const char *)(uintptr_t)kIOSurfacePixelFormat},
            {IOSURFACE_PROP_NONE, {0}, NULL}};
        iosurface *io = iosurface_create(props);
        CHECK(io != NULL);
        CHECK(iosurface_get_id(io) != 0);
        uint8_t *lb = (uint8_t *)iosurface_lock(io);
        CHECK(lb != NULL);
        for (int i = 0; i < 16 * 16; i++) {
            lb[i * 4 + 0] = 255; /* R */
            lb[i * 4 + 1] = 255; /* G */
            lb[i * 4 + 2] = 0;   /* B */
            lb[i * 4 + 3] = 255;
        }
        CHECK(iosurface_unlock(io));
        ca_layer *root = ca_layer_create();
        ca_layer_set_bounds(root, 32, 32);
        ca_layer_set_position(root, 16, 16);
        ca_layer_set_background_color(root, 0, 0, 255, 255); /* blue bg */
        ca_layer *contents = ca_layer_create();
        ca_layer_set_bounds(contents, 16, 16);
        ca_layer_set_anchor_point(contents, 0, 0);
        ca_layer_set_position(contents, 0, 0);
        ca_layer_set_contents_iosurface(contents, io); /* yellow square */
        ca_layer_add_sublayer(root, contents);
        gfx_surface *dst = gfx_surface_create(32, 32, GFX_PF_RGBA8888, 0);
        CHECK(ca_composite(root, dst));
        const uint8_t *px = (const uint8_t *)gfx_surface_base(dst);
        /* inside the contents square: yellow */
        CHECK(px_eq(px[(4 * 32 + 4) * 4], px[(4 * 32 + 4) * 4 + 1],
                    px[(4 * 32 + 4) * 4 + 2], 255, 255, 255, 0, 255));
        /* outside it: the blue background layer */
        CHECK(px_eq(px[(28 * 32 + 4) * 4], px[(28 * 32 + 4) * 4 + 1],
                    px[(28 * 32 + 4) * 4 + 2], 255, 0, 0, 255, 255));
        gfx_surface_release(dst);
        ca_layer_release(contents);
        ca_layer_release(root);
        iosurface_release(io);
        CHECK(ca_live_layer_count() == 0);
        CHECK(iosurface_live_count() == 0);
    }

    /* [M8] touch input: mapping, phases, multi-touch, cancel */
    {
        gfx_touch_config tc;
        gfx_touch_default_config(&tc);
        tc.android_width = 640;
        tc.android_height = 1136; /* 2x: no letterbox */
        CHECK(gfx_touch_init(&tc));
        gfx_android_touch_sample s;
        memset(&s, 0, sizeof(s));
        s.tool_type = GFX_TOOL_FINGER;
        s.pressure = 0.5f;
        s.time_ns = 1000000000LL;
        gfx_touch_event te;
        s.action = GFX_AT_DOWN;
        s.pointer_id = 5;
        s.x = 320;
        s.y = 284;
        CHECK(gfx_touch_push(&s, &te) == 1);
        CHECK(te.phase == GFX_TOUCH_PHASE_BEGAN);
        CHECK(te.x == 160.0f && te.y == 142.0f);
        CHECK(te.tap_count == 1 && te.in_bounds);
        CHECK(te.timestamp == 1.0);
        uint32_t id = te.touch_id;
        s.action = GFX_AT_MOVE;
        s.x = 330; /* five points */
        s.time_ns += 1000000;
        CHECK(gfx_touch_push(&s, &te) == 1);
        CHECK(te.phase == GFX_TOUCH_PHASE_MOVED && te.touch_id == id);
        CHECK(te.x == 165.0f);
        s.action = GFX_AT_MOVE;
        s.x = 330.4f; /* a fifth of a point: suppressed */
        CHECK(gfx_touch_push(&s, &te) == 0);
        s.action = GFX_AT_DOWN;
        s.pointer_id = 6;
        s.x = 100;
        s.y = 900;
        CHECK(gfx_touch_push(&s, &te) == 1);
        CHECK(te.touch_id != id);
        CHECK(gfx_touch_active_count() == 2);
        s.action = GFX_AT_UP;
        CHECK(gfx_touch_push(&s, &te) == 1);
        CHECK(te.phase == GFX_TOUCH_PHASE_ENDED);
        CHECK(gfx_touch_active_count() == 1);
        gfx_touch_event cancelled[2];
        CHECK(gfx_touch_cancel_all(cancelled, 2, s.time_ns + 1) == 1);
        CHECK(cancelled[0].phase == GFX_TOUCH_PHASE_CANCELLED);
        CHECK(cancelled[0].touch_id == id);
        CHECK(gfx_touch_active_count() == 0);
        s.time_ns += 2;
        CHECK(gfx_touch_push(&s, &te) == GFX_TOUCH_ENOENT);
    }

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
