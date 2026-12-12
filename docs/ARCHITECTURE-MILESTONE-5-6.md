# Milestones 5 and 6 — architecture: real-app boot and pthread synchronization

Status: implemented and exercised under `qemu-aarch64` against the real
iPhone6,1 iOS 7.1.2 firmware artifacts. Evidence:
[reports/milestone-5-6-evidence.json](reports/milestone-5-6-evidence.json) and
[TEST-REPORT-MILESTONE-5-6.md](TEST-REPORT-MILESTONE-5-6.md). The milestone
split was assumed (no roadmap text on disk): **Milestone 5 = the real-app boot
path** (kernel maps app + dyld + shared cache and enters real dyld), **Milestone
6 = the pthread synchronization layer** (the psynch_* family that real
libpthread-105 requires).

## 1. Milestone 5 — booting a real app through real dyld

### 1.1 What the real 11D257 boot looks like

The 7.1.2 shared cache uses the dyld-210-era header (`dyld_v1   arm64`,
104 bytes, imagesOffset at 0x18, **no dyldInCache fields**), and
`dyldBaseAddress = 0x120000000` shows dyld is **not** in the cache. The boot
therefore mirrors real xnu exec:

1. ikernel maps the app (`ik_world_load`, arm64 slice of the fat file) at its
   preferred base (`0x100000000` for PIE images), patches every `svc #0x80` to
   `brk #0x80` and rewrites commpage pointer sequences to the shadow page.
2. ikernel maps the shared cache file at its unslid addresses
   (`ik_world_map_cache`): three `MAP_PRIVATE` file mappings, the executable
   one re-protected writable, every `svc` site rewritten, then read-execute
   again — exactly the M3/M4 treatment extended to 237 MiB of cache text.
3. ikernel maps the real `/usr/lib/dyld` at `0x120000000`
   (`ik_world_load_dylinker`) and enters **its** entry point (`0x120001010`,
   LC_UNIXTHREAD), with the dyld-210 stack contract `sp[0] = app mach header`,
   `sp[1] = argc`.
4. dyld calls `shared_region_check_np` (syscall 294, reached through the
   indirect `syscall(294, ...)`); the kernel answers with the cache base, so
   dyld adopts the already-mapped cache instead of mapping the file itself.

### 1.2 What the real consumers need

Traces of the real dyld and real libSystem (mount) fixed the syscall surface:

- **sysctl (202)**: libpthread's `__pthread_init` reads
  `{CTL_KERN, KERN_USRSTACK64}` (mib 59 — `KERN_USRSTACK == KERN_USRSTACK64`
  on LP64) for the main-thread stack address; dyld reads `kern.safeboot` and
  `kern.boottime`. ikernel answers ostype/osrelease/version/boottime/usrstack/
  safeboot and the CTL_HW machine/ncpu/byteorder/pagesize/memsize set; unknown
  mibs keep the ENOSYS every observed caller tolerates.
- **thread_set_tsd_base**: the hidden arm64 syscall `mov w16, #0x80000000;
  svc #0x80` (measured at `libsystem_pthread+0x153c`). It must be matched
  before the 32-bit sign-extension the mach-trap dispatch uses. xnu writes
  `tpidrro_el0`; ikernel stores the value in `kt->guest_tp`, which
  `ik_host_signal_entry` reloads into `tpidr_el0` on every resume — the guest's
  live self pointer changes at the next instruction.
- **MIG**: libpthread's `__pthread_init` calls `host_info(HOST_PRIORITY_INFO)`
  and `PTHREAD_ABORT`s on failure (the fix: the eight integers from
  xnu-2422 `osfmk/kern/host.c`: 80/80/64/31/0/0/0/79). libSystem's
  initializer also drives `host_get_io_master` (MIG 206 — without it the
  client retries in a `__semwait_signal(0,0,1,1)` sleep loop and then aborts),
  `host_get_clock_service` (207), `host_page_size` (202), and creates its
  semaphore through the **task.defs MIG route** (3418 `semaphore_create`,
  a 40-byte complex message) rather than the trap.
- **VM traps**: the arm64 numbers are `-12 deallocate, -14 protect, -15 map`
  (xnu-2422 `osfmk/mach/syscall_sw.h:86-89`); the M4 handlers sat at the x86
  numbers. pthread's TSD/stack allocation is `mach_vm_map` at `-15`.
- **pthread_kill** resolves the target thread by kernel port name (what real
  libpthread passes from `thread_self_trap`) as well as by tid.

### 1.3 Where the real-app runs stand

- `mount`: full link-edit and binding of the real binary
  (`DYLD_PRINT_BINDINGS` shows every bind: `___stack_chk_guard`, `___stderrp`,
  `dyld_stub_binder`...), the complete libSystem initializer chain entered.
  It aborts on a corrupted libobjc hash table (heap corruption, origin not yet
  localized — see the evidence JSON; the commpage rewrite was excluded by
  count).
- `launchctl`: the full 37-image graph (CoreFoundation, IOKit, libedit,
  libSystem, every libsystem_*) resolves **from the cache in memory**; dyld
  then fails re-referencing an already-loaded cache dylib, a dyld-210
  `loadPhase5load` bookkeeping issue, and its rollback unmaps the app (the
  kernel correctly refuses the 4 GiB `__PAGEZERO` munmap with EINVAL but the
  app-segment munmaps land).

Both blockers are inside the last mile of real dyld/libSystem interplay; the
kernel-side surface they exercised is implemented and covered by the guest
tests.

## 2. Milestone 6 — the psynch synchronization layer

The protocol was taken from libpthread-105.1.4's own sources (`kern/
synch_internal.h`, `src/pthread_mutex.c`, `src/pthread_cond.c`): the **guest
CAS owns the generation word** — the low 8 bits are flags
(`KBIT=0x01` "kernel involved", `EBIT=0x02` "exclusive in progress",
`PBIT=0x04` prepost), bits 8..31 the count, `PTHRW_INC = 0x100` — and the
kernel is a wait/notify mailbox keyed by the guest object address:

- `psynch_mutexwait(mutex, mgen, ugen, tid, flags)` blocks until the next
  drop for that address and returns the drop's mgen (never -1). No guest
  memory is written: the dropping thread already CASed the word
  (`__mtx_droplock`), and the woken thread's `__mtx_updatebits` CASes the
  bits back in and takes the tid word.
- `psynch_mutexdrop(...)` records the drop generation and wakes **one**
  waiter (firstfit handoff), returning the same mgen with no PBIT set.
- `psynch_cvwait(cv, ..., sec, nsec)` — eight arguments; x6/x7 are read from
  the frame because the dispatch passes six registers. `(0,0)` waits forever;
  a deadline that expires returns -1 with errno ETIMEDOUT through the standard
  BSD error path (libsystem_kernel's wrapper converts that to -1 + errno for
  libpthread). Waking returns 0.
- `psynch_cvsignal` wakes one waiter, `psynch_cvbroad` all, and
  `psynch_cvclrprepost` is a no-op (ikernel never sets prepost bits).
- `psynch_rw_rdlock/wrlock/unlock/unlock2` keep a kernel-side reader count
  and writer flag; the returned generation is a documented simplification.

The `t_pthread` guest test drives the exact libpthread sequence by hand across
two real guest threads: contended mutex handoff with tid-word ownership, a
200 ms cvwait that must return -1/errno=60, a cvsignal wake, and the rw
round trip — exit 71, 24 syscalls, 0 faults.

Known gaps, documented: blocked psynch waits are not interruptible by guest
signals (xnu returns EINTR); `workq_kernreturn` keeps its stub response; MIG
routes beyond the measured set still answer KERN_NOT_SUPPORTED.
