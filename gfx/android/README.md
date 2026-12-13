# gfx/android — audit APK (graphics + touch)

An Android app that runs the Milestone 5/6 graphics audit and the
Milestone 8 touch audit against the real Android display stack:
`SurfaceView` → `ANativeWindow` → EGL → the device's GLES driver →
`eglSwapBuffers`, with `glReadPixels` verification.

It prints to logcat under the tag `gfx-device-audit`:

```
AUDIT item=<name> result=PASS|FAIL detail=...
AUDIT-VERDICT ALL-PASS            (or AUDIT-VERDICT <N>-FAILURES)
TOUCH phase=began|moved|ended|cancelled id= x= y= radius= tap= in_bounds=
TOUCH-VERDICT ALL-PASS            (or TOUCH-VERDICT <N>-FAILURES)
```

## Status

| Environment | Graphics (14 checks) | Touch (4 items) |
| --- | --- | --- |
| Android emulator, Android 10 x86 image, software CPU, SwiftShader GL | **PASS** (`AUDIT-VERDICT ALL-PASS`) | **PASS** (`TOUCH-VERDICT ALL-PASS`) |
| Physical ARM64 device | **NOT TESTED** | **NOT TESTED** |

The emulator is not a device: its GL is software and its touch events are
synthesised by `adb shell input`. Details and the list of bugs the emulator
run found are in `docs/TEST-REPORT-MILESTONE-8.md`; the emulator log is in
`docs/reports/milestone8-emulator-logcat.txt`.

## Build

Without Gradle, the NDK or a JDK compiler (`build-apk.sh`): zig
(`pip install ziglang`), SDK platform 34 and build-tools 34.0.0, a Java
runtime, binutils `readelf`, the Eclipse compiler jar (`ecj.jar`) and the
public Android/Khronos headers.

```sh
export ANDROID_HOME=~/Android/Sdk JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64
export ECJ_JAR=/path/to/ecj.jar ANDROID_HDR=/path/to/android-headers
cd gfx/android && ./build-apk.sh
# output: build/idroid-gfx-audit-debug.apk (arm64-v8a, x86_64, x86)
```

The native library is linked against generated stub libraries in place of
the NDK's, so `libEGL`, `libGLESv2`, `libandroid` and `liblog` are recorded
as dependencies. The Gradle project next to it is the alternative for
Android Studio users (SDK 34, NDK r26+, CMake):

```sh
cd gfx/android && gradle :app:assembleDebug
```

## Run

```sh
adb install -r gfx/android/build/idroid-gfx-audit-debug.apk
adb logcat -c
adb shell am start -n com.idroid.gfx/.GfxAuditActivity
adb logcat -s gfx-device-audit
# the graphics audit takes about a minute (300-frame leak loop); then:
adb shell input swipe 100 200 600 1000 500   # began -> moved -> ended
adb shell input tap 384 568                  # a tap
```

The touch report is printed three seconds after the last touch. Swiping
and tapping by hand works the same way; a quick double tap should show
`tap=2` on its `began` line.

On a phone, check that `AUDIT-VERDICT ALL-PASS` and `TOUCH-VERDICT
ALL-PASS` are printed, then rotate the device while the app is open and
start it again: the `resize_render` and `resize_present` items should
then report a new size instead of `same size`.

## Layout

| File | Purpose |
| --- | --- |
| `gfx_device_audit.cpp` | the checklists (JNI + native audit; no STL/libc stream I/O) |
| `../gfx_android.cpp` | the EGL/ANativeWindow bridge the graphics audit drives |
| `../gfx_android.h` | bridge API |
| `../touch.cpp` | the touch translator the touch audit drives |
| `app/…/GfxAuditActivity.java` | `SurfaceView` plumbing, `MotionEvent` flattening, verdict display |
| `include-shim/` | minimal bionic headers for the script build only |
| `CMakeLists.txt` | native lib for the Gradle build (links EGL, GLESv2, android, log) |
| `app/build.gradle.kts` | Gradle module |
| `build-apk.sh` | command-line build without Gradle/NDK |
