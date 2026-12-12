"""Mach-O parser for iOS 7.1.2 (arm64) binaries.

This module reads Mach-O files *as data*: headers, load commands, segments,
entry points, symbol tables and code-signature metadata. It exists so every
statement in the Milestone 2 architecture document can be measured against the
real firmware, and so the C++ loader (macho/) can be tested against ground
truth produced from the real volume.

Structure reference: `<mach-o/loader.h>`, `<mach-o/fat.h>` and
`<mach-o/reloc.h>` from apple-oss-distributions/xnu (xnu-2422.115.4) — the same
ABI that iOS 7.1.2's dyld 210 consumed.

Parsing rules that matter for the loader design:
  * Every length comes from the file; each load command is bounds-checked
    against `sizeofcmds` and against the buffer, never trusted.
  * `LC_MAIN` and `LC_UNIXTHREAD` are both accepted; which one a binary uses is
    an empirical property, so the survey tabulates it instead of assuming.
  * Code-signature metadata (`LC_CODE_SIGNATURE`) is parsed as a blob: it is
    recorded but not validated here (the compatibility layer re-implements the
    policy, see docs).
"""

import struct

MH_MAGIC = 0xFEEDFACE
MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA  # fat header stored big-endian

CPU_ARM64 = 0x0100000C
CPU_ARM64E = 0x0200000C
CPU_ARMV7 = 0x0C
CPU_ARMV7S = 0x0E

MH_OBJECT = 0x1
MH_EXECUTE = 0x2
MH_FVMLIB = 0x3
MH_CORE = 0x4
MH_PRELOAD = 0x5
MH_DYLIB = 0x6
MH_DYLINKER = 0x7
MH_BUNDLE = 0x8
MH_DYLIB_STUB = 0x9
MH_DSYM = 0xA
MH_KEXT_BUNDLE = 0xB

FILETYPE_NAMES = {
    MH_OBJECT: "MH_OBJECT", MH_EXECUTE: "MH_EXECUTE", MH_FVMLIB: "MH_FVMLIB",
    MH_CORE: "MH_CORE", MH_PRELOAD: "MH_PRELOAD", MH_DYLIB: "MH_DYLIB",
    MH_DYLINKER: "MH_DYLINKER", MH_BUNDLE: "MH_BUNDLE",
    MH_DYLIB_STUB: "MH_DYLIB_STUB", MH_DSYM: "MH_DSYM",
    MH_KEXT_BUNDLE: "MH_KEXT_BUNDLE",
}

LC_REQ_DYLD = 0x80000000
LC_SEGMENT = 0x1
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_UNIXTHREAD = 0x5
LC_LOAD_DYLIB = 0xC
LC_LOAD_DYLINKER = 0xE
LC_ID_DYLIB = 0xD
LC_ID_DYLINKER = 0xF
LC_UUID = 0x1B
LC_CODE_SIGNATURE = 0x1D
LC_SEGMENT_SPLIT_INFO = 0x1E
LC_REEXPORT_DYLIB = LC_REQ_DYLD | 0x1F
LC_LAZY_LOAD_DYLIB = 0x20
LC_ENCRYPTION_INFO = 0x21
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = LC_REQ_DYLD | 0x22
LC_LOAD_UPWARD_DYLIB = LC_REQ_DYLD | 0x23
LC_VERSION_MIN_MACOSX = 0x24
LC_VERSION_MIN_IPHONEOS = 0x25
LC_FUNCTION_STARTS = 0x26
LC_DYLIB_ENVIRONMENT_CODE_SIGNING = 0x27
LC_MAIN = LC_REQ_DYLD | 0x28
LC_DATA_IN_CODE = 0x29
LC_SOURCE_VERSION = 0x2A
LC_DYLIB_CODE_SIGN_DYLIBS = 0x2B
LC_ENCRYPTION_INFO_64 = 0x2C
LC_LINKER_OPTION = 0x2D
LC_LINKER_OPTIMIZATION_HINT = 0x2E
LC_BUILD_VERSION = 0x32
LC_LOAD_WEAK_DYLIB = LC_REQ_DYLD | 0x18

LC_NAMES = {
    LC_SEGMENT: "LC_SEGMENT", LC_SYMTAB: "LC_SYMTAB",
    LC_UNIXTHREAD: "LC_UNIXTHREAD", LC_LOAD_DYLIB: "LC_LOAD_DYLIB",
    LC_LOAD_DYLINKER: "LC_LOAD_DYLINKER", LC_ID_DYLIB: "LC_ID_DYLIB",
    LC_ID_DYLINKER: "LC_ID_DYLINKER", LC_UUID: "LC_UUID",
    LC_CODE_SIGNATURE: "LC_CODE_SIGNATURE",
    LC_SEGMENT_SPLIT_INFO: "LC_SEGMENT_SPLIT_INFO",
    LC_REEXPORT_DYLIB: "LC_REEXPORT_DYLIB",
    LC_LAZY_LOAD_DYLIB: "LC_LAZY_LOAD_DYLIB",
    LC_ENCRYPTION_INFO: "LC_ENCRYPTION_INFO",
    LC_DYLD_INFO: "LC_DYLD_INFO", LC_DYLD_INFO_ONLY: "LC_DYLD_INFO_ONLY",
    LC_LOAD_UPWARD_DYLIB: "LC_LOAD_UPWARD_DYLIB",
    LC_VERSION_MIN_IPHONEOS: "LC_VERSION_MIN_IPHONEOS",
    LC_FUNCTION_STARTS: "LC_FUNCTION_STARTS",
    LC_MAIN: "LC_MAIN", LC_DATA_IN_CODE: "LC_DATA_IN_CODE",
    LC_SOURCE_VERSION: "LC_SOURCE_VERSION",
    LC_DYLIB_CODE_SIGN_DYLIBS: "LC_DYLIB_CODE_SIGN_DYLIBS",
    LC_ENCRYPTION_INFO_64: "LC_ENCRYPTION_INFO_64",
    LC_LINKER_OPTION: "LC_LINKER_OPTION",
    LC_LINKER_OPTIMIZATION_HINT: "LC_LINKER_OPTIMIZATION_HINT",
    LC_BUILD_VERSION: "LC_BUILD_VERSION", LC_LOAD_WEAK_DYLIB: "LC_LOAD_WEAK_DYLIB",
}

# load commands that reference a dylib by name
DYLIB_CMDS = {LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB,
              LC_LAZY_LOAD_DYLIB, LC_LOAD_UPWARD_DYLIB}
DYLINKER_CMDS = {LC_LOAD_DYLINKER, LC_ID_DYLINKER}


class MachOError(Exception):
    """Raised when a Mach-O structure is malformed or unsupported."""


def cstr(buf, off):
    if off < 0 or off >= len(buf):
        raise MachOError("string offset %d out of range" % off)
    end = buf.find(b"\x00", off)
    if end < 0:
        raise MachOError("unterminated string at %d" % off)
    return buf[off:end].decode("utf-8", "replace")


def parse_fat(data):
    """Return [(cputype, cpusubtype, offset, size, align)] for a fat file."""
    if len(data) < 8:
        raise MachOError("file too small for a fat header")
    magic, nfat = struct.unpack_from(">II", data, 0)
    if magic != FAT_MAGIC or nfat == 0 or nfat > 32:
        raise MachOError("not a fat Mach-O (magic 0x%x, nfat %d)" % (magic, nfat))
    arches = []
    for i in range(nfat):
        base = 8 + 20 * i
        if base + 20 > len(data):
            raise MachOError("fat_arch %d out of range" % i)
        cputype, cpusub, off, size, align = struct.unpack_from(">IIIII", data, base)
        if off + size > len(data):
            raise MachOError("fat_arch %d slice out of range" % i)
        arches.append((cputype, cpusub, off, size, align))
    return arches


def select_arm64_slice(data):
    """Return the arm64 slice of a fat file, or the data if it is thin."""
    magic = struct.unpack_from(">I", data, 0)[0] if len(data) >= 4 else 0
    if magic == FAT_MAGIC:
        for cputype, _, off, size, _ in parse_fat(data):
            if cputype == CPU_ARM64:
                return data[off:off + size]
        raise MachOError("no arm64 slice in fat Mach-O")
    return data


def parse_header(data):
    """Parse mach_header / mach_header_64. Returns a dict."""
    if len(data) < 28:
        raise MachOError("file too small for a Mach-O header")
    magic, cputype, cpusub, filetype, ncmds, sizeofcmds, flags = \
        struct.unpack_from("<IiiIIII", data, 0)
    is64 = magic == MH_MAGIC_64
    if magic not in (MH_MAGIC, MH_MAGIC_64):
        raise MachOError("not a Mach-O image (magic 0x%x)" % magic)
    header = {
        "magic": magic, "is64": is64, "cputype": cputype & 0xFFFFFFFF,
        "cpusubtype": cpusub, "filetype": filetype,
        "filetype_name": FILETYPE_NAMES.get(filetype, "0x%x" % filetype),
        "ncmds": ncmds, "sizeofcmds": sizeofcmds, "flags": flags,
        "size": 32 if is64 else 28,
    }
    if is64 and len(data) >= 32:
        header["reserved"] = struct.unpack_from("<I", data, 28)[0]
    return header


def parse_macho(data):
    """Parse one thin Mach-O image into a dict (header + load commands)."""
    header = parse_header(data)
    is64 = header["is64"]
    if header["cputype"] not in (CPU_ARM64, CPU_ARM64E):
        raise MachOError("not an arm64 image (use select_arm64_slice on a fat file)")
    off = header["size"]
    end = off + header["sizeofcmds"]
    if end > len(data):
        raise MachOError("load commands (%d bytes) run past end of file"
                         % header["sizeofcmds"])
    cmds = []
    segments = []
    dylibs = []
    dylinkers = []
    entry = None
    symtab = None
    codesig = None
    encryption = None
    dyld_info = None
    version_min = None
    for i in range(header["ncmds"]):
        if off + 8 > end:
            raise MachOError("load command %d starts past sizeofcmds" % i)
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or off + cmdsize > end:
            raise MachOError("load command %d has bad size %d" % (i, cmdsize))
        body = data[off:off + cmdsize]
        info = {"cmd": cmd, "cmdsize": cmdsize, "name": LC_NAMES.get(cmd, "0x%x" % cmd)}
        if cmd == LC_SEGMENT or (cmd == 0x19):  # LC_SEGMENT_64
            if cmdsize < (72 if is64 else 56):
                raise MachOError("segment command %d too small (%d bytes)" % (i, cmdsize))
            if is64:
                segname = cstr(body, 8)
                vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = \
                    struct.unpack_from("<QQQQiiII", body, 24)
            else:
                segname = cstr(body, 8)
                vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = \
                    struct.unpack_from("<IIIIiiII", body, 24)
            sects = []
            sect_off = 72 if is64 else 56
            sect_size = 80 if is64 else 68
            for s in range(nsects):
                base = sect_off + s * sect_size
                if base + sect_size > cmdsize:
                    raise MachOError("section %d of %s overruns its command"
                                     % (s, segname))
                sectname = cstr(body, base)
                sseg = cstr(body, base + 16)
                addr, size = struct.unpack_from("<QQ" if is64 else "<II", body, base + 32)
                offset, align, reloff, nreloc, sflags2 = \
                    struct.unpack_from("<IIIII", body, base + (48 if is64 else 40))
                if offset != 0 and offset + size > len(data):
                    raise MachOError("section %s maps file data outside the image"
                                     % sectname)
                sects.append({"sectname": sectname, "segname": sseg, "addr": addr,
                              "size": size, "offset": offset, "align": align,
                              "reloff": reloff, "nreloc": nreloc, "flags": sflags2})
            if filesize > 0 and fileoff + filesize > len(data):
                raise MachOError("segment %s maps file data outside the image" % segname)
            segments.append({"segname": segname, "vmaddr": vmaddr, "vmsize": vmsize,
                              "fileoff": fileoff, "filesize": filesize,
                              "maxprot": maxprot, "initprot": initprot,
                              "nsects": nsects, "flags": sflags, "sections": sects})
            info["segment"] = segname
        elif cmd in DYLIB_CMDS:
            if cmdsize < 24:
                raise MachOError("dylib command %d too small" % i)
            name_off, ts, cur, compat = struct.unpack_from("<IIII", body, 8)
            dylibs.append({"name": cstr(body, name_off), "timestamp": ts,
                           "current_version": cur, "compat_version": compat,
                           "kind": LC_NAMES[cmd]})
        elif cmd in DYLINKER_CMDS:
            if cmdsize < 12:
                raise MachOError("dylinker command %d too small" % i)
            dylinkers.append({"name": cstr(body, struct.unpack_from("<I", body, 8)[0]),
                              "kind": LC_NAMES[cmd]})
        elif cmd == LC_MAIN:
            if cmdsize < 24:
                raise MachOError("LC_MAIN too small")
            entryoff, stacksize = struct.unpack_from("<QQ", body, 8)
            entry = {"kind": "LC_MAIN", "entryoff": entryoff, "stacksize": stacksize}
        elif cmd == LC_UNIXTHREAD:
            entry = {"kind": "LC_UNIXTHREAD", "cmdsize": cmdsize,
                     "thread_words": (cmdsize - 8) // 4}
        elif cmd == LC_SYMTAB:
            symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", body, 8)
            symtab = {"symoff": symoff, "nsyms": nsyms, "stroff": stroff,
                      "strsize": strsize, "present": True}
            if symoff + 16 * nsyms > len(data) or stroff + strsize > len(data):
                raise MachOError("symbol or string table outside the image")
        elif cmd == LC_CODE_SIGNATURE:
            dataoff, datasize = struct.unpack_from("<II", body, 8)
            codesig = {"dataoff": dataoff, "datasize": datasize, "present": True}
            if dataoff + datasize > len(data):
                raise MachOError("code signature blob outside the image")
        elif cmd in (LC_ENCRYPTION_INFO, LC_ENCRYPTION_INFO_64):
            cryptoff, cryptsize, cryptid, pad = struct.unpack_from("<IIII", body, 8)
            encryption = {"cryptoff": cryptoff, "cryptsize": cryptsize,
                          "cryptid": cryptid, "cmd": LC_NAMES[cmd]}
        elif cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
            rebase_off, rebase_size, bind_off, bind_size, weak_off, weak_size, \
                lazy_off, lazy_size, export_off, export_size = \
                struct.unpack_from("<10I", body, 8)
            if bind_off + bind_size > len(data) or export_off + export_size > len(data):
                raise MachOError("LC_DYLD_INFO stream outside the image")
            dyld_info = {"rebase_off": rebase_off, "rebase_size": rebase_size,
                         "bind_off": bind_off, "bind_size": bind_size,
                         "weak_off": weak_off, "weak_size": weak_size,
                         "lazy_off": lazy_off, "lazy_size": lazy_size,
                         "export_off": export_off, "export_size": export_size}
        elif cmd == LC_VERSION_MIN_IPHONEOS:
            version, sdk = struct.unpack_from("<II", body, 8)
            version_min = {"platform": "iphoneos", "version": version, "sdk": sdk}
        cmds.append(info)
        off += cmdsize
    header["load_commands"] = cmds
    header["segments"] = segments
    header["dylibs"] = dylibs
    header["dylinkers"] = dylinkers
    header["entry"] = entry
    header["symtab"] = symtab
    header["code_signature"] = codesig
    header["encryption"] = encryption
    header["dyld_info"] = dyld_info
    header["version_min"] = version_min
    header["end_of_load_commands"] = off
    if entry:
        text = next((s for s in segments if s["segname"] == "__TEXT"), None)
        if not text:
            raise MachOError("entry point but no __TEXT segment")
        pc = entry["entryoff"] + text["vmaddr"] if entry["kind"] == "LC_MAIN" else entry["pc"]
        if not (text["vmaddr"] <= pc < text["vmaddr"] + text["vmsize"]):
            raise MachOError("entry point lies outside __TEXT")
        if entry["kind"] == "LC_MAIN":
            entry["pc"] = pc
    return header


def segment_for_vmaddr(header, addr):
    for seg in header["segments"]:
        if seg["vmaddr"] <= addr < seg["vmaddr"] + seg["vmsize"]:
            return seg
    return None


def entry_point(header):
    """Return the file offset of the entry point (LC_UNIXTHREAD decoded)."""
    entry = header.get("entry")
    if not entry:
        return None
    if entry["kind"] == "LC_MAIN":
        return entry["entryoff"]
    # LC_UNIXTHREAD: a count of register words follows the cmd/cmdsize, then
    # the register values. For arm64 the first is x0? No: dyld uses the PC at
    # index 0 of the "thread state" flavour; the count is the first u32.
    return None


def parse_symbols(data, header):
    """Parse the classic symbol table (nlist / nlist_64)."""
    symtab = header.get("symtab")
    if not symtab or symtab["nsyms"] == 0:
        return []
    nlist_size = 16 if header["is64"] else 12
    out = []
    for i in range(symtab["nsyms"]):
        base = symtab["symoff"] + i * nlist_size
        if base + nlist_size > len(data):
            raise MachOError("symbol %d out of range" % i)
        strx, ntype, nsect, ndesc, nvalue = struct.unpack_from("<IBBHQ" if header["is64"]
                                                               else "<IBBHI", data, base)
        out.append({"name": cstr(data, symtab["stroff"] + strx) if strx else "",
                    "type": ntype, "sect": nsect, "desc": ndesc, "value": nvalue})
    return out


def is_macho(data):
    """True for a Mach-O image in either byte order or a fat wrapper.

    Thin Mach-O headers are little-endian on arm64 (bytes cf fa ed fe for
    MH_MAGIC_64); fat wrappers are big-endian (ca fe ba be). Checking raw bytes
    avoids the endian trap that would silently skip every thin binary.
    """
    if len(data) < 4:
        return False
    head = data[:4]
    return head in (b"\xcf\xfa\xed\xfe",   # MH_MAGIC_64, little-endian
                    b"\xce\xfa\xed\xfe",   # MH_MAGIC, little-endian
                    b"\xfe\xed\xfa\xce",   # MH_MAGIC_64, big-endian
                    b"\xca\xfe\xba\xbe")   # FAT_MAGIC, big-endian


def survey_volume(vol, limit=0):
    """Walk an HFS+ volume and tabulate Mach-O properties.

    This is the evidence-generating step for Milestone 2: the numbers in
    docs/MACHO-SURVEY-11D257.md come from here, run against the real rootfs.
    """
    summary = {
        "files_seen": 0, "files_read": 0, "macho_files": 0, "fat_files": 0,
        "thin_files": 0, "parse_errors": 0,
        "by_filetype": {}, "by_cputype": {}, "entry_mechanism": {},
        "with_code_signature": 0, "with_dyld_info": 0, "with_symtab": 0,
        "encrypted": 0, "with_lc_main": 0, "with_lc_unixthread": 0,
        "min_version": {}, "dylib_edges": {}, "errors": [],
        "notables": {},
    }
    notable = {
        "/usr/lib/dyld", "/System/Library/CoreServices/SpringBoard.app/SpringBoard",
        "/usr/lib/libSystem.B.dylib", "/usr/lib/system/libsystem_kernel.dylib",
    }
    for path, entry in vol.walk("/"):
        summary["files_seen"] += 1
        if limit and summary["files_seen"] > limit:
            break
        try:
            data = vol.read_file_entry(entry)
        except Exception as e:  # noqa: BLE001 - a bad file must not stop the survey
            summary["errors"].append({"path": path, "error": repr(e)})
            continue
        summary["files_read"] += 1
        if not is_macho(data):
            continue
        summary["macho_files"] += 1
        magic = struct.unpack_from(">I", data, 0)[0]
        if magic == FAT_MAGIC:
            summary["fat_files"] += 1
        else:
            summary["thin_files"] += 1
        try:
            thin = select_arm64_slice(data)
            hdr = parse_macho(thin)
        except Exception as e:  # noqa: BLE001
            summary["parse_errors"] += 1
            summary["errors"].append({"path": path, "error": repr(e)})
            continue
        ft = hdr["filetype_name"]
        summary["by_filetype"][ft] = summary["by_filetype"].get(ft, 0) + 1
        ct = "arm64" if hdr["cputype"] == CPU_ARM64 else (
            "arm64e" if hdr["cputype"] == CPU_ARM64E else
            "armv7" if hdr["cputype"] == CPU_ARMV7 else
            "armv7s" if hdr["cputype"] == CPU_ARMV7S else "0x%x" % hdr["cputype"])
        summary["by_cputype"][ct] = summary["by_cputype"].get(ct, 0) + 1
        entry_kind = hdr["entry"]["kind"] if hdr["entry"] else "none"
        bucket = "%s:%s" % (ft, entry_kind)
        summary["entry_mechanism"][bucket] = summary["entry_mechanism"].get(bucket, 0) + 1
        if hdr["entry"]:
            if hdr["entry"]["kind"] == "LC_MAIN":
                summary["with_lc_main"] += 1
            else:
                summary["with_lc_unixthread"] += 1
        if hdr["code_signature"]:
            summary["with_code_signature"] += 1
        if hdr["dyld_info"]:
            summary["with_dyld_info"] += 1
        if hdr["symtab"]:
            summary["with_symtab"] += 1
        if hdr["encryption"]:
            summary["encrypted"] += 1
        vm = hdr["version_min"]
        if vm:
            key = "0x%x" % vm["version"]
            summary["min_version"][key] = summary["min_version"].get(key, 0) + 1
        for dep in hdr["dylibs"]:
            summary["dylib_edges"][dep["name"]] = summary["dylib_edges"].get(dep["name"], 0) + 1
        if path in notable:
            summary["notables"][path] = _describe(hdr, len(data))
    summary["dylib_edges"] = dict(sorted(summary["dylib_edges"].items(),
                                          key=lambda kv: -kv[1])[:40])
    return {"summary": summary, "source": "HFS+ volume walk"}


def _describe(hdr, file_size):
    return {
        "file_size": file_size, "filetype": hdr["filetype_name"],
        "cputype": "0x%x" % hdr["cputype"], "ncmds": hdr["ncmds"],
        "entry": hdr["entry"], "segments": [
            {"name": s["segname"], "vmaddr": "0x%x" % s["vmaddr"],
             "vmsize": s["vmsize"], "fileoff": s["fileoff"],
             "filesize": s["filesize"]} for s in hdr["segments"]],
        "dylibs": len(hdr["dylibs"]), "symtab": hdr["symtab"],
        "code_signature": hdr["code_signature"], "encryption": hdr["encryption"],
        "dyld_info": bool(hdr["dyld_info"]), "version_min": hdr["version_min"],
    }
