# ARM64 Execution Architecture (DRAFT 1 — mandatory before Milestone 2)

> **Superseded in part by Milestone 2 measurements.** The seven open items below
> were written before any firmware was read. Items 1 (syscall numbering) and 3
> (entry-point mechanism) are now **closed by measurement**, and item 1's
> expected encoding was **wrong** — see §7. The current architecture is
> [docs/ARCHITECTURE-MILESTONE-2.md](docs/ARCHITECTURE-MILESTONE-2.md).

**Status: DRAFT.** This document satisfies the brief's requirement that an
explicit architecture document exists *before Milestone 2 implementation
starts*. It is grounded in files actually inspected (cited by path), and it
separates **verified facts** from **open items that must be pinned by
experiment against the real iOS 7.1.2 firmware**. No claim below is presented
as working code that has not been compiled or tested.

## 1. Execution model (fixed by the brief)

Native ARM64 execution of iOS 7.1.2 user space on ARM64 Android. No ARMv7
translation, no QEMU on the guest-CPU path. "ikernel" (userspace kernel)
supplies Darwin semantics on top of Linux. This is exactly the tiann/iDroid
model, evidenced by `kernel/entry.S`, `kernel/trap.cpp`, `kernel/signals.cpp`,
`docs/architecture.md` (see REPOSITORY-INSPECTION.md).

## 2. Verified mechanism facts (from tiann/iDroid @ 8c9e2b68)

1. **Trap path.** Guest `svc #0x80` is intercepted two ways:
   - *Fast path:* the `svc #0x80` instruction sites inside the guest's
     `libsystem_kernel` and `dyld` are rewritten to jump to a userspace
     trampoline (`idroid_fast_svc_entry`, `kernel/entry.S`) that builds a
     `ucontext_t`, switches TPIDR_EL0/x18 between the guest and host worlds,
     and calls the C dispatcher. >99% of traps bypass seccomp entirely
     (`kernel/loader.cpp` line 454 comment).
   - *Catch-all:* a seccomp BPF filter keyed on `seccomp_data.instruction_pointer`
     (guest address range → `SECCOMP_RET_TRAP`, else ALLOW), installed with
     `SECCOMP_SET_MODE_FILTER` + `SECCOMP_FILTER_FLAG_TSYNC`
     (`kernel/signals.cpp:697`). SIGSYS handler recovers the Darwin syscall.
2. **Darwin arm64 ABI** (observed in `kernel/trap.cpp`): syscall number in
   **x16**; arguments x0–x7 (+x4 stack form for indirect); **mach traps arrive
   as negative numbers**; ARM time traps −3/−4; platform call number
   0x80000000; BSD errors return errno in x0 **with the carry flag set**
   (pstate bit 29); success returns x0 (+x1) and clears carry.
3. **World-switch invariants:** x18 = guest thread pointer in guest world,
   Android shadow-call-stack in host world; TPIDR_EL0 = guest `ThreadHost*` in
   guest world, bionic TLS in host world (`kernel/entry.S` header comment).
   q0–q31 preserved across dispatch.
4. **Process model:** one Linux process per iOS process (fork), kernel state
   (ports, messages, process table, IOSurfaces, memory entries) in a single
   shared-memory arena (`docs/architecture.md`).
5. **Feasibility anchor:** Linux/arm64 routes *any* EL0 `svc` into the syscall
   path with the number from x8 — iDroid's filter only needs the instruction
   pointer to classify guest vs host, which is possible only because the
   kernel does not reject `svc #0x80` outright. This is a **verified,
   in-production** fact on Android (the project ships as an APK), not an
   assumption.

## 3. What changes for iOS 7.1.2 (iPhone6,1 / A7)

| Area | iOS 27 (upstream) | iOS 7.1.2 (ours) | Consequence |
| --- | --- | --- | --- |
| CPU features | arm64e, PAuth, LSE, RCpc | **armv8.0** A7: no PAuth, no LSE, no RCpc | `isa_compat.cpp` complexity mostly *disappears*; no PAuth disabling needed |
| Shared cache | modern format, rebased at slide 0, thread-ptr rewrites, codePatches | iOS 7 dyld shared cache (dyld-210 era) — different header/layout, **no codePatches** | New cache parser/patcher in fwprep7 or ikernel |
| Mach-O | modern load commands, chained fixups | `LC_SEGMENT_64`, `LC_LOAD_DYLIB`, `LC_LOAD_DYLINKER`, `LC_MAIN` (or `LC_UNIXTHREAD`), classic symbol tables + two-level binding | loader.cpp adaptation; verify entry-point mechanism per binary (brief §3.2) |
| Code signing | modern provisions | iOS 7 AMFI + CS_KILL/-enforcement semantics; firmware binaries are signed but our environment reimplements validation policy | codesigning.cpp adaptation; explicit design needed |
| XNU reference | xnu-10063-era | **xnu-2422 lineage** — public 2422 tree has **no ARM64 backend** (verified: `osfmk/mach/` i386-only in xnu-2422.115.4) | iOS 7 arm64 syscall/trap numbers must be extracted from the firmware's `libsystem_kernel.dylib` / dyld shared cache, not from public sources |
| Graphics | Metal→Vulkan | OpenGL ES 2.0/3.0 + IOKit IOMobileFramebuffer/IOGPU-predecessor era | separate graphics milestone; no Metal path |
| Sandbox/app | Android app with phantom-process limits | same | reuse |

## 4. Open items that must be pinned by experiment (each with its method)

1. **iOS 7.1.2 arm64 syscall number bases and tables.** Method: extract
   `libsystem_kernel.dylib` from the decrypted rootfs (`usr/lib/system/`), find
   `svc #0x80` sites, recover the BSD (expected `0x2000000 + n` from
   `xnu-2422.115.4 bsd/kern/syscalls.master`, which we cloned) and mach trap
   numbering (expected negative indices per iDroid's trap.cpp, but the iOS 7
   mach table itself must come from the binary — public 2422 has no arm64
   traps.h). Deliverable: generated `fwprep7`-style table + a test that boots a
   trivial guest function.
2. **dyld 210-era shared cache validity under slide-0 rebase.** Method: parse
   `System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64` from the
   extracted rootfs; verify against iOS 7 dyld sources (apple-oss-distributions
   `dyld-210.4.x`? — confirm exact version from the firmware); then attempt the
   upstream slide-0 rebase procedure.
3. **Entry-point mechanism per binary.** iOS 7 executables use `LC_MAIN` or
   `LC_UNIXTHREAD`; the loader must support both (brief §3.2 explicitly forbids
   assuming one). Method: parse every Mach-O in the extracted rootfs (a script
   over ~49k files is feasible offline) and tabulate.
4. **Linux/arm64 seccomp TSYNC availability on target Android kernels.** iDroid
   requires Linux 5.13+ for its modern path; iOS 7 userspace needs less, but
   TSYNC (4.2+) and SECCOMP_RET_TRAP are floor requirements. Method: a 30-line
   probe program shipped in `tests/` for device runs (blocked until device
   access).
5. **Signal translation set** (SIGSYS/SIGSEGV/SIGBUS/SIGILL/SIGTRAP/SIGABRT —
   brief §3.6): map Darwin signal numbers (xnu-2422 `bsd/sys/signalvar.h` is
   present in the public tree) to Linux; synchronous faults must carry guest
   register state for diagnosis — reuse upstream `trap.cpp` logging.

## 5. Decision requests for the repository owner

1. Confirm GPL-3.0 for the fork (iDroid upstream is GPL-3.0; LightTouch
   references GPL-2.0+; a mixed binary must be GPL-3.0-compatible — vendoring
   Rust firmwarekit code would keep GPL terms).
2. Confirm that "ikernel" is forked/derived from upstream iDroid's kernel/
   (recommended: retain git history or clear attribution) vs clean-room —
   affects how much of `kernel/` we can carry over verbatim.

## 6. Explicitly out of scope of this draft

- Any claim that the above compiles/runs on Android — none of it does yet;
  nothing in Milestone 2 may be marked TESTED until it runs on real hardware
  with real iOS 7.1.2 binaries.
- CPU emulation of any kind (forbidden by the brief unless a technical
  requirement is demonstrated — none has been).


## 7. Milestone 2 outcome against these open items

| # | Open item | Outcome (measured on 11D257) |
| --- | --- | --- |
| 1 | syscall number bases | **Closed, and the guess was wrong.** BSD numbers are plain 1…455 in x16, not `0x2000000 + n`; mach traps are negative (−3…−89). 400 `svc` sites in `libsystem_kernel`, 399 resolved. 251 numbers corroborated by the public master, 86 land on `nosys` slots (iOS 7 has calls the 2422 master lacks). |
| 2 | dyld-210 shared cache under slide | Partly closed: the cache *format* is fully mapped (702 images, 3 mappings, base 0x120000000) and images can be extracted; the slide/rebase procedure is still **BLOCKED** on a device. |
| 3 | entry-point mechanism per binary | **Closed.** 303 executables use `LC_MAIN`, `dyld` alone uses `LC_UNIXTHREAD`, 476 images have no entry. The loader supports both and is tested on both. |
| 4 | seccomp `TSYNC` availability | Still **BLOCKED** — no device. The probe program and acceptance criteria are in `docs/TEST-REPORT-MILESTONE-2.md` §6. |
| 5 | signal translation set | Not started; the mapping table and the "record registers before deciding" rule are specified in `docs/ARCHITECTURE-MILESTONE-2.md` §6. |
| 6 | decision requests (licence, vendoring) | Still open for the repository owner; no upstream code has been vendored, which keeps both options available. |
