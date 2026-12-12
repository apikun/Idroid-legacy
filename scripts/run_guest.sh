#!/bin/sh
# Run one guest program under ikernel with qemu-aarch64 and print the verdict.
# Usage: scripts/run_guest.sh <guest-program> [guest args...]
#   exit code = the guest's Darwin exit status; the JSONL syscall trace is
#   written next to the program as <name>.trace.jsonl
set -e
cd "$(dirname "$0")/.."
QEMU=${QEMU:-/home/z/my-project/work/qemu-src/qemu-11.1.4/build/qemu-aarch64}
GUEST=$1
shift 2>/dev/null || true
TRACE="ikernel/tests/guest/bin/$(basename "$GUEST").trace.jsonl"
set +e
"$QEMU" ./ikernel/ikernel --trace "$TRACE" "$GUEST" "$@"
RC=$?
set -e
echo "exit=$RC trace=$TRACE"
exit $RC
