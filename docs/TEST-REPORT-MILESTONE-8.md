# Milestone 8 — Touch Input Translation

Date: 2026-12-13 · Status labels: PASS / FAIL / NOT TESTED only.

## Definition note (stated interpretation)

The repository contains no official Milestone 8 text. Following the order of
`docs/COMPATIBILITY-MATRIX.md`, the row after the graphics rows
(Framebuffer, EAGL, IOSurface, CoreAnimation) is **Touch input
translation**, so Milestone 8 is implemented as that row: turning Android
touch events into the touch events iOS 7 userspace expects. The next row,
SpringBoard to Home Screen, is not started.

## What was implemented

`gfx/touch.h` / `gfx/touch.cpp` are a small, allocation-free translator
with no Android dependency, so they build and run on the host, under
qemu-aarch64 and inside the Android APK from the same source.

| Piece | Behaviour |
| --- | --- |
| Input | One Android sample at a time: action (down / up / move / cancel), pointer id, surface pixel position, pressure, normalised size, tool type, time in nanoseconds. The audit app flattens each `MotionEvent` batch into these samples before calling in. |
| Output | One iOS-style touch event: phase (began, moved, stationary, ended, cancelled), touch id, position in iOS points, pressure, radius, tap count, in-bounds flag, timestamp in seconds. |
| Coordinate mapping | Uniform scale (the smaller of the two axis ratios) with the picture centred, so the iOS screen is never stretched. The default is a 320 × 568 pt screen (iPhone 5s). A touch outside the letterboxed screen is still delivered, with `in_bounds` false. |
| Movement threshold | A move is only reported once the touch has moved at least 0.5 pt from its last reported position; smaller moves are dropped. |
| Tap count | A new touch that begins within 0.35 s and 10 pt of the end of the previous unmoved touch continues the tap chain (count 2, 3, …); anything else restarts at 1. |
| Multi-touch | Up to 16 tracked contacts. Each pointer keeps its own id and threshold state. A down for a pointer already down is rejected, as is a 17th contact. |
| Cancellation | Android `ACTION_CANCEL` becomes one cancelled event per active contact and clears the tap chain, the same event UIKit delivers when the system takes a touch away (incoming call, gesture start). |
| Error handling | Unknown pointer, unknown action, non-finite coordinates and time running backwards each return a distinct error code and change no state. Pressure is clamped to 0…1. |

The 0.5 pt threshold, the 0.35 s tap interval and the 10 pt tap radius are
**policy constants chosen for this project**, not values recovered from iOS
7.1.2. The 320 × 568 pt screen is a default that the caller can override.

## Test results

| Suite | Result | What it covers |
| --- | --- | --- |
| `gfx/tests/touch_test.cpp` (host, g++) | **PASS** — 340 checks, 0 failures | Config validation; mapping and letterbox for wide and tall surfaces; began/moved/ended lifecycle; sub-threshold moves suppressed; 16 contacts and the capacity error; duplicate pointer; cancel; single, double and triple taps and chain breaks; off-screen contacts; pressure clamping; time base; time going backwards |
| `gfx/tests/gfx_test_a64.cpp` (qemu-aarch64, static) | **PASS** — 67 checks, 0 failures (21 of them for this milestone) | The translator running as real ARM64 machine code in the ikernel execution model |
| Audit APK on the Android emulator | **PASS** (emulator evidence) | Real Android `MotionEvent`s delivered to an `Activity`, flattened in Java, translated by the same C++ in the APK, checked in logcat |
| Physical ARM64 device with a real digitizer | **NOT TESTED** | No device was available |

Reproduce the first two with `make -C gfx test` and `make -C gfx run-aarch64`.

### Emulator run (2026-12-13)

| Item | Value |
| --- | --- |
| Emulator | Android emulator 37.3.10.0, headless, no window |
| System image | `system-images;android-29;default;x86` — Android 10, 32-bit x86 |
| CPU | Software emulation only (no KVM in the sandbox; started with the emulator's own `ANDROID_I_WANT_MY_TCG=yes` switch) |
| GPU | SwiftShader software GL (`-gpu swiftshader_indirect`) |
| Display | 768 × 1280 at 320 dpi; the app surface is 768 × 1136 |
| APK | `idroid-gfx-audit-debug.apk` version 0.7.1, built by `gfx/android/build-apk.sh`, `libgfx_audit.so` for arm64-v8a, x86_64 and x86 |

The emulator is **not a device**. Its GL is software, its CPU is emulated,
and its touch events are synthesised by `adb shell input`. These results
show that the code runs correctly on a real Android framework; they do not
replace a run on an ARM64 phone.

Input injected after the graphics audit finished:

```sh
adb shell input swipe 100 200 600 1000 500
adb shell input tap 384 568
```

Resulting logcat (`docs/reports/milestone8-emulator-logcat.txt`):

| Audit item | Result | Evidence |
| --- | --- | --- |
| `touch_down` | PASS | 2 began events (one per gesture), ids 1 and 2 |
| `touch_move` | PASS | 18 moved events during the swipe, none during the tap |
| `touch_up` | PASS | 2 ended events; every began has a matching ended |
| `touch_coordinates` | PASS | Every logged point matches the mapping recomputed from the raw Android coordinates |

The mapping check in detail (surface 768 × 1136 px → 320 × 568 pt, scale
0.416667, vertical offset 47.33 pt):

| Point | Android px | Expected (pt) | Logged (pt) |
| --- | --- | --- | --- |
| Swipe begins | 100, 200 | 41.667, 130.667 | 41.7, 130.7 |
| Swipe ends | 600, 1000 | 250.000, 464.000 | 250.0, 464.0 |
| Tap | 384, 568 | 160.000, 284.000 | 160.0, 284.0 |

`AUDIT-VERDICT ALL-PASS` and `TOUCH-VERDICT ALL-PASS` were both printed by
the final build. The machine-readable record, including the screenshot
colour samples, is `docs/reports/touch-milestone8-evidence.json`.

### What the emulator did not exercise

- **Tap counting.** `adb shell input` cannot send two taps within the
  0.35 s window, so every injected tap reports count 1. Double and triple
  taps are covered by the host suite only.
- **Multi-touch and cancel.** The injection tool sends one pointer and
  never cancels; both paths are covered by the host and qemu-aarch64
  suites only.
- **Real pressure and contact size.** Injected events carry pressure 1.0
  and size 1.0, so the reported radius is the 160 pt maximum. This is a
  property of the injection tool, not of a digitizer.

## Bugs found by running on the emulator

Running the APK on a real Android framework found problems that compile
checks could not. Each was fixed and the final build above was run after
the last fix.

1. **EGL config selection (bridge bug, `gfx/gfx_android.cpp`).**
   `eglChooseConfig` was called with a NULL match-count pointer. The
   emulator's EGL returned success but no config, so `gfx_android_init`
   failed and the audit stopped at its first item. With a real count
   variable the RGBA 8/8/8/8 config is selected on the first try. A
   fallback to a config without alpha was added for drivers that expose
   none; it was not needed on the emulator and is untested.
2. **Missing library dependencies (build script).** The empty stub
   libraries used in place of the NDK's did not define any symbol, so the
   linker recorded no dependency on `liblog`, `libEGL`, `libGLESv2` or
   `libandroid`, and Android refused to load the library. The stubs are
   now generated from the library's own undefined symbols, and the build
   fails if a symbol has C++ linkage.
3. **C++ linkage in the C shims (build script headers).** Four of the
   minimal bionic headers in `gfx/android/include-shim/` lacked
   `extern "C"` guards, so `calloc`, `free`, `open`, `read`, `close`,
   `strtol` and `abs` were referenced by mangled names. The guards were
   added. This affects only the script build; the Gradle/NDK build uses
   the real bionic headers.
4. **Packaging (build script).** `classes.dex` was stored under `dex/`
   instead of at the APK root, so Android installed an app with no code,
   and each rebuild generated a new signing key, which Android rejects as
   an update. Both are fixed.

The APK attached to the earlier `v0.7.0-device-audit` release was built
with Gradle and the NDK and is not affected by items 2 to 4; it does
contain bug 1. That APK itself was never run: on the emulator the same
call returns no config and the audit stops at its first item, and how a
phone's EGL treats a NULL count is unknown. The `v0.7.1-device-audit`
release carries the fixed build.

## What a device run must still exercise

1. Install the APK on an ARM64 phone, open `GfxAuditActivity` and confirm
   `AUDIT-VERDICT ALL-PASS` and, after a swipe and a tap,
   `TOUCH-VERDICT ALL-PASS` in logcat (commands in
   `gfx/android/README.md`).
2. Double-tap and triple-tap the screen quickly and check `tap=2` and
   `tap=3` in the `TOUCH phase=began` lines.
3. Put two fingers down and lift one, and check two ids with independent
   began/ended pairs.

## Verdict

Touch input translation is **implemented and PASS** on the host suite
(340 checks), under qemu-aarch64 (67 checks) and on the Android emulator.
It is **NOT TESTED on a physical device**.
