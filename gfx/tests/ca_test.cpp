/* ca_test.cpp — Milestone 7 suite: IOSurface subset + CoreAnimation
 * compositing. Exit code 0 = all pass. */
#include "../ca.h"
#include "../eagl.h"
#include "../gfx.h"
#include "../iosurface.h"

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
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)
#define SECTION(name) printf("== %s\n", name)

static bool px_eq(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t R,
                  uint8_t G, uint8_t B, uint8_t A, int tol = 3) {
    return std::abs(r - R) <= tol && std::abs(g - G) <= tol &&
           std::abs(b - B) <= tol && std::abs(a - A) <= tol;
}

static void test_iosurface(void) {
    SECTION("[M7] IOSurface create/properties/lock/registry");
    size_t baseline = gfx_live_allocations();

    /* invalid creations */
    {
        iosurface_prop p[] = {{IOSURFACE_PROP_UINT32, {0}, NULL}};
        (void)p;
    }
    iosurface_prop bad1[] = {
        {IOSURFACE_PROP_UINT32, {64}, (const char *)(uintptr_t)kIOSurfaceWidth},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    CHECK(iosurface_create(bad1) == NULL); /* height missing */
    iosurface_prop bad2[] = {
        {IOSURFACE_PROP_UINT32, {64}, (const char *)(uintptr_t)kIOSurfaceWidth},
        {IOSURFACE_PROP_UINT32, {32}, (const char *)(uintptr_t)kIOSurfaceHeight},
        {IOSURFACE_PROP_UINT32, {3}, (const char *)(uintptr_t)kIOSurfaceBytesPerElement},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    CHECK(iosurface_create(bad2) == NULL); /* bpe mismatch vs format */
    iosurface_prop bad3[] = {
        {IOSURFACE_PROP_UINT32, {64}, (const char *)(uintptr_t)999},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    CHECK(iosurface_create(bad3) == NULL); /* unknown creation key */

    /* valid creation */
    iosurface_prop props[] = {
        {IOSURFACE_PROP_UINT32, {64}, (const char *)(uintptr_t)kIOSurfaceWidth},
        {IOSURFACE_PROP_UINT32, {32}, (const char *)(uintptr_t)kIOSurfaceHeight},
        {IOSURFACE_PROP_UINT32, {4}, (const char *)(uintptr_t)kIOSurfaceBytesPerElement},
        {IOSURFACE_PROP_UINT32, {IOSURFACE_FMT_RGBA8888}, (const char *)(uintptr_t)kIOSurfacePixelFormat},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    iosurface *io = iosurface_create(props);
    CHECK(io != NULL);
    CHECK(iosurface_width(io) == 64);
    CHECK(iosurface_height(io) == 32);
    CHECK(iosurface_bytes_per_element(io) == 4);
    CHECK(iosurface_pixel_format(io) == IOSURFACE_FMT_RGBA8888);
    CHECK(iosurface_alloc_size(io) >= (size_t)64 * 32 * 4);
    CHECK(iosurface_get_id(io) != 0);

    /* identity + lookup + live count */
    size_t live0 = iosurface_live_count();
    iosurface *found = iosurface_lookup(iosurface_get_id(io));
    CHECK(found == io);
    iosurface_release(found);
    CHECK(iosurface_lookup(0xDEADBEEF) == NULL);
    CHECK(iosurface_live_count() == live0);

    /* typed properties */
    iosurface_prop v;
    CHECK(!iosurface_get_property(io, "layer", &v));
    iosurface_prop p1 = {IOSURFACE_PROP_STRING, {0}, "test-layer"};
    CHECK(iosurface_set_property(io, "name", p1));
    CHECK(iosurface_get_property(io, "name", &v));
    CHECK(v.type == IOSURFACE_PROP_STRING && v.str &&
          strcmp(v.str, "test-layer") == 0);
    iosurface_prop p2 = {IOSURFACE_PROP_UINT64, {123456789ULL}, NULL};
    CHECK(iosurface_set_property(io, "timestamp", p2));
    CHECK(iosurface_get_property(io, "timestamp", &v));
    CHECK(v.v.u64 == 123456789ULL);

    /* locking */
    CHECK(!iosurface_is_locked(io));
    uint8_t *base = (uint8_t *)iosurface_lock(io);
    CHECK(base != NULL);
    CHECK(iosurface_lock(io) == NULL); /* double lock refused */
    CHECK(iosurface_is_locked(io));
    base[0] = 200; /* pixel write through the locked address */
    CHECK(iosurface_unlock(io));
    CHECK(!iosurface_unlock(io)); /* unlock without lock fails */
    gfx_surface *s = iosurface_surface(io);
    const uint8_t *sb = (const uint8_t *)gfx_surface_base(s);
    CHECK(sb[0] == 200); /* write visible through the surface */
    gfx_surface_release(s);

    /* attach: compatible + incompatible */
    gfx_surface *ok_s = gfx_surface_create(16, 16, GFX_PF_RGBA8888, 0);
    gfx_surface *bad_s = gfx_surface_create(16, 16, GFX_PF_RGB565, 0);
    CHECK(iosurface_attach_surface(io, ok_s));
    CHECK(iosurface_width(io) == 16 && iosurface_height(io) == 16);
    CHECK(!iosurface_attach_surface(io, bad_s)); /* 565 vs RGBA8888 bpe 2 */
    gfx_surface_release(ok_s);
    gfx_surface_release(bad_s);

    iosurface_release(io);
    CHECK(iosurface_live_count() == live0 - 1);
    CHECK(gfx_live_allocations() == baseline);
}

static void test_layer_tree(void) {
    SECTION("[M7] CALayer tree, geometry, validation");
    size_t baseline = gfx_live_allocations();
    ca_layer *root = ca_layer_create();
    ca_layer *a = ca_layer_create();
    ca_layer *b = ca_layer_create();
    CHECK(ca_live_layer_count() == 3);

    /* cycles and self-parenting refused */
    CHECK(!ca_layer_add_sublayer(a, a));
    CHECK(ca_layer_add_sublayer(root, a));
    CHECK(ca_layer_add_sublayer(a, b));
    CHECK(!ca_layer_add_sublayer(b, root));   /* would cycle */
    CHECK(!ca_layer_add_sublayer(b, a));      /* a is b's ancestor */
    CHECK(ca_layer_parent(b) == a);
    CHECK(ca_layer_sublayer_count(root) == 1);
    CHECK(ca_layer_sublayer_count(a) == 1);

    /* z-ordered sibling listing */
    ca_layer *c = ca_layer_create();
    ca_layer_set_zposition(c, -1);
    ca_layer_add_sublayer(root, c);
    ca_layer_set_zposition(a, 5);
    CHECK(ca_layer_sublayer(root, 0) == c); /* z -1 first */
    CHECK(ca_layer_sublayer(root, 1) == a);
    ca_layer_set_zposition(a, -2); /* now a goes first */
    CHECK(ca_layer_sublayer(root, 0) == a);
    /* stable order for equal z: insertion order */
    ca_layer *d = ca_layer_create();
    ca_layer_add_sublayer(root, d);
    ca_layer_set_zposition(a, 1);
    ca_layer_set_zposition(c, 1);
    ca_layer_set_zposition(d, 1);
    CHECK(ca_layer_sublayer(root, 1) == c);
    CHECK(ca_layer_sublayer(root, 2) == d);

    /* geometry validation */
    CHECK(ca_layer_set_position(a, 10, 20));
    CHECK(ca_layer_position_x(a) == 10 && ca_layer_position_y(a) == 20);
    CHECK(!ca_layer_set_position(a, INFINITY, 0));
    CHECK(ca_layer_set_bounds(a, 32, 16));
    CHECK(ca_layer_bounds_width(a) == 32);
    CHECK(!ca_layer_set_bounds(a, -1, 5));
    CHECK(!ca_layer_set_anchor_point(a, 1.5f, 0));
    CHECK(ca_layer_set_anchor_point(a, 0.5f, 0.5f));
    CHECK(ca_layer_set_opacity(a, 2));
    CHECK(ca_layer_opacity(a) == 1); /* clamped */
    CHECK(ca_layer_set_opacity(a, -1));
    CHECK(ca_layer_opacity(a) == 0);
    CHECK(ca_layer_set_opacity(a, 0.5f));
    CHECK(!ca_layer_set_transform(a, NULL));
    ca_affine rot = {0, 1, -1, 0, 0, 0};
    CHECK(ca_layer_set_transform(a, &rot));
    CHECK(ca_layer_is_hidden(b) == false);
    CHECK(ca_layer_set_hidden(b, true));
    CHECK(ca_layer_is_hidden(b));

    /* removal */
    CHECK(ca_layer_remove_from_superlayer(d));
    CHECK(ca_layer_parent(d) == NULL);
    CHECK(!ca_layer_remove_from_superlayer(d));
    ca_layer_release(d);

    ca_layer_release(c);
    ca_layer_release(b);
    ca_layer_release(a);
    ca_layer_release(root);
    CHECK(ca_live_layer_count() == 0);
    CHECK(gfx_live_allocations() == baseline);
}

static void test_compositing(void) {
    SECTION("[M7] compositing: background, overlap, opacity, z, hidden");
    size_t baseline = gfx_live_allocations();
    gfx_surface *dst = gfx_surface_create(64, 64, GFX_PF_RGBA8888, 0);

    /* full-screen red background layer */
    ca_layer *root = ca_layer_create();
    ca_layer_set_bounds(root, 64, 64);
    ca_layer_set_position(root, 32, 32); /* anchor 0.5 -> origin (0,0) */
    ca_layer_set_background_color(root, 255, 0, 0, 255);
    CHECK(ca_composite(root, dst));
    const uint8_t *px = (const uint8_t *)gfx_surface_base(dst);
    CHECK(px_eq(px[(10 * 64 + 10) * 4], px[(10 * 64 + 10) * 4 + 1],
                px[(10 * 64 + 10) * 4 + 2], 255, 255, 0, 0, 255));

    /* green square layer on top, then 50%-opacity blue square overlapping:
     * overlap = 0.5*blue + 0.5*green = (0,128,128) */
    ca_layer *green = ca_layer_create();
    ca_layer_set_bounds(green, 32, 32);
    ca_layer_set_position(green, 16, 16); /* anchor 0.5 -> origin (0,0) */
    ca_layer_set_background_color(green, 0, 255, 0, 255);
    ca_layer_add_sublayer(root, green);
    ca_layer *blue = ca_layer_create();
    ca_layer_set_bounds(blue, 32, 32);
    ca_layer_set_position(blue, 32, 32); /* origin (16,16) -> overlaps green */
    ca_layer_set_opacity(blue, 0.5f);
    ca_layer_set_background_color(blue, 0, 0, 255, 255);
    ca_layer_add_sublayer(root, blue);
    CHECK(ca_composite(root, dst));
    /* inside green-only area (8,8) */
    CHECK(px_eq(px[(8 * 64 + 8) * 4], px[(8 * 64 + 8) * 4 + 1],
                px[(8 * 64 + 8) * 4 + 2], 255, 0, 255, 0, 255));
    /* overlap area (24,24) */
    CHECK(px_eq(px[(24 * 64 + 24) * 4], px[(24 * 64 + 24) * 4 + 1],
                px[(24 * 64 + 24) * 4 + 2], 255, 0, 128, 128, 255, 2));
    /* outside both, still red (56,56) */
    CHECK(px_eq(px[(56 * 64 + 56) * 4], px[(56 * 64 + 56) * 4 + 1],
                px[(56 * 64 + 56) * 4 + 2], 255, 255, 0, 0, 255));

    /* z-order flip: raising green's z above blue's makes green win overlap */
    ca_layer_set_zposition(green, 10);
    CHECK(ca_composite(root, dst));
    CHECK(px_eq(px[(24 * 64 + 24) * 4], px[(24 * 64 + 24) * 4 + 1],
                px[(24 * 64 + 24) * 4 + 2], 255, 0, 255, 0, 255));

    /* hidden layer skipped */
    ca_layer_set_hidden(green, true);
    CHECK(ca_composite(root, dst));
    CHECK(px_eq(px[(8 * 64 + 8) * 4], px[(8 * 64 + 8) * 4 + 1],
                px[(8 * 64 + 8) * 4 + 2], 255, 255, 0, 0, 255));
    ca_layer_set_hidden(green, false);

    /* IOSurface contents sampling: 8x8 surface, all-green, layer 16x16 */
    iosurface_prop props[] = {
        {IOSURFACE_PROP_UINT32, {8}, (const char *)(uintptr_t)kIOSurfaceWidth},
        {IOSURFACE_PROP_UINT32, {8}, (const char *)(uintptr_t)kIOSurfaceHeight},
        {IOSURFACE_PROP_UINT32, {4}, (const char *)(uintptr_t)kIOSurfaceBytesPerElement},
        {IOSURFACE_PROP_UINT32, {IOSURFACE_FMT_BGRA8888}, (const char *)(uintptr_t)kIOSurfacePixelFormat},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    iosurface *io = iosurface_create(props);
    uint8_t *lb = (uint8_t *)iosurface_lock(io);
    for (int i = 0; i < 8 * 8; i++) {
        lb[i * 4 + 0] = 255; /* B */
        lb[i * 4 + 1] = 0;   /* G */
        lb[i * 4 + 2] = 255; /* R */
        lb[i * 4 + 3] = 255; /* A */
    }
    iosurface_unlock(io);
    ca_layer_set_contents_iosurface(green, io);
    CHECK(ca_composite(root, dst));
    /* green layer now samples magenta contents (255,0,255 in RGBA) */
    CHECK(px_eq(px[(8 * 64 + 8) * 4], px[(8 * 64 + 8) * 4 + 1],
                px[(8 * 64 + 8) * 4 + 2], 255, 255, 0, 255, 255, 3));
    ca_layer_set_contents_iosurface(green, NULL);
    iosurface_release(io);

    /* 90-degree rotation about the anchor: the 16x32 vertical rect becomes
     * a horizontal band centered on position (32,40) — CA anchor semantics */
    ca_layer *bar = ca_layer_create();
    ca_layer_set_bounds(bar, 16, 32);
    ca_layer_set_anchor_point(bar, 0.5f, 0.5f);
    ca_layer_set_position(bar, 32, 40);
    ca_layer_set_background_color(bar, 0, 0, 255, 255);
    ca_affine rot = {0, 1, -1, 0, 0, 0}; /* local (u,v) -> (v,-u) */
    ca_layer_set_transform(bar, &rot);
    ca_layer_add_sublayer(root, bar);
    CHECK(ca_composite(root, dst));
    /* the band covers x 16..48, y 32..48; its center is exactly position */
    CHECK(px_eq(px[(40 * 64 + 32) * 4], px[(40 * 64 + 32) * 4 + 1],
                px[(40 * 64 + 32) * 4 + 2], 255, 0, 0, 255, 255, 4));
    /* (32,10) is above the rotated band: still the green layer's color */
    CHECK(px_eq(px[(10 * 64 + 31) * 4], px[(10 * 64 + 31) * 4 + 1],
                px[(10 * 64 + 31) * 4 + 2], 255, 0, 255, 0, 255, 12));

    /* clipping: layer mostly outside the destination, no crash */
    ca_layer *off = ca_layer_create();
    ca_layer_set_bounds(off, 32, 32);
    ca_layer_set_position(off, 90, 90);
    ca_layer_set_background_color(off, 255, 255, 0, 255);
    ca_layer_add_sublayer(root, off);
    CHECK(ca_composite(root, dst));
    ca_layer_remove_from_superlayer(off);
    ca_layer_release(off);

    /* every creation reference must be released: the tree holds its own */
    ca_layer_release(bar);
    ca_layer_release(blue);
    ca_layer_release(green);
    ca_layer_release(root);
    gfx_surface_release(dst);
    CHECK(ca_live_layer_count() == 0);
    CHECK(gfx_live_allocations() == baseline);
}

static void test_composite_display_pipeline(void) {
    SECTION("[M7] full pipeline: GLES render -> EAGL present -> layer tree -> fb");
    size_t baseline = gfx_live_allocations();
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
    eagl_context *ctx = eagl_context_create(kEAGLRenderingAPIOpenGLES2);
    eagl_drawable *d = eagl_drawable_create(32, 32, GFX_PF_RGBA8888);
    CHECK(ctx && d);
    CHECK(eagl_set_current_context(ctx));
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
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    GLint ok;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    CHECK(ok == GL_TRUE);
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
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(eagl_present_renderbuffer(ctx, rb));

    /* wrap the presented frame as an IOSurface-backed layer */
    gfx_surface *front = gfx_fb_front(eagl_drawable_framebuffer(d));
    iosurface_prop props[] = {
        {IOSURFACE_PROP_UINT32, {32}, (const char *)(uintptr_t)kIOSurfaceWidth},
        {IOSURFACE_PROP_UINT32, {32}, (const char *)(uintptr_t)kIOSurfaceHeight},
        {IOSURFACE_PROP_UINT32, {4}, (const char *)(uintptr_t)kIOSurfaceBytesPerElement},
        {IOSURFACE_PROP_UINT32, {IOSURFACE_FMT_RGBA8888}, (const char *)(uintptr_t)kIOSurfacePixelFormat},
        {IOSURFACE_PROP_NONE, {0}, NULL}};
    iosurface *io = iosurface_create(props);
    CHECK(iosurface_attach_surface(io, front));

    /* fullscreen background + the frame layer composited onto a dst */
    gfx_surface *dst = gfx_surface_create(64, 64, GFX_PF_RGBA8888, 0);
    ca_layer *root = ca_layer_create();
    ca_layer_set_bounds(root, 64, 64);
    ca_layer_set_position(root, 32, 32);
    ca_layer_set_background_color(root, 30, 30, 30, 255);
    ca_layer *frame = ca_layer_create();
    ca_layer_set_bounds(frame, 32, 32);
    ca_layer_set_anchor_point(frame, 0, 0);
    ca_layer_set_position(frame, 16, 16);
    ca_layer_set_contents_iosurface(frame, io);
    ca_layer_add_sublayer(root, frame);
    CHECK(ca_composite(root, dst));

    /* verify the composited frame against the presented drawable pixels */
    gfx_framebuffer *dfb = eagl_drawable_framebuffer(d);
    uint8_t r1, g1, b1, a1, r2, g2, b2, a2;
    /* triangle apex area of the frame (window y ~26 => logical y ~5) */
    CHECK(gfx_fb_read_pixel(dfb, 16, 5, &r1, &g1, &b1, &a1));
    const uint8_t *px = (const uint8_t *)gfx_surface_base(dst);
    /* dst pixel (16+16, 16+5): composited == frame pixel (opaque contents) */
    size_t off = ((size_t)(16 + 5) * 64 + (16 + 16)) * 4;
    CHECK(px_eq(px[off], px[off + 1], px[off + 2], 255, r1, g1, b1, 255, 2));
    /* background corner (dst (4,4)) stays the background color */
    CHECK(px_eq(px[(4 * 64 + 4) * 4], px[(4 * 64 + 4) * 4 + 1],
                px[(4 * 64 + 4) * 4 + 2], 255, 30, 30, 30, 255));

    (void)r2, (void)g2, (void)b2, (void)a2;
    iosurface_release(io);
    gfx_surface_release(front);
    gfx_surface_release(dst);
    ca_layer_release(frame);
    ca_layer_release(root);
    glDeleteBuffers(1, &vbo);
    glDeleteProgram(prog);
    glDeleteRenderbuffers(1, &rb);
    eagl_drawable_release(d);
    eagl_context_destroy(ctx);
    CHECK(ca_live_layer_count() == 0);
    CHECK(gfx_live_allocations() == baseline);
}

int main(void) {
    printf("gfx milestone-7 test suite (IOSurface + CoreAnimation)\n");
    test_iosurface();
    test_layer_tree();
    test_compositing();
    test_composite_display_pipeline();
    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
