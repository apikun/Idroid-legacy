/* ca.h — CoreAnimation-compatible layer tree and compositor (subset).
 *
 * Models the iOS 7 CoreAnimation surface the graphics milestones need:
 *   CALayer tree          ca_layer_create / add_sublayer / remove
 *   geometry              position, bounds, anchorPoint, zPosition,
 *                         2D affine transform (translate/scale/rotate)
 *   contents              IOSurface-backed layer contents or flat color
 *   opacity / hidden      src-over alpha compositing
 *   rendering             ca_composite renders the tree into a gfx_surface
 *                         (the caller presents it via the framebuffer/EAGL)
 *
 * Subset limits (documented): no CoreAnimation server/transactions, no
 * implicit animations, no 3D transforms, no masking/masksToBounds, one
 * contents plane, nearest-neighbor contents sampling.
 */
#ifndef GFX_CA_H
#define GFX_CA_H

#include "iosurface.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ca_layer ca_layer;

/* 2D affine transform: [a b; c d] + (tx, ty). Identity = {1,0,0,1,0,0}. */
typedef struct ca_affine {
    float a, b, c, d, tx, ty;
} ca_affine;

ca_layer *ca_layer_create(void);
ca_layer *ca_layer_retain(ca_layer *l);
void ca_layer_release(ca_layer *l);
size_t ca_live_layer_count(void);

/* Tree. add_sublayer refuses self-parenting and cycles. */
bool ca_layer_add_sublayer(ca_layer *parent, ca_layer *child);
bool ca_layer_remove_from_superlayer(ca_layer *child);
ca_layer *ca_layer_parent(const ca_layer *l);
int ca_layer_sublayer_count(const ca_layer *l);
ca_layer *ca_layer_sublayer(const ca_layer *l, int index); /* z-ordered */

/* Geometry and properties (all validated; out-of-range refused). */
bool ca_layer_set_position(ca_layer *l, float x, float y);
float ca_layer_position_x(const ca_layer *l);
float ca_layer_position_y(const ca_layer *l);
bool ca_layer_set_bounds(ca_layer *l, int w, int h);
int ca_layer_bounds_width(const ca_layer *l);
int ca_layer_bounds_height(const ca_layer *l);
bool ca_layer_set_anchor_point(ca_layer *l, float ax, float ay);
bool ca_layer_set_zposition(ca_layer *l, float z);
float ca_layer_zposition(const ca_layer *l);
bool ca_layer_set_opacity(ca_layer *l, float opacity); /* clamped 0..1 */
float ca_layer_opacity(const ca_layer *l);
bool ca_layer_set_hidden(ca_layer *l, bool hidden);
bool ca_layer_is_hidden(const ca_layer *l);
bool ca_layer_set_background_color(ca_layer *l, uint8_t r, uint8_t g,
                                   uint8_t b, uint8_t a);
bool ca_layer_set_contents_iosurface(ca_layer *l, iosurface *io); /* NULL clears */
bool ca_layer_set_transform(ca_layer *l, const ca_affine *m);

/* Compositing. Renders the tree (depth-first, siblings by zPosition, then
 * insertion order) into dst with src-over alpha. Layers whose bounds are
 * fully outside dst are clipped, not errors. */
bool ca_composite(ca_layer *root, gfx_surface *dst);

#ifdef __cplusplus
}
#endif
#endif /* GFX_CA_H */
