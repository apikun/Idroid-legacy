#!/bin/sh
# fetch-fixtures.sh — extract real iOS 7.1.2 binaries for the Mach-O tests.
#
# The fixtures are Apple firmware and are NEVER committed to this repository.
# Each test fixture is extracted locally from a decrypted rootfs image with
# fwprep (Milestone 1), so the tests always run against the real target.
#
# Usage:
#   ./fetch-fixtures.sh /path/to/rootfs-hfs.img [fixtures-dir]
#
# Prerequisite: fwprep decrypt + extract have produced rootfs-hfs.img.

set -e

IMG=${1:?usage: fetch-fixtures.sh <rootfs-hfs.img> [fixtures-dir]}
OUT=${2:-"$(cd "$(dirname "$0")" && pwd)/fixtures"}

cd "$(dirname "$0")/.."
mkdir -p "$OUT"

echo "extracting fixtures into $OUT (real 11D257 binaries; do not commit)"

python3 - "$IMG" "$OUT" <<'PY'
import os
import sys

sys.path.insert(0, os.path.join(os.getcwd(), "fwprep"))
from fwprep import hfsplus  # noqa: E402

img, out = sys.argv[1], sys.argv[2]
targets = {
    "/usr/lib/dyld": "dyld",
    "/System/Library/CoreServices/SpringBoard.app/SpringBoard": "SpringBoard",
    "/Applications/Preferences.app/Preferences": "Preferences",
}
with hfsplus.HFSVolume(img) as vol:
    for path, name in targets.items():
        data = vol.read_file(path)
        dst = os.path.join(out, name)
        with open(dst, "wb") as f:
            f.write(data)
        info = vol.decmpfs_info(vol.resolve(path)[0])
        print("wrote %s (%d bytes)%s" % (
            dst, len(data),
            "" if not info else " [decmpfs type %d]" % info["compression_type"]))
PY

ls -l "$OUT"
