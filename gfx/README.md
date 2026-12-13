# gfx — iDroid Legacy graphics compatibility layer

Framebuffer, GLES 2.0 subset and EAGL/CAEAGLLayer compatibility for the
iOS 7.1.2 (11D257) userland. Everything here is portable C++17 with a C
API so it can later be linked into `ikernel` and called by guest code.

## Layout

| File | Contents |
| --- | --- |
| `gfx.h` / `gfx_core.cpp` | Surfaces (refcounted, 64-byte-aligned stride) and the double-buffered framebuffer: RGBA8888 / BGRA8888 / RGB565, bounds-checked pixel writes, blit with clipping, red/green/blue/white test pattern, rotation 0/90/180/270, viewport, swap-by-flip, resize with generation counter |
| `gles2.h` / `gles2.cpp` | GLES 2.0 subset entry points with real GL semantics: object model, sticky `glGetError`, buffers, vertex arrays, RGBA8 textures (NEAREST/LINEAR), renderbuffers/framebuffers, `glReadPixels` (bottom-up window coords), draw dispatch |
| `gles2_shader.cpp` | GLSL ES 1.00 **subset**: lexer/parser/interpreter. Unsupported constructs fail compilation with an info log — never silently |
| `gles2_raster.cpp` | Software rasterizer: clip-volume culling, edge-function fill, perspective-correct varying interpolation, depth test (LESS), (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) blending, `discard` |
| `eagl.h` / `eagl.cpp` | EAGL context API (ES1 refused, ES2, ES3 runs the ES2-semantics subset), sharegroups (identity), CAEAGLLayer-style drawable (double-buffered), `renderbufferStorage:fromDrawable`, `presentRenderbuffer` (flip + re-attach), stale-storage refusal via the framebuffer generation counter |
| `gfx_android.cpp` | Android EGL/ANativeWindow bridge (builds only for Android) — **PASS on the Android emulator** (Android 10 x86 image, software CPU, SwiftShader GL); **NOT TESTED on a physical device** |
| `iosurface.h` / `iosurface.cpp` | IOSurface subset (Milestone 7): typed creation properties, IDs/lookup, lock/unlock, surface attach (32bpp, one plane) |
| `ca.h` / `ca.cpp` | CoreAnimation subset (Milestone 7): layer tree with z-order, anchor-correct 2D transforms, opacity blend, IOSurface contents, software compositor |
| `touch.h` / `touch.cpp` | Touch input translation (Milestone 8): Android touch samples → iOS-style touch events (began/moved/ended/cancelled, up to 16 contacts, tap count, letterboxed coordinate mapping) |
| `tests/gfx_test.cpp` | Host audit suite: 942 checks over every audit item |
| `tests/touch_test.cpp` | Milestone 8 host suite: 340 checks (mapping, lifecycle, multi-touch, cancel, tap counts, error paths) |
| `tests/ca_test.cpp` | Milestone 7 host suite: 100 checks (IOSurface + compositing + full GLES→EAGL→CA pipeline) |
| `tests/gfx_test_a64.cpp` | 67-check subset compiled static aarch64-musl, executed under qemu-aarch64 (the ikernel execution model) |

## Honest scope (what is NOT implemented)

- The GLES backend is a **software reference subset**, not a full GLES 2.0
  driver: no mipmaps (incomplete texture samples (0,0,0,1) per spec), no
  line/point-of-size primitives (lines are refused), no scissor, no stencil,
  blending supports only the classic SRC_ALPHA pair, textures are RGBA8/
  RGB/Luminance uploads, GLSL covers the documented subset only.
- **Android presentation is tested on the emulator only.** The audit APK
  (`gfx/android/`) passes all 14 graphics checks on the Android emulator
  (Android 10 x86 image, software CPU and SwiftShader GL). No physical
  ARM64 device was available, so a device run is still open.
- The EAGL sharegroup is identity metadata; cross-context GL object
  sharing is not implemented.

## Build and run

```sh
make -C gfx test        # host suites (g++): 942 + 100 + 340 checks
make -C gfx run-aarch64 # static aarch64-musl build, run under qemu-aarch64
```
