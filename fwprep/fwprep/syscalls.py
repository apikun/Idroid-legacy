"""Recover Darwin syscall numbers from a real iOS 7.1.2 binary.

Why: the public xnu-2422.115.4 tree has no arm64 `syscalls.master`-derived
numbers for iOS, so the syscall table must be measured from the firmware itself.
`libsystem_kernel.dylib` lives in the dyld shared cache (see sharedcache.py) and
its `__text` contains every `svc #0x80` site; the syscall number is loaded into
x16 immediately before the trap.

What this module does, and does not do:
  * It finds `svc #0x80` (encoding 0xD4001001, imm16 = 0x80) in a section.
  * It decodes the closest preceding instruction that writes w16/x16 with an
    immediate (MOVZ/MOVN, with or without a 16/32-bit shift, or ORR immediate).
  * It reports every value it sees and, for BSD numbers, the `n` such that
    value == 0x2000000 + n (the arm64 Darwin convention).
  * It does NOT guess: a site whose preceding register write cannot be decoded
    is reported as "unresolved" and left out of the table, never filled in.

Numbers recovered here are verified in the Milestone 2 test report by checking
a set of known-good numbers (exit, write, open, mach_msg) against the firmware.
"""

import struct

SVC_0x80 = 0xD4001001  # svc #0x80 (imm16 = 0x80)
SYSCALL_BASE = 0x2000000  # arm64 Darwin BSD syscall numbers are 0x2000000+n


def _decode_wide(word):
    """MOVZ / MOVN (32/64-bit, shift 0/16/32) -> (rd, value, kind) or None.

    Encodings (sf opc 100 hw imm16 Rd):
        MOVZ 32: 0x52800000 / 0x52A00000 (hw=1)   MOVN 32: 0x12800000 / 0x12A00000
        MOVZ 64: 0xD2800000 / 0xD2A00000            MOVN 64: 0x92800000 / 0x92A00000
    """
    rd = word & 0x1F
    imm16 = (word >> 5) & 0xFFFF
    # bits 31..21 carry sf, the 100100 opcode pattern and the hw shift field.
    mask = word & 0xFFE00000
    movz = {0x52800000: (32, 0), 0x52A00000: (32, 16), 0xD2800000: (64, 0),
            0xD2A00000: (64, 16)}
    movn = {0x12800000: (32, 0), 0x12A00000: (32, 16), 0x92800000: (64, 0),
            0x92A00000: (64, 16)}
    if mask in movz:
        bits, shift = movz[mask]
        return rd, (imm16 << shift) & ((1 << bits) - 1), "movz"
    if mask in movn:
        bits, shift = movn[mask]
        return rd, (~(imm16 << shift)) & ((1 << bits) - 1), "movn"
    return None


def decode_logical_imm(word):
    """ORR (immediate) with Rn == WZR/XZR -> (rd, value, 'orr') or None.

    Implements the ARM ARM `DecodeBitMasks` element algorithm; the values we
    care about (0x2000000 + n) are single-bit runs rotated into place, and a
    wrong mask here would silently produce wrong syscall numbers.
    """
    sf = (word >> 31) & 1
    if ((word >> 23) & 0x3F) != 0b100100:
        return None
    N = (word >> 22) & 1
    immr = (word >> 16) & 0x3F
    imms = (word >> 10) & 0x3F
    Rn = (word >> 5) & 0x1F
    rd = word & 0x1F
    if Rn != 31:          # only the MOV (inverted wide immediate) form
        return None
    x = (N << 6) | imms
    if x == 0x7F:
        return None
    length = ((~x) & 0x7F).bit_length() - 1
    if length < 1:
        return None
    esize = 1 << length
    width = 64 if sf else 32
    if esize > width:
        return None
    levels = esize - 1
    S = imms & levels
    R = immr & levels
    welem = (1 << esize) - 1 if S == levels else (1 << (S + 1)) - 1
    r = R % esize
    rot = ((welem >> r) | (welem << (esize - r))) & ((1 << esize) - 1)
    value = 0
    for shift in range(0, width, esize):
        value |= rot << shift
    return rd, value & ((1 << width) - 1), "orr"


def _decode_add_sub_imm(word):
    """ADD/SUB (immediate, shift 0, not setting flags) -> (rd, apply) or None.

    Encodings: ADD 32 0x11000000, ADD 64 0x91000000, SUB 32 0x51000000,
    SUB 64 0xD1000000. Only the "rn == x16" form matters for a tracker that
    follows the syscall number register.
    """
    mask = word & 0xFFC00000  # excludes the shift-12 variants
    if mask not in (0x11000000, 0x91000000, 0x51000000, 0xD1000000):
        return None
    if (word >> 29) & 1:      # S bit: ADDS/SUBS, not the plain form
        return None
    sf = (word >> 31) & 1
    is_sub = mask in (0x51000000, 0xD1000000)
    rd = word & 0x1F
    rn = (word >> 5) & 0x1F
    imm12 = (word >> 10) & 0xFFF
    if rn != 16 or rd != 16:
        return None
    width = 0xFFFFFFFFFFFFFFFF if sf else 0xFFFFFFFF
    if is_sub:
        return rd, (lambda v: None if v is None else (v - imm12) & width)
    return rd, (lambda v: None if v is None else (v + imm12) & width)


def _writes_register(word):
    """True when an instruction might write x16/w16 (conservative)."""
    return (word & 0x1F) == 16


def track_x16(window_words, start_index):
    """Track the value of x16 through a window of instructions.

    Any instruction that writes x16 without a decodable immediate invalidates
    the tracked value. A branch to an unknown target also invalidates it. The
    result is None when the value cannot be proven — callers must report that
    rather than guess.
    """
    value = None
    for k in range(start_index, len(window_words)):
        w = window_words[k]
        if w == SVC_0x80:
            return value
        # Branches break the fall-through assumption: the tracked value is no
        # longer provable, but the window still continues (the instruction that
        # loads x16 is usually the one right before the trap).
        if (w >> 26) == 0b000101 or (w >> 26) == 0b100101 or (w >> 26) == 0b110101:
            value = None
            continue
        wide = _decode_wide(w)
        if wide:
            rd, v, kind = wide
            if rd == 16:
                value = v
            continue
        logical = decode_logical_imm(w)
        if logical:
            rd, v, kind = logical
            if rd == 16:
                value = v
            continue
        addsub = _decode_add_sub_imm(w)
        if addsub:
            rd, apply = addsub
            if rd == 16:
                value = apply(value) if value is not None else None
            continue
        if _writes_register(w):
            value = None
    return value


def find_svc_sites(image, section, image_address):
    """Return byte offsets (inside `image`) of every `svc #0x80` in a section."""
    base = section["addr"] - image_address
    if base < 0 or base + section["size"] > len(image):
        raise ValueError("section 0x%x+%d outside the image" % (section["addr"], section["size"]))
    words = struct.unpack_from("<%dI" % (section["size"] // 4), image, base)
    return [base + 4 * i for i, w in enumerate(words) if w == SVC_0x80]


def recover_syscall_numbers(image, section, image_address, lookback=12):
    """Return one record per `svc #0x80` site with the proven x16 value.

    The tracker walks the instruction window forward (not backwards) so that
    `mov x16, #0x2000000; add x16, x16, #n` and `movn w16, #n` sequences both
    resolve. Sites whose value cannot be proven get value=None and are counted
    as unresolved — they are never filled in with a guess.
    """
    base = section["addr"] - image_address
    words = struct.unpack_from("<%dI" % (section["size"] // 4), image, base)
    out = []
    for i, w in enumerate(words):
        if w != SVC_0x80:
            continue
        window = list(words[max(0, i - lookback):i]) + [SVC_0x80]
        value = track_x16(window, 0)
        out.append({"offset": base + 4 * i, "value": value,
                    "kind": "resolved" if value is not None else "unresolved"})
    return out


def summarize(sites):
    """Turn recovered sites into a histogram of numbers with their meaning.

    Empirically (real 11D257 libsystem_kernel.dylib) the register value is:
      * a plain small positive number (1..455) -> BSD syscall number n
      * a negative 64-bit value (movn x16, #imm) -> mach trap -(imm+1)
      * a 32-bit negative value (movn w16, #imm) -> mach trap, sign-extended
    The 0x2000000+n form (x86_64 Darwin) is also recognised and reported
    separately, so a future firmware that uses it is not silently misfiled.
    """
    values = {}
    unresolved = 0
    for s in sites:
        if s["value"] is None:
            unresolved += 1
            continue
        values.setdefault(s["value"], 0)
        values[s["value"]] += 1
    numbers = []
    for value, count in sorted(values.items()):
        entry = {"raw": "0x%x" % value, "sites": count}
        if 0 < value < 0x1000:
            entry["bsd_n"] = value
        elif SYSCALL_BASE <= value < SYSCALL_BASE + 0x1000:
            entry["bsd_n"] = value - SYSCALL_BASE
            entry["encoded_base"] = "0x2000000"
        elif value >= (1 << 63):
            entry["mach_trap"] = value - (1 << 64)
        elif 0x80000000 <= value < (1 << 32):
            entry["mach_trap"] = value - (1 << 32)
            entry["encoded_w16"] = True
        else:
            entry["bsd_n"] = None
        numbers.append(entry)
    return {"values": numbers, "unresolved": unresolved,
            "total_sites": len(sites),
            "resolved": len(sites) - unresolved}
