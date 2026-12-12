# Milestone 2 Architecture — Mach-O loader, dyld and the Darwin ABI

**Status:** architecture fixed and *partly measured*; loader core **IMPLEMENTED /
TESTED on host**; every device-dependent layer is **BLOCKED** (no ARM64 Android
hardware in this session). Nothing below is marked VERIFIED: compiling and
parsing real firmware is not execution on the target.

**Scope:** this document is the mandatory pre-implementation architecture for
Milestone 2, covering the seven areas the brief requires: the native ARM64
execution model, the Mach-O loader, dyld, syscall interception, the
process/thread model, the signal layer, and Mach IPC. Every claim is either
**measured** (with the command that measured it), **read from upstream source**
(cited by path), or **open** (with the method that will close it).

**Evidence base for this document**

| Item | Value | How obtained |
| --- | --- | --- |
| Upstream codebase | tiann/iDroid @ `8c9e2b68` (GPL-3.0) | `docs/REPOSITORY-INSPECTION.md` |
| Firmware | iPhone6,1 7.1.2 11D257 rootfs | fwprep download/decrypt/extract |
| Rootfs | HFSX, 4096-byte blocks, 49,142 files / 21,702 folders | `docs/TEST-REPORT-MILESTONE-1.md` |
| Mach-O inventory | 780 images (461 fat, 319 thin arm64) | `docs/MACHO-SURVEY-11D257.md` |
| dyld | FAT armv7+arm64, MH_DYLINKER, `__TEXT+0x1010` | measured, §3 |
| Shared cache | 702 images, 3 mappings, base `0x120000000` | measured, §3.2 |
| Syscall numbers | 337 BSD + 42 mach traps from `libsystem_kernel` (251 names corroborated, 86 `nosys` slots) | `docs/SYSCALLS-11D257.md` |
| Mach-O loader | 57 C++ checks + 65 Python tests pass on real binaries | `docs/TEST-REPORT-MILESTONE-2.md` |

---

## 1. Native ARM64 execution model

### 1.1 What upstream iDroid does (source-inspected)

iDroid executes iOS user space **natively on the host CPU** and intercepts the
Darwin trap instruction instead of emulating it. Two cooperating mechanisms:

1. **Fast path.** The `svc #0x80` sites inside the guest's `libsystem_kernel`
   and `dyld` are rewritten to jump to `idroid_fast_svc_entry`
   (`kernel/entry.S`), which builds a `ucontext_t`, swaps TPIDR_EL0/x18 between
   guest and host worlds and calls the C dispatcher. Upstream states that more
   than 99 % of traps bypass seccomp entirely.
2. **Catch-all.** A seccomp BPF filter classifies `seccomp_data.instruction_pointer`
   as guest-address-range → `SECCOMP_RET_TRAP`, else ALLOW, installed with
   `SECCOMP_SET_MODE_FILTER` + `SECCOMP_FILTER_FLAG_TSYNC` (`kernel/signals.cpp`).
   The resulting SIGSYS is turned back into a Darwin syscall by the handler.

Facts that transfer to iOS 7 unchanged: the Darwin arm64 ABI puts the syscall
number in **x16**, arguments in x0–x7, returns BSD errors with the **carry flag
set**, and preserves q0–q31 across dispatch (`kernel/trap.cpp`).

### 1.2 What changes for iOS 7.1.2 / A7

| Area | Upstream target (iOS 27) | iOS 7.1.2 (this fork) | Consequence |
| --- | --- | --- | --- |
| CPU | arm64e, PAuth, LSE, RCpc | armv8.0 (A7): no PAuth, no LSE | ISA-compat work largely disappears |
| Syscall encoding | 0x2000000+n (x86_64-style) | **plain n** (measured, §4) | the dispatcher must use the measured table |
| dyld | modern, shared-cache slide/rebase | dyld 210, `LC_UNIXTHREAD` | new loader entry path |
| Shared cache | modern format | 7-image-header format, no codePatches | new parser (implemented) |
| Code signing | modern team IDs | AMFI-era blobs, unencrypted rootfs | policy re-implemented, see §2.4 |

### 1.3 This fork's execution model

```
iOS process (Linux task)  ── svc #0x80 ──►  ikernel dispatcher (C++)
      ▲                                            │
      │                                            ├─ Mach trap  (x16 < 0)      → Mach IPC
      │ register state + signal frame               ├─ BSD syscall (x16 = n)    → BSD layer
      │                                            └─ platform call 0x80000000 → diagnostic
      └──────────────  return in x0/x1, carry  ◄────┘
```

* One Linux process per iOS process (fork), as upstream does.
* Per-thread guest state: x0–x30, sp, pc, cpsr, TPIDR_EL0, v0–v31, saved in the
  thread block before dispatch and restored after.
* The syscall number is taken from **x16 as written by the firmware**; the
  dispatcher never re-encodes it. The number→handler table is generated from
  the firmware (§4), not from public XNU (xnu-2422 has no arm64 table).

**Status of the mechanism itself:** the seccomp/T_SYNC feasibility on the
target Android kernel is **BLOCKED** until a device run; the probe program and
acceptance criteria are specified in `docs/TEST-REPORT-MILESTONE-2.md` §6. No
claim is made that the trap path works on Android.

---

## 2. Mach-O loader

### 2.1 Measured inventory (real rootfs)

| Property | Value |
| --- | --- |
| Mach-O images | **780** of 49,142 files (461 FAT, 319 thin arm64) |
| Filetypes | MH_EXECUTE **303**, MH_BUNDLE **458**, MH_DYLIB **18**, MH_DYLINKER **1** |
| FAT slices | armv7 + arm64 (two-slice universal binaries) |
| Entry mechanism | `LC_MAIN` 303, `LC_UNIXTHREAD` 1 (dyld), none 476 (bundles/dylibs) |
| Code signature (`LC_CODE_SIGNATURE`) | 780 / 780 |
| `LC_ENCRYPTION_INFO` | **0 / 780** — the rootfs binaries are not encrypted |
| `LC_DYLD_INFO` | 779 / 780 (dyld itself has none) |
| Symbol table | 780 / 780 |

All 303 executables use `LC_MAIN`; only `dyld` uses `LC_UNIXTHREAD`. The
brief's requirement to support *both* is therefore satisfied by necessity: a
loader that assumes `LC_MAIN` cannot start dyld, and one that assumes
`LC_UNIXTHREAD` cannot start apps.

### 2.2 Loader design (implemented in `macho/`)

`macho/` is a C++17 core with no libc dependency beyond mmap, intended to be
compiled into ikernel for ARM64 Android:

```
macho.h        types, bounds-checked API, constants from <mach-o/loader.h>
macho.cpp      parser + mapping plan + symbol reader + entry resolver
macho_tool.cpp CLI: info | map | symbols
macho_test.cpp 57 checks against real iOS 7.1.2 binaries
Makefile       host build (g++), -Wall -Wextra -Werror
```

Rules enforced by the parser (each has a test):

* magic must be `MH_MAGIC_64`/`MH_MAGIC` (or FAT first), CPU must be arm64;
* `sizeofcmds` must fit in the file, `ncmds` ≤ 4096, every `cmdsize` ≥ 8 and
  a multiple of 8, every command inside `sizeofcmds`;
* segment and section file ranges must lie inside the image;
* symbol table, string table, code-signature blob and every `LC_DYLD_INFO`
  stream must lie inside the image;
* `LC_MAIN`'s `entryoff` is a **file offset**, converted to `pc =
  __TEXT.vmaddr + entryoff` and then required to land inside `__TEXT`;
* `LC_UNIXTHREAD` must carry flavour `ARM_THREAD_STATE64` (6) and 68 state words;
  `pc` is the u64 at body offset 264 and `sp` at 256 (measured on the real dyld);
* a failed parse never returns a partially filled object.

Fat files are sliced by `select_arm64_slice`; dyld's armv7 slice is rejected by
the parser by design.

### 2.3 Mapping plan

Each segment yields `(vmaddr, map_offset, map_size, prot)`; `__PAGEZERO`
(vmaddr 0, filesize 0) is recorded as a **guard region and not mapped** —
mapping address 0 fails on Linux (`mmap_min_addr`) and on Android. Zerofill
segments map anonymous memory of `vmsize` bytes; file-backed segments map
`filesize` bytes at `fileoff`.

Host mapping test (real binaries, x86_64 Linux, arm64 code **not executed**):

| Binary | Segments mapped | Entry pc | Entry bytes |
| --- | --- | --- | --- |
| `dyld` (arm64 slice, 236,592 B) | `__TEXT` 0x120000000+0x28000, `__DATA` 0x120028000, `__LINKEDIT` 0x120060000 | 0x120001010 (`__TEXT+0x1010`) | match file |
| `SpringBoard` (5,332,672 B) | `__PAGEZERO` guard + 0x100000000+0x394000 … | 0x100004e64 (`__TEXT+20068`) | match file |
| `Preferences` (853,904 B) | guard + 0x100000000+0x90000 … | 0x100004a60 (`__TEXT+19040`) | match file |

This proves the address translation, segment extents and entry resolution are
correct for the real firmware. It proves nothing about executing the code.

### 2.4 Code signing and encryption policy

Every image carries a code-signature blob; none is encrypted. The compatibility
layer therefore has to *re-implement a policy*, not a decryption step: the
loader records `LC_CODE_SIGNATURE` (offset, size, blob magic `0xFADE0CC0`) and
will refuse images whose blob is outside the file. Actual AMFI validation is out
of scope for Milestone 2 and is recorded as an open item: the decision whether
to validate hashes against the firmware's trust chain or to accept all
firmware binaries must be taken before Milestone 3 (it affects only security
posture, not compatibility).

---

## 3. dyld architecture (dyld 210, iOS 7)

### 3.1 The on-disk dyld

Measured from `/usr/lib/dyld` (decmpfs type 4, 482,352 B expanded):

| Property | Value |
| --- | --- |
| Format | FAT, slices armv7 (221,216 B) and arm64 (236,592 B) |
| Filetype | MH_DYLINKER, 14 load commands |
| Segments | `__TEXT` 0x120000000 +0x28000, `__DATA` 0x120028000 +0x38000, `__LINKEDIT` 0x120060000 +0xe000 |
| Entry | `LC_UNIXTHREAD` (288-byte command, flavour 6, 68 words) → pc 0x120001010, sp 0 |
| Symbols | 929 |
| Links | no dylibs; `LC_ID_DYLINKER` = `/usr/lib/dyld` |
| Version | `LC_VERSION_MIN_IPHONEOS` 7.0.0 (0x70000) |
| Code signature | 1,328 B at 235,264 |

Two consequences: (a) the loader must slice FAT and read `LC_UNIXTHREAD`;
(b) dyld is self-contained — it does not link `libSystem`, so the first process
can be started before any dependency resolution exists.

### 3.2 The dyld shared cache (measured)

`/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64` (373,058,050 B):

| Field | Value |
| --- | --- |
| magic | `"dyld_v1   arm64\0"` |
| mapping table | 104 offset, 3 mappings |
| mapping 0 | 0x180000000 + 0x0e34c000, r-x, file 0 |
| mapping 1 | 0x18e34c000 + 0x02d24000, rw-, file 0x0e34c000 |
| mapping 2 | 0x191070000 + 0x02520000, r--, file 0x11070000 |
| dyld base | 0x120000000 (same as dyld's `__TEXT`) |
| images | 702, table at 200, 32-byte entries (address, mtime, inode, pathOffset, pad) |
| local symbols | 46,630,927 B at 324,599,808 |
| UUID | cd8d0c230aec3396842850eac7c877e0 |

The 32-byte image-entry stride was measured, not assumed: the public struct is
28 bytes, and using 28 silently corrupts the table (the first attempt did).

**Why this matters for the loader:** almost every system library the apps link
is *not a file on the rootfs*. `/usr/lib/libSystem.B.dylib` does not exist on
disk — it lives in the cache. `sharedcache.py` therefore reads images out of the
cache (`read_image`), and 702 images are enumerated; `libsystem_kernel.dylib`
was extracted (131,072 B) and parsed. A loader that resolves dylibs by path
alone cannot start SpringBoard (104 dependencies, most of them cache-only).

**Measured gotcha:** inside the cache, segment and section `fileoff`/`offset`
fields still refer to the *original file layout*. Parsing a cached image with
those offsets raises "section maps file data outside the image" — the correct
translation is `offset = section.addr - image.address` (implemented in
`sharedcache.read_image` consumers and in the syscall scanner).

### 3.3 dyld start-up sequence (design, not implemented)

1. Map dyld's segments at their vmaddr values (`__PAGEZERO` reserved as guard).
2. Build the initial stack (args, env, apple[] strings), set sp.
3. Jump to pc 0x120001010 (or the slide-adjusted value) with x0 = apple[0]
   pointer per dyld 210's `_start` convention — **to be verified by running
   dyld, not by assumption**.
4. dyld maps the shared cache itself. Two options for ikernel:
   (a) let dyld do it and provide mmap semantics over the cache file (preferred,
   fewer moving parts), or (b) pre-map the cache and hand dyld a pre-slid view.
   Option (a) requires `mmap` of the 373 MB cache at 0x180000000 with the three
   mappings and the exact protections; option (b) requires rebasing, which
   iOS 7 dyld performs via its own slide info. **Decision deferred** until the
   trap layer can run dyld far enough to observe its first mmap.

Status: **design only**; no dyld code has been executed. This is the first
device-dependent milestone and is BLOCKED on hardware.

---

## 4. Syscall interception

### 4.1 The measured Darwin ABI (this replaces an assumption)

`libsystem_kernel.dylib` from the real shared cache: 400 `svc #0x80` sites
(`0xD4001001`, imm16 = 0x80), 399 resolved, 1 unresolved.

* **BSD syscalls are plain numbers in x16** — 337 distinct values, 1 … 455,
  e.g. 1 = exit, 4 = write, 5 = open, 20 = getpid, 197 = mmap.
* **Mach traps are negative** — 42 distinct values, −3 … −89 (loaded with
  `movn x16, #imm`), plus the −3 form written through w16 (`movn w16, #2`).
* The x86_64-style `0x2000000 + n` encoding does **not** occur in this firmware;
  the earlier architecture draft assumed it from upstream iDroid's modern
  target. That assumption is corrected here by measurement.

Validation: 251 of the 337 numbers match a real syscall name in
`bsd/kern/syscalls.master` from xnu-2422.115.4 (456 entries, max 455); **86 land
on `nosys` slots** — direct evidence that iOS 7.1.2 (xnu-2423 lineage) has
syscalls the public 2422 master does not list, so the public master cannot name
them and the firmware is the authority. 19 real syscalls (fork, read, close,
unlink, getfsstat, …) are absent from this dylib because they are wrapped
elsewhere; they are reported as absent, never invented.

### 4.2 Interception mechanism (design)

* **Classification, not translation, at the trap site**: the filter only has to
  recognise "this fault came from a guest instruction pointer". Everything else
  (number decode, argument marshalling, error mapping) happens in the C++
  dispatcher with full register state — a seccomp filter cannot express Darwin
  semantics and must not try.
* **Two paths, as upstream**: fast-path patching of the `svc` sites (measured:
  400 sites in one dylib) and a seccomp `RET_TRAP` catch-all for unpatched
  sites. The patching must be done by symbol/section walk, not by scanning for
  `0xD4001001` in arbitrary buffers (a false positive would corrupt code).
* **Errors**: BSD failures return `-errno`-style results with the carry flag set
  and errno visible through `__error(); the dispatcher must set the carry bit in
  the saved pstate — the brief forbids turning a fault into a success return.
* **Numbers table**: generated from the firmware (`fwprep syscalls`), stored as
  JSON evidence (`docs/reports/syscalls-11D257.json`), and compiled into a
  header for the dispatcher. Unknown numbers must return `ENOSYS`, never be
  silently mapped to a neighbour.

**Feasibility still open:** `SECCOMP_RET_TRAP` + `TSYNC` availability on the
target Android kernel, and whether `SECCOMP_USER_NOTIF` is preferable for the
first milestone (it avoids signal-context work but adds a supervisor thread).
Both are **BLOCKED** on a device; the probe and acceptance criteria are in the
test report.

---

## 5. Process and thread model

* **Process**: one Linux process per iOS process. The Darwin `task` is the
  ikernel object holding the port namespace, memory map and thread list; it is
  *not* a Linux task.
* **Thread**: a Linux clone thread with a `thread_block` containing x0–x30,
  sp, pc, cpsr, v0–v31, TPIDR_EL0 and the Mach thread port. TLS: Darwin's
  `pthread` TLS lives at `TPIDR_EL0` in the guest world; the host's bionic TLS
  uses the same register, so every guest→host transition swaps TPIDR_EL0
  (exactly what upstream `kernel/entry.S` does with TPIDR_EL0 and x18).
* **Creation**: `pthread_create` → clone with a guest stack; the thread's
  `bsd_info` and `thread_id` must be stable across the guest's lifetime because
  `mach_thread_self()` and `pthread_mach_thread_np()` leak the port.
* **Scheduling**: guest threads are normal Linux threads; Darwin's `thread_policy`
  is advisory and can be mapped to nice/priority later. No real-time guarantees
  are required for Milestone 2.

Status: design only. No thread code exists in this repository yet.

---

## 6. Signal compatibility layer

| Darwin signal | Linux delivery in ikernel | Handling |
| --- | --- | --- |
| SIGSYS (seccomp trap) | host SIGSYS | turned into a Darwin syscall entry, never delivered to the guest |
| SIGSEGV / SIGBUS | host SIGSEGV/SIGBUS | recorded with fault address + register state, then delivered as the Darwin equivalent |
| SIGILL | host SIGILL | recorded; if the PC is a guest `svc` that was not patched, it is a dispatch bug and must abort loudly |
| SIGTRAP | host SIGTRAP | guest debugger breakpoints; recorded, not swallowed |
| SIGABRT | host SIGABRT | converted to a guest-visible abort with the Mach exception path (to be designed) |

Rules the brief requires and this design enforces:

* a fault is **never** silently converted into a successful syscall return;
  the dispatcher records `pc`, `sp`, `x0–x7`, `spsr` and the fault address
  before deciding;
* signal numbers must be mapped through a table (Darwin ↔ Linux), not assumed
  equal — xnu-2422 `bsd/sys/signalvar.h` is public and is the reference for the
  Darwin side;
* guest signal handlers run on the guest stack with a Darwin `ucontext`; the
  host handler must not run guest code on the host stack.

Status: design only.

---

## 7. Mach IPC architecture

iOS 7.1.2 user space starts with `mach_msg` before the first BSD call, so the
IPC layer is not optional. Design (per-task, in ikernel's shared arena):

* **Ports**: a port is an entry in a per-task name table (`mach_port_name_t` is
  an index, not a pointer). Each entry carries the right type (send/receive/
  send-once), a pointer to the port object, and a reference count.
* **Rights**: send rights are duplicated by `mach_port_insert_right`; receive
  rights move; a dead name is created when the port is destroyed and is
  reported through `mach_port_names` with the proper type bits.
* **Messages**: `mach_msg` is a copy of a message buffer into a queue owned by
  the receiving port; `MACH_SEND_TIMEOUT`/`RCV_TIMEOUT` are optional; the
  header's `msgh_remote_port`/`msgh_local_port` are name-table slots, and
  descriptors (port, memory, osatomic) must be translated, not memcpy'd raw.
* **Port sets**: a set is a many-to-one receive; `mach_msg` on a set dequeues
  from any member and reports which port delivered.
* **Memory entries**: `mach_make_memory_entry` produces a memory object backed
  by a host fd/memfd; `mach_vm_map` of an entry maps it at the requested address.
* **Task/thread ports**: the task port and each thread port are ports like any
  other, created at process start and inserted into the task's name table.

Transport: Unix sockets or eventfd/epoll may be used *under* the queue, but the
semantics (ordering, rights, dead names, queues) must be implemented on top —
the brief explicitly forbids treating a socket as Mach IPC. The per-task name
table is what makes that possible; upstream `kernel/ipc.cpp` is the design
reference.

Status: design only. No Mach IPC code exists yet; `mach_trap` numbers are
recovered (§4) so the trap table can be built from evidence.

---

## 8. Status summary

| Component | State | Evidence |
| --- | --- | --- |
| HFS+ reader incl. decmpfs | IMPLEMENTED / TESTED (real volume) | 41,947 compressed files expand to the exact header size, 0 mismatches |
| Mach-O parser + mapping plan | IMPLEMENTED / TESTED (real binaries) | 57 C++ checks, 65 Python tests |
| dyld shared-cache reader | IMPLEMENTED / TESTED | 702 images enumerated; `libsystem_kernel` extracted and parsed |
| Syscall number recovery | IMPLEMENTED / TESTED | 399/400 sites resolved; 337 BSD numbers named |
| Mach-O loader execution on device | NOT STARTED | needs ARM64 Android + trap layer |
| dyld 210 start-up | NOT STARTED | design in §3.3 |
| seccomp/T_SYNC feasibility | **BLOCKED** | no device |
| Mach IPC, signals, threads | NOT STARTED | designs in §5–§7 |

---

## 9. Reproduction

```sh
# firmware → rootfs image (Milestone 1)
python3 -m fwprep.cli download --cache-dir ./cache
python3 -m fwprep.cli decrypt --cache-dir ./cache --key <72-hex> --out rootfs.dmg
python3 -m fwprep.cli extract --dmg rootfs.dmg --out rootfs-hfs.img

# HFS+ and decmpfs
python3 -m fwprep.cli hfs-ls --img rootfs-hfs.img --path /usr/lib
python3 -m fwprep.cli hfs-extract --img rootfs-hfs.img --path /usr/lib/dyld --out dyld

# inventory + syscall recovery
python3 -m fwprep.cli macho-survey --img rootfs-hfs.img --report survey.json
python3 -m fwprep.cli syscalls --img rootfs-hfs.img \
    --master xnu-2422.115.4/bsd/kern/syscalls.master --report syscalls.json

# loader core (host build, real fixtures)
./macho/fetch-fixtures.sh rootfs-hfs.img
make -C macho test
./macho/macho_test macho/fixtures
./macho/macho_tool map macho/fixtures/SpringBoard
```
