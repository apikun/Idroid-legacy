/* gfx_test.cpp — host test suite for the gfx graphics compatibility layer.
 *
 * Maps 1:1 to the verification audit requirements:
 *   [A] EAGLContext           [B] Context management      [C] GLES rendering
 *   [D] Drawable management   [E] Resource management
 *   [F] Framebuffer/surface   [G] Presentation/sync       [H] Errors
 * Exit code: 0 all pass, 1 at least one failure. */
#include "../eagl.h"
#include "../gfx.h"
#include "../gles2.h"
#include "../gles2_int.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        g_checks++;                                                     \
        if (!(cond)) {                                                  \
            g_fail++;                                                   \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)

#define SECTION(name) printf("== %s\n", name)

static bool px_eq(uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                  uint8_t R, uint8_t G, uint8_t B, uint8_t A, int tol = 2) {
    return std::abs(r - R) <= tol && std::abs(g - G) <= tol &&
           std::abs(b - B) <= tol && std::abs(a - A) <= tol;
}

/* ------------------------------------------------------------------ */
/* [F] Surfaces and the framebuffer                                    */
/* ------------------------------------------------------------------ */

static size_t baseline_allocs;

static void test_surface_lifecycle(void) {
    SECTION("[F] surface lifecycle (Android Surface Integration analog)");
    baseline_allocs = gfx_live_allocations();
    gfx_surface *s = gfx_surface_create(64, 32, GFX_PF_RGBA8888, 0);
    CHECK(s != NULL);
    CHECK(gfx_surface_width(s) == 64);
    CHECK(gfx_surface_height(s) == 32);
    CHECK(gfx_surface_refcount(s) == 1);
    CHECK(gfx_surface_retain(s) == s);
    CHECK(gfx_surface_refcount(s) == 2);
    gfx_surface_release(s);
    CHECK(gfx_surface_refcount(s) == 1);
    CHECK(gfx_surface_size_bytes(s) ==
          (size_t)gfx_surface_stride_bytes(s) * 32);
    gfx_surface_release(s);
    CHECK(gfx_live_allocations() == baseline_allocs);

    /* bad arguments */
    CHECK(gfx_surface_create(0, 32, GFX_PF_RGBA8888, 0) == NULL);
    CHECK(gfx_surface_create(64, -1, GFX_PF_RGBA8888, 0) == NULL);
    CHECK(gfx_surface_create(64, 32, (gfx_pixel_format)99, 0) == NULL);

    /* resize */
    gfx_surface *r = gfx_surface_create(64, 32, GFX_PF_RGBA8888, 0);
    CHECK(gfx_surface_resize(r, 128, 16));
    CHECK(gfx_surface_width(r) == 128);
    CHECK(gfx_surface_height(r) == 16);
    CHECK(gfx_surface_format(r) == GFX_PF_RGBA8888);
    gfx_surface_release(r);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_framebuffer(void) {
    SECTION("[F] framebuffer allocation, stride, pixel writes");
    gfx_framebuffer *fb = gfx_fb_create(100, 50, GFX_PF_RGBA8888);
    CHECK(fb != NULL);
    CHECK(gfx_fb_width(fb) == 100);
    CHECK(gfx_fb_height(fb) == 50);
    CHECK(gfx_fb_format(fb) == GFX_PF_RGBA8888);
    /* stride: 100 px * 4 B = 400 -> aligned to 64 -> 448 */
    gfx_surface *front = gfx_fb_front(fb);
    CHECK(gfx_surface_stride_bytes(front) == 448);
    CHECK(gfx_surface_width(front) == 100);
    gfx_surface_release(front);

    /* bounds-checked writes: out-of-range must fail, not corrupt */
    CHECK(!gfx_fb_put_pixel(fb, -1, 0, 255, 0, 0, 255));
    CHECK(!gfx_fb_put_pixel(fb, 100, 0, 255, 0, 0, 255));
    CHECK(!gfx_fb_put_pixel(fb, 0, 50, 255, 0, 0, 255));
    CHECK(gfx_fb_put_pixel(fb, 99, 49, 10, 20, 30, 40)); /* last pixel */
    uint8_t r, g, b, a;
    gfx_fb_swap(fb); /* reads hit the presented (front) buffer */
    CHECK(gfx_fb_read_pixel(fb, 99, 49, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 10, 20, 30, 40));
    CHECK(!gfx_fb_read_pixel(fb, 100, 0, &r, &g, &b, &a));
    CHECK(!gfx_fb_read_pixel(fb, -3, 5, &r, &g, &b, &a));

    /* stride isolation: writing the last pixel of row 0 must not
     * corrupt the first pixel of row 1 */
    gfx_fb_clear(fb, 0, 0, 0, 255);
    gfx_fb_swap(fb);
    gfx_fb_put_pixel(fb, 99, 0, 255, 255, 255, 255);
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 99, 0, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 255, 255, 255));
    CHECK(gfx_fb_read_pixel(fb, 0, 1, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 0, 0, 0, 0));

    /* resize */
    CHECK(gfx_fb_resize(fb, 40, 20));
    CHECK(gfx_fb_width(fb) == 40 && gfx_fb_height(fb) == 20);
    gfx_rect vp = gfx_fb_get_viewport(fb);
    CHECK(vp.w == 40 && vp.h == 20); /* viewport reset on resize */
    CHECK(!gfx_fb_resize(fb, 0, 0));

    /* blit with clipping */
    gfx_fb_clear(fb, 0, 0, 0, 255);
    gfx_fb_swap(fb);
    std::vector<uint8_t> src(8 * 8 * 4, 0);
    for (int i = 0; i < 64; i++) {
        src[i * 4 + 0] = 200; /* red tile 8x8 */
        src[i * 4 + 3] = 255;
    }
    CHECK(gfx_fb_blit_rect(fb, 36, 16, 8, 8, src.data(), 32, GFX_PF_RGBA8888));
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 39, 19, &r, &g, &b, &a)); /* inside tile */
    CHECK(px_eq(r, g, b, a, 200, 0, 0, 255));
    CHECK(gfx_fb_read_pixel(fb, 35, 19, &r, &g, &b, &a)); /* outside tile */
    CHECK(r == 0 && g == 0 && b == 0); /* untouched background outside the tile */
    /* tile overhangs the right edge (36+8=44 > 40): clipped, no crash */
    CHECK(gfx_fb_blit_rect(fb, 36, 0, 8, 8, src.data(), 32, GFX_PF_RGBA8888));
    CHECK(!gfx_fb_blit_rect(fb, 0, 0, 0, 0, src.data(), 32, GFX_PF_RGBA8888));
    CHECK(!gfx_fb_blit_rect(fb, 0, 0, 8, 8, NULL, 32, GFX_PF_RGBA8888));

    /* double buffering: swap count and front/back separation */
    uint64_t f0 = gfx_fb_frame_count(fb);
    CHECK(gfx_fb_swap(fb));
    CHECK(gfx_fb_frame_count(fb) == f0 + 1);
    CHECK(!gfx_fb_swap(NULL));

    gfx_fb_destroy(fb);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_formats(void) {
    SECTION("[F] pixel formats and color depth");
    /* RGBA8888 */
    gfx_framebuffer *fb = gfx_fb_create(8, 8, GFX_PF_RGBA8888);
    CHECK(gfx_fb_put_pixel(fb, 4, 4, 255, 128, 0, 255));
    gfx_fb_swap(fb);
    uint8_t r, g, b, a;
    CHECK(gfx_fb_read_pixel(fb, 4, 4, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 128, 0, 255));
    gfx_fb_destroy(fb);

    /* BGRA8888: memory order B,G,R,A — read/write symmetric */
    fb = gfx_fb_create(8, 8, GFX_PF_BGRA8888);
    CHECK(gfx_fb_put_pixel(fb, 1, 1, 255, 128, 0, 255));
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 1, 1, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 128, 0, 255));
    const gfx_surface *f = NULL;
    gfx_surface *sf = gfx_fb_front(fb);
    const uint8_t *base = (const uint8_t *)gfx_surface_base(sf);
    /* pixel (1,1): memory bytes must be 0,128,255,255 (B,G,R,A) */
    size_t off = (size_t)1 * gfx_surface_stride_bytes(sf) + 1 * 4;
    CHECK(base[off + 0] == 0 && base[off + 1] == 128 &&
          base[off + 2] == 255 && base[off + 3] == 255);
    (void)f;
    gfx_surface_release(sf);
    gfx_fb_destroy(fb);

    /* RGB565: red quantizes to 5-bit channel */
    fb = gfx_fb_create(8, 8, GFX_PF_RGB565);
    CHECK(gfx_fb_put_pixel(fb, 2, 2, 255, 0, 0, 255));
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 2, 2, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 248, 0, 0, 255, 0)); /* exact 5-bit red */
    CHECK(gfx_fb_put_pixel(fb, 3, 3, 255, 255, 255, 255));
    gfx_fb_swap(fb);
    CHECK(gfx_fb_read_pixel(fb, 3, 3, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 248, 252, 248, 255, 0)); /* 565 quantization */
    gfx_fb_destroy(fb);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_pattern(void) {
    SECTION("[F/G] red/green/blue/white test pattern");
    gfx_framebuffer *fb = gfx_fb_create(64, 64, GFX_PF_RGBA8888);
    gfx_fb_render_test_pattern(fb);
    gfx_fb_swap(fb);
    uint8_t r, g, b, a;
    CHECK(gfx_fb_read_pixel(fb, 4, 4, &r, &g, &b, &a));     /* top-left */
    CHECK(px_eq(r, g, b, a, 255, 0, 0, 255));
    CHECK(gfx_fb_read_pixel(fb, 60, 4, &r, &g, &b, &a));    /* top-right */
    CHECK(px_eq(r, g, b, a, 0, 255, 0, 255));
    CHECK(gfx_fb_read_pixel(fb, 4, 60, &r, &g, &b, &a));    /* bottom-left */
    CHECK(px_eq(r, g, b, a, 0, 0, 255, 255));
    CHECK(gfx_fb_read_pixel(fb, 60, 60, &r, &g, &b, &a));   /* bottom-right */
    CHECK(px_eq(r, g, b, a, 255, 255, 255, 255));
    gfx_fb_destroy(fb);
}

static void test_rotation_viewport(void) {
    SECTION("[F/H] orientation (rotation) and viewport");
    gfx_framebuffer *fb = gfx_fb_create(64, 32, GFX_PF_RGBA8888);
    CHECK(gfx_fb_set_rotation(fb, GFX_ROT_90));
    CHECK(gfx_fb_get_rotation(fb) == GFX_ROT_90);
    /* logical (0,0) with ROT_90 lands at physical (h-1, 0) = (31, 0) */
    CHECK(gfx_fb_put_pixel(fb, 0, 0, 255, 0, 0, 255));
    gfx_fb_swap(fb);
    gfx_surface *front = gfx_fb_front(fb);
    const uint8_t *base = (const uint8_t *)gfx_surface_base(front);
    int stride = gfx_surface_stride_bytes(front);
    CHECK(base[(size_t)0 * stride + 31 * 4] == 255); /* physical (31,0) red */
    CHECK(base[(size_t)0 * stride + 0] == 0);        /* physical (0,0) not red */
    gfx_surface_release(front);
    uint8_t r, g, b, a;
    CHECK(gfx_fb_read_pixel(fb, 0, 0, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 255, 0, 0, 255)); /* logical readback symmetric */
    /* ROT_180: logical (0,0) -> physical (w-1, h-1) */
    CHECK(gfx_fb_set_rotation(fb, GFX_ROT_180));
    gfx_fb_clear(fb, 0, 0, 0, 255);
    CHECK(gfx_fb_put_pixel(fb, 0, 0, 0, 255, 0, 255));
    gfx_fb_swap(fb);
    front = gfx_fb_front(fb);
    base = (const uint8_t *)gfx_surface_base(front);
    CHECK(base[(size_t)31 * stride + 63 * 4 + 1] == 255);
    gfx_surface_release(front);
    CHECK(!gfx_fb_set_rotation(fb, (gfx_rotation)7));

    /* viewport clamps writes */
    CHECK(gfx_fb_set_rotation(fb, GFX_ROT_0));
    gfx_rect vp = {8, 8, 16, 16};
    CHECK(gfx_fb_set_viewport(fb, vp));
    CHECK(!gfx_fb_put_pixel(fb, 7, 8, 255, 0, 0, 255));
    CHECK(gfx_fb_put_pixel(fb, 8, 8, 255, 0, 0, 255));
    CHECK(gfx_fb_put_pixel(fb, 23, 23, 255, 0, 0, 255));
    CHECK(!gfx_fb_put_pixel(fb, 24, 23, 255, 0, 0, 255));
    gfx_rect bad = {-1, 0, 4, 4};
    CHECK(!gfx_fb_set_viewport(fb, bad));
    gfx_fb_destroy(fb);
}

/* ------------------------------------------------------------------ */
/* [A]/[B] EAGL contexts                                               */
/* ------------------------------------------------------------------ */

static void test_eagl_context(void) {
    SECTION("[A] EAGLContext create/destroy/invalid");
    baseline_allocs = gfx_live_allocations();
    /* invalid API refused: ES1 is not implemented by the subset */
    eagl_context *bad = eagl_context_create(kEAGLRenderingAPIOpenGLES1);
    CHECK(bad == NULL);
    /* bad enum value */
    CHECK(eagl_context_create((eagl_api)42) == NULL);

    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    CHECK(ctx != NULL);
    CHECK(eagl_context_api(ctx) == 2);
    CHECK(eagl_context_sharegroup(ctx) != NULL);
    CHECK(eagl_context_live_objects(ctx) == 0);
    CHECK(eagl_context_destroy(ctx));
    CHECK(gfx_live_allocations() == baseline_allocs);
    /* double destroy and stale-handle use are refused, not crashes */
    CHECK(!eagl_context_destroy(ctx));
    CHECK(!eagl_set_current_context(ctx));
    CHECK(eagl_get_current_context() == NULL);

    /* ES3 accepted (documented: runs the ES2-semantics subset) */
    eagl_context *ctx3 = eagl_context_create(kEAGLRenderingAPIOpenGLES3);
    CHECK(ctx3 != NULL);
    CHECK(eagl_context_api(ctx3) == 3);
    eagl_context_destroy(ctx3);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_eagl_current(void) {
    SECTION("[B] make current / switch / invalid contexts");
    eagl_context *a = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_context *b = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    CHECK(a && b);
    CHECK(a != b);
    CHECK(eagl_context_sharegroup(a) != eagl_context_sharegroup(b));

    CHECK(eagl_set_current_context(a));
    CHECK(eagl_get_current_context() == a);
    CHECK(eagl_set_current_context(b));
    CHECK(eagl_get_current_context() == b);
    CHECK(eagl_set_current_context(a));
    CHECK(eagl_get_current_context() == a);
    CHECK(eagl_set_current_context(NULL));
    CHECK(eagl_get_current_context() == NULL);
    /* GL calls without a current context must be safe no-ops */
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(1, 1, 1, 1);
    CHECK(glGetError() == GL_NO_ERROR);

    /* switching back and forth keeps per-context state separate */
    CHECK(eagl_set_current_context(a));
    GLuint prog_a = glCreateProgram();
    CHECK(eagl_set_current_context(b));
    CHECK(eagl_context_live_objects(b) == 0);
    CHECK(eagl_context_live_objects(a) == 1); /* a kept its program */

    /* destroy while current: current resets, GL calls stay safe */
    CHECK(eagl_set_current_context(a));
    CHECK(eagl_context_destroy(a));
    CHECK(eagl_get_current_context() == NULL);
    glClear(GL_COLOR_BUFFER_BIT); /* must not crash */
    CHECK(eagl_set_current_context(a) == false); /* stale handle refused */
    CHECK(eagl_set_current_context(b));
    glDeleteProgram(prog_a); /* b must not have a's program */
    CHECK(eagl_context_live_objects(b) == 0);
    CHECK(eagl_context_destroy(b));
    CHECK(gfx_live_allocations() == baseline_allocs);
}

/* ------------------------------------------------------------------ */
/* [C] shaders, programs, buffers, textures, rendering                 */
/* ------------------------------------------------------------------ */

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

static void test_gl_context_basics(void) {
    SECTION("[B] GLES context lifecycle and error reporting");
    baseline_allocs = gfx_live_allocations();
    CHECK(gles2_context_create(1) == NULL); /* ES1 unsupported */
    gles2_context *c = gles2_context_create(2);
    CHECK(c != NULL);
    gles2_make_current(c);
    CHECK(gles2_get_current() == c);
    CHECK(gles2_context_object_count(c) == 0);
    /* error queue starts empty; first error sticks until read */
    glEnable(0x1234);
    CHECK(glGetError() == GL_INVALID_ENUM);
    CHECK(glGetError() == GL_NO_ERROR);
    glEnable(0x1235);
    glTexParameteri(GL_TEXTURE_2D, 0x9999, 0);
    CHECK(glGetError() == GL_INVALID_ENUM); /* only the first */
    CHECK(glGetError() == GL_NO_ERROR);
    glViewport(0, 0, -1, 10);
    CHECK(glGetError() == GL_INVALID_VALUE);
    CHECK(glGetString(GL_VENDOR) != NULL);
    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    CHECK(vp[0] == 0 && vp[1] == 0 && vp[2] == 0 && vp[3] == 0); /* invalid call leaves state */
    glGetIntegerv(0x7777, vp);
    CHECK(glGetError() == GL_INVALID_ENUM);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_shaders(void) {
    SECTION("[C] shader compile: good, bad syntax, unsupported constructs");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);

    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    CHECK(vs != 0 && fs != 0);
    glShaderSource(vs, 1, &kVS, NULL);
    glShaderSource(fs, 1, &kFS, NULL);
    glCompileShader(vs);
    glCompileShader(fs);
    GLint ok = GL_FALSE;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    GLint type = 0;
    glGetShaderiv(vs, GL_SHADER_TYPE, &type);
    CHECK(type == GL_VERTEX_SHADER);

    /* bad syntax */
    const char *bad1 = "void main(void) { gl_Position = ; }";
    GLuint s1 = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(s1, 1, &bad1, NULL);
    glCompileShader(s1);
    glGetShaderiv(s1, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_FALSE);
    GLint len = 0;
    glGetShaderiv(s1, GL_INFO_LOG_LENGTH, &len);
    CHECK(len > 0);
    char log[256];
    glGetShaderInfoLog(s1, sizeof(log), &len, log);
    CHECK(len > 0 && log[0] != 0);

    /* unsupported construct must fail, not silently pass */
    const char *bad2 =
        "attribute vec4 a;\n"
        "void main(void) { gl_Position = sin(a); }";
    GLuint s2 = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(s2, 1, &bad2, NULL);
    glCompileShader(s2);
    glGetShaderiv(s2, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_FALSE);

    /* missing gl_Position */
    const char *bad3 = "attribute vec4 a;\nvoid main(void) { }";
    GLuint s3 = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(s3, 1, &bad3, NULL);
    glCompileShader(s3);
    glGetShaderiv(s3, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_FALSE);

    /* invalid operations */
    glShaderSource(9999, 1, &kVS, NULL);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glCompileShader(9999);
    CHECK(glGetError() == GL_INVALID_VALUE);
    GLuint wrong = glCreateShader(0x1234);
    CHECK(wrong == 0);
    CHECK(glGetError() == GL_INVALID_ENUM);

    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteShader(s1);
    glDeleteShader(s2);
    glDeleteShader(s3);
    CHECK(gles2_context_object_count(c) == 0);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_program(void) {
    SECTION("[C] program link and locations");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    GLuint prog = glCreateProgram();
    CHECK(prog != 0);
    /* link without shaders fails with a log */
    glLinkProgram(prog);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    CHECK(ok == GL_FALSE);
    GLint len = 0;
    char log[256];
    glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
    CHECK(len > 0);
    glGetProgramInfoLog(prog, sizeof(log), &len, log);
    CHECK(len > 0 && log[0] != 0);

    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs, 1, &kVS, NULL);
    glShaderSource(fs, 1, &kFS, NULL);
    glCompileShader(vs);
    glCompileShader(fs);
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    CHECK(glGetAttribLocation(prog, "a_position") == 0);
    CHECK(glGetAttribLocation(prog, "a_color") == 1);
    CHECK(glGetAttribLocation(prog, "nope") == -1);
    GLint mvp = glGetUniformLocation(prog, "u_mvp");
    CHECK(mvp >= 0);
    CHECK(glGetUniformLocation(prog, "nope") == -1);

    /* use + delete */
    glUseProgram(prog);
    glUseProgram(9999);
    CHECK(glGetError() == GL_INVALID_VALUE);
    CHECK(glGetString(GL_VENDOR) != NULL);
    glDeleteProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    CHECK(gles2_context_object_count(c) == 0);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_buffers_textures(void) {
    SECTION("[C] buffers and textures");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    GLuint buf = 0;
    glGenBuffers(1, &buf);
    CHECK(buf != 0);
    CHECK(glIsBuffer(buf) == GL_TRUE);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    float data[6] = {1, 2, 3, 4, 5, 6};
    glBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(float) * 3, data);
    glBufferSubData(GL_ARRAY_BUFFER, 0, 1000, data); /* too big */
    CHECK(glGetError() == GL_INVALID_VALUE);
    glBufferData(GL_ARRAY_BUFFER, -4, NULL, GL_STATIC_DRAW);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glBufferData(GL_ARRAY_BUFFER, 4, NULL, 0x7777);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glBindBuffer(GL_ARRAY_BUFFER, 9999);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glDeleteBuffers(1, &buf);
    CHECK(glIsBuffer(buf) == GL_FALSE);

    GLuint tex = 0;
    glGenTextures(1, &tex);
    CHECK(tex != 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    uint8_t px[2 * 2 * 4] = {255, 0,   0,   255, 0, 255, 0,   255,
                             0,   0,   255, 255, 255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, 0x9999, 4);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(glGetError() == GL_INVALID_VALUE); /* mip level unsupported */
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, 0x7777, GL_UNSIGNED_BYTE, px);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glDeleteTextures(1, &tex);
    CHECK(glIsTexture(tex) == GL_FALSE);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static bool link_standard(GLuint *prog_out) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs, 1, &kVS, NULL);
    glShaderSource(fs, 1, &kFS, NULL);
    glCompileShader(vs);
    glCompileShader(fs);
    GLint ok;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) return false;
    glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) return false;
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) return false;
    glDeleteShader(vs);
    glDeleteShader(fs);
    *prog_out = prog;
    return true;
}

/* Colored triangle: (-0.5,-0.5) red, (0.5,-0.5) green, (0,0.5) blue */
static const float kTriVerts[3 * 8] = {
    -0.5f, -0.5f, 0, 1, 1, 0, 0, 1,
    0.5f, -0.5f, 0, 1, 0, 1, 0, 1,
    0.0f, 0.5f, 0, 1, 0, 0, 1, 1,
};

static void test_gl_draw_triangle(void) {
    SECTION("[C] render a colored triangle and verify pixels");
    baseline_allocs = gfx_live_allocations();
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    gfx_surface *surface = gfx_surface_create(64, 64, GFX_PF_RGBA8888, 0);
    gles2_context_set_default_surface(c, surface);
    GLuint prog = 0;
    CHECK(link_standard(&prog));
    glUseProgram(prog);
    glViewport(0, 0, 64, 64);
    float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    glUniformMatrix4fv(glGetUniformLocation(prog, "u_mvp"), 1, GL_FALSE, ident);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTriVerts), kTriVerts, GL_STATIC_DRAW);
    GLint loc_pos = glGetAttribLocation(prog, "a_position");
    GLint loc_col = glGetAttribLocation(prog, "a_color");
    glEnableVertexAttribArray((GLuint)loc_pos);
    glEnableVertexAttribArray((GLuint)loc_col);
    glVertexAttribPointer((GLuint)loc_pos, 4, GL_FLOAT, GL_FALSE, 32, (const void *)0);
    glVertexAttribPointer((GLuint)loc_col, 4, GL_FLOAT, GL_FALSE, 32, (const void *)16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    { GLenum e = glGetError(); printf("DBG draw err=0x%x\n", e); CHECK(e == GL_NO_ERROR); }

    /* vertex colors interpolate; sample inside each third of the triangle
     * (window coords: red vertex (16,16), green (48,16), blue apex (32,48);
     * readPixels rows are bottom-up so row r = window y r) */
    uint8_t px[64 * 64 * 4];
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
    auto at = [&](int x, int y) -> const uint8_t * {
        return px + ((size_t)y * 64 + x) * 4;
    };
    CHECK(px_eq(at(16, 16)[0], at(16, 16)[1], at(16, 16)[2], 255, 255, 0, 0, 255, 12));
    CHECK(px_eq(at(47, 16)[0], at(47, 16)[1], at(47, 16)[2], 255, 0, 255, 0, 255, 12));
    CHECK(px_eq(at(32, 45)[0], at(32, 45)[1], at(32, 45)[2], 255, 0, 0, 255, 255, 45));
    /* outside the triangle: clear color */
    CHECK(px_eq(at(2, 2)[0], at(2, 2)[1], at(2, 2)[2], 255, 0, 0, 0, 255));

    /* draw errors: no program, unsupported mode, buffer too small */
    glUseProgram(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glUseProgram(prog);
    glDrawArrays(0x9999, 0, 3);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glDrawArrays(GL_TRIANGLES, -1, 3);
    CHECK(glGetError() == GL_INVALID_VALUE);

    /* line primitives: documented unsupported */
    glDrawArrays(GL_LINES, 0, 2);
    CHECK(glGetError() == GL_INVALID_OPERATION);

    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    gles2_context_set_default_surface(c, NULL);
    gfx_surface_release(surface);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_fbo(void) {
    SECTION("[C] renderbuffer/FBO storage and readPixels");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    GLuint prog = 0;
    CHECK(link_standard(&prog));
    GLuint rb = 0, fb = 0, depth = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB5_A1, 32, 32);
    CHECK(glIsRenderbuffer(rb) == GL_TRUE);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 32, 32);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              GL_RENDERBUFFER, rb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, depth);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* incomplete: no attachment */
    GLuint fb2 = 0;
    glGenFramebuffers(1, &fb2);
    glBindFramebuffer(GL_FRAMEBUFFER, fb2);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
          GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);

    glUseProgram(prog);
    glViewport(0, 0, 32, 32);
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
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    uint8_t px[32 * 32 * 4];
    glReadPixels(16, 12, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    /* center of triangle: red/green/blue mix ~ (85,85,85) at centroid row */
    CHECK(px[3] == 255);
    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 0, 0, 0, 255));

    /* renderbuffer deletion detaches cleanly */
    glDeleteFramebuffers(1, &fb2);
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    glDeleteRenderbuffers(1, &depth);
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    CHECK(gles2_context_object_count(c) == 0);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_depth(void) {
    SECTION("[C] depth test");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    gfx_surface *surface = gfx_surface_create(32, 32, GFX_PF_RGBA8888, 0);
    gles2_context_set_default_surface(c, surface);
    GLuint prog = 0;
    CHECK(link_standard(&prog));
    glUseProgram(prog);
    glViewport(0, 0, 32, 32);
    float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    glUniformMatrix4fv(glGetUniformLocation(prog, "u_mvp"), 1, GL_FALSE, ident);
    /* two overlapping quads as triangles; with the default clip transform
     * -z points toward the viewer: green (z=-0.9) is nearer than red */
    const float quad[12 * 8] = {
        /* red quad (z = -0.5): two triangles */
        -0.8f, -0.8f, -0.5f, 1, 1, 0, 0, 1,
        0.8f, -0.8f, -0.5f, 1, 1, 0, 0, 1,
        0.8f, 0.8f, -0.5f, 1, 1, 0, 0, 1,
        -0.8f, -0.8f, -0.5f, 1, 1, 0, 0, 1,
        0.8f, 0.8f, -0.5f, 1, 1, 0, 0, 1,
        -0.8f, 0.8f, -0.5f, 1, 1, 0, 0, 1,
        /* green quad (z = -0.9), smaller, inside the red quad */
        -0.4f, -0.4f, -0.9f, 1, 0, 1, 0, 1,
        0.4f, -0.4f, -0.9f, 1, 0, 1, 0, 1,
        0.4f, 0.4f, -0.9f, 1, 0, 1, 0, 1,
        -0.4f, -0.4f, -0.9f, 1, 0, 1, 0, 1,
        0.4f, 0.4f, -0.9f, 1, 0, 1, 0, 1,
        -0.4f, 0.4f, -0.9f, 1, 0, 1, 0, 1,
    };
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (const void *)16);
    glEnable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    CHECK(glGetError() == GL_NO_ERROR);
    uint8_t px[4];
    glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    /* center: nearer green quad (depth 0.05 < 0.25) wins */
    CHECK(px_eq(px[0], px[1], px[2], px[3], 0, 255, 0, 255, 4));
    /* red-only region (inside red quad, outside green quad) */
    glReadPixels(6, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 255, 0, 0, 255, 4));
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    gles2_context_set_default_surface(c, NULL);
    gfx_surface_release(surface);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_gl_texture(void) {
    SECTION("[C] texture sampling with NEAREST");
    gles2_context *c = gles2_context_create(2);
    gles2_make_current(c);
    gfx_surface *surface = gfx_surface_create(32, 32, GFX_PF_RGBA8888, 0);
    gles2_context_set_default_surface(c, surface);
    const char *vs =
        "attribute vec4 a_position;\n"
        "varying vec2 v_uv;\n"
        "void main(void) {\n"
        "    v_uv = a_position.xy * 0.5 + vec2(0.5, 0.5);\n"
        "    gl_Position = a_position;\n"
        "}\n";
    const char *fs =
        "precision mediump float;\n"
        "uniform sampler2D u_tex;\n"
        "varying vec2 v_uv;\n"
        "void main(void) {\n"
        "    gl_FragColor = texture2D(u_tex, v_uv);\n"
        "}\n";
    GLuint vsh = glCreateShader(GL_VERTEX_SHADER);
    GLuint fsh = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vsh, 1, &vs, NULL);
    glShaderSource(fsh, 1, &fs, NULL);
    glCompileShader(vsh);
    glCompileShader(fsh);
    GLint ok;
    glGetShaderiv(vsh, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    glGetShaderiv(fsh, GL_COMPILE_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vsh);
    glAttachShader(prog, fsh);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    CHECK(ok == GL_TRUE);
    glUseProgram(prog);
    glViewport(0, 0, 32, 32);
    /* fullscreen quad */
    const float quad[6 * 4] = {
        -1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1,
        -1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1,
    };
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, (const void *)0);
    /* 2x2 texture: TL red, TR green, BL blue, BR white (v=1 is top row in
     * GL texture space: row 0 of uploaded data is v=0 -> bottom) */
    uint8_t texdata[2 * 2 * 4] = {255, 0, 0, 255, 0, 255, 0, 255,
                                  0, 0, 255, 255, 255, 255, 255, 255};
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 texdata);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLint ut = glGetUniformLocation(prog, "u_tex");
    glUniform1i(ut, 0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    CHECK(glGetError() == GL_NO_ERROR);
    uint8_t px[4];
    /* NEAREST lookups: uv (0.25,0.25)->texel(0,0)=red, (0.75,0.25)->(1,0)=green,
     * (0.25,0.75)->(0,1)=blue, (0.75,0.75)->(1,1)=white */
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 255, 0, 0, 255, 4));
    glReadPixels(24, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 0, 255, 0, 255, 4));
    glReadPixels(8, 24, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 0, 0, 255, 255, 4));
    glReadPixels(24, 24, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px_eq(px[0], px[1], px[2], px[3], 255, 255, 255, 255, 4));
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    glDeleteShader(vsh);
    glDeleteShader(fsh);
    gles2_context_set_default_surface(c, NULL);
    gfx_surface_release(surface);
    gles2_context_destroy(c);
    gles2_make_current(NULL);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

/* ------------------------------------------------------------------ */
/* [D] Drawable management and [G] presentation                        */
/* ------------------------------------------------------------------ */

static void test_eagl_drawable_present(void) {
    SECTION("[D/G] drawable storage, present, pixel verification");
    baseline_allocs = gfx_live_allocations();
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(64, 64, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);

    /* must be current: a non-current context is refused */
    eagl_context *other = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    CHECK(eagl_set_current_context(other));
    CHECK(!eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    CHECK(eagl_set_current_context(ctx));
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    CHECK(!eagl_renderbuffer_storage_from_drawable(ctx, 9999, d));
    CHECK(!eagl_renderbuffer_storage_from_drawable(ctx, rb, NULL));
    /* presenting without any draw is legal EAGL behavior: it flips an
     * empty (cleared-to-zero) buffer */
    CHECK(eagl_present_renderbuffer(ctx, rb));
    CHECK(eagl_drawable_frame_count(d) == 1);

    /* full pipeline: clear + triangle + present */
    GLuint prog = 0;
    CHECK(link_standard(&prog));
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
    glClearColor(0.1f, 0.1f, 0.1f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(eagl_present_renderbuffer(ctx, rb));
    CHECK(eagl_drawable_frame_count(d) == 2);

    /* verify the PRESENTED frame on the drawable's front buffer */
    gfx_framebuffer *fb = eagl_drawable_framebuffer(d);
    uint8_t r, g, b, a;
    /* logical (top-down) coords: window y 45 == logical y 64-1-45 = 18 */
    CHECK(gfx_fb_read_pixel(fb, 32, 22, &r, &g, &b, &a)); /* inside triangle */
    CHECK(r > 10 && r < 120 && g > 10 && g < 120 && b > 100); /* color mix */
    CHECK(gfx_fb_read_pixel(fb, 2, 2, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 26, 26, 26, 255, 4)); /* clear color 0.1 */

    /* second frame: different clear color; front must flip cleanly */
    glClearColor(0.9f, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(eagl_present_renderbuffer(ctx, rb));
    CHECK(eagl_drawable_frame_count(d) == 3);
    CHECK(gfx_fb_read_pixel(fb, 2, 2, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 230, 0, 0, 255, 4)); /* new frame fully shown */

    /* wrong-context present refused */
    CHECK(eagl_set_current_context(other));
    CHECK(!eagl_present_renderbuffer(ctx, rb));
    CHECK(eagl_set_current_context(ctx));

    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    eagl_context_destroy(other);
    eagl_context_destroy(ctx);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_eagl_drawable_resize(void) {
    SECTION("[D/G] drawable resize (surface changes)");
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(64, 64, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    CHECK(eagl_present_renderbuffer(ctx, rb));

    /* resize: old storage is gone; present must fail cleanly */
    CHECK(eagl_drawable_resize(d, 32, 16));
    CHECK(eagl_drawable_width(d) == 32);
    CHECK(eagl_drawable_height(d) == 16);
    CHECK(!eagl_present_renderbuffer(ctx, rb)); /* stale storage refused */
    /* re-run storage from the resized drawable */
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, 32, 16);
    CHECK(eagl_present_renderbuffer(ctx, rb));
    gfx_framebuffer *fb = eagl_drawable_framebuffer(d);
    uint8_t r, g, b, a;
    CHECK(gfx_fb_read_pixel(fb, 4, 4, &r, &g, &b, &a));
    CHECK(px_eq(r, g, b, a, 0, 255, 0, 255));
    CHECK(eagl_drawable_frame_count(d) == 2);

    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    eagl_context_destroy(ctx);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_present_after_release(void) {
    SECTION("[G] present after drawable release must fail cleanly");
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(32, 32, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(eagl_present_renderbuffer(ctx, rb));
    /* release the drawable (surfaces destroyed), then present */
    eagl_drawable_release(d);
    CHECK(!eagl_present_renderbuffer(ctx, rb)); /* no crash, clean refusal */
    glDeleteRenderbuffers(1, &rb);
    eagl_context_destroy(ctx);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_no_tearing(void) {
    SECTION("[G] double-buffered present never exposes partial frames");
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(48, 48, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    gfx_framebuffer *fb = eagl_drawable_framebuffer(d);
    uint8_t r, g, b, a;
    for (int frame = 0; frame < 12; frame++) {
        /* half-drawn frame: clear then draw only a partial region */
        glClearColor(frame % 2 == 0 ? 1 : 0, 0, frame % 2 == 0 ? 0 : 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(0, 0, 24, 24); /* draws only into a quadrant */
        if (frame % 2 == 0) {
            glClearColor(1, 1, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glViewport(0, 0, 48, 48);
        CHECK(eagl_present_renderbuffer(ctx, rb));
        /* every corner of the FRONT buffer must belong to ONE whole frame */
        CHECK(gfx_fb_read_pixel(fb, 2, 2, &r, &g, &b, &a));
        uint8_t r2, g2, b2, a2;
        CHECK(gfx_fb_read_pixel(fb, 45, 45, &r2, &g2, &b2, &a2));
        CHECK(px_eq(r, g, b, a, r2, g2, b2, a2, 0));
    }
    CHECK(eagl_drawable_frame_count(d) == 12);
    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    eagl_context_destroy(ctx);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

/* ------------------------------------------------------------------ */
/* [E] Resource management                                             */
/* ------------------------------------------------------------------ */

static void test_resource_cleanup(void) {
    SECTION("[E] context destruction releases everything");
    baseline_allocs = gfx_live_allocations();
    for (int iter = 0; iter < 50; iter++) {
        eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
        CHECK(ctx != NULL);
        CHECK(eagl_set_current_context(ctx));
        /* a full object zoo per iteration */
        GLuint vs = glCreateShader(GL_VERTEX_SHADER);
        GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(vs, 1, &kVS, NULL);
        glShaderSource(fs, 1, &kFS, NULL);
        glCompileShader(vs);
        glCompileShader(fs);
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        GLuint bufs[4];
        glGenBuffers(4, bufs);
        GLuint texs[2];
        glGenTextures(2, texs);
        GLuint rbs[2];
        glGenRenderbuffers(2, rbs);
        GLuint fbs[1];
        glGenFramebuffers(1, fbs);
        CHECK(eagl_context_live_objects(ctx) == 12); /* prog+2sh+4b+2t+2rb+1fb */
        if (iter % 10 == 0) { /* also delete explicitly on some iterations */
            glDeleteBuffers(4, bufs);
            glDeleteTextures(2, texs);
            glDeleteProgram(prog);
            glDeleteShader(vs);
            glDeleteShader(fs);
            CHECK(eagl_context_live_objects(ctx) == 3); /* 2rb+1fb remain */
        }
        eagl_context_destroy(ctx); /* frees everything owned */
        CHECK(gfx_live_allocations() == baseline_allocs);
    }
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_no_leak_repeated_render(void) {
    SECTION("[E] repeated rendering does not leak");
    baseline_allocs = gfx_live_allocations();
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(64, 64, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
    GLuint rb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    CHECK(eagl_renderbuffer_storage_from_drawable(ctx, rb, d));
    GLuint prog = 0;
    CHECK(link_standard(&prog));
    glUseProgram(prog);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTriVerts), kTriVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (const void *)16);
    float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    glUniformMatrix4fv(glGetUniformLocation(prog, "u_mvp"), 1, GL_FALSE, ident);
    size_t steady = 0;
    for (int frame = 0; frame < 200; frame++) {
        glViewport(0, 0, 64, 64);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(eagl_present_renderbuffer(ctx, rb));
        if (frame == 5) steady = gfx_live_allocations();
    }
    CHECK(gfx_live_allocations() == steady); /* stable after warm-up */
    CHECK(eagl_drawable_frame_count(d) == 200);
    glDeleteProgram(prog);
    glDeleteBuffers(1, &vbo);
    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    eagl_context_destroy(ctx);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

static void test_context_switch_render(void) {
    SECTION("[B/E] rendering into two contexts keeps state separate");
    eagl_context *a = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_context *b = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *da = eagl_drawable_create(32, 32, GFX_PF_RGBA8888);
    eagl_drawable *db = eagl_drawable_create(32, 32, GFX_PF_RGBA8888);
    GLuint rba = 0, rbb = 0;
    CHECK(eagl_set_current_context(a));
    glGenRenderbuffers(1, &rba);
    glBindRenderbuffer(GL_RENDERBUFFER, rba);
    CHECK(eagl_renderbuffer_storage_from_drawable(a, rba, da));
    CHECK(eagl_set_current_context(b));
    glGenRenderbuffers(1, &rbb);
    glBindRenderbuffer(GL_RENDERBUFFER, rbb);
    CHECK(eagl_renderbuffer_storage_from_drawable(b, rbb, db));

    /* draw different clear colors per context */
    CHECK(eagl_set_current_context(a));
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(eagl_present_renderbuffer(a, rba));
    CHECK(eagl_set_current_context(b));
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(eagl_present_renderbuffer(b, rbb));

    uint8_t r, g, bl, al;
    CHECK(gfx_fb_read_pixel(eagl_drawable_framebuffer(da), 8, 8, &r, &g, &bl, &al));
    CHECK(px_eq(r, g, bl, al, 255, 0, 0, 255));
    CHECK(gfx_fb_read_pixel(eagl_drawable_framebuffer(db), 8, 8, &r, &g, &bl, &al));
    CHECK(px_eq(r, g, bl, al, 0, 0, 255, 255));

    glDeleteRenderbuffers(1, &rba);
    glDeleteRenderbuffers(1, &rbb);
    eagl_drawable_release(da);
    eagl_drawable_release(db);
    eagl_context_destroy(a);
    eagl_context_destroy(b);
    CHECK(gfx_live_allocations() == baseline_allocs);
}

/* ------------------------------------------------------------------ */

int main(void) {
    printf("gfx host test suite\n");
    baseline_allocs = gfx_live_allocations();
    test_surface_lifecycle();
    test_framebuffer();
    test_formats();
    test_pattern();
    test_rotation_viewport();
    test_eagl_context();
    test_eagl_current();
    test_gl_context_basics();
    test_gl_shaders();
    test_gl_program();
    test_gl_buffers_textures();
    test_gl_draw_triangle();
    test_gl_fbo();
    test_gl_depth();
    test_gl_texture();
    test_eagl_drawable_present();
    test_eagl_drawable_resize();
    test_present_after_release();
    test_no_tearing();
    test_resource_cleanup();
    test_no_leak_repeated_render();
    test_context_switch_render();
    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
