/* touch.h — Milestone 8: Android touch input -> iOS 7 touch events.
 *
 * Android delivers input as AMotionEvent batches: surface pixels, origin
 * top-left, y down, one pointer list per event, timestamps on
 * CLOCK_MONOTONIC (nanoseconds). iOS 7 (UIKit) delivers UITouch objects:
 * screen points, origin top-left, y down, a phase per touch, a tap count,
 * and a timestamp in seconds derived from mach_absolute_time.
 *
 * This layer owns that translation and nothing else. The Android side
 * flattens each changed pointer into one gfx_android_touch_sample (see
 * gfx/android/GfxAuditActivity.kt); the iOS side consumes
 * gfx_touch_event. It is pure, allocation-free and host-testable.
 *
 * Coordinates. The Android surface is mapped onto the iOS screen with a
 * uniform scale and centred letterboxing, so the guest always sees its
 * own logical screen size (320x568 points on iPhone6,1). Bounds are
 * reported, not clamped: UIKit keeps delivering a touch that slides off
 * the screen, and the guest decides what that means.
 *
 * Not implemented (documented limits): stylus orientation and tilt,
 * hover and mouse buttons, touch coalescing, and rotation of the Android
 * surface relative to the iOS screen.
 */
#ifndef GFX_TOUCH_H
#define GFX_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Android MotionEvent actions, flattened to one pointer per sample. */
enum {
    GFX_AT_DOWN = 0,
    GFX_AT_UP = 1,
    GFX_AT_MOVE = 2,
    GFX_AT_CANCEL = 3,
};

/* Android tool types. */
enum {
    GFX_TOOL_FINGER = 1,
    GFX_TOOL_STYLUS = 2,
    GFX_TOOL_MOUSE = 3,
    GFX_TOOL_ERASER = 4,
};

/* UITouch phases, with the numeric values of iOS 7 UIKit. */
enum {
    GFX_TOUCH_PHASE_BEGAN = 0,
    GFX_TOUCH_PHASE_MOVED = 1,
    GFX_TOUCH_PHASE_STATIONARY = 2,
    GFX_TOUCH_PHASE_ENDED = 3,
    GFX_TOUCH_PHASE_CANCELLED = 4,
};

/* Largest number of simultaneous touches tracked. A DOWN beyond this is
 * refused with GFX_TOUCH_EFULL. */
#define GFX_TOUCH_MAX 16

/* Errors (negative return values). */
enum {
    GFX_TOUCH_EARG = -1,   /* NULL argument or non-finite coordinate */
    GFX_TOUCH_ENOENT = -2, /* MOVE/UP for a pointer that is not down */
    GFX_TOUCH_EDUP = -3,   /* DOWN for a pointer that is already down */
    GFX_TOUCH_EFULL = -4,  /* more than GFX_TOUCH_MAX touches */
    GFX_TOUCH_ETIME = -5,  /* timestamp earlier than the previous sample */
};

typedef struct gfx_touch_config {
    float ios_width;  /* iOS screen size in points (e.g. 320) */
    float ios_height; /* iOS screen size in points (e.g. 568) */
    float android_width;  /* Android surface size in pixels */
    float android_height; /* Android surface size in pixels */
    /* Guest clock conversion: one Android nanosecond is numer / denom
     * guest ticks and the guest clock counts nanosecond ticks, so the
     * default 1 / 1 passes Android time through unchanged. */
    uint32_t timebase_numer;
    uint32_t timebase_denom;
} gfx_touch_config;

typedef struct gfx_android_touch_sample {
    int32_t action;      /* GFX_AT_* */
    int32_t pointer_id;  /* stable while the pointer is down */
    float x, y;          /* Android surface pixels, top-left origin */
    float pressure;      /* 0..1 */
    float size;          /* 0..1, normalised touch size */
    int32_t tool_type;   /* GFX_TOOL_* */
    int64_t time_ns;     /* nanoseconds on the Android clock */
} gfx_android_touch_sample;

typedef struct gfx_touch_event {
    uint32_t phase;     /* GFX_TOUCH_PHASE_* */
    uint32_t touch_id;  /* per-contact identifier, stable from DOWN to UP */
    float x, y;         /* iOS points, top-left origin */
    float pressure;     /* 0..1 as Android reported it, clamped. Carried
                         * for the guest: iOS 7 UITouch has no pressure
                         * property, so UIKit never exposes it. */
    float radius;       /* points; derived from the normalised size */
    uint32_t tap_count; /* 1 for the first tap, 2 for a double tap ... */
    bool in_bounds;     /* false once the touch left the iOS screen */
    double timestamp;   /* seconds, on the guest's mach_absolute_time base */
} gfx_touch_event;

/* Configure the mapping. Resets all tracked touches. Returns false on a
 * non-positive or non-finite screen size. */
bool gfx_touch_init(const gfx_touch_config *cfg);

/* Default configuration: 320x568 points over a 1080x1920 surface,
 * 1 GHz timebase. */
void gfx_touch_default_config(gfx_touch_config *cfg);

/* Translate one Android sample. Returns 1 when an event was emitted into
 * *out, 0 when the sample was valid but suppressed (a MOVE below the
 * movement threshold), and a negative GFX_TOUCH_E* code on error. A
 * CANCEL sample cancels every tracked touch: the first Cancelled event is
 * in *out and the return value is the number of touches cancelled. */
int gfx_touch_push(const gfx_android_touch_sample *sample, gfx_touch_event *out);

/* Cancel every tracked touch (surface destroyed, app paused). Emits up to
 * max_out Cancelled events and returns how many were emitted. */
int gfx_touch_cancel_all(gfx_touch_event *out, int max_out, int64_t time_ns);

/* Number of touches currently down. */
int gfx_touch_active_count(void);

/* Map Android surface pixels to iOS points without touching any state.
 * Fills *out_x / *out_y and returns false when the point lies outside the
 * iOS screen. */
bool gfx_touch_map_xy(float android_x, float android_y, float *out_x,
                      float *out_y);

#ifdef __cplusplus
}
#endif
#endif /* GFX_TOUCH_H */
