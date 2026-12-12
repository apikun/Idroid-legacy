# Milestones 3 and 4 — architecture: the BSD layer, signals and Mach IPC

Status: implemented and exercised under `qemu-aarch64` with synthetic guests
and with the real iOS 7.1.2 dyld (see
[reports/milestone-3-4-evidence.json](reports/milestone-3-4-evidence.json) and
[TEST-REPORT-MILESTONE-3-4.md](TEST-REPORT-MILESTONE-3-4.md)).
The roadmap text for these milestones was not on disk, so the split below was
assumed: **Milestone 3 = ikernel core** (syscall interception, Darwin BSD
layer, process/thread model, signals) and **Milestone 4 = Mach IPC + dyld
start-up**.

## 1. Execution model

ikernel is a static ARM64 Linux program. Under it, guest code runs **natively
on the CPU** — there is no interpreter. Three pieces of assembly
(`ikernel/src/arch_aarch64.S`) make that work:

- `ik_enter_guest(kt, pc, sp, tp)` puts the kernel thread pointer into x18
  (Darwin reserves x18 as the platform register, so no iOS user code uses it),
  sets the guest thread pointer in `tpidr_el0`, and jumps to the guest entry.
- `ik_enter_thread(kt, pc, sp, regs[6])` does the same for a newly created
  guest thread running on its own host pthread.
- `ik_host_signal_entry` is the shim the Linux kernel calls for every host
  signal: it saves the guest thread pointer, installs the kernel thread
  pointer (kernel C code uses musl TLS for its mutexes), calls
  `ik_host_signal_c`, and restores the thread pointer on the way out.

## 2. Syscall interception

Guest binaries are arm64 Mach-O images mapped by `macho/` at their preferred
addresses. Before entering the guest, every `svc #0x80` site in executable
segments is rewritten to `brk #0x80` (a fixed 32-bit word). A guest syscall is
therefore a **host SIGTRAP**:

1. Linux delivers SIGTRAP to `ik_host_signal_entry`.
2. `ik_host_signal_c` reads the instruction at the saved pc; `d4201000`
   (brk #0x80) means syscall, everything else is a real fault.
3. For a syscall, the Linux ucontext is unpacked into a `GuestFrame` (800
   bytes: x0–x30, sp, nzcv, guest tp, v0–v31, fpsr/fpcr and a resume pc),
   `x16` is the Darwin syscall number, `ik_dispatch` routes it — negative
   numbers to `ik_mach` (Mach traps), 1–511 to `ik_bsd` — and the Linux
   context is rewritten so execution resumes at pc+4 with the result in x0 and
   the BSD carry flag (nzcv bit 29) set from the kernel's errno.

A shared-trampoline fast path (rewrite `svc` to a branch) was designed and
**shelved**: a shared trampoline entered by `bl` destroys the guest's lr, and
one entered by `b` cannot know the return address. The exception path costs a
signal round trip per syscall, which is acceptable for this milestone.

Every syscall is traced as one JSON line (`--trace FILE`), and the process
summary line at exit counts BSD calls, Mach traps, faults, delivered signals
and unimplemented numbers.

## 3. The BSD layer (Milestone 3)

`ik_bsd.cpp`, `ik_bsd_files.cpp`, `ik_signal.cpp` implement the numbers
recovered from the 11D257 firmware in Milestone 2. Translation is generated
into `abi_tables.h` (`scripts/gen_abi_tables.py` from xnu-2422.115.4 headers):
Linux→Darwin errno, `kern_return_t`, `mach_msg` result codes, the Mach traps,
337 BSD numbers and the Linux/Darwin signal map (Linux 10→Darwin SIGUSR1 30,
16→10, 17→20, 18→19, 19→17, 20→18, 23→16, 29→23, 30→15, 31→12 and so on).

- **Files and identity**: open/close/read/write/pread/pwrite with
  root-sandboxed paths, stat64/lstat64/fstat64 (128-byte Linux stat packed
  into Darwin's 144-byte `stat64`), getdirentries64 with Darwin's dirent
  layout (namelen in the high byte of d_fileno), xattr calls, fcntl
  (F_GETPATH, F_PREALLOCATE, F_FULLFSYNC and the no-op fcodes), getrlimit,
  csops, issetugid, getpid/getuid family with the iOS identity (pid 1,
  uid 501 mobile).
- **Memory**: mmap/munmap/mprotect/madvise/msync over a `Regions` registry;
  every pointer the guest hands the kernel is validated against it. MAP_FIXED
  is refused outside the guest window [0x100000000, 0x400000000) and over any
  host mapping that is not registered guest memory, which protects the kernel
  itself (`ik_world_protect_kernel` also marks its own file mappings, heap and
  stack).
- **Threads**: the libpthread-105 contract — `bsdthread_register` records
  `thread_start`, `start_wqthread`, `pthreadsize` and the dispatch-queue
  offset; `bsdthread_create` fast path allocates a guard page, the requested
  stack and the pthread structure at its top, returns the pthread pointer as
  `pthread_t`, and starts a host pthread that enters
  `thread_start(self, kport, fun, arg, stacksize, flags)`; `bsdthread_terminate`
  unregisters the stack (pages are intentionally left mapped — see
  limitations), returns the thread's kernel port and signals the join
  semaphore. `thread_selfid` returns the per-thread id. `workq_*` and the
  `psynch_*` family return ENOTSUP.
- **Signals**: `sigaction` stores the Darwin `__sigaction` (handler, tramp,
  mask, flags); `kill`/`__pthread_kill` post pending bits; delivery happens at
  the next syscall return (`ik_check_signals`). `ik_deliver_signal` builds a
  Darwin `ucontext64`/`mcontext64`/`siginfo` triple on the guest stack,
  enters the handler with (sig, info, uc) and the registered trampoline in lr;
  the trampoline ends in `sigreturn` (184), which copies the machine context
  back into the frame. Host faults (SIGSEGV/SIGBUS/SIGILL/SIGFPE) are mapped
  to Darwin numbers and delivered as real signals — the guest handler sees the
  faulting pc and may resume past it. SIG_IGN on a fault-type signal is forced
  to the default action, which terminates with 128+signal and a trace record.

## 4. Mach IPC (Milestone 4)

`ik_ipc.cpp`/`ik_ipc_msg.cpp` implement a single-task port namespace:
names are a 24-bit index with an 8-bit generation, rights are SEND, RECEIVE,
SEND_ONCE, PORT_SET and DEAD_NAME with a type mask of `1 << (right+16)`,
queues hold MACH_PORT_QLIMIT_DEFAULT (5) messages with per-send timeouts, a
send-once right is consumed by its send, a port whose receive right dies
becomes a dead name, and sets are member lists. The message layer
(`ik_mach.cpp`) implements `mach_msg` send and receive: headers are rewritten
at receive time (local port, sequence number, size including the 8-byte
trailer), MAKE_SEND/MAKE_SEND_ONCE in `msgh_bits` create the right from a
receive right and move it with the message, port-array descriptors are
translated into receiver names, and out-of-line data is copied at send time
and mapped into the guest afresh at receive. Semaphores are ports claimed by
their first semaphore operation (a documented single-task simplification) or
created by the kernel-private `IK_MPO_SEMAPHORE` flag on
`mach_port_construct`. The traps cover self/reply ports, VM
allocate/deallocate/protect/map, port allocate/destroy/deallocate/mod_refs/
move_member/construct/destruct, the semaphore family, `clock_sleep`,
`mach_timebase_info` (125/3, the A7 ratio — an assumption, not measured) and
`mach_wait_until`.

## 5. The dyld contract (Milestone 4, partial)

`ik_world.cpp` builds the dyld-210 stack contract (sp[0] = mach header when
booting dyld, then argc/argv/env/apple and the string area) and maps the dyld
shared cache file: the `dyld_v1` header's three mappings are placed
read-executable / read-write / read-only at 0x180000000 exactly as the cache
demands, and `shared_region_check_np` (294) reports the base so libsystem code
can find it. What is **not** implemented yet is the real boot path: entering
dyld through the cache's `dyldInCacheEntry` with an app image at sp[0]. The
`--dyld` test mode therefore feeds dyld itself as the app image; real dyld
runs its boot code, allocates ports, reads /dev/random for its UUIDs, prints
its own diagnostics (`dyld: missing LC_DYLD_INFO load command` — the dyld
slice genuinely has no LC_DYLD_INFO, verified by walking its 14 load
commands) and halts. That is the honest boundary of this milestone.

## 6. What the real-firmware run proved

With the rootfs key from the user, fwprep decrypted the 11D257 rootfs and the
arm64 dyld shared cache was extracted. Real dyld-210.2.3 executed about
125 KB of its own code through the kernel, calling `task_self_trap`,
`mach_reply_port`, `thread_selfid`, `open`/`read`/`close` on /dev/random,
`issetugid`, `fstat64` and `write` — the kernel's syscall interception,
Mach namespace and file layer all behaved against a genuine Apple binary.
The remaining gap to a full dyld boot is the cache-entry boot path and the
launchd-facing Mach messages dyld sends next.
