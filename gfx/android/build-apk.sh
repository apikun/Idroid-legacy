#!/bin/bash
# Build the audit APK from the command line with only the SDK + NDK + a
# JDK: no Gradle, no Kotlin, no Maven downloads. Same result as the Gradle
# project next to it (which Android Studio users can keep using).
#
# Needs: ANDROID_HOME with platforms;android-34 and build-tools;34.0.0,
# a Java runtime (JAVA_HOME) with the Eclipse compiler jar at
# $ECJ_JAR (download: repo1.maven.org/maven2/org/eclipse/jdt/ecj/3.38.0/
# ecj-3.38.0.jar), `python3 -m ziglang` (pip install ziglang)
# and the public Android/Khronos headers from fetch-headers.sh in
# ANDROID_HDR. The native library is built with zig cc; EGL, GLESv2,
# android and log are recorded as dependencies through empty stub
# libraries, the same way the NDK's stub .so files work.
# Output: gfx/android/build/idroid-gfx-audit-debug.apk
set -euo pipefail
DIR=$(cd "$(dirname "$0")" && pwd)
: "${ANDROID_HOME:?set ANDROID_HOME}"
: "${JAVA_HOME:?set JAVA_HOME}"
BT=$ANDROID_HOME/build-tools/34.0.0
AJ=$ANDROID_HOME/platforms/android-34/android.jar
ANDROID_HDR=${ANDROID_HDR:-/home/z/my-project/work/android-headers}
ZIG="python3 -m ziglang"
OUT=$DIR/build
rm -rf "$OUT"
mkdir -p "$OUT/dex" "$OUT/stubs" "$OUT"/lib/{arm64-v8a,x86_64,x86}

READELF=${READELF:-readelf}

# Stub libraries stand in for the NDK's: empty .so files that only define
# the exported symbols, so the linker records libEGL, libGLESv2, libandroid
# and liblog as dependencies. They are generated from the undefined symbols
# of a first link, and anything left over must be plain C (libc); a C++
# mangled name means a header leaked C++ linkage.
stubs_for() { # $1 = library name, reads the undefined symbol list on stdin
    case "$1" in
        EGL) pat='^egl' ;;
        GLESv2) pat='^gl' ;;
        android) pat='^(ANativeWindow_|AHardwareBuffer_)' ;;
        log) pat='^__android_log_' ;;
    esac
    awk -v pat="$pat" '$0 ~ pat { printf "void %s(void) {}\n", $1 }'
}

echo "== native library (arm64-v8a, x86_64, x86)"
for abi in arm64-v8a x86_64 x86; do
    case "$abi" in
        arm64-v8a) arch=aarch64 ;;
        x86) arch=x86 ;;
        *) arch=x86_64 ;;
    esac
    mkdir -p "$OUT/stubs/$abi"
    # -nostdlib: no bundled libc for Android. Every libc, GL and JNI symbol
    # stays undefined here and is resolved by the device at load time.
    $ZIG c++ -std=c++17 -O2 -target $arch-linux-android -shared -fPIC -nostdlib \
        -fno-stack-protector -fno-builtin -Wall -Wextra \
        -I"$DIR/.." -I"$DIR/include-shim" -I"$ANDROID_HDR" \
        -Wl,-soname,libgfx_audit.so -o "$OUT/lib/$abi/libgfx_audit.so" \
        "$DIR/gfx_device_audit.cpp" "$DIR/../gfx_android.cpp" "$DIR/../touch.cpp"
    "$READELF" -W --dyn-syms "$OUT/lib/$abi/libgfx_audit.so" |
        awk '$7 == "UND" { print $8 }' | sed 's/@.*//' | sort -u > "$OUT/stubs/$abi/undef.txt"
    if grep -q '^_Z' "$OUT/stubs/$abi/undef.txt"; then
        echo "$abi: C++ linkage leaked into a C library symbol:" >&2
        grep '^_Z' "$OUT/stubs/$abi/undef.txt" >&2
        exit 1
    fi
    libs=()
    for lib in EGL GLESv2 android log; do
        stubs_for "$lib" < "$OUT/stubs/$abi/undef.txt" > "$OUT/stubs/$abi/stub_$lib.c"
        $ZIG cc -target $arch-linux-android -shared -nostdlib \
            -Wl,-soname,lib$lib.so "$OUT/stubs/$abi/stub_$lib.c" \
            -o "$OUT/stubs/$abi/lib$lib.so"
        libs+=(-L"$OUT/stubs/$abi" -l$lib)
    done
    $ZIG c++ -std=c++17 -O2 -target $arch-linux-android -shared -fPIC -nostdlib \
        -fno-stack-protector -fno-builtin -Wall -Wextra \
        -I"$DIR/.." -I"$DIR/include-shim" -I"$ANDROID_HDR" \
        -Wl,-soname,libgfx_audit.so -o "$OUT/lib/$abi/libgfx_audit.so" \
        "$DIR/gfx_device_audit.cpp" "$DIR/../gfx_android.cpp" "$DIR/../touch.cpp" \
        "${libs[@]}"
done

echo "== manifest"
"$BT/aapt2" link -o "$OUT/base.apk" -I "$AJ" --manifest "$DIR/app/src/main/AndroidManifest.xml" \
    --min-sdk-version 26 --target-sdk-version 34 --version-code 2 \
    --version-name 0.7.1

echo "== java"
rm -rf "$OUT/classes"
mkdir -p "$OUT/classes"
SRC=$(find "$DIR/app/src/main/java" -name '*.java')
ECJ_JAR=${ECJ_JAR:-/home/z/my-project/work/tools/ecj.jar}
"$JAVA_HOME/bin/java" -jar "$ECJ_JAR" -source 1.8 -target 1.8 -nowarn \
    -bootclasspath "$AJ" -d "$OUT/classes" $SRC
"$BT/d8" --lib "$AJ" --min-api 26 --output "$OUT/dex" \
    $(find "$OUT/classes" -name '*.class')

echo "== package + sign"
cp "$OUT/base.apk" "$OUT/unsigned.apk"
# classes.dex must sit at the APK root; native libraries under lib/<abi>/.
(cd "$OUT/dex" && zip -q "$OUT/unsigned.apk" classes.dex)
(cd "$OUT" && zip -q -r unsigned.apk lib)
"$BT/zipalign" -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"
# Kept outside build/ so rebuilding does not change the signing key
KEYSTORE=${KEYSTORE:-$DIR/debug.keystore}
if [ ! -f "$KEYSTORE" ]; then
    "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$KEYSTORE" \
        -storepass android -keypass android -alias androiddebugkey \
        -dname "CN=Android Debug,O=Android,C=US" -keyalg RSA -validity 10000 >/dev/null
fi
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT/idroid-gfx-audit-debug.apk" "$OUT/aligned.apk"
ls -la "$OUT/idroid-gfx-audit-debug.apk"
