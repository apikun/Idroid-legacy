# Architecture Comparison — LightTouch vs iDroid (vs Un1box / HyperHLE / Darling)

Mandatory comparison per project brief §2.B. Every cell reflects files actually
inspected on 2026-12-11 (paths cited; SHAs in REPOSITORY-INSPECTION.md). No cell
is filled with assumptions; where a property was not verifiable it says so.

## Primary comparison table

| Area | iDroid (tiann/iDroid) — OUR BASE | LightTouch (blake-lucas/LightTouch) |
| --- | --- | --- |
| **CPU execution** | **Native ARM64.** Guest code runs on the host CPU; `svc #0x80` sites rewritten to a userspace fast-svc trampoline, residual traps via seccomp `SECCOMP_RET_TRAP` → SIGSYS (`kernel/entry.S`, `kernel/signals.cpp`, `docs/architecture.md`). No instruction emulation on the fast path; `isa_compat.cpp` traps unsupported instructions into software. | **Emulated.** QEMU TCG dynamic translation of ARMv6/ARMv7 guests; "there is no hardware virtualization of the guest CPU" (README §Performance). Cross-page chaining + indirect-branch caches are TCG speedups, not native execution. |
| **ARM64 support** | Yes — arm64/arm64e hosts; PAuth disabled, ISA-compat rewrites where the SoC lacks Armv8.3 features. | No — guests are ARMv6 (iPhone OS 1–4) and ARMv7 (iPhone 3GS…iPad); ARM64 not emulated. |
| **Firmware preparation** | `tools/fwprep` (Go + cgo LZFSE): downloads 3 IPSW members via HTTP byte ranges (resumable, ZIP-CRC verified), reads **AEA** archives, unpacks **APFS** System volume + OS cryptex, rebases dyld shared cache at slide 0, compiles IOKit registry from the device tree, builds Data volume state, injects launchd jobs. Targets iOS 27.2.1 (~11 GB). | `firmwarekit` (Rust workspace): downloads/prepares IPSW for iPod touch 2G…iPhone 5-class devices; decrypts img3/8900 components with KBAG keys, kernelcache `complzss`, ramdisks, rootfs via **vfdecrypt (encrcdsa)**. Catalog reaches "iPhone OS 1 to iOS 7". |
| **DMG handling** | AEA + APFS images (no classic DMG decryption path needed upstream). | Classic encrypted UDIF: detects `encrcdsa` magic, vfdecrypt with 36-byte key (AES-128+HMAC-SHA1, per-chunk HMAC-derived IV), outputs a UDIF; also handles unencrypted rootfs. |
| **Filesystem handling** | APFS volumes unpacked into a root directory; sparse APFS data disk image created with the firmware's own `newfs_apfs`. | HFS+-era images; prepared system never modified; per-device storage (`.itbase`-style). |
| **Syscall compatibility** | Full BSD layer (`bsd_*.cpp`), Mach traps, kqueue/kevent, pthread workqueue, sysctl; syscall number tables generated from XNU (`kernel/gen/`). Darwin ABI: x16 number, carry-flag error convention (`kernel/trap.cpp`). | Provided *inside the emulated guest* by the real iOS kernel running under QEMU — no syscall translation layer exists (the emulator supplies hardware, not Darwin semantics). |
| **Mach IPC** | Implemented in `kernel/ipc.cpp` (2,505 lines): ports, rights, messages, port sets, MIG to kernel objects; state shared across forked processes via a shared-memory arena. | N/A (guest kernel provides its own). |
| **Graphics** | Metal → Vulkan (`reims-vgpu`, `metal2vulkan`) on Adreno; CPU-rendered CoreAnimation fallback; presented via AHardwareBuffer, no copy. | QEMU emulated hardware + "faster OpenGL ES path" in the fork; guest uses its own (iOS ≤ 6) graphics stack; Android UI in Kotlin. |
| **Android integration** | App is "the phone": ikernel + fwprep as `lib/arm64/` native libs; fork-based processes inside the app sandbox; display/touch/sensors/audio/haptics/battery links; phantom-process-limit workaround; no root. | Android APK (Kotlin, Android 10+) is the main test platform: touch, tilt, audio, internet-in-iOS, IPA installs, Legacy Store. Runs inside an ordinary app too. |

## Additional references (abridged, same evidence rules)

| Area | Un1box (KlugKlugTG/Un1box) | HyperHLE-Reborn (KlugKlugTG/HyperHLE-Reborn) | darling / darling-dmg (darlinghq) |
| --- | --- | --- | --- |
| Nature | Fork of LightTouch (verified via repo metadata `parent`), own Android package; engine + preparer unchanged. | Fork of HyperHLE ← **touchHLE**: high-level *app* emulator; reimplements UIKit/Foundation etc.; never boots iOS. | Darwin userspace on desktop Linux (syscalls, Mach via its own layer); darling-dmg mounts HFS+ via FUSE. |
| CPU | QEMU TCG (ARMv6/v7). | ARMv6 interpreter inside touchHLE (apps only). | Runs compiled Darwin binaries natively on x86-64/arm64 Linux hosts. |
| ARM64 | No. | No. | Host-side arm64 exists, but ABI is modern macOS, not iOS 7. |
| Firmware | Same as LightTouch (catalog to iOS 7; iPhone 5 iOS 10.3.4 "experimental"). | None (apps only, no IPSW boot). | None. |
| Reusable for us | Firmware preparation reference (same vfdecrypt pipeline); python test-harness conventions. | GLES/EAGL/CoreAnimation compatibility ideas for the future graphics bridge; MPL-2.0. | darling-dmg HFS+ B-tree reader design; BSD syscall coverage map. Not iOS-7-specific. |

## Decision record

1. **ikernel stays the compatibility layer** (brief §B rule 5): the native-ARM64
   seccomp design of tiann/iDroid is the only inspected architecture that
   matches the project's execution model; LightTouch's TCG engine is
   architecturally excluded (brief: "Do not adopt its ARMv7 execution
   architecture", "no QEMU dependency for ordinary guest CPU execution").
2. **fwprep7 is a separate implementation**, not a copy of either upstream:
   upstream iDroid's fwprep targets AEA/APFS and cannot read iOS 7.1.2; the
   encrcdsa/vfdecrypt algorithm was re-implemented in Python from the
   LightTouch port of vfdecrypt.c (GPL-2.0+; we keep licensing compatible with
   GPL-3.0 and cite rather than vendor, until the maintainers decide about
   vendoring Rust code).
3. **Nothing from HyperHLE's execution side** is adopted (ARMv6 interpreter,
   app-level HLE); its GLES/EAGL work remains a reading reference for the
   graphics milestone.
4. **XNU 2422 lineage is the ABI reference** (with the documented limitation
   that Apple's public 2422 tree has no ARM64 backend — see
   ARM64-EXECUTION-ARCHITECTURE.md for how the iOS 7 arm64 ABI will be pinned).
