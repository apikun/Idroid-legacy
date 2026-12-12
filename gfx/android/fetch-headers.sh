#!/bin/sh
# fetch-headers.sh — download the public Android/Khronos headers needed by
# the gfx android compile-check (gfx/Makefile android-cc target). These are
# upstream public headers; they are not committed to the repository.
#
# Usage: sh gfx/android/fetch-headers.sh [dest-dir]   (default ../..../work)
set -e
DEST="${1:-/home/z/my-project/work/android-headers}"
mkdir -p "$DEST/EGL" "$DEST/KHR" "$DEST/GLES2" "$DEST/android" "$DEST/sys"
EGL=https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/main/api
OGL=https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/api
NDK=https://raw.githubusercontent.com/gubaojian/sysroot/master/usr/include
for f in egl.h eglplatform.h eglext.h; do
    curl -sf "$EGL/EGL/$f" -o "$DEST/EGL/$f" && echo "EGL/$f"
done
curl -sf "$EGL/KHR/khrplatform.h" -o "$DEST/KHR/khrplatform.h" && echo "KHR/khrplatform.h"
for f in gl2.h gl2platform.h gl2ext.h; do
    curl -sf "$OGL/GLES2/$f" -o "$DEST/GLES2/$f" && echo "GLES2/$f"
done
for f in native_window.h rect.h hardware_buffer.h log.h looper.h \
         choreographer.h native_window_jni.h; do
    curl -sf "$NDK/android/$f" -o "$DEST/android/$f" && echo "android/$f"
done
curl -sf "$NDK/jni.h" -o "$DEST/jni.h" && echo "jni.h"
echo "headers fetched into $DEST"
