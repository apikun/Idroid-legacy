"""fwprep command line interface.

Subcommands:
  lookup    resolve the exact firmware via ipsw.me (no download)
  download  download + checksum verification, resumable
  identify  parse the IPSW: BuildManifest, root filesystem DMG, kernel cache
  decrypt   decrypt the root filesystem DMG (validated; wrong keys fail loudly)
  extract   extract the HFS+ partition from the decrypted UDIF image
  verify    run structural verification and write a JSON report
  all       lookup -> download -> identify -> decrypt -> extract -> verify
  wiki-key  fetch candidate RootFilesystemKey/IV from theiphonewiki (untrusted)
  hfs-ls    list a directory inside the extracted HFS+ volume
  hfs-extract  copy one file out of the volume (decmpfs expanded)
  macho-survey  tabulate Mach-O properties of every binary in the volume
  syscalls   recover Darwin syscall/mach-trap numbers from the real firmware
  hfs-attrs  dump the extended attributes of one file
  hfs-verify validate every file of the volume (decmpfs expansion included)
"""

import argparse
import json
import os
import sys

from . import (
    BUILD_DEFAULT,
    DEVICE_DEFAULT,
    VERSION_DEFAULT,
    download as dl,
    decrypt,
    dmg,
    firmware,
    hfs,
    hfsplus,
    macho,
    verify,
    wikikey,
)
from .errors import FwprepError


def _add_common(p):
    p.add_argument("--device", default=DEVICE_DEFAULT, help="device identifier (default %(default)s)")
    p.add_argument("--version", default=VERSION_DEFAULT, help="iOS version (default %(default)s)")
    p.add_argument("--build", default=BUILD_DEFAULT, help="exact build id (default %(default)s)")
    p.add_argument("--cache-dir", default="./cache", help="download cache directory")


def _resolve_ipsw(args):
    if getattr(args, "ipsw", None):
        return args.ipsw
    meta = dl.lookup_build(args.device, args.version, args.build)
    path = dl.expected_path(args.cache_dir, meta)
    if not os.path.exists(path):
        raise FwprepError("no IPSW in cache (%s); run the download step first" % path)
    return path


def _write_report(args, report, suffix):
    if not getattr(args, "report", None):
        return None
    path = args.report if args.report.endswith(".json") else args.report + suffix + ".json"
    os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
    verify.dump(report, path)
    print("report: %s" % path)
    return path


def cmd_lookup(args):
    meta = dl.lookup_build(args.device, args.version, args.build)
    print(json.dumps(meta, indent=2))
    print("signed: %s (informational — signing state is irrelevant for local "
          "compatibility use)" % meta["signed"])
    return 0


def cmd_download(args):
    meta = dl.lookup_build(args.device, args.version, args.build)
    dest = dl.expected_path(args.cache_dir, meta)
    if os.path.exists(dest):
        print("cache hit: %s (verifying)" % dest)
        try:
            res = dl.verify_file(dest, _expected(meta))
            print("verified: %s (%d bytes)" % (res["dest"], res["size"]))
            return 0
        except Exception as e:  # noqa: BLE001 - fall through to a fresh download
            print("cache verification failed (%s); re-downloading" % e)
    expected = {k.lower(): v for k, v in _expected(meta).items()}
    res = dl.download(meta["url"], dest, expected=expected or None, resume=not args.no_resume)
    print("downloaded+verified: %s (%d bytes)" % (res["dest"], res["size"]))
    for algo, r in res["checksums"].items():
        print("  %s ok=%s" % (algo, r["ok"]))
    return 0


def _expected(meta):
    out = {}
    for algo in ("sha256", "sha1", "md5"):
        v = meta.get(algo)
        if v:
            out[algo] = v
    return out


def cmd_identify(args):
    path = _resolve_ipsw(args)
    result = firmware.identify_ipsw(path, args.device, args.build, args.version)
    print(json.dumps(result, indent=2))
    _write_report(args, {"ipsw": path, "identify": result}, "_identify")
    return 0


def _parse_key_args(args):
    kind, key = decrypt.parse_key(args.key)
    if kind == "vfdecrypt":
        return kind, key, None
    return kind, key, decrypt.parse_iv(args.iv)


def _decrypt_dispatch(path, key_tuple, out, quick, force, args):
    """Sniff the container type and run the matching decrypt/validation path."""
    kind, key, iv = key_tuple
    sniffed = decrypt.sniff_image(path)
    if sniffed == "encrcdsa" and kind == "cbc":
        raise SystemExit(
            "fwprep: error: the image is an encrcdsa container; it needs a "
            "36-byte (72 hex char) AES-128+HMAC key, not a raw AES-CBC key")
    if sniffed == "raw" and kind == "vfdecrypt":
        raise SystemExit(
            "fwprep: error: the image has no encrcdsa container; supply a raw "
            "AES-CBC key (32/48/64 hex) and --iv")
    if sniffed == "encrcdsa":
        if quick:
            checks = decrypt.quick_check_encrcdsa(path, key)
            print(json.dumps(checks, indent=2))
            return {"kind": "encrcdsa", "quick_check": checks}
        checks = decrypt.quick_check_encrcdsa(path, key)
        print("head/tail validation passed (%s)" % json.dumps(checks))
        report = decrypt.decrypt_file_encrcdsa(path, out, key)
        report["kind"] = "encrcdsa"
        report["quick_check"] = checks
        return report
    if quick:
        checks = decrypt.quick_check(path, key, iv)
        print(json.dumps(checks, indent=2))
        return {"kind": "raw-cbc", "quick_check": checks}
    checks = decrypt.quick_check(path, key, iv)
    print("head/tail validation passed: %s" % checks)
    report = decrypt.decrypt_file(path, out, key, iv, force=force)
    report["kind"] = "raw-cbc"
    report["quick_check"] = checks
    return report


def cmd_decrypt(args):
    path = _resolve_ipsw(args)
    ident = firmware.identify_ipsw(path, args.device, args.build, args.version)
    # Extract the encrypted root filesystem member to a temp file first
    # (the IPSW is a zip; decrypt its DMG member stream).
    import zipfile

    out = args.out or "rootfs-decrypted.dmg"
    tmp = out + ".part"
    with zipfile.ZipFile(path) as zf:
        with zf.open(ident["rootfs_path"]) as src, open(tmp, "wb") as dst:
            print("extracting %s (%d bytes) ..." % (ident["rootfs_path"], ident["rootfs_size"]))
            while True:
                buf = src.read(4 << 20)
                if not buf:
                    break
                dst.write(buf)

    key_tuple = _parse_key_args(args)
    try:
        report = _decrypt_dispatch(tmp, key_tuple, out, args.quick, args.force, args)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
    if args.quick:
        _write_report(args, {"ipsw": path, **report}, "_decrypt")
        return 0
    print("decrypted -> %s (%d bytes)" % (report["dst"], report["decrypted_bytes"]))
    _write_report(args, {"ipsw": path, "decrypt": report}, "_decrypt")
    return 0


def cmd_extract(args):
    src = args.dmg
    out = args.out or "rootfs-hfs.img"
    koly, tables = dmg.list_tables(src)
    print("UDIF: version=%s sector_count=%d tables=%d" % (koly["version"], koly["sector_count"], len(tables)))
    for t in tables:
        print("  blkx %-4s %-40s sectors=%d chunks=%d" % (
            t.get("id"), t.get("name", "")[:40], t["sector_count"], len(t["chunks"])))
    hfs_tables = [t for t in tables if "Apple_HFS" in (t.get("name") or "")]
    if hfs_tables:
        table = max(hfs_tables, key=lambda t: t["sector_count"])
        print("extracting the Apple_HFS partition: %r" % table.get("name"))
    else:
        table = max(tables, key=lambda t: t["sector_count"])
        print("no Apple_HFS-named table; extracting the largest: %r" % table.get("name"))
    print("largest blkx: sectors=%d chunks=%d types=%s" % (
        table["sector_count"], len(table["chunks"]),
        sorted({c["type_name"] for c in table["chunks"]})))
    stats = dmg.extract_partition(src, out, table)
    print("extracted %d chunks -> %s (%d bytes)" % (stats["chunks"], out, stats["out_bytes"]))
    header = hfs.read_volume_header(out)
    print("HFS+ volume header: %s" % json.dumps(header, indent=2))
    _write_report(args, {"dmg": src, "extract": stats, "volume_header": header}, "_extract")
    if not header.get("ok"):
        print("WARNING: extracted image does not carry a valid HFS+ volume header")
        return 2
    return 0


def _open_img(args):
    return hfsplus.HFSVolume(args.img)


def cmd_hfs_ls(args):
    vol = _open_img(args)
    entries = vol.listdir(args.path)
    for name in sorted(entries):
        e = entries[name]
        if e["type"] == "folder":
            print("d %8d  %s" % (e["valence"], name))
        else:
            print("f %8d  %s" % (e["data"].logical_size, name))
    return 0


def cmd_hfs_extract(args):
    vol = _open_img(args)
    data = vol.read_file(args.path)
    out = args.out or os.path.basename(args.path.rstrip("/")) or "extracted.bin"
    with open(out, "wb") as f:
        f.write(data)
    info = vol.decmpfs_info(vol.resolve(args.path)[0])
    print("wrote %s (%d bytes)%s" % (
        out, len(data),
        " decmpfs type %d, %d -> %d bytes" % (info["compression_type"],
                                              info["uncompressed_size"], len(data))
        if info else ""))
    return 0


def cmd_macho_survey(args):
    vol = _open_img(args)
    report = macho.survey_volume(vol, limit=args.limit)
    print(json.dumps(report["summary"], indent=2))
    _write_report(args, report, "_macho_survey")
    return 0


def cmd_syscalls(args):
    vol = _open_img(args)
    cache_rel = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64"
    import os
    import tempfile
    from fwprep import sharedcache, syscalls as sc
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tmp = tf.name
    try:
        with open(tmp, "wb") as f:
            f.write(vol.read_file(cache_rel))
        cache = sharedcache.SharedCache(tmp)
        image = cache.read_image(args.dylib)
        hdr = macho.parse_macho(image)
        address = cache.find_image(args.dylib)["address"]
        section = next(s for s in hdr["segments"] if s["segname"] == "__TEXT")
        text = next(s for s in section["sections"] if s["sectname"] == "__text")
        sites = sc.recover_syscall_numbers(image, text, address, lookback=args.lookback)
        report = sc.summarize(sites)
        report["dylib"] = args.dylib
        report["section"] = {"addr": "0x%x" % text["addr"], "size": text["size"]}
        report["dylib_bytes"] = len(image)
        report["mach_traps"] = [
            {"raw": "0x%x" % v, "trap": v - (1 << 64)} for v in
            sorted({x["value"] for x in sites
                    if x["value"] is not None and x["value"] >= (1 << 63)})]
        if args.master:
            report["master_check"] = _check_against_master(report, args.master)
        print("dylib %s: %d bytes, %d svc sites, %d resolved, %d unresolved" % (
            args.dylib, len(image), len(sites),
            sum(1 for x in sites if x["value"] is not None),
            sum(1 for x in sites if x["value"] is None)))
        print("BSD numbers: %d distinct (max %d)" % (
            len([v for v in report["values"] if v.get("bsd_n") is not None]),
            max((v["bsd_n"] for v in report["values"] if v.get("bsd_n") is not None),
                default=0)))
        print("mach traps: %s" % [t["trap"] for t in report["mach_traps"]][:12])
        _write_report(args, report, "_syscalls")
        return 0
    finally:
        os.unlink(tmp)


def _check_against_master(report, master_path):
    """Name the recovered numbers with xnu's syscalls.master, if available.

    The master is a *reference*, not an authority for iOS 7.1.2: it is the
    public xnu-2422.115.4 file, which has no arm64 entry, but its numbering has
    been stable across Darwin releases for the BSD calls, so a name match is
    strong corroboration and a mismatch is reported, never hidden.
    """
    import re
    names = {}
    try:
        with open(master_path) as f:
            for line in f:
                m = re.match(r"^(\d+)\s+AUE_\w+\s+\w+\s+\{\s+(.*)$", line)
                if not m:
                    continue
                n = int(m.group(1))
                call = re.search(r"(\w+)\(", m.group(2))
                names[n] = call.group(1) if call else m.group(2).split(";")[0].strip()
    except OSError as e:
        return {"error": "cannot read %s: %s" % (master_path, e)}
    present = []
    for v in report["values"]:
        n = v.get("bsd_n")
        if n is not None:
            v["name"] = names.get(n)
            present.append(n)
    missing = [n for n in sorted(set(names) - set(present))
               if names.get(n) != "nosys"]
    return {
        "master": master_path,
        "master_max": max(names) if names else None,
        "named": sum(1 for v in report["values"] if v.get("name")),
        "present": len(present),
        "missing": [{"n": n, "name": names[n]} for n in missing],
        "note": "xnu-2422.115.4 master has no arm64 table; names corroborate, "
                "they do not define, the firmware numbers",
    }


def cmd_hfs_attrs(args):
    vol = _open_img(args)
    entry, _ = vol.resolve(args.path)
    if not entry:
        print("no such file: %s" % args.path)
        return 1
    attrs = vol.attributes(entry["id"])
    print("file %s (id %d): %d attribute(s)" % (args.path, entry["id"], len(attrs)))
    for name in sorted(attrs):
        data = attrs[name]
        print("  %-24s %d bytes  %s" % (name, len(data), data[:32].hex()))
    return 0


def cmd_hfs_verify(args):
    vol = _open_img(args)
    from fwprep import sharedcache  # noqa: F401  (documented in the report)
    files = 0
    compressed = 0
    types = {}
    failures = []
    for path, entry in vol.walk("/"):
        files += 1
        info = vol.decmpfs_info(entry) if entry["type"] == "file" else None
        if info:
            compressed += 1
            types[str(info["compression_type"])] = types.get(str(info["compression_type"]), 0) + 1
        try:
            data = vol.read_file_entry(entry)
        except Exception as e:  # noqa: BLE001 - report, do not abort
            failures.append({"path": path, "error": repr(e)})
            continue
        if info and len(data) != info["uncompressed_size"]:
            failures.append({"path": path, "error": "size mismatch",
                             "got": len(data), "expected": info["uncompressed_size"]})
        if args.limit and files >= args.limit:
            break
    report = {"image": args.img, "files": files, "compressed": compressed,
              "compression_types": types, "failures": failures[:50],
              "failure_count": len(failures),
              "volume": {"signature": vol.signature, "block_size": vol.block_size,
                          "file_count": vol.file_count, "folder_count": vol.folder_count}}
    print("files %d, compressed %d, types %s, failures %d" % (
        files, compressed, types, len(failures)))
    _write_report(args, report, "_hfs_verify")
    return 0 if not failures else 1


def cmd_verify(args):
    path = _resolve_ipsw(args)
    report = verify.verify_ipsw(path, args.device, args.build, args.version)
    _write_report(args, report, "_verify")
    print(json.dumps(report.get("identify", {}), indent=2))
    return 0


def cmd_wiki_key(args):
    title, found = wikikey.fetch_key(args.device, args.build)
    print("page: %s" % title)
    if not found:
        print("no RootFilesystemKey/IV found (or theiphonewiki unreachable). "
              "Values printed here must be validated with `decrypt` before use.")
        return 1
    print(json.dumps(found, indent=2))
    print("NOTE: candidate values from theiphonewiki; validate with decrypt --quick "
          "against the real IPSW before trusting.")
    return 0


def cmd_all(args):
    print("== lookup ==")
    meta = dl.lookup_build(args.device, args.version, args.build)
    print("%s %s build %s\n  %s\n  size=%s sha256=%s" % (
        meta["identifier"], meta["version"], meta["build"], meta["url"],
        meta["filesize"], meta["sha256"]))
    dest = dl.expected_path(args.cache_dir, meta)
    if os.path.exists(dest):
        print("== cache hit, verifying ==")
        dl.verify_file(dest, _expected(meta))
    else:
        print("== download ==")
        dl.download(meta["url"], dest, expected=_expected(meta) or None)
    path = dest
    print("== identify ==")
    ident = firmware.identify_ipsw(path, args.device, args.build, args.version)
    print("rootfs: %s (%d bytes, selected by %s)" % (
        ident["rootfs_path"], ident["rootfs_size"], ident["rootfs_selected_by"]))
    print("kernelcache: %s" % ident["kernelcache_path"])

    if not args.key:
        print("== done (no --key supplied; decryption step skipped) ==")
        _write_report(args, {"ipsw": path, "identify": ident}, "_all")
        return 0

    print("== decrypt ==")
    key_tuple = _parse_key_args(args)
    import zipfile

    out = args.out or "rootfs-decrypted.dmg"
    tmp = out + ".part"
    with zipfile.ZipFile(path) as zf:
        with zf.open(ident["rootfs_path"]) as src, open(tmp, "wb") as dst:
            while True:
                buf = src.read(4 << 20)
                if not buf:
                    break
                dst.write(buf)
    report = _decrypt_dispatch(tmp, key_tuple, out, False, args.force, args)
    try:
        os.unlink(tmp)
    except OSError:
        pass
    print("decrypted -> %s (koly=%s hfs=%s)" % (
        out, report.get("koly_trailer"), report.get("hfs_signature_at_0x400")))

    print("== extract ==")
    img = args.hfs_out or "rootfs-hfs.img"
    koly, tables = dmg.list_tables(out)
    hfs_tables = [t for t in tables if "Apple_HFS" in (t.get("name") or "")]
    table = max(hfs_tables, key=lambda t: t["sector_count"]) if hfs_tables else max(tables, key=lambda t: t["sector_count"])
    stats = dmg.extract_partition(out, img, table)
    header = hfs.read_volume_header(img)
    print("extracted %d chunks -> %s; HFS+ header ok=%s block_size=%s total_blocks=%s" % (
        stats["chunks"], img, header.get("ok"), header.get("block_size"), header.get("total_blocks")))
    _write_report(args, {"ipsw": path, "identify": ident, "decrypt": report,
                         "quick_check": report.get("quick_check"), "extract": stats,
                         "volume_header": header}, "_all")
    return 0


def build_parser():
    p = argparse.ArgumentParser(prog="fwprep", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("lookup", help="resolve exact firmware metadata")
    _add_common(sp)
    sp.set_defaults(func=cmd_lookup)

    sp = sub.add_parser("download", help="download (resumable) + checksum verify")
    _add_common(sp)
    sp.add_argument("--no-resume", action="store_true")
    sp.set_defaults(func=cmd_download)

    sp = sub.add_parser("identify", help="identify root filesystem inside the IPSW")
    _add_common(sp)
    sp.add_argument("--ipsw")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_identify)

    sp = sub.add_parser("decrypt", help="decrypt the root filesystem DMG")
    _add_common(sp)
    sp.add_argument("--ipsw")
    sp.add_argument("--key", required=True, help="key, hex: 72 chars for encrcdsa rootfs (AES-128+HMAC) or 32/48/64 for raw AES-CBC")
    sp.add_argument("--iv", help="CBC IV, hex (32 chars); default zeros")
    sp.add_argument("--out", help="output decrypted DMG path")
    sp.add_argument("--quick", action="store_true",
                    help="validate key on head/tail only (no full decrypt)")
    sp.add_argument("--force", action="store_true",
                    help="keep output even when validation fails")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_decrypt)

    sp = sub.add_parser("extract", help="extract HFS+ partition from decrypted DMG")
    sp.add_argument("--dmg", required=True)
    sp.add_argument("--out")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_extract)

    sp = sub.add_parser("verify", help="verify IPSW structure, emit JSON report")
    _add_common(sp)
    sp.add_argument("--ipsw")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_verify)

    sp = sub.add_parser("all", help="lookup -> download -> identify -> decrypt -> extract")
    _add_common(sp)
    sp.add_argument("--key", help="key, hex: 72 chars for encrcdsa rootfs (AES-128+HMAC) or 32/48/64 for raw AES-CBC")
    sp.add_argument("--iv", help="CBC IV, hex (32 chars); default zeros")
    sp.add_argument("--out")
    sp.add_argument("--hfs-out")
    sp.add_argument("--force", action="store_true")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_all)

    sp = sub.add_parser("hfs-ls", help="list a directory of the extracted volume")
    sp.add_argument("--img", required=True)
    sp.add_argument("--path", default="/")
    sp.set_defaults(func=cmd_hfs_ls)

    sp = sub.add_parser("hfs-extract", help="copy one file out of the volume")
    sp.add_argument("--img", required=True)
    sp.add_argument("--path", required=True)
    sp.add_argument("--out")
    sp.set_defaults(func=cmd_hfs_extract)

    sp = sub.add_parser("macho-survey", help="tabulate Mach-O properties")
    sp.add_argument("--img", required=True)
    sp.add_argument("--limit", type=int, default=0)
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_macho_survey)

    sp = sub.add_parser("syscalls", help="recover Darwin syscall numbers from the firmware")
    sp.add_argument("--img", required=True)
    sp.add_argument("--dylib", default="/usr/lib/system/libsystem_kernel.dylib")
    sp.add_argument("--lookback", type=int, default=16)
    sp.add_argument("--master", help="xnu bsd/kern/syscalls.master for name cross-check")
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_syscalls)

    sp = sub.add_parser("hfs-verify", help="validate every file (decmpfs included)")
    sp.add_argument("--img", required=True)
    sp.add_argument("--limit", type=int, default=0)
    sp.add_argument("--report")
    sp.set_defaults(func=cmd_hfs_verify)

    sp = sub.add_parser("hfs-attrs", help="dump a file's extended attributes")
    sp.add_argument("--img", required=True)
    sp.add_argument("--path", required=True)
    sp.set_defaults(func=cmd_hfs_attrs)

    sp = sub.add_parser("wiki-key", help="fetch candidate key/IV from theiphonewiki")
    _add_common(sp)
    sp.set_defaults(func=cmd_wiki_key)

    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        return args.func(args)
    except FwprepError as e:
        print("fwprep: error: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
