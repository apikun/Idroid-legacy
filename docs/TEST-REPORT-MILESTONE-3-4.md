# Milestones 3 and 4 — test report

Date: 2026-12-12. Branch `milestones-3-4`. Raw evidence:
[reports/milestone-3-4-evidence.json](reports/milestone-3-4-evidence.json).
Every number below was re-read from the artifacts by the verification steps
listed at the end.

## 1. Environment

- Repository `apikun/Idroid-legacy`, branch `milestones-3-4`.
- Kernel: `ikernel/ikernel`, static ARM64 musl ELF, built by
  `make -f ikernel/Makefile ikernel/ikernel`
  (`python3 -m ziglang c++ -target aarch64-linux-musl -static -O1
  -ffixed-x18 -fno-stack-protector -fno-exceptions`).
- Emulator: `qemu-aarch64` rebuilt from source (qemu 11.1.4,
  `--static --disable-system --target-list=aarch64-linux-user`).
- Firmware: `iPhone6,1_7.1.2_11D257_Restore.ipsw` downloaded and checksum
  verified by fwprep; rootfs decrypted with the key from the wiki key page
  (head/tail validation passed, head non-zero ratio 0.9668); HFS+ volume
  extracted (header ok, 4096-byte blocks, 8340 chunks); the real
  `dyld-210.2.3` (482,352-byte fat file) and the 373 MB
  `dyld_shared_cache_arm64` were extracted with `fwprep hfs-extract`.

## 2. Host unit tests — PASS

`ikernel/tests/ik_ipc_test` (host g++, the portable namespace code):
19 checks, **ALL PASS**. It proves receive/send/send-once rights, message
queuing with sequence numbers starting at 0, `MACH_SEND_INVALID_DEST` for an
unused name, send-once consumption, semaphore signal/wait/timeout, port sets
with member insert/extract, and that `destroy` leaves a dead name behind.

## 3. Guest integration tests under qemu-aarch64 — 4/4 PASS

Each guest is a freestanding arm64 Mach-O built with
`python3 -m ziglang cc -target aarch64-macos -nostdlib`; the kernel maps it,
rewrites its `svc #0x80` sites to `brk #0x80`, and the guest exercises the
Darwin ABI directly.

| Test | Exit | Verdict | What it proves |
| --- | --- | --- | --- |
| `t_probe` | 7 | PASS | load, patch, syscall interception, write to fd 2, exit |
| `t_mach` | 42 | PASS | reply port, `mach_msg` MAKE_SEND self-send round trip (payload, local port, seqno 0 then 1), `MACH_SEND_INVALID_DEST`, semaphore construct/signal/wait, `mach_timebase_info` 125/3, port allocate+destroy |
| `t_signal` | 51 | PASS | sigaction, kill(self), handler entered through the registered trampoline with a Darwin ucontext, sigreturn restores registers/flags, host SIGSEGV delivered as Darwin SIGSEGV with the handler resuming past the faulting store, SIG_IGN drops |
| `t_thread` | 61 | PASS | bsdthread_register/create (guard+stack+pthread allocation), the worker thread runs guest code and makes syscalls, join via a constructed semaphore, bsdthread_terminate, thread_selfid |

All four exit codes were produced by the kernel's own `exit_group` handler and
are recorded in the JSONL traces (`/tmp/<test>.trace.jsonl` in the runs; the
`scripts/run_guest.sh` helper reproduces them).

## 4. Real firmware: dyld-210.2.3 — partial, strong evidence

`qemu-aarch64 ./ikernel/ikernel --dyld firmware/dyld` boots the real Apple
dyld:

- 14 traced kernel calls: `task_self_trap`, `mach_reply_port`,
  `thread_selfid`, one unknown trap (0x80000000, ENOSYS, dyld continued),
  two `open`/`read`/`close` cycles on **/dev/random** (its UUID entropy),
  `issetugid`, `fstat64(2)`, and two `write(2, …)` calls.
- dyld executed roughly 125 KB of its own arm64 code (entry 0x120001010,
  last fault 0x12001f000) — through the interception path, the port
  namespace and the file layer, all against a genuine Apple binary.
- dyld printed its own diagnostics to stderr:
  `dyld: missing LC_DYLD_INFO load command`, then halted (SIGTRAP, rc=133).

The halt is **expected in this mode**: `--dyld` passes dyld itself as the app
image, and the dyld slice carries no LC_DYLD_INFO (all 14 load commands were
walked and listed). Real hardware never does this — the kernel maps the app
and enters dyld through the shared cache's `dyldInCacheEntry`, which is the
remaining piece of the M4 boot path.

## 5. Bugs found and fixed during testing

1. **macho.cpp mapping plan** used page-rounded filesize, leaving BSS beyond
   the file data unmapped (dyld's `__DATA` vmsize 0x38000 vs filesize
   0x4000) — fixed to map the full vmsize.
2. **guest syscall argument macro** (`_PAD6`) collapsed all arguments to one
   zero — the probe's syscalls ran with x0=0; fixed with a comma-swallowing
   `_SIX_G`.
3. **Linux signal-frame offsets**: register block at 184, sp 432, pc 440,
   pstate 448, fpsimd at 464 — determined empirically from a ucontext dump,
   not from glibc's layout.
4. **frame_to_ucontext wrote the restored pstate at u+0** instead of u+448,
   so the kernel's leftover carry flag (C=1 from kernel C code) survived into
   every guest syscall and every BSD call looked failed; also wrote
   fpsr/fpcr as single bytes — fixed with proper 32-bit stores.
5. **mcontext lr/pc swap in signal frames**: delivery must record
   `lr = x30 (tramp)` and `pc = ret_addr (handler)`; sigreturn must restore
   `x30 = mc.lr` and resume at `mc.pc`.
6. **carry flag not set in the frame** after dispatch (the deleted asm
   trampoline used to do it) — `ik_syscall_from_frame` now sets/clears
   nzcv bit 29 from the kernel errno.
7. **thread signal mask**: musl's thread start keeps SIGTRAP in the child's
   mask and a blocked synchronous SIGTRAP is fatal under qemu — `thread_host`
   and `ik_main` clear the mask before entering the guest.
8. **mach_msg MAKE_SEND with an invalid destination** now returns
   `MACH_SEND_INVALID_DEST` (xnu semantics), and received `msgh_size`
   includes the trailer.

## 6. Verification steps

- Host unit test exit code 0 (`./ikernel/tests/ik_ipc_test`).
- Each guest's exit code read from the shell and from the trace summary line.
- The dyld trace JSON parsed and every entry re-checked (14 calls).
- `fwprep` decrypt report: `koly_trailer=true`, `head_nonzero_ratio=0.9668`.
- Shared cache header parsed: magic `dyld_v1   arm64`, 3 mappings at
  0x180000000 / 0x18e34c000 / 0x191070000 with r-x/rw-/r-- protections.
- The dyld slice's 14 load commands walked in the raw bytes to confirm the
  absence of LC_DYLD_INFO (commands 0x19, 0x19, 0x2, 0xb, 0xf, 0x1b, 0x25,
  0x2a, 0x5, 0x1e, 0x26, 0x29, 0x1d, 0x19).

## 7. Honest status

Milestone 3 (BSD layer, threads, signals) is implemented and passes its guest
tests. Milestone 4 (Mach IPC) is implemented and passes its guest tests and
the real-dyld traps seen so far; the dyld cache-entry boot path and the
launchd-facing messages are future work. Trap numbers beyond -26/-28/-24 and
the arm64 `mcontext64` layout remain **unverified against the firmware** —
they follow the M2 notes and the xnu-2422 headers, and the real dyld run only
exercised a handful of them.
