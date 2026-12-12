# Milestone 7 — IOSurface + CoreAnimation Compositing

Date: 2026-12-12 · Status honest labels used throughout.

## Definition note (stated interpretation)

The repository contains no official Milestone 7 text (no ROADMAP.md, no
GitHub milestones, no wiki). Per the repository's own
[COMPATIBILITY-MATRIX.md](COMPATIBILITY-MATRIX.md) the two rows immediately
following the graphics rows are **IOSurface** and **CoreAnimation
compositing**; Milestone 7 is therefore implemented as those two systems, in
the same `gfx/` module and with the same test discipline as the framebuffer
and EAGL work. This interpretation is stated here rather than invented
silently.

## What was implemented

### IOSurface subset (`gfx/iosurface.h`, `gfx/iosurface.cpp`)

| API | Notes |
| --- | --- |
| `iosurface_create(props)` | kIOSurfaceWidth/Height/BytesPerElement/PixelFormat/AllocSize equivalents; RGBA8888 and BGRA8888 32bpp formats; invalid or contradictory properties refused (missing dims, bpe/format mismatch, unknown keys) |
| `iosurface_get_id` / `iosurface_lookup` | process-unique monotonic IDs; lookup retains |
| `iosurface_lock` / `iosurface_unlock` | lock returns the pixel base address, refuses double lock; unlock without lock fails |
| typed properties | uint32/uint64/bool/string with type-checked get/set |
| `iosurface_attach_surface` | wraps an existing `gfx_surface` (shared storage, retained); format/bpe compatibility enforced |
| lifetime | refcounted, registry erase on destroy, allocation-balance verified |

Subset limits (documented, not silent): one plane, no tiling, no
cross-process transfer (registry is process-local), 32bpp formats only.

### CoreAnimation compositing subset (`gfx/ca.h`, `gfx/ca.cpp`)

| Area | Behavior |
| --- | --- |
| layer tree | `ca_layer` with parent/sublayers; add/remove with cycle detection (re-parenting an ancestor refused); z-ordered sibling listing (zPosition, stable insertion order) |
| geometry | position, bounds, anchorPoint, zPosition, opacity (clamped 0..1), hidden; 2D affine transform |
| transform semantics | CA anchor semantics: the transform is applied **about the anchor point** and the anchor lands on `position` (verified by a 90° rotation test) |
| contents | IOSurface-backed contents (nearest-neighbor sampling over bounds) or flat background color |
| compositing | depth-first traversal, siblings by z-order, src-over alpha blending with per-layer opacity, clipped to the destination |
| rendering | `ca_composite(root, dst)` renders into any `gfx_surface`; the framebuffer/EAGL present path displays it |

Subset limits (documented): no render server/transactions, no implicit
animations, no 3D transforms, no masking, one contents plane, nearest
sampling.

## Test results

| Suite | Command | Result |
| --- | --- | --- |
| Host (x86_64 g++) — M7 suite | `make -C gfx test` (second binary) | **100 checks, 0 failures** |
| Host — M5/M6 audit suite (regression) | `make -C gfx test` (first binary) | **942 checks, 0 failures** |
| aarch64 static musl under qemu-aarch64 11.1.4 | `make -C gfx run-aarch64` | **46 checks, 0 failures** (now includes an IOSurface + compositing subset) |

Covered by the M7 suite: IOSurface creation/property validation (3 invalid
forms refused), ID/lookup/registry accounting, lock/unlock semantics,
typed properties, attach compatibility, layer-tree cycle refusal (both
directions), z-ordered listing, geometry/opacity/hidden/transform validation,
compositing of background + overlapping layers with 50 % opacity blend
((0,128,128) verified), z-order flip, hidden skip, IOSurface contents
sampling (BGRA8888), anchor-correct 90° rotation, out-of-bounds clipping,
full-pipeline test (GLES triangle → EAGL present → IOSurface wrap → CA
composite → pixel match against the presented frame), and allocation/layer
balance after each section.

## Status labels

- IOSurface: **IMPLEMENTED / TESTED** (host + qemu-aarch64)
- CoreAnimation compositing: **IMPLEMENTED / TESTED** (host + qemu-aarch64)
- Not in scope / not started: implicit animations, render-server
  transaction model, 3D transforms, off-screen CAContext rendering
- Android on-device rendering of the composited tree: **NOT TESTED**
  (no ARM64 Android device in the environment; bridge is `gfx/gfx_android.cpp`)

## Reproduction

```sh
make -C gfx test          # 942 + 100 checks, 0 failures
make -C gfx run-aarch64   # 46 checks, 0 failures
```
