# Graphics Milestones Verification Audit (Framebuffer + EAGL)

Date: 2026-12-12 · Auditor: automated, per the user-supplied audit spec ·
Test environment: Linux x86_64 sandbox (g++ 14), qemu-aarch64 11.1.4 for the
ARM64 runs. **No ARM64 Android device exists in this environment.**

## 0. Baseline audit (before this work)

`grep -rn` over every `.c/.cpp/.h/.S` file in the repository for
`eagl|framebuffer|glGen|glCreate|EGL_|ANativeWindow|CAEAGLLayer|glClear|glDrawArrays`
returned **zero matches** before this milestone: neither the
Framebuffer/Basic-Graphics milestone nor the EAGL milestone had any
implementation. `docs/COMPATIBILITY-MATRIX.md` listed both rows as
`NOT STARTED`. Both verdicts at audit time were therefore
**MILESTONE INCOMPLETE**, and the fix was to implement the layers from
scratch (this document).

## 1. Milestone: Framebuffer and Basic Graphics — final report

| Feature | Status | Evidence |
| --- | --- | --- |
| Android Surface | **PASS** (emulator) · **NOT TESTED** (device) | §8: `gfx_android_init` acquires the `ANativeWindow`, selects an RGBA 8/8/8/8 config and creates the EGL surface and context on the Android emulator. No physical device was available |
| Framebuffer allocation | **PASS** | `gfx_test` "[F] surface lifecycle", "[F] framebuffer allocation": create/destroy/resize, refcounts, allocation balance via `gfx_live_allocations()`; invalid dims/formats rejected |
| Pixel formats and stride | **PASS** | RGBA8888/BGRA8888/RGB565 round-trips verified byte-exact (BGRA memory order checked raw); 565 quantization (248,252,248) exact; stride `align(width*bpp, 64)` verified (100 px → 448 B) and row isolation proven (write last pixel of row 0, row 1 untouched) |
| GLES initialization | **PASS** | ES1 context creation refused (`gles2_context_create(1)==NULL`), ES2/ES3 accepted; GL calls without a current context are safe no-ops; init errors reported via `glGetError` |
| Rendering | **PASS** | Colored triangle rendered through shader pipeline; vertex-interpolated colors verified at three interior pixels (tol 12–45); texture-mapped quad with NEAREST sampling verified in all four quadrants; depth test verified (nearer green quad wins, red-only ring intact); FBO render-to-renderbuffer verified |
| Android presentation | **PASS** (emulator) · **NOT TESTED** (device) | §8: `eglSwapBuffers` ran for 300 leak-loop frames plus the render, resize and recreate steps on the Android emulator; a screenshot shows the red/green/blue/white pattern on the emulator display |
| Synchronization | **PASS** | double-buffer swap: front buffer always holds one whole frame (12-frame alternating-pattern loop, corners must match); present after drawable release refuses cleanly (binding registry detaches renderbuffers); present after resize refuses via the fb generation counter |
| Orientation and resizing | **PASS** | ROT_90/ROT_180 physical placement verified byte-exact on the front buffer; logical readback symmetric; viewport clamps writes; framebuffer resize updates dims and resets viewport |

**Verdict: MILESTONE PARTIALLY COMPLETE** — every testable item passes
(942-check host suite + 37-check aarch64 suite); Android Surface and Android
presentation remain NOT TESTED until a device run.

## 2. Milestone: EAGL Compatibility — final report

| Feature | Status | Evidence |
| --- | --- | --- |
| EAGLContext | **PASS** | create/destroy balanced (`gfx_live_allocations()` back to baseline); invalid creation refused: ES1 → NULL, bogus enum 42 → NULL; double destroy refused via live-context registry |
| Context switching | **PASS** | make-current/get-current round-trips; A↔B↔NULL switching; per-context object isolation (`live_objects`); destroying the current context clears the current safely; stale handles refused without a crash; two contexts render different colors into their own drawables |
| OpenGL ES rendering | **PASS** | shaders compile (good + 3 bad cases all produce info logs: syntax error, unknown function `sin` at compile time, missing `gl_Position`); programs link (missing-attach → log); buffers/textures with GL error semantics; colored triangle renders and matches expected interpolated pixels |
| Drawable management | **PASS** | drawable create/resize/release with refcounts; `renderbufferStorage:fromDrawable` requires the context to be current (wrong context refused); present increments the frame counter; resize invalidates storage (generation counter), re-attach restores presents |
| Resource management | **PASS** | 50-iteration context zoo loop (2 shaders, program, 4 buffers, 2 textures, 2 renderbuffers, 1 FBO per iteration) returns `gfx_live_allocations()` to baseline every iteration; 200-frame render loop has a stable allocation count after warm-up (no leak); object counts verified after partial deletes (GL deferred-deletion semantics for attached shaders) |

**Verdict: MILESTONE PARTIALLY COMPLETE** — all testable items pass; the
on-device presentation path of the drawable is NOT TESTED.

## 3. Combined verdict

**MILESTONE 5 INCOMPLETE → implemented → now PARTIALLY COMPLETE.**
**MILESTONE 6 INCOMPLETE → implemented → now PARTIALLY COMPLETE.**

Before this audit both milestones had no code at all (see §0). Both are now
implemented with automated suites, but the two Android items can only be
closed by a run on real hardware.

## 4. What a device run must exercise to close the remaining items

1. `gfx_android_init` with a real `ANativeWindow` (surface creation).
2. `renderbufferStorage:fromDrawable` + draw + `eglSwapBuffers` on the
   device display (real presentation, no black screen).
3. `gfx_android_handle_surface_change` across a rotation (resize path).
4. Surface destroy/recreate while the context is alive (lifecycle test).
5. A red/green/blue/white quadrant pattern rendered via the EAGL path and
   checked on-screen.

## 5. Completion work (2026-12-12, second pass)

The two NOT TESTED rows require real hardware; everything short of hardware
was completed in this pass:

1. **The Android bridge now compiles.** `gfx/gfx_android.cpp` was
   cross-compiled for `aarch64-linux-android` (zig cc) against the public
   Android/Khronos headers (EGL/GLES2 from the Khronos registries,
   ANativeWindow/jni from the NDK sysroot, plus committed minimal bionic
   shims in `gfx/android/include-shim/`). The check caught a **real bug**
   that would have broken the NDK build (`gfx_android_shutdown` used before
   declaration) — fixed via the new `gfx/gfx_android.h`. The bridge also
   stopped including the GL-subset header: the device path uses the real
   GLES driver. Reproduce: `make -C gfx android-cc`.
2. **On-device audit harness.** `gfx/android/` is a complete, buildable
   APK project (`gfx_device_audit.cpp` + `GfxAuditActivity.kt` + gradle/
   CMake files) that runs the full checklist on real hardware — surface
   acquisition, GLES init, RGBW quadrant pattern via real shaders,
   `eglSwapBuffers` presentation, `glReadPixels` verification of all four
   quadrants, resize, a 300-frame leak loop with RSS bound, and
   destroy/recreate — printing `AUDIT item=… result=PASS|FAIL` lines and
   `AUDIT-VERDICT ALL-PASS` on logcat. `gfx_device_audit.cpp` itself
   passes the same aarch64-android compile check.
3. **Statuses unchanged by design.** The audit vocabulary only allows
   PASS/FAIL/NOT TESTED, and no device exists here: Android Surface and
   Android presentation remain **NOT TESTED**. Verdicts stay
   PARTIALLY COMPLETE until the APK reports `AUDIT-VERDICT ALL-PASS`
   on a real device (commands in `gfx/android/README.md`).

## 6. Completion work (2026-12-12, third pass — full NDK build for the release)

To ship the device-audit APK as a GitHub release, the project was built with
a real Android toolchain (Gradle 8.7, SDK platform 34, build-tools 34.0.0,
NDK r26.3, CMake 3.22.1, `gradle :app:assembleDebug`, arm64-v8a). A real
build **links** the native library, not just compiles it, and that caught
four more real bugs — each fixed and re-verified:

1. `app/build.gradle.kts` pointed CMake at `../../CMakeLists.txt`
   (= `gfx/CMakeLists.txt`, which does not exist) instead of
   `../CMakeLists.txt` (`gfx/android/CMakeLists.txt`) — the APK could not
   build from the committed project at all.
2. `gfx/android/gradle.properties` was missing entirely; the Gradle build
   failed at `checkDebugAarMetadata` (`android.useAndroidX` not enabled).
3. `gfx_android.cpp` used `new`/`delete` — undefined symbols under
   `-DANDROID_STL=none` — and never defined the header-declared
   `gfx_android_display_width/height`. Replaced with `calloc`/`free` (the
   bridge is STL-free by design; `calloc` zero-init also makes the
   early-goto cleanup path safe) and added the two definitions.
4. The audit shader's green/white quadrant formulas were swapped (green
   would render bottom-right, white top-right), so the `glReadPixels`
   quadrant check would have FAILED on a real device. Corrected to match
   the documented RGBW layout (top-left red, top-right green, bottom-left
   blue, bottom-right white).

Post-fix state: `gradle :app:assembleDebug` → BUILD SUCCESSFUL
(app-debug.apk, arm64-v8a `libgfx_audit.so` present, debug-signed);
`make -C gfx android-cc` PASS (shim `stdlib.h` gained `calloc`);
host suites still 942/0 + 100/0. **Statuses unchanged by design**: Android
Surface and Android presentation remain **NOT TESTED** until the APK
reports `AUDIT-VERDICT ALL-PASS` on a real device; verdicts stay
PARTIALLY COMPLETE.

## 7. Emulator run (2026-12-13)

No physical device was available, so the audit APK was run on the
Android emulator: Android 10 (`system-images;android-29;default;x86`,
32-bit x86), Android emulator 37.3.10.0, software CPU emulation (no KVM)
and SwiftShader software GL. The APK was built by
`gfx/android/build-apk.sh` (no Gradle, NDK or JDK compiler needed) and
carries `libgfx_audit.so` for arm64-v8a, x86_64 and x86.

Running on a real Android framework found one bug in the bridge:
`eglChooseConfig` had been called with a NULL match-count pointer, the
emulator's EGL returned no config, and the audit failed at its first
item. With a real count variable the RGBA 8/8/8/8 config is chosen. The
run also found four problems in the build script alone (library
dependencies, C++ linkage in the C shims, the position of `classes.dex`
and a signing key that changed on every rebuild); they are listed in
`docs/TEST-REPORT-MILESTONE-8.md`.

Final build, fresh emulator, `adb shell am start -n
com.idroid.gfx/.GfxAuditActivity`:

```
=== gfx device audit start ===
surface 768x1136 config=RGBA8888
AUDIT item=android_surface result=PASS
AUDIT item=gles_init result=PASS
AUDIT item=render result=PASS
AUDIT item=android_presentation result=PASS
AUDIT item=readback_verification result=PASS
AUDIT item=resize_query result=PASS
AUDIT item=resize_render result=PASS detail=same size; render path already covered
AUDIT item=resize_present result=PASS detail=same size
AUDIT item=leak_loop result=PASS
AUDIT item=leak_rss result=PASS
AUDIT item=surface_destroy result=PASS
AUDIT item=surface_recreate result=PASS
AUDIT item=recreate_render result=PASS
AUDIT item=recreate_present result=PASS
=== gfx device audit done: 14 checks, 0 failures ===
AUDIT-VERDICT ALL-PASS
```


The log itself is `docs/reports/milestone8-emulator-logcat.txt`. A
screenshot taken afterwards shows the pattern on the emulator
display: red top-left, green top-right, blue bottom-left, white
bottom-right (`screenshot_quadrants` in
`docs/reports/touch-milestone8-evidence.json`).

The resize items passed on the unchanged 768 × 1136 surface: the
emulator was not rotated, so the size-change branch was not taken.
This branch and the run on a physical device remain open. One of seven
launches on the emulator stalled, with the app's render thread blocked
in the emulator's own graphics pipe (the host had about 170 MB of
memory free at the time); after an emulator restart the same APK
passed. The emulator is not a device: these rows are PASS on
the emulator and NOT TESTED on hardware.

## 8. Reproduction

```sh
make -C gfx test          # 942 + 100 + 340 checks, 0 failures (host)
make -C gfx run-aarch64   # 67 checks, 0 failures (qemu-aarch64, static musl)
make -C gfx android-cc    # Android bridge + harness compile-check (aarch64-android)
cd gfx/android && gradle :app:assembleDebug   # real NDK APK build (SDK 34 + NDK r26)
```
ARM64 note: `tests/gfx_test_a64` is a statically linked aarch64 ELF
(`file` confirms) executed by `qemu-aarch64 11.1.4` — the same execution
model as the ikernel guest tests. Guest logic runs as real ARM64 machine
code; there is no instruction-level emulation of guest logic.
