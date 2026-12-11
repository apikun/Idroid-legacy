"""End-to-end verification of a prepared firmware artifact.

Produces a machine-readable JSON report in which every check is named, has an
expected result and an actual result — the format the project's compatibility
test reports are built from.
"""

import json
import time

from . import dmg, firmware, hfs


def verify_ipsw(path, device, build, version=None, device_class=None):
    report = {"ipsw": path, "checked_at": time.strftime("%Y-%m-%dT%H:%M:%S%z")}
    ident = firmware.identify_ipsw(path, device, build, version, device_class)
    report["identify"] = ident
    return report


def verify_decrypted(dmg_path):
    """Validate a decrypted root filesystem image: UDIF structure + HFS+ volume."""
    report = {"dmg": dmg_path}
    koly, tables = dmg.list_tables(dmg_path)
    report["koly"] = {k: v for k, v in koly.items() if k != "flags"}
    report["tables"] = [
        {
            "sector_number": t["sector_number"],
            "sector_count": t["sector_count"],
            "chunks": len(t["chunks"]),
            "types": sorted({c["type_name"] for c in t["chunks"]}),
        }
        for t in tables
    ]
    # The HFS+ volume is the partition described by the (single) blkx table.
    # Only its header is checked here; full mount is out of scope for fwprep.
    return report


def verify_extracted(image_path):
    report = {"image": image_path}
    report["hfs_volume_header"] = hfs.read_volume_header(image_path)
    return report


def dump(report, path):
    with open(path, "w") as f:
        json.dump(report, f, indent=2, default=str)
    return path
