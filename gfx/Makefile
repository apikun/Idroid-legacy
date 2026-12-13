# gfx — iDroid Legacy graphics compatibility layer.
#
# Host build (g++) runs the full audit test suite; the aarch64 build proves
# the same layer compiles static musl (zig cc) and runs natively ARM64 under
# qemu-aarch64 — same execution model as ikernel.
#
#   make -C gfx test        # host suite (g++)
#   make -C gfx aarch64     # static aarch64 build
#   make -C gfx run-aarch64 # run under qemu-aarch64 (QEMU= env override)

GXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -I. -I..
ZIG := python3 -m ziglang
QEMU ?= /home/z/my-project/work/qemu-aarch64

HOSTSRC := gfx_core.cpp gles2.cpp gles2_shader.cpp gles2_raster.cpp eagl.cpp \
           iosurface.cpp ca.cpp touch.cpp
A64SRC := $(HOSTSRC)

.PHONY: all test clean aarch64 run-aarch64 android-cc touch_test

all: test

gfx_test: tests/gfx_test.cpp $(HOSTSRC) gfx.h gles2.h gles2_int.h eagl.h
	$(GXX) $(CXXFLAGS) -o $@ tests/gfx_test.cpp $(HOSTSRC)

ca_test: tests/ca_test.cpp $(HOSTSRC) gfx.h gles2.h gles2_int.h eagl.h \
         iosurface.h ca.h
	$(GXX) $(CXXFLAGS) -o $@ tests/ca_test.cpp $(HOSTSRC)

touch_test: tests/touch_test.cpp touch.cpp touch.h
	$(GXX) $(CXXFLAGS) -o $@ tests/touch_test.cpp touch.cpp

test: gfx_test ca_test touch_test
	./gfx_test
	./ca_test
	./touch_test

# NOTE: gfx_android.cpp is excluded on purpose — it compiles only for
# Android builds (needs EGL/ANativeWindow headers from the NDK).

aarch64: tests/gfx_test_a64
tests/gfx_test_a64: tests/gfx_test_a64.cpp $(A64SRC) gfx.h gles2.h gles2_int.h eagl.h touch.h
	$(ZIG) c++ $(CXXFLAGS) -target aarch64-linux-musl -static -o $@ \
	    tests/gfx_test_a64.cpp $(A64SRC)

run-aarch64: aarch64
	$(QEMU) tests/gfx_test_a64

# Compile-check the Android bridge + on-device harness for aarch64 Android.
# Needs the public Android/Khronos headers (EGL, GLES2, ANativeWindow, jni)
# in ANDROID_HDR — fetch them per gfx/android/README.md. The minimal bionic
# shims in android/include-shim stand in for the NDK libc headers.
ANDROID_HDR ?= /home/z/my-project/work/android-headers
android-cc:
	$(ZIG) c++ -std=c++17 -Wall -Wextra -target aarch64-linux-android -c \
	    -Iandroid/include-shim -I$(ANDROID_HDR) gfx_android.cpp -o /tmp/gfx_android.o
	$(ZIG) c++ -std=c++17 -Wall -Wextra -target aarch64-linux-android -c \
	    -I. -Iandroid/include-shim -I$(ANDROID_HDR) android/gfx_device_audit.cpp \
	    -o /tmp/gfx_device_audit.o
	@echo "android compile-check PASS (gfx_android.o + gfx_device_audit.o)"

clean:
	rm -f gfx_test ca_test touch_test tests/gfx_test_a64
