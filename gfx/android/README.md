# gfx/android — on-device Milestone 5/6 verification APK

Runs the graphics audit checklist on a **real ARM64 Android device**:
ANativeWindow acquisition, EGL/GLES 2.0 init, an RGBW quadrant pattern
rendered through the real GLES driver, real `eglSwapBuffers` presentation,
`glReadPixels` verification of all four quadrants, surface resize handling,
a 300-frame leak loop with RSS bound, and destroy/recreate — printing one
`AUDIT item=… result=PASS|FAIL` line per item plus
`AUDIT-VERDICT ALL-PASS` / `AUDIT-VERDICT <N>-FAILURES` on logcat.

## Status

- `gfx_device_audit.cpp` and `../gfx_android.cpp` are **compile-checked**
  for `aarch64-linux-android` (zig cc + the public Android/Khronos headers;
  the bridge bug `gfx_android_shutdown` used-before-declared was found and
  fixed by this check). Neither has ever been **executed** — a device run
  is still required before any on-device PASS may be claimed.
- The full NDK build also now **succeeds and links** (`gradle
  :app:assembleDebug` with SDK 34 + NDK r26.3): it caught and fixed the
  CMake path (`../CMakeLists.txt`), missing `gradle.properties`
  (`android.useAndroidX`), `new`/`delete` under `-DANDROID_STL=none`,
  the missing `gfx_android_display_width/height` definitions, and swapped
  green/white quadrant formulas in the audit shader. The compiled APK is
  attached to the GitHub release; execution status is still NOT TESTED
  until your device run.

## Build (Android Studio or command line)

```sh
cd gfx/android
gradle :app:assembleDebug        # needs Android SDK 34 + NDK r26+ + cmake
# output: app/build/outputs/apk/debug/app-debug.apk
```

Or open `gfx/android/` in Android Studio and press Run with an ARM64
device/emulator attached.

## Run

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb logcat -c
adb shell am start -n com.idroid.gfx/.GfxAuditActivity
adb logcat -s gfx-device-audit
```

Expected logcat (on a healthy device):

```
=== gfx device audit start ===
AUDIT item=android_surface result=PASS
AUDIT item=gles_init result=PASS
AUDIT item=render result=PASS
AUDIT item=android_presentation result=PASS
AUDIT item=readback_verification result=PASS
AUDIT item=resize_query result=PASS
…
AUDIT-VERDICT ALL-PASS
```

The activity title also shows the verdict. When the device reports
`AUDIT-VERDICT ALL-PASS`, the two NOT TESTED rows of the Milestone 5/6
audit (Android Surface, Android presentation) can be flipped to PASS with
this logcat as the evidence.

## Layout

| File | Purpose |
| --- | --- |
| `gfx_device_audit.cpp` | the checklist (JNI + native audit; no STL/libc I/O by design) |
| `../gfx_android.cpp` | the EGL/ANativeWindow bridge it drives |
| `../gfx_android.h` | bridge API |
| `app/…/GfxAuditActivity.kt` | SurfaceView plumbing + verdict display |
| `CMakeLists.txt` | native lib (links EGL, GLESv2, android, log) |
| `app/build.gradle.kts` | gradle module (arm64-v8a only) |
