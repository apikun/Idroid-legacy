#!/usr/bin/env python3
"""Generate ikernel/src/abi_tables.h from primary sources.

The tables are derived, not hand-typed, so they can be re-derived when the
reference trees move:

  * Darwin errno names/values and the kern_return / mach_msg result codes come
    from the public xnu source tree (tag xnu-2422.115.4).
  * BSD syscall names come from the Milestone 2 measurement of the real
    libsystem_kernel in 11D257 (docs/reports/syscalls-11D257.json); numbers the
    firmware never references are left unnamed ("sys_<n>") rather than guessed.
  * Mach trap names/argument counts come from osfmk/mach/syscall_sw.h.
  * Linux errno values and the Linux<->Darwin signal map are the asm-generic
    constants; they are written out here because Linux is the other side of the
    translation, with a comment on every value that does not keep its number.

Usage: gen_abi_tables.py [--xnu DIR] [--report JSON] [--out FILE]
"""
import argparse
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Linux asm-generic errno values (include/uapi/asm-generic/errno-base.h, errno.h).
LINUX_ERRNO = {
    "EPERM": 1, "ENOENT": 2, "ESRCH": 3, "EINTR": 4, "EIO": 5, "ENXIO": 6,
    "E2BIG": 7, "ENOEXEC": 8, "EBADF": 9, "ECHILD": 10, "EAGAIN": 11,
    "ENOMEM": 12, "EACCES": 13, "EFAULT": 14, "ENOTBLK": 15, "EBUSY": 16,
    "EEXIST": 17, "EXDEV": 18, "ENODEV": 19, "ENOTDIR": 20, "EISDIR": 21,
    "EINVAL": 22, "ENFILE": 23, "EMFILE": 24, "ENOTTY": 25, "ETXTBSY": 26,
    "EFBIG": 27, "ENOSPC": 28, "ESPIPE": 29, "EROFS": 30, "EMLINK": 31,
    "EPIPE": 32, "EDOM": 33, "ERANGE": 34, "EDEADLK": 35, "ENAMETOOLONG": 36,
    "ENOLCK": 37, "ENOSYS": 38, "ENOTEMPTY": 39, "ELOOP": 40, "ENOMSG": 42,
    "EIDRM": 43, "ENOSTR": 60, "ENODATA": 61, "ETIME": 62, "ENOSR": 63,
    "ENOLINK": 67, "EPROTO": 71, "EBADMSG": 74, "EOVERFLOW": 75,
    "EILSEQ": 84, "ENOTSOCK": 88, "EDESTADDRREQ": 89, "EMSGSIZE": 90,
    "EPROTOTYPE": 91, "ENOPROTOOPT": 92, "EPROTONOSUPPORT": 93,
    "ESOCKTNOSUPPORT": 94, "ENOTSUP": 95, "EPFNOSUPPORT": 96,
    "EAFNOSUPPORT": 97, "EADDRINUSE": 98, "EADDRNOTAVAIL": 99,
    "ENETDOWN": 100, "ENETUNREACH": 101, "ENETRESET": 102,
    "ECONNABORTED": 103, "ECONNRESET": 104, "ENOBUFS": 105, "EISCONN": 106,
    "ENOTCONN": 107, "ESHUTDOWN": 108, "ETOOMANYREFS": 109, "ETIMEDOUT": 110,
    "ECONNREFUSED": 111, "EHOSTDOWN": 112, "EHOSTUNREACH": 113,
    "EALREADY": 114, "EINPROGRESS": 115, "ESTALE": 116, "EDQUOT": 122,
    "ECANCELED": 125,
}
# Linux errno with no Darwin equivalent of the same name -> what ikernel reports.
LINUX_ERRNO_FALLBACK = {
    "ENOSTR": "ENOTSUP", "ENODATA": "ENOATTR", "ETIME": "ETIMEDOUT",
    "ENOSR": "ENOTSUP", "ENOLINK": "EIO",
}

# Signal number translation. 1-9 are identical; everything after differs.
SIGNAL_L2D = {1: 1, 2: 2, 3: 3, 4: 4, 5: 5, 6: 6, 7: 7, 8: 8, 9: 9,
              10: 30, 11: 11, 12: 31, 13: 13, 14: 14, 15: 15, 16: 10,
              17: 20, 18: 19, 19: 17, 20: 18, 21: 21, 22: 22, 23: 16,
              24: 24, 25: 25, 26: 26, 27: 27, 28: 28, 29: 23, 30: 15, 31: 12}
SIGNAL_D2L = {}
for linux, darwin in SIGNAL_L2D.items():
    # Prefer the entry that keeps the signal's meaning when two collide
    # (Linux 16 STKFLT and 30 PWR are folded onto existing Darwin signals).
    if darwin not in SIGNAL_D2L or linux in (10, 12, 13, 17, 19, 23, 29, 31):
        SIGNAL_D2L[darwin] = linux


def parse_errno(path):
    out = {}
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = re.match(r"#define\s+(E[A-Z0-9]+)\s+(\d+)\s", line)
            if m:
                out.setdefault(m.group(1), int(m.group(2)))
    return out


def parse_defines(path, prefix):
    out = {}
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = re.match(r"#define\s+(%s[A-Z0-9_]+)(?![A-Z0-9_])\s+\(?(0x[0-9A-Fa-f]+|\d+)(?![A-Za-z0-9_])"
                         % prefix, line)
            if m:
                out.setdefault(m.group(1), int(m.group(2), 0))
    return out


def parse_traps(path):
    traps = {}
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = re.match(r"\s*kernel_trap\(\s*([A-Za-z_0-9]+)\s*,\s*(-?\d+)\s*,\s*(\d+)\s*\)", line)
            if m:
                traps[int(m.group(2))] = (m.group(1), int(m.group(3)))
    return traps


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xnu", default=os.path.join(os.path.dirname(ROOT), "apple-src", "xnu"))
    ap.add_argument("--report", default=os.path.join(ROOT, "docs/reports/syscalls-11D257.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "ikernel/src/abi_tables.h"))
    args = ap.parse_args()

    errno_d = parse_errno(os.path.join(args.xnu, "bsd/sys/errno.h"))
    kern = parse_defines(os.path.join(args.xnu, "osfmk/mach/kern_return.h"), "KERN_")
    mmsg = parse_defines(os.path.join(args.xnu, "osfmk/mach/message.h"), "MACH_(?:SEND|RCV)_")
    mopt = parse_defines(os.path.join(args.xnu, "osfmk/mach/message.h"), "MACH_MSG_")
    traps = parse_traps(os.path.join(args.xnu, "osfmk/mach/syscall_sw.h"))
    with open(args.report, encoding="utf-8") as fh:
        report = json.load(fh)
    bsd = {int(v["bsd_n"]): v.get("name") for v in report["values"] if v.get("bsd_n") is not None}
    measured_traps = sorted(t["trap"] for t in report["mach_traps"])

    missing = [t for t in measured_traps if t not in traps]
    if missing:
        sys.exit("measured traps missing from syscall_sw.h: %r" % missing)

    l2d = [0] * 133
    names = [""] * 133
    for name, dval in errno_d.items():
        if name in ("ELAST",) or dval >= 100 and name not in ("EWOULDBLOCK", "EOPNOTSUPP", "ENOPOLICY"):
            continue
        if name == "EWOULDBLOCK":
            continue
        names[dval] = name
        lval = LINUX_ERRNO.get(name)
        if lval is None:
            continue
        l2d[lval] = dval
    for lname, dname in LINUX_ERRNO_FALLBACK.items():
        l2d[LINUX_ERRNO[lname]] = errno_d[dname]

    out = []
    w = out.append
    w("// GENERATED FILE - do not edit. Regenerate with scripts/gen_abi_tables.py.")
    w("// Sources: xnu-2422.115.4 (bsd/sys/errno.h, osfmk/mach/kern_return.h,")
    w("// osfmk/mach/message.h, osfmk/mach/syscall_sw.h) and the Milestone 2")
    w("// measurement docs/reports/syscalls-11D257.json (11D257 libsystem_kernel).")
    w("#ifndef IDROID_IKERNEL_ABI_TABLES_H")
    w("#define IDROID_IKERNEL_ABI_TABLES_H")
    w("")
    w("namespace idroid {")
    w("namespace abi {")
    w("")
    w("// Linux errno -> Darwin errno (0: no mapping, ikernel reports EIO).")
    w("constexpr unsigned char kLinuxToDarwinErrno[133] = {")
    for i in range(0, 133, 13):
        w("    " + ", ".join("%2d" % v for v in l2d[i:i + 13]) + ",")
    w("};")
    w("")
    w("// Darwin errno number -> name (index 0 is unused).")
    w("constexpr const char* kDarwinErrnoName[107] = {")
    for i in range(0, 107, 6):
        w("    " + " ".join('"%s",' % names[j] for j in range(i, min(i + 6, 107))))
    w("};")
    w("")
    w("enum KernReturn {")
    for k, v in sorted(kern.items(), key=lambda kv: kv[1]):
        w("    %s = %d," % (k, v))
    w("};")
    w("")
    w("enum MachMsgResult {")
    for k, v in sorted(mmsg.items(), key=lambda kv: kv[1]):
        w("    %s = 0x%08x," % (k, v))
    w("};")
    w("")
    w("enum MachMsgOption {")
    for k, v in sorted(mopt.items(), key=lambda kv: kv[1]):
        if k.startswith("MACH_MSG_TYPE_") or k == "MACH_MSG_SUCCESS":
            continue
        w("    %s = 0x%08x," % (k, v))
    w("};")
    w("")
    w("// Mach traps measured in the real libsystem_kernel (all %d resolve" % len(measured_traps))
    w("// against syscall_sw.h). Negative numbers are the kernel ABI.")
    w("struct MachTrap { int number; const char* name; int nargs; };")
    w("constexpr MachTrap kMachTraps[] = {")
    for t in measured_traps:
        name, nargs = traps[t]
        w("    {%d, \"%s\", %d}," % (t, name, nargs))
    w("};")
    w("")
    w("// BSD syscall numbers measured in the real libsystem_kernel.")
    w("constexpr struct { int number; const char* name; } kBsdSyscalls[] = {")
    for n in sorted(bsd):
        w("    {%d, \"%s\"}," % (n, bsd[n] or "sys_%d" % n))
    w("};")
    w("")
    w("constexpr unsigned char kSignalLinuxToDarwin[32] = {%s};" %
      ", ".join(str(SIGNAL_L2D.get(i, 0)) for i in range(32)))
    w("constexpr unsigned char kSignalDarwinToLinux[32] = {%s};" %
      ", ".join(str(SIGNAL_D2L.get(i, 0)) for i in range(32)))
    w("")
    w("}  // namespace abi")
    w("}  // namespace idroid")
    w("")
    w("#endif  // IDROID_IKERNEL_ABI_TABLES_H")

    text = "\n".join(out) + "\n"
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write(text)
    print("wrote %s: %d kern codes, %d mach_msg codes, %d traps, %d BSD syscalls, errno EAGAIN=%d ENOSYS=%d"
          % (args.out, len(kern), len(mmsg), len(measured_traps), len(bsd), l2d[11], l2d[38]))


if __name__ == "__main__":
    main()
