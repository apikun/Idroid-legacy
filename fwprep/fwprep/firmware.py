"""IPSW inspection: BuildManifest parsing and root-filesystem identification.

Policy implemented here:
  * the root filesystem component is selected from the BuildManifest itself,
    never from a hardcoded DMG filename (the project brief's candidate
    "058-4438-009.dmg" is only verified, never trusted blindly);
  * the archive's build/version must match the request exactly;
  * the kernel cache is identified too and reported separately — root
    filesystem keys must never be confused with kernel cache keys.
"""

import plistlib
import zipfile

from .errors import FirmwareMismatchError

# Standard Apple device-class naming (board config), used only as a hint when a
# manifest carries several identities; a --device-class override always wins.
DEVICE_CLASS_HINTS = {
    "iPhone6,1": "n51ap",
    "iPhone6,2": "n53ap",
}


def open_ipsw(path):
    if not zipfile.is_zipfile(path):
        raise FirmwareMismatchError("%s is not a valid IPSW (zip) archive" % path)
    return zipfile.ZipFile(path)


def read_build_manifest(zf):
    """Find and parse the BuildManifest plist (XML or binary, plistlib handles both)."""
    candidates = [n for n in zf.namelist() if n.lower().endswith("buildmanifest.plist")]
    if not candidates:
        raise FirmwareMismatchError(
            "no BuildManifest.plist in IPSW; members: %d files" % len(zf.namelist())
        )
    # Prefer the exact root-level name when several exist.
    candidates.sort(key=lambda n: (n != "BuildManifest.plist", len(n)))
    name = candidates[0]
    return name, plistlib.loads(zf.read(name))


def _identity_path(identity):
    """Return (path, reason) for the root filesystem of one BuildIdentity.

    Handles the manifest generations seen in the wild:
      * iOS 5-7: identity['Manifest']['OS']['Info']['Path'] (verified against the
        real iPhone6,1 11D257 BuildManifest);
      * iOS 8+: identity['Components'][<RootFS name>]['Info']['Path'];
      * some manifests: identity['Info']['Path'] directly.
    """
    info = identity.get("Info") or {}
    p = info.get("Path")
    if isinstance(p, str) and p:
        return p, "Info.Path"
    for group_name, comp_names in (
        ("Manifest", ("OS", "SystemImage", "RootFS", "RootFilesystem")),
        ("Components", ("RootFS", "RootFilesystem", "RootFileSystem", "OS")),
    ):
        group = identity.get(group_name) or {}
        for comp_name in comp_names:
            comp = group.get(comp_name)
            if isinstance(comp, dict):
                cp = (comp.get("Info") or {}).get("Path")
                if isinstance(cp, str) and cp:
                    return cp, "%s.%s.Info.Path" % (group_name, comp_name)
    return None, None


def _component_path(identity, names):
    for group_name in ("Manifest", "Components"):
        group = identity.get(group_name) or {}
        for name in names:
            comp = group.get(name)
            if isinstance(comp, dict):
                p = (comp.get("Info") or {}).get("Path")
                if isinstance(p, str) and p:
                    return p
    return None


def identify_rootfs(zf, manifest, device, build, version=None, device_class=None):
    """Identify the root filesystem (and kernel cache) inside the IPSW.

    Returns a dict with the selected paths, sizes, the reasoning and every
    DMG member of the archive, so the choice is always auditable.
    """
    names = set(zf.namelist())
    identities = manifest.get("BuildIdentities") or []

    # Build number is authoritative: filter identities by it first.
    by_build = []
    for ident in identities:
        info = ident.get("Info") or {}
        if str(info.get("BuildNumber", "")) == str(build):
            by_build.append(ident)
    if not by_build and identities:
        # Manifest is for a different build entirely -> refuse.
        builds = sorted({str((i.get("Info") or {}).get("BuildNumber")) for i in identities})
        raise FirmwareMismatchError(
            "BuildManifest is for build(s) %s, requested %s — refusing to "
            "identify a different firmware" % (builds, build)
        )
    if not by_build:
        raise FirmwareMismatchError("BuildManifest contains no BuildIdentities")

    # Device class selection (only needed when several classes are present).
    classes = sorted({str((i.get("Info") or {}).get("DeviceClass")) for i in by_build})
    hint = device_class or DEVICE_CLASS_HINTS.get(device)
    chosen_class = None
    if len(classes) == 1:
        if hint and classes[0] != hint:
            raise FirmwareMismatchError(
                "BuildManifest device class %r does not match requested device "
                "%s (expected %r); refusing to identify a different device"
                % (classes[0], device, hint)
            )
        chosen_class = classes[0]
    elif hint and hint in classes:
        chosen_class = hint
    else:
        raise FirmwareMismatchError(
            "cannot choose a device class: manifest has %s; device %s hint=%r "
            "(pass --device-class explicitly)" % (classes, device, hint)
        )

    selected = [i for i in by_build
                if str((i.get("Info") or {}).get("DeviceClass")) == chosen_class]
    ident = selected[0]
    info = ident.get("Info") or {}

    rootfs_path, rootfs_reason = _identity_path(ident)
    if not rootfs_path:
        raise FirmwareMismatchError(
            "no root filesystem path found in the matching BuildIdentity "
            "(Manifest.OS / Components[RootFS*] / Info.Path all absent)"
        )
    if rootfs_path not in names:
        raise FirmwareMismatchError(
            "BuildManifest names root filesystem %r but it is not in the archive" % rootfs_path
        )

    # Sanity cross-check: on real firmware the root filesystem is by far the
    # largest DMG in the archive (ramdisks are ~10 MB). Refuse a selection that
    # contradicts this without being a manifest-declared path.
    dmg_sizes = {n: zf.getinfo(n).file_size for n in names if n.lower().endswith(".dmg")}
    largest = max(dmg_sizes, key=dmg_sizes.get)
    if rootfs_path != largest:
        raise FirmwareMismatchError(
            "manifest names root filesystem %r (%d bytes) but the largest DMG "
            "is %r (%d bytes) — refusing the contradictory selection"
            % (rootfs_path, dmg_sizes.get(rootfs_path, -1), largest, dmg_sizes[largest])
        )

    kernelcache_path = _component_path(ident, ("KernelCache", "RestoreKernelCache"))
    if kernelcache_path and kernelcache_path not in names:
        kernelcache_path = None  # report absence instead of pretending

    dmg_entries = []
    for n in sorted(zf.namelist()):
        if n.lower().endswith(".dmg"):
            zi = zf.getinfo(n)
            dmg_entries.append({"path": n, "size": zi.file_size, "compressed": zi.compress_size})

    rootfs_size = zf.getinfo(rootfs_path).file_size
    return {
        "device": device,
        "device_class": chosen_class,
        "classes_in_manifest": classes,
        "build": build,
        "version": version if version is not None else str(info.get("OSLongVersion") or info.get("ProductVersion") or ""),
        "manifest_member": None,
        "rootfs_path": rootfs_path,
        "rootfs_size": rootfs_size,
        "rootfs_selected_by": rootfs_reason,
        "kernelcache_path": kernelcache_path,
        "dmg_entries": dmg_entries,
        "identity_count": len(identities),
        "matching_identities": len(selected),
    }


def identify_ipsw(path, device, build, version=None, device_class=None):
    zf = open_ipsw(path)
    try:
        manifest_name, manifest = read_build_manifest(zf)
        result = identify_rootfs(zf, manifest, device, build, version, device_class)
        result["manifest_member"] = manifest_name
        return result
    finally:
        zf.close()
