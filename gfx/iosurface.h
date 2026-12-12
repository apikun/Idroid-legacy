/* iosurface.h — IOSurface-compatible buffer objects (subset).
 *
 * Models the iOS 7 IOSurface API surface used by clients:
 *   IOSSurfaceCreate(properties)        iosurface_create
 *   IOSurfaceGetID / IOSurfaceLookup    iosurface_get_id / iosurface_lookup
 *   IOSurfaceLock / Unlock              iosurface_lock / iosurface_unlock
 *   property get/set                    iosurface_set/get_property (typed)
 *   IOSurfaceGetWidth/Height/BPE...     accessors
 *
 * An IOSurface wraps a gfx_surface (shared pixel storage), so it can be
 * attached to EAGL drawables or composited by the CoreAnimation layer.
 * Subset limits (documented): one plane, no tiling, no cross-process
 * transfer (the "global" registry is process-local).
 */
#ifndef GFX_IOSURFACE_H
#define GFX_IOSURFACE_H

#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iosurface iosurface;

/* kIOSurfacePixelFormat values (subset: 32bpp formats only) */
#define IOSURFACE_FMT_RGBA8888 0x52474241u /* 'ARGB' little-endian RGBA */
#define IOSURFACE_FMT_BGRA8888 0x42475241u /* 'BGRA' */

/* Creation properties (kIOSurface* equivalents) */
#define kIOSurfaceWidth 1
#define kIOSurfaceHeight 2
#define kIOSurfaceBytesPerElement 3
#define kIOSurfacePixelFormat 4
#define kIOSurfaceAllocSize 5

/* Property storage types */
typedef enum iosurface_prop_type {
    IOSURFACE_PROP_NONE = 0,
    IOSURFACE_PROP_UINT32,
    IOSURFACE_PROP_UINT64,
    IOSURFACE_PROP_BOOL,
    IOSURFACE_PROP_STRING,
} iosurface_prop_type;

typedef struct iosurface_prop {
    iosurface_prop_type type;
    union {
        uint32_t u32;
        uint64_t u64;
        bool b;
    } v;
    const char *str;
} iosurface_prop;

/* Create from a NULL-terminated property array (NULL for defaults).
 * Returns NULL on invalid/contradictory properties. */
iosurface *iosurface_create(const iosurface_prop *props);
iosurface *iosurface_retain(iosurface *io);
void iosurface_release(iosurface *io);

/* Identity: process-unique monotonic ID; lookup by ID (IOSurfaceLookup). */
uint32_t iosurface_get_id(const iosurface *io);
iosurface *iosurface_lookup(uint32_t iosurface_id);
size_t iosurface_live_count(void);

/* Accessors */
int iosurface_width(const iosurface *io);
int iosurface_height(const iosurface *io);
int iosurface_bytes_per_element(const iosurface *io);
uint32_t iosurface_pixel_format(const iosurface *io);
size_t iosurface_alloc_size(const iosurface *io);
gfx_pixel_format iosurface_gfx_format(const iosurface *io);

/* Typed properties (user metadata). Returns false on type mismatch or
 * missing key. */
bool iosurface_set_property(iosurface *io, const char *key, iosurface_prop v);
bool iosurface_get_property(const iosurface *io, const char *key,
                            iosurface_prop *out);

/* Locking: lock returns the pixel base address (borrowed; valid until
 * unlock) and refuses double-lock. Unlock without lock fails. */
void *iosurface_lock(iosurface *io);
bool iosurface_unlock(iosurface *io);
bool iosurface_is_locked(const iosurface *io);

/* Attach to an existing surface (shared storage, retained). Returns false
 * if formats/dimensions are incompatible. */
bool iosurface_attach_surface(iosurface *io, gfx_surface *s);
/* The wrapped surface, retained — caller releases. */
gfx_surface *iosurface_surface(iosurface *io);

#ifdef __cplusplus
}
#endif
#endif /* GFX_IOSURFACE_H */
