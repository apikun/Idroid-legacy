# Milestones 5 and 6 — test report

Date: 2026-12-12. Branch `milestones-5-6`. Raw evidence:
[reports/milestone-5-6-evidence.json](reports/milestone-5-6-evidence.json).
Every number below was re-read from the artifacts by the verification steps at
the end.

## 1. Environment

- Repository `apikun/Idroid-legacy`, branch `milestones-5-6` (on top of the
  pushed `milestones-3-4` / `main` at 919f8ad).
- Kernel: `ikernel/ikernel`, static ARM64 musl ELF
  (`python3 -m ziglang c++ -target aarch64-linux-musl -static -O1
  -ffixed-x18 -fno-stack-protector -fno-exceptions`).
- Emulator: `qemu-aarch64` 11.1.4 (rebuilt from source in the M3/M4 session;
  binary kept at `work/qemu-aarch64.keep`).
- Firmware re-acquired this session: IPSW re-downloaded and checksum-verified
  (sha256/sha1/md5 all ok), rootfs key re-fetched from theapplewiki and
  re-validated by the decrypt quick check (`koly_trailer=true`,
  `head_nonzero_ratio=0.9668` — identical to the previous session's values),
  HFS+ volume extracted, and `/usr/lib/dyld`, `/sbin/mount`, `/bin/launchctl`
  pulled out with `fwprep hfs-extract`.

## 2. Regression — all green

`ikernel/tests/ik_ipc_test` (host): ALL PASS. Guest tests under
`qemu-aarch64`, exit codes read from the shell and the trace summaries:

| Test | Exit | Trace summary |
| --- | --- | --- |
| `t_probe` | 7 | exit |
| `t_mach` | 42 | exit |
| `t_signal` | 51 | exit |
| `t_thread` | 61 | 8 syscalls, 0 faults |
| `t_pthread` (new) | 71 | 24 syscalls, 0 faults |

## 3. Milestone 5 — real dyld boots real apps

Boot line:
`qemu-aarch64 ./ikernel/ikernel --dyld-file work/firmware/dyld --cache
work/firmware/dyld_shared_cache_arm64 [--trace ...] work/firmware/apps/mount`

### 3.1 What works (verified from traces and dyld's own output)

- dyld-210.2.3 boots from its own mapped file, adopts the mapped cache via
  `shared_region_check_np` (the indirect `syscall(294)`), and for `mount`
  performs the **full link-edit of the real app**:
  `DYLD_PRINT_BINDINGS` shows every bind resolving
  (`mount:0x100004000 = libsystem_c.dylib:___stack_chk_guard *0x100004000 =
  0x191050098`, `___stderrp`, `_optarg`, `_optind`, `_sys_siglist`,
  `dyld_stub_binder`).
- `mount` reaches the libSystem initializer chain (dyld prints libc++, libobjc,
  then libSystem.B) after 212 syscalls at the furthest run: MIG host_info
  (both flavors), `sysctl` usrstack, the hidden `thread_set_tsd_base`,
  `bsdthread_register`, `mach_vm_map` for the pthread TSD, the malloc nano
  zone's 8 MiB `mach_vm_map` (mask 0x7fffff), semaphore/MIG traffic.
- `launchctl` resolves its **entire 37-image dependency graph from the cache
  in memory** — `DYLD_PRINT_LIBRARIES` lists CoreFoundation, IOKit, libedit,
  libSystem.B and every `/usr/lib/system/libsystem_*.dylib`.

### 3.2 Kernel fixes proven by these runs

Each fix below was driven by a concrete trace failure and re-verified by the
boot progressing further:

1. `host_info` flavor 5 (HOST_PRIORITY_INFO) — the values xnu-2422
   `osfmk/kern/host.c` fills; without it libpthread's `__pthread_init`
   `PTHREAD_ABORT`s (the first M5 blocker, `libsystem_c+0x628a8`).
2. MIG 206 `host_get_io_master` (client sleep-retry loop aborted without it),
   207 `host_get_clock_service`, 202 `host_page_size`.
3. task.defs MIG 3418 `semaphore_create` — the libSystem initializer uses the
   MIG route, not the trap (40-byte complex message).
4. `__sysctl` (202) with the real mibs (KERN_USRSTACK64=59, KERN_SAFEBOOT=66,
   CTL_HW set) from xnu-2422 `bsd/sys/sysctl.h`.
5. The hidden arm64 `thread_set_tsd_base` syscall (`w16=0x80000000`),
   matched before the mach-trap sign extension; the guest's live
   `tpidr_el0` changes because the signal-entry path reloads `kt->guest_tp`.
6. VM traps renumbered to the arm64 table (-12/-14/-15); pthread's
   `mach_vm_map` was previously answered by nothing (return 46).
7. `__pthread_kill` by kernel port name (real libpthread passes the port).
8. **A real dispatch bug**: `mprotect`/`madvise`/`msync` broke out of the
   switch into the "unimplemented → ENOSYS" tail, so every mprotect the guest
   issued returned errno 78. `mount`'s boot depth jumped from 99 to 212
   syscalls when fixed.

### 3.3 Where the real-app runs stop (honest status)

- `mount`: abort inside libSystem.B's initializer — an objc `NXHashTable`
  read with a corrupted bucket pointer (0x70) on the msgSend path
  (libobjc+0x4680, `far=0x60`, x0 overwritten to 0 in the walk). The
  corruption source is not yet localized; the commpage pointer rewrite was
  ruled out by count (60 sequences, matching the M2 survey), and the mprotect
  bug above was ruled out by the re-run.
- `launchctl`: after the full 37-image cache-resident load, dyld-210 fails to
  short-circuit a **re-reference of an already-loaded cache dylib**
  (`loadPhase5load`'s `findInSharedCacheImage` + `machHeader()` match) and
  aborts with `Library not loaded: /usr/lib/system/libsystem_malloc.dylib /
  Referenced from: /usr/lib/system/libcache.dylib / Reason:` (empty). The
  rollback unmaps the app segments; the kernel refused the 4 GiB
  `__PAGEZERO` munmap with EINVAL but the segment munmaps are user-visible
  guest memory and landed.

## 4. Milestone 6 — psynch synchronization

`t_pthread` (exit 71, 24 syscalls, 0 faults) drives the libpthread-105.1.4
protocol by hand across two real guest threads:

1. A takes the mutex (CAS: lgen 0x80+0x100 with E|K, IBIT init), creates B via
   `bsdthread_create`.
2. B records contention (CAS lgen+INC), sets the handshake, and blocks in
   `psynch_mutexwait` (301).
3. A drops exactly like `__mtx_droplock` (ugen+INC, K|E cleared, tid word
   zeroed) and calls `psynch_mutexdrop` (302); B wakes, `__mtx_updatebits`
   re-CASes the bits and takes the tid word (verified non-zero by A).
4. B runs a 200 ms `psynch_cvwait` (305) with nobody signaling: it must return
   -1 with errno 60 (ETIMEDOUT) — verified.
5. B signals the cv (304); A's infinite cvwait wakes with return 0 and sees
   the handshake payload.
6. B and A exercise the rw locks (306/307/308): a writer pass and a reader
   pass, all returning non-error generations.

## 5. Verification steps

- Exit codes: read from the shell after each run and cross-checked against the
  trace `summary` rows (`71 exit` for t_pthread with `via_brk: 24,
  faults: 0`).
- The MIG replies were verified against the xnu-2422 sources fetched from the
  same tag as the M2 notes (`osfmk/kern/host.c`, `osfmk/mach/host_info.h`,
  `osfmk/mach/task.defs` routine order for id 3418, `osfmk/mach/syscall_sw.h`
  lines 86-89 for the VM trap numbers).
- `libcache.dylib`'s presence in the cache and its exact LC_LOAD_DYLIB paths
  were parsed from the cache file to confirm the launchctl failure is a dyld
  bookkeeping issue, not a missing image.
- The abort-site disassembly (capstone) and the crash stack words were
  resolved image-by-image using the cache's own image table.

## 6. Honest status

Milestone 5's kernel-side boot surface is implemented and exercised by real
firmware code; the last mile (real dyld cache re-reference + one heap
corruption during libSystem init) is documented with traces and hypotheses but
not yet fixed. Milestone 6's psynch layer is implemented per libpthread's own
protocol description and passes its contended guest test; real-libpthread
exercise through the M5 boot path remains pending on M5's last mile.
