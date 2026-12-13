/* touch.cpp — Milestone 8: Android touch input -> iOS 7 touch events.
 * See touch.h for the contract. */
#include "touch.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* Tunables. These are policy, not recovered iOS constants:
 *  - a touch must move at least MOVE_THRESHOLD points from its last
 *    reported location before it counts as moved;
 *  - a new touch within TAP_INTERVAL seconds and TAP_RADIUS points of the
 *    previous touch's end raises the tap count. */
#define MOVE_THRESHOLD 0.5f
#define TAP_INTERVAL 0.35
#define TAP_RADIUS 10.0f

typedef struct tracked {
    bool used;
    int32_t pointer_id;
    float last_x, last_y; /* last reported location, iOS points */
    bool moved;        /* an emitted MOVE happened: no longer a tap */
    uint32_t tap_count; /* tap chain length decided at Began */
    uint32_t next_id;  /* identifier handed to the guest */
} tracked;

static gfx_touch_config g_cfg;
static tracked g_touches[GFX_TOUCH_MAX];
static uint32_t g_next_id = 1;
static double g_last_time = -1.0;
static uint32_t g_last_tap_count = 0;
static float g_last_tap_x = 0.0f, g_last_tap_y = 0.0f;
static double g_last_tap_time = -1.0;

static bool finite_pos(float x, float y) {
    return isfinite(x) && isfinite(y);
}

bool gfx_touch_init(const gfx_touch_config *cfg) {
    if (!cfg) return false;
    if (!(cfg->ios_width > 0) || !(cfg->ios_height > 0) ||
        !(cfg->android_width > 0) || !(cfg->android_height > 0))
        return false;
    if (!finite_pos(cfg->ios_width, cfg->ios_height) ||
        !finite_pos(cfg->android_width, cfg->android_height))
        return false;
    if (cfg->timebase_numer == 0 || cfg->timebase_denom == 0) return false;
    g_cfg = *cfg;
    memset(g_touches, 0, sizeof(g_touches));
    g_next_id = 1;
    g_last_time = -1.0;
    g_last_tap_count = 0;
    g_last_tap_time = -1.0;
    return true;
}

void gfx_touch_default_config(gfx_touch_config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->ios_width = 320.0f;
    cfg->ios_height = 568.0f;
    cfg->android_width = 1080.0f;
    cfg->android_height = 1920.0f;
    cfg->timebase_numer = 1;
    cfg->timebase_denom = 1;
}

/* The bound is the iOS screen, not the scaled Android rectangle. A
 * thousandth of a point of slack absorbs float rounding at the far edge,
 * so the last pixel column of the surface is still on screen. */
#define EDGE_SLACK 0.001f
static bool in_screen(float x, float y) {
    return x >= -EDGE_SLACK && x <= g_cfg.ios_width + EDGE_SLACK &&
           y >= -EDGE_SLACK && y <= g_cfg.ios_height + EDGE_SLACK;
}

bool gfx_touch_map_xy(float android_x, float android_y, float *out_x,
                      float *out_y) {
    if (!out_x || !out_y || !finite_pos(android_x, android_y)) return false;
    float sx = g_cfg.ios_width / g_cfg.android_width;
    float sy = g_cfg.ios_height / g_cfg.android_height;
    float s = sx < sy ? sx : sy;
    float ox = (g_cfg.ios_width - g_cfg.android_width * s) * 0.5f;
    float oy = (g_cfg.ios_height - g_cfg.android_height * s) * 0.5f;
    float ix = android_x * s + ox;
    float iy = android_y * s + oy;
    *out_x = ix;
    *out_y = iy;
    return in_screen(ix, iy);
}

static double to_seconds(int64_t time_ns) {
    /* timebase: one Android nanosecond is numer/denom guest ticks, and
     * the guest clock is counted in nanosecond ticks. */
    long double ns = (long double)time_ns * (long double)g_cfg.timebase_numer /
                     (long double)g_cfg.timebase_denom;
    return (double)(ns * 1e-9L);
}

static tracked *find(int32_t pointer_id) {
    for (int i = 0; i < GFX_TOUCH_MAX; i++)
        if (g_touches[i].used && g_touches[i].pointer_id == pointer_id)
            return &g_touches[i];
    return NULL;
}

static void fill(gfx_touch_event *out, const tracked *t, uint32_t phase,
                 const gfx_android_touch_sample *s, float x, float y,
                 double now) {
    float p = s->pressure;
    if (!(p >= 0.0f)) p = 0.0f; /* also catches NaN */
    if (p > 1.0f) p = 1.0f;
    out->phase = phase;
    out->touch_id = t->next_id;
    out->x = x;
    out->y = y;
    out->pressure = p;
    /* Android's normalised size is the touch diameter relative to the
     * largest touch the digitiser reports. On the iOS screen that is a
     * diameter of size * screen width, hence a radius of half of it. */
    float size = s->size;
    if (!(size > 0.0f)) size = 0.0f;
    out->radius = size * g_cfg.ios_width * 0.5f;
    out->tap_count = 0;
    out->in_bounds = in_screen(x, y);
    out->timestamp = now;
}

int gfx_touch_push(const gfx_android_touch_sample *sample, gfx_touch_event *out) {
    if (!sample || !out) return GFX_TOUCH_EARG;
    if (!finite_pos(sample->x, sample->y)) return GFX_TOUCH_EARG;
    double now = to_seconds(sample->time_ns);
    if (g_last_time >= 0.0 && now < g_last_time) return GFX_TOUCH_ETIME;
    g_last_time = now;

    if (sample->action != GFX_AT_DOWN && sample->action != GFX_AT_UP &&
        sample->action != GFX_AT_MOVE && sample->action != GFX_AT_CANCEL)
        return GFX_TOUCH_EARG;

    if (sample->action == GFX_AT_CANCEL) {
        int n = gfx_touch_cancel_all(out, 1, sample->time_ns);
        if (n == 0) return GFX_TOUCH_ENOENT;
        return n; /* the first cancelled event is in *out */
    }

    if (sample->action == GFX_AT_DOWN) {
        if (find(sample->pointer_id)) return GFX_TOUCH_EDUP;
        tracked *t = NULL;
        for (int i = 0; i < GFX_TOUCH_MAX; i++)
            if (!g_touches[i].used) {
                t = &g_touches[i];
                break;
            }
        if (!t) return GFX_TOUCH_EFULL;
        float x, y;
        gfx_touch_map_xy(sample->x, sample->y, &x, &y);
        memset(t, 0, sizeof(*t));
        t->used = true;
        t->pointer_id = sample->pointer_id;
        t->last_x = x;
        t->last_y = y;
        t->next_id = g_next_id++;
        if (g_next_id == 0) g_next_id = 1;
        fill(out, t, GFX_TOUCH_PHASE_BEGAN, sample, x, y, now);
        float dx = x - g_last_tap_x, dy = y - g_last_tap_y;
        if (g_last_tap_time >= 0.0 && g_last_tap_count != 0 &&
            now - g_last_tap_time <= TAP_INTERVAL &&
            dx * dx + dy * dy <= TAP_RADIUS * TAP_RADIUS)
            out->tap_count = g_last_tap_count + 1;
        else
            out->tap_count = 1;
        t->tap_count = out->tap_count;
        return 1;
    }

    tracked *t = find(sample->pointer_id);
    if (!t) return GFX_TOUCH_ENOENT;
    float x, y;
    gfx_touch_map_xy(sample->x, sample->y, &x, &y);

    if (sample->action == GFX_AT_UP) {
        fill(out, t, GFX_TOUCH_PHASE_ENDED, sample, x, y, now);
        out->tap_count = t->tap_count;
        /* The touch began inside the tap radius of the previous tap and
         * never moved: it extends the chain. Anything else ends it. */
        bool is_tap = t->tap_count > 0 && !t->moved;
        if (is_tap) {
            g_last_tap_x = x;
            g_last_tap_y = y;
            g_last_tap_time = now;
            g_last_tap_count = t->tap_count;
        } else {
            g_last_tap_count = 0;
            g_last_tap_time = -1.0;
        }
        t->used = false;
        return 1;
    }

    if (sample->action == GFX_AT_MOVE) {
        float dx = x - t->last_x, dy = y - t->last_y;
        if (dx * dx + dy * dy < MOVE_THRESHOLD * MOVE_THRESHOLD) return 0;
        t->last_x = x;
        t->last_y = y;
        t->moved = true;
        fill(out, t, GFX_TOUCH_PHASE_MOVED, sample, x, y, now);
        out->tap_count = t->tap_count; /* unchanged by movement */
        return 1;
    }
    return GFX_TOUCH_EARG;
}

int gfx_touch_cancel_all(gfx_touch_event *out, int max_out, int64_t time_ns) {
    if (max_out < 0 || (max_out > 0 && !out)) return GFX_TOUCH_EARG;
    double now = to_seconds(time_ns);
    if (g_last_time >= 0.0 && now < g_last_time) return GFX_TOUCH_ETIME;
    g_last_time = now;
    gfx_android_touch_sample blank;
    memset(&blank, 0, sizeof(blank));
    blank.pressure = 1.0f;
    blank.time_ns = time_ns;
    int n = 0;
    for (int i = 0; i < GFX_TOUCH_MAX; i++) {
        if (!g_touches[i].used) continue;
        tracked *t = &g_touches[i];
        if (n < max_out) {
            fill(&out[n], t, GFX_TOUCH_PHASE_CANCELLED, &blank, t->last_x,
                 t->last_y, now);
        }
        t->used = false;
        n++;
    }
    g_last_tap_count = 0;
    g_last_tap_time = -1.0;
    return n;
}

int gfx_touch_active_count(void) {
    int n = 0;
    for (int i = 0; i < GFX_TOUCH_MAX; i++)
        if (g_touches[i].used) n++;
    return n;
}
