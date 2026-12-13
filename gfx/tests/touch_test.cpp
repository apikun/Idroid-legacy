/* touch_test.cpp — Milestone 8 suite: Android touch input -> iOS 7 touch
 * events. Exit code 0 = all pass. */
#include "../touch.h"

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

static bool near(float a, float b, float tol = 0.01f) {
    return std::fabs(a - b) <= tol;
}

/* 320x568 points over a 640x1136 surface: exactly 2x, no letterbox. */
static gfx_touch_config plain_cfg(void) {
    gfx_touch_config c;
    gfx_touch_default_config(&c);
    c.android_width = 640.0f;
    c.android_height = 1136.0f;
    return c;
}

/* Builds a sample in a small rotating pool so callers can pass ev(...)
 * straight to gfx_touch_push. */
static gfx_android_touch_sample *ev(int action, int id, float x, float y,
                                    int64_t ns) {
    static gfx_android_touch_sample pool[4];
    static int next;
    gfx_android_touch_sample *sp = &pool[next++ & 3];
    gfx_android_touch_sample &s = *sp;
    memset(&s, 0, sizeof(s));
    memset(&s, 0, sizeof(s));
    s.action = action;
    s.pointer_id = id;
    s.x = x;
    s.y = y;
    s.pressure = 0.5f;
    s.size = 0.1f;
    s.tool_type = GFX_TOOL_FINGER;
    s.time_ns = ns;
    return sp;
}

static void test_config(void) {
    SECTION("[M8] configuration and validation");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    CHECK(gfx_touch_active_count() == 0);
    CHECK(!gfx_touch_init(NULL));
    gfx_touch_config bad = c;
    bad.ios_width = 0;
    CHECK(!gfx_touch_init(&bad));
    bad = c;
    bad.android_height = -5;
    CHECK(!gfx_touch_init(&bad));
    bad = c;
    bad.ios_width = NAN;
    CHECK(!gfx_touch_init(&bad));
    bad = c;
    bad.timebase_denom = 0;
    CHECK(!gfx_touch_init(&bad));
    gfx_touch_event e;
    CHECK(gfx_touch_push(NULL, &e) == GFX_TOUCH_EARG);
    gfx_android_touch_sample s = *ev(GFX_AT_DOWN, 1, 10, 10, 0);
    CHECK(gfx_touch_push(&s, NULL) == GFX_TOUCH_EARG);
    s.x = INFINITY;
    CHECK(gfx_touch_push(&s, &e) == GFX_TOUCH_EARG);
    s.x = 10;
    s.action = 99;
    CHECK(gfx_touch_push(&s, &e) == GFX_TOUCH_EARG);
    CHECK(gfx_touch_active_count() == 0);
}

static void test_mapping(void) {
    SECTION("[M8] Android pixels -> iOS points (scale, letterbox, bounds)");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    float x, y;
    CHECK(gfx_touch_map_xy(640, 1136, &x, &y));
    CHECK(near(x, 320) && near(y, 568));
    CHECK(gfx_touch_map_xy(320, 568, &x, &y));
    CHECK(near(x, 160) && near(y, 284));
    CHECK(gfx_touch_map_xy(0, 0, &x, &y));
    CHECK(near(x, 0) && near(y, 0));
    CHECK(!gfx_touch_map_xy(-1, 0, &x, &y));
    CHECK(!gfx_touch_map_xy(0, 2000, &x, &y));
    CHECK(gfx_touch_map_xy(NAN, 0, &x, &y) == false);
    CHECK(!gfx_touch_map_xy(1, 1, NULL, &y));

    /* Wide Android surface (2x): the uniform scale follows the width, so
     * the picture is letterboxed top and bottom and centred:
     * 1280x1136 -> 320x284 at y offset (568 - 284) / 2 = 142. */
    c.android_width = 1280;
    c.android_height = 1136;
    CHECK(gfx_touch_init(&c));
    CHECK(gfx_touch_map_xy(0, 0, &x, &y));
    CHECK(near(x, 0) && near(y, 142));
    CHECK(gfx_touch_map_xy(640, 1136, &x, &y));
    CHECK(near(x, 160) && near(y, 426));
    CHECK(gfx_touch_map_xy(320, 568, &x, &y));
    CHECK(near(x, 80) && near(y, 284)); /* the centre stays the centre */
    CHECK(gfx_touch_map_xy(960, 568, &x, &y));
    CHECK(near(x, 240) && near(y, 284));
    CHECK(gfx_touch_map_xy(1280, 1136, &x, &y));
    CHECK(near(x, 320) && near(y, 426)); /* the last pixel column is on screen */
    /* below the surface the point leaves the iOS screen */
    CHECK(!gfx_touch_map_xy(640, 5000, &x, &y));
    CHECK(near(y, 1392));

    /* Tall Android surface (2x): the scale follows the height, so the
     * picture is letterboxed left and right: 640x2272 -> 160x568. */
    c.android_width = 640;
    c.android_height = 2272;
    CHECK(gfx_touch_init(&c));
    CHECK(gfx_touch_map_xy(0, 0, &x, &y));
    CHECK(near(x, 80) && near(y, 0));
    CHECK(gfx_touch_map_xy(320, 1136, &x, &y));
    CHECK(near(x, 160) && near(y, 284));
    CHECK(gfx_touch_map_xy(640, 2272, &x, &y));
    CHECK(near(x, 240) && near(y, 568));
    /* the letterbox band itself maps back onto the screen edge */
    CHECK(gfx_touch_map_xy(-320, 0, &x, &y));
    CHECK(near(x, 0) && near(y, 0));
    CHECK(gfx_touch_map_xy(-321, 0, &x, &y) == false);
}

static void test_lifecycle(void) {
    SECTION("[M8] DOWN / MOVE / UP phases and identifiers");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    gfx_touch_event e, e2;
    int64_t t = 1000000000LL; /* 1 s */

    /* events for a pointer that is not down are refused */
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 10, 10, t), &e) == GFX_TOUCH_ENOENT);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 7, 10, 10, t), &e) == GFX_TOUCH_ENOENT);

    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 7, 100, 100, t), &e) == 1);
    CHECK(e.phase == GFX_TOUCH_PHASE_BEGAN);
    CHECK(near(e.x, 50) && near(e.y, 50));
    CHECK(e.tap_count == 1);
    CHECK(e.in_bounds);
    CHECK(near(e.pressure, 0.5f));
    CHECK(near(e.radius, 16.0f)); /* 0.1 * 320 / 2 */
    CHECK(near((float)e.timestamp, 1.0f, 1e-6f));
    uint32_t id = e.touch_id;
    CHECK(id != 0);
    CHECK(gfx_touch_active_count() == 1);

    /* the same pointer cannot go down twice */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 7, 100, 100, t + 1000000), &e) ==
          GFX_TOUCH_EDUP);
    CHECK(gfx_touch_active_count() == 1);

    /* sub-threshold moves are suppressed */
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 100.2f, 100, t + 2000000), &e) == 0);
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 100.9f, 100, t + 3000000), &e) == 0);
    /* 0.475 points: still below the threshold */
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 100.95f, 100, t + 4000000), &e) == 0);
    /* 0.5 points exactly counts as moved */
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 101.0f + 0.001f, 100, t + 5000000), &e) == 1);
    CHECK(e.phase == GFX_TOUCH_PHASE_MOVED);
    CHECK(e.touch_id == id);
    CHECK(near(e.x, 50.5f, 0.01f) && near(e.y, 50));
    CHECK(e.tap_count == 1); /* a tap count never drops below 1 */
    /* a move is measured from the last reported position */
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 103, 100, t + 6000000), &e) == 1);
    CHECK(near(e.x, 51.5f, 0.01f));
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 7, 103.2f, 100, t + 7000000), &e) == 0);

    CHECK(gfx_touch_push(ev(GFX_AT_UP, 7, 103, 100, t + 8000000), &e) == 1);
    CHECK(e.phase == GFX_TOUCH_PHASE_ENDED);
    CHECK(e.touch_id == id);
    CHECK(e.tap_count == 1); /* reported; it does not extend a tap chain */
    CHECK(gfx_touch_active_count() == 0);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 7, 103, 100, t + 9000000), &e) ==
          GFX_TOUCH_ENOENT);

    /* time must not go backwards */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 7, 10, 10, t + 1000000), &e) ==
          GFX_TOUCH_ETIME);
    /* equal timestamps are allowed (batched events) */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 7, 10, 10, t + 9000000), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 7, 10, 10, t + 9000000), &e2) == 1);
    CHECK(e2.touch_id != id); /* a new contact gets a new identifier */
}

static void test_multitouch(void) {
    SECTION("[M8] multi-touch: independent contacts and ordering");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    gfx_touch_event e;
    int64_t t = 5000000000LL;

    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 10, 100, 100, t), &e) == 1);
    uint32_t a = e.touch_id;
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 20, 500, 900, t + 1000000), &e) == 1);
    uint32_t b = e.touch_id;
    CHECK(a != b);
    CHECK(gfx_touch_active_count() == 2);
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 20, 510, 900, t + 2000000), &e) == 1);
    CHECK(e.touch_id == b && near(e.x, 255));
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 10, 100, 100, t + 3000000), &e) == 1);
    CHECK(e.touch_id == a);
    CHECK(gfx_touch_active_count() == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 20, 520, 900, t + 4000000), &e) == 1);
    CHECK(e.touch_id == b); /* lifting a finger does not disturb the other */
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 20, 520, 900, t + 5000000), &e) == 1);
    CHECK(gfx_touch_active_count() == 0);

    /* capacity: GFX_TOUCH_MAX contacts, the next is refused */
    for (int i = 0; i < GFX_TOUCH_MAX; i++) {
        CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 100 + i, 10 + i, 10, t + 6000000 + i), &e) == 1);
    }
    CHECK(gfx_touch_active_count() == GFX_TOUCH_MAX);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 200, 10, 10, t + 7000000), &e) ==
          GFX_TOUCH_EFULL);
    CHECK(gfx_touch_active_count() == GFX_TOUCH_MAX);
    gfx_touch_event all[GFX_TOUCH_MAX];
    CHECK(gfx_touch_cancel_all(all, GFX_TOUCH_MAX, t + 8000000) == GFX_TOUCH_MAX);
    CHECK(gfx_touch_active_count() == 0);
    for (int i = 0; i < GFX_TOUCH_MAX; i++) {
        CHECK(all[i].phase == GFX_TOUCH_PHASE_CANCELLED);
        CHECK(near(all[i].x, 5 + i * 0.5f));
    }
    /* all identifiers distinct */
    for (int i = 0; i < GFX_TOUCH_MAX; i++)
        for (int j = i + 1; j < GFX_TOUCH_MAX; j++)
            CHECK(all[i].touch_id != all[j].touch_id);
    CHECK(gfx_touch_cancel_all(all, GFX_TOUCH_MAX, t + 9000000) == 0);
}

static void test_cancel(void) {
    SECTION("[M8] cancel: surface loss and Android ACTION_CANCEL");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    gfx_touch_event e, out[4];
    int64_t t = 9000000000LL;
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, t), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 2, 200, 200, t), &e) == 1);
    uint32_t first = e.touch_id;
    CHECK(gfx_touch_cancel_all(out, 2, t - 1) == GFX_TOUCH_ETIME);
    CHECK(gfx_touch_cancel_all(out, 2, t + 1) == 2);
    CHECK(out[0].phase == GFX_TOUCH_PHASE_CANCELLED &&
          out[1].phase == GFX_TOUCH_PHASE_CANCELLED);
    CHECK(near(out[0].pressure, 1.0f));
    CHECK(gfx_touch_active_count() == 0);
    /* with too small a buffer the touches are still all cancelled */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, t + 2), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 2, 200, 200, t + 2), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 3, 300, 300, t + 2), &e) == 1);
    CHECK(gfx_touch_cancel_all(out, 1, t + 3) == 3);
    CHECK(gfx_touch_active_count() == 0);
    CHECK(gfx_touch_cancel_all(NULL, 1, t + 4) == GFX_TOUCH_EARG);
    /* an Android cancel event cancels every contact */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, t + 5), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 2, 200, 200, t + 5), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_CANCEL, 1, 0, 0, t + 6), &e) == 2);
    CHECK(e.phase == GFX_TOUCH_PHASE_CANCELLED);
    CHECK(gfx_touch_active_count() == 0);
    CHECK(gfx_touch_push(ev(GFX_AT_CANCEL, 1, 0, 0, t + 7), &e) == GFX_TOUCH_ENOENT);
    (void)first;
}

static void test_taps(void) {
    SECTION("[M8] tap counts: single, double, triple, chain breaks");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    gfx_touch_event e;
    int64_t s = 10000000000LL;
    int64_t ms = 1000000LL;

    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, s), &e) == 1);
    CHECK(e.tap_count == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 100, 100, s + 80 * ms), &e) == 1);
    CHECK(e.tap_count == 1);
    /* second tap within the window: a double tap */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 102, 101, s + 200 * ms), &e) == 1);
    CHECK(e.tap_count == 2);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 102, 101, s + 280 * ms), &e) == 1);
    CHECK(e.tap_count == 2);
    /* third tap: still inside 0.35 s of the previous release */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 101, 100, s + 500 * ms), &e) == 1);
    CHECK(e.tap_count == 3);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 101, 100, s + 560 * ms), &e) == 1);
    CHECK(e.tap_count == 3);
    /* too slow: the chain restarts */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 101, 100, s + 1000 * ms), &e) == 1);
    CHECK(e.tap_count == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 101, 100, s + 1050 * ms), &e) == 1);
    /* too far from the previous tap (20 points = 40 px): restarts */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 180, 100, s + 1100 * ms), &e) == 1);
    CHECK(e.tap_count == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 180, 100, s + 1150 * ms), &e) == 1);
    /* exactly 0.35 s after the release still chains */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 180, 100, s + 1500 * ms), &e) == 1);
    CHECK(e.tap_count == 2);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 180, 100, s + 1540 * ms), &e) == 1);
    /* a drag ends the chain even if it comes back to where it began */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 180, 100, s + 1600 * ms), &e) == 1);
    CHECK(e.tap_count == 3);
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 1, 260, 100, s + 1620 * ms), &e) == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 180, 100, s + 1640 * ms), &e) == 1);
    CHECK(e.tap_count == 3 && e.phase == GFX_TOUCH_PHASE_ENDED);
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 180, 100, s + 1660 * ms), &e) == 1);
    CHECK(e.tap_count == 1);
    CHECK(gfx_touch_push(ev(GFX_AT_UP, 1, 180, 100, s + 1700 * ms), &e) == 1);
}

static void test_bounds_and_time(void) {
    SECTION("[M8] off-screen contacts, pressure clamping, timebase");
    gfx_touch_config c = plain_cfg();
    CHECK(gfx_touch_init(&c));
    gfx_touch_event e;
    int64_t t = 20000000000LL;
    /* a touch that slides past the edge is still reported */
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 700, 500, t), &e) == 1);
    CHECK(!e.in_bounds);
    CHECK(near(e.x, 350));
    CHECK(gfx_touch_push(ev(GFX_AT_MOVE, 1, 600, 500, t + 1), &e) == 1);
    CHECK(e.in_bounds);
    /* pressure is clamped and garbage reads as no pressure */
    gfx_android_touch_sample s = *ev(GFX_AT_UP, 1, 600, 500, t + 2);
    s.pressure = 4.0f;
    CHECK(gfx_touch_push(&s, &e) == 1);
    CHECK(near(e.pressure, 1.0f));
    s = *ev(GFX_AT_DOWN, 1, 600, 500, t + 3);
    s.pressure = NAN;
    CHECK(gfx_touch_push(&s, &e) == 1);
    CHECK(near(e.pressure, 0.0f));
    s = *ev(GFX_AT_UP, 1, 600, 500, t + 4);
    s.size = -1.0f;
    CHECK(gfx_touch_push(&s, &e) == 1);
    CHECK(near(e.radius, 0.0f));
    s = *ev(GFX_AT_DOWN, 1, 600, 500, t + 5);
    s.size = 1.0f;
    CHECK(gfx_touch_push(&s, &e) == 1);
    CHECK(near(e.radius, 160.0f)); /* a whole-screen touch */

    /* timebase 125 / 3 (the armv7 iOS timebase): 3 ns = 125 ticks */
    gfx_touch_config c3 = plain_cfg();
    c3.timebase_numer = 125;
    c3.timebase_denom = 3;
    CHECK(gfx_touch_init(&c3));
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, 3), &e) == 1);
    CHECK(near((float)e.timestamp, 125e-9f, 1e-9f));
    CHECK(gfx_touch_init(&c));
    CHECK(gfx_touch_push(ev(GFX_AT_DOWN, 1, 100, 100, 2500000000LL), &e) == 1);
    CHECK(near((float)e.timestamp, 2.5f, 1e-6f));
}

int main(void) {
    printf("gfx milestone-8 test suite (touch input translation)\n");
    test_config();
    test_mapping();
    test_lifecycle();
    test_multitouch();
    test_cancel();
    test_taps();
    test_bounds_and_time();
    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
