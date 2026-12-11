# Repository Inspection Record

**Inspected:** 2026-12-11, via GitHub REST API and direct git protocol (shallow
clones) with the sources cached under `/refs/` during the session. Every fact
below was read from the actual repositories — nothing is assumed from project
descriptions. HEAD commit SHAs are recorded per repository so every citation is
reproducible.

---

## A. tiann/iDroid — primary codebase

- URL: https://github.com/tiann/iDroid
- HEAD at inspection: `8c9e2b68e71cf9092b20ab3d981e9d0b26079fc7` (2026-12-11, "kernel, guest, app: iOS's haptics, on the device's motor (#448)")
- License: **GPL-3.0** (per-file `SPDX-License-Identifier`); GPU parts GPL-2.0-or-later OR LGPL-3.0-or-later
- Languages: C++ (1.13 MB), Java (353 KB), C (296 KB), Go (219 KB), Objective-C (107 KB), Shell, Python, JS, Assembly (8.4 KB), Metal
- **EXISTS and is actively developed.** This is the real "run unmodified iOS natively on Android" project: `ikernel` (a static C++20 arm64 binary) plays XNU.

### Files actually inspected

| File | Facts established |
| --- | --- |
| `README.md` | Targets **iOS 27.2.1 for iPhone 14** (~11 GB IPSW, AEA archives). `ikernel` answers every guest syscall via seccomp; each iOS process is a real Linux process (fork); Metal→Vulkan via reims-vgpu/metal2vulkan; `tools/fwprep` prepares firmware. |
| `docs/architecture.md` | Full design: shared-cache rebase at slide 0 with thread-pointer rewrites; arm64e PAuth disabled (Linux 5.13+); ISA compat rewrites (`isa_compat.cpp`); IOKit registry generated from the phone's device tree (`fwprep registry`); kernel state (ports, messages, process table, IOSurfaces) in a **shared memory arena** across forked processes. |
| `kernel/entry.S` (241 lines) | The world-switch: rewritten `svc #0x80` sites in libsystem_kernel/dyld jump to a userspace fast-svc trampoline (`idroid_fast_svc_entry`) — **no seccomp/SIGSYS round trip** on the hot path; remaining svc/faults arrive via `idroid_signal_entry` on a sigaltstack. x18 = guest thread pointer (host: Android shadow call stack); TPIDR_EL0 = guest `ThreadHost*` (host: bionic TLS). q0–q31 saved/restored around dispatch. |
| `kernel/trap.cpp` (132 lines) | Dispatch semantics: syscall number in **x16** (Darwin arm64 ABI); mach traps arrive as **negative** numbers; BSD traps positive; ARM time traps −3/−4; platform call 0x80000000. Darwin error ABI: on error x0 = errno **and carry flag (pstate bit 29) set**; success clears carry, returns x0/x1. |
| `kernel/signals.cpp` (install_seccomp, line 697) | BPF filter keyed on `seccomp_data.instruction_pointer` (high bits = guest range) → `SECCOMP_RET_TRAP`, else ALLOW; installed with `SECCOMP_SET_MODE_FILTER` + `SECCOMP_FILTER_FLAG_TSYNC`. This proves Linux/arm64 delivers guest `svc #0x80` into the syscall path (Darwin numbers land in x8 for the host filter, guest semantics recovered from x16). |
| `kernel/loader.cpp` (866 lines) | Mach-O handling: `LC_SEGMENT_64` (0x19), entry via `LC_UNIXTHREAD` (0x5) + `ARM_THREAD_STATE64` (6); maps the dyld shared cache. Modern-iOS oriented. |
| `kernel/ipc.cpp` (2,505 lines) | Real Mach IPC implementation (ports, rights, messages, MIG). |
| `kernel/isa_compat.cpp` (261 lines) | Software handling of instructions the CPU lacks (PAuth, LDAPR…). |
| `tools/fwprep/main.go` + siblings (Go, cgo LZFSE) | Upstream fwprep: `install/ls/extract/cache/registry/data/job/decrypt` — reads **AEA** archives, unpacks **APFS** volumes, rebases the shared cache, compiles the IOKit registry. Modern-iOS only. |

### What is reusable for iOS 7.1.2 vs what must change

- **Reusable (architecture + large parts of kernel/):** seccomp trap design, fast-svc trampoline, world-switch (x18/TPIDR handling), Mach IPC core, process model (fork + shared arena), signal dispatch, commpage, vm/memobj layers. iOS 7 arm64 uses the same `svc #0x80` / x16 / negative-mach-trap ABI shape.
- **Must be adapted:** loader.cpp (iOS 7 Mach-O: no chained fixups, `LC_LOAD_DYLIB`+dyld 210-era, different shared cache format — iOS 7 has a **dyld shared cache** but no code-signing provision slices; entry via LC_UNIXTHREAD), commpage layout (iOS 7 commpage differs from iOS 27), ISA compat targets (A7 = armv8.0: no PAuth/LSE needed — simpler), all GPU paths (iOS 7 uses OpenGL ES + IOKit IOGPU predecessors, not Metal).
- **Not reusable for our target:** `tools/fwprep` (AEA/APFS/cryptex — iOS 7 uses encrypted UDIF + HFS+; this is why Milestone 1 fwprep7 exists as a separate implementation), `fw/` modern firmware tables.

---

## B. blake-lucas/LightTouch — reference implementation

- URL: https://github.com/blake-lucas/LightTouch
- HEAD at inspection: `80ddc9100c4a`; fork of `samhenrigold/LightTouchMac`
- License: **GPL-2.0-or-later**; languages: Rust (2.8 MB), Kotlin (1.17 MB), Python (1.09 MB), C++ (740 KB)
- Runs **iPhone OS 1–iOS 7-era** systems for iPod touch 2G/3G/4G, iPhone 3GS/4, iPad via **QEMU TCG CPU emulation** (explicitly: "Guests run through QEMU's TCG dynamic translation; there is no hardware virtualization") — a fundamentally different execution model from ours. Android (ARM64 APK, Android 10+) is the main test platform.

### Files actually inspected

| File | Facts established |
| --- | --- |
| `README.md` | Device/iOS compatibility table (up to iOS 7 "can be prepared, not yet checked"); `firmwarekit` is "the preparer every platform uses" (Rust workspace, `Portable/firmware`); engine is blake-lucas/qemu-ios. |
| `crates/lighttouch-firmware/src/decrypt.rs` | Component decryption pipeline: img3/8900 containers, KBAG-based kernelcache keys, **plain_tail convention decided via kernelcache checksum**, rootfs decrypted via vfdecrypt; *"an encrypted one starts with 'encrcdsa'"*. |
| `crates/lighttouch-firmware/src/vfdecrypt.rs` | **The encrcdsa algorithm** (ported from imgtools/vfdecrypt.c): header 0x100 bytes; block size u32 BE @52; data length u64 BE @56; data offset u64 BE @64; 36-byte key = AES-128 key ‖ HMAC-SHA1 key; chunk IV = HMAC-SHA1(hmac_key, be32(n))[0:16]; AES-128-CBC NoPadding per chunk. This is the algorithm our fwprep implements for iOS 7.1.2. |

### Reusable / incompatibilities

- **Reusable (licensed GPL-2.0+, compatible with GPL-3.0):** encrcdsa/vfdecrypt algorithm (re-implemented in Python with citation), firmware-key handling conventions, BuildManifest component naming (`OS`, `KernelCache`, `RestoreRamDisk`), ramdisk/iBoot preparation concepts, Android touch/graphics UX ideas.
- **Not reusable:** the QEMU TCG engine (ARMv6/v7 emulation — architecturally forbidden for our native-ARM64 target), egui desktop UI, iOS ≤ 6-era guest tools.

---

## C. klugklugtg/qemu-ios — engine reference

- URL: https://github.com/klugklugtg/qemu-ios
- HEAD at inspection: `1955aea69301`; fork lineage: samhenrigold/qemu-ios ← blake-lucas/qemu-ios ← klugklugtg/qemu-ios; C, 714 MB (full QEMU tree)
- Files inspected: `block/dmg.c` (26 KB, fetched raw) — the production UDIF parser: koly field offsets (dataForkOffset @0x18, rsrc @0x28/0x30, xml @0xD8/0xE0, sectorCount @0x1EC), resource-fork walk, mish table (chunks at +204, 40-byte entries, fields BE), block-type enum (UDZE/UDRW/UDIG/UDCO/UDZO/UDBZ/ULFO/UDCM/UDLE), zlib/bzip2/lzfse decompression paths.
- **Our fwprep's UDIF/blkx parsing follows exactly these offsets** (and handles both the resource-fork and the XML-plist blkx variants; the real iPhone6,1 11D257 image uses the XML variant).
- Not usable as our engine (TCG emulation); GPL-2.0-compatible licensing for reference reading.

## D. KlugKlugTG/Un1box

- URL: https://github.com/KlugKlugTG/Un1box — HEAD `2391cc0904a4`; **fork of blake-lucas/LightTouch** (confirmed via repo metadata), Rust/Python/Kotlin, GPL-2.0-or-later
- Android app rebranded (`org.un1box.android`), desktop ports unchanged; same QEMU TCG engine and same `firmwarekit` preparer (Portable/firmware). Adds iPhone 5 iOS 10.3.4 as "experimental". Adds python test harness (`tests/branding`, `tests/idle`, `tests/mic`, `tests/camera`, `tests/gles`, `tests/i18n`).
- **Does support iOS 7.1.2-class firmware preparation** (catalog "iPhone OS 1 to iOS 7 — can be prepared and tried; not yet checked"), so its firmware preparation is a valid reference; it is NOT a required runtime dependency and its engine architecture is not ours.

## E. KlugKlugTG/HyperHLE-Reborn

- URL: https://github.com/KlugKlugTG/HyperHLE-Reborn — HEAD `59112c579ba7` (branch `trunk`); license **MPL-2.0**; Rust (12.3 MB), Objective-C, GLSL, Swift
- Fork lineage confirmed: HyperHLE/HyperHLE ← **touchHLE/touchHLE**. It is a **high-level emulator** (reimplements iOS frameworks on the host; runs individual apps, never boots iOS). OpenGL ES/EAGL/CoreAnimation compatibility work is relevant as reference for our future graphics layer, but: ARMv6 CPU interpreter (not ARM64), MPL-2.0 (compatible with GPL-3.0 combining with care), and no firmware/verification environment we can reuse for the system. Reference only.

## F. darlinghq/darling + darling-dmg

- https://github.com/darlinghq/darling — HEAD `fb4d6113bea2`, GPL-3.0, Objective-C/C/C++ (65 MB). Darwin syscall translation + Mach IPC for desktop macOS binaries on Linux. Useful design reference for BSD layer coverage; desktop-macOS-oriented (not iOS 7 semantics), large abstraction differences.
- https://github.com/darlinghq/darling-dmg — HEAD `9970e1606de7`, GPL-3.0, C++ (356 KB). FUSE HFS+ mounter; parses UDIF (`UDIFResourceFile`, koly XML) and HFS+ volumes (`HFSVolume.h`, `hfsplus.h`). Inspected structure via `src/DMGDisk.{h,cpp}`, `src/ResourceFork.h`. The darling-dmg HFS+ B-tree reader is the strongest candidate for future read-only rootfs tooling, subject to GPL-3.0 compatibility (same license family as iDroid — fine).

## G. apple-oss-distributions/xnu

- URL: https://github.com/apple-oss-distributions/xnu — HEAD `f6217f891ac0` (main)
- **Branches/tags enumerated via `git ls-remote` (not assumed):** `rel/xnu-2422` branch exists; tags `xnu-2422.1.72`, `xnu-2422.90.20`, `xnu-2422.100.13`, `xnu-2422.110.17`, `xnu-2422.115.4`. **There is NO xnu-2423.\* anywhere** — the project brief's target kernel name "xnu-2423.10.71~1" does not exist in Apple's public distribution. Nearest public lineage for the iOS 7 era is xnu-2422.\* (OS X 10.9.x).
- Cloned tag `xnu-2422.115.4` (61 MB). Files inspected:
  - `bsd/hfs/hfs_format.h` (lines 661–695): `struct HFSPlusVolumeHeader` — field offsets used by `fwprep/fwprep/hfs.py` (signature@0, blockSize@0x28, totalBlocks@0x2C, freeBlocks@0x30; volume header at offset 1024).
  - `bsd/kern/syscalls.master` (718 lines): BSD syscall table (indirect syscall = 0, etc.) — ABI reference for the ikernel BSD layer.
- **Important negative finding:** the public xnu-2422 tree contains **no ARM64 backend** (`osfmk/mach/` has i386 only; no `osfmk/mach/arm/`). Apple first open-sourced arm64 XNU with xnu-3789 (macOS 10.13/iOS 11 era). Consequence: iOS 7.1.2 arm64 Mach-trap numbering must be derived from the firmware's own `libsystem_kernel.dylib` (disassembly of the dyld shared cache), not from public 2422 sources. Recorded as an open item for the ARM64 execution architecture document.
- License: APSL (APPLE_LICENSE) — reference-only, do not copy code into the GPL fork.

## H. Firmware metadata (ipsw.me) — verified live

- `https://api.ipsw.me/v4/device/iPhone6,1?type=ipsw` returns the exact build **11D257** (iPhone 5s GSM, board N51AP):
  - URL: `https://secure-appldnld.apple.com/iOS7.1/031-4821.20140627.ZhtJx/iPhone6,1_7.1.2_11D257_Restore.ipsw` (Apple's official CDN)
  - size 1,541,699,106 bytes; sha256 `ad508e4e1014db3ed46db71c0676802eecc1a4dd36fe81034649d904cb28eef7`; sha1 `d4b2280d210ec61c14a8c82ddde50d8da3b40e31`; md5 `e7cab6c20efcc63d4fc8957f04f161e0`; `signed: false` (expected — irrelevant for local compatibility use)
  - Note: the brief's endpoint form `ipsw.me/api/v4/...` returns 404; the working endpoint is `api.ipsw.me/v4/...`. fwprep tries both.
- theiphonewiki returned **HTTP 504 on every route for the whole session** — no key was taken from the wiki; instead the key quoted in the brief was validated empirically against the real firmware (stronger evidence; see TEST-REPORT).

## I. Apikun/idroid-legacy — target repository

- URL: https://github.com/Apikun/idroid-legacy — **exists, empty** (0 KB, default branch `main`, created 2026-12-11). No README, no license, no commits. All content in this delivery is the initial population.
