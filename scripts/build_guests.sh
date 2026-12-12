#!/bin/sh
# Build the freestanding arm64 Darwin-ABI guest test programs.
# Entry point is the C function `start` (symbol _start in Mach-O).
set -e
cd "$(dirname "$0")/.."
mkdir -p ikernel/tests/guest/bin
for g in t_probe t_mach t_signal t_thread t_pthread; do
    python3 -m ziglang cc -target aarch64-macos -nostdlib -O1 -fno-stack-protector \
        -Wl,-e,_start -Wl,-undefined,dynamic_lookup \
        -o "ikernel/tests/guest/bin/$g" "ikernel/tests/guest/$g.c"
    echo "built ikernel/tests/guest/bin/$g"
done
