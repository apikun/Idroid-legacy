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
                         "quick_check": checks, "extract": stats,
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
