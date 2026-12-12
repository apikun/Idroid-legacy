// ik_signal.cpp — Darwin signals and the thread-creation contract.
//
// Signal frames: a handler is entered with (sig, siginfo*, ucontext*) and its
// return address set to the trampoline the program registered in
// struct __sigaction. That trampoline ends in `sigreturn` (syscall 184), which
// copies the machine context back into the live register frame. Faults are
// delivered by rewriting the Linux signal context; other signals are delivered
// when the thread's next syscall returns.
//
// Threads: __bsdthread_create's fast path (stack == stacksize) is implemented.
// The kernel allocates a guard page, the stack and the pthread structure at the
// top of it, exactly what libpthread 105 derives from the returned pthread_t.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <chrono>
#include <condition_variable>
#include <map>

#include <cstring>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "ik_lx.h"

namespace idroid {
namespace ik {

namespace {
constexpr uint64_t kPage = 0x1000;
constexpr uint32_t kUnblockable = (1u << D_SIGKILL) | (1u << D_SIGSTOP);
// Linux aarch64 signal context offsets (kernel rt_sigframe ucontext: flags 0,
// link 8, stack 16..40, sigmask 40..168, mcontext 168: fault_address 168,
// regs[31] 176, sp 424, pc 432, pstate 440, __reserved 448 with the fpsimd
// record inside).
constexpr size_t kUcRegs = 184, kUcSp = 432, kUcPc = 440, kUcPstate = 448;
constexpr size_t kUcFpMagic = 464, kUcFpRegs = 472, kUcFpsr = 984, kUcFpcr = 988;

uint64_t ld64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
void st64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
uint32_t ld32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
void st32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

// Linux signal context -> kernel frame. x30 gets the interrupted pc.
void frame_from_ucontext(const void* uc, GuestFrame* f) {
    const uint8_t* u = (const uint8_t*)uc;
    for (int i = 0; i < 31; ++i) f->x[i] = ld64(u + kUcRegs + 8 * i);
    f->sp = ld64(u + kUcSp);
    f->ret_addr = ld64(u + kUcPc);   // x30 keeps the guest lr from regs[30]
    f->nzcv = ld32(u + kUcPstate) & 0xf0000000u;
    if (ld32(u + kUcFpMagic) == 0x46508001u) {
        memcpy(f->v, u + kUcFpRegs, 512);
        f->fpsr = ld32(u + kUcFpsr);
        f->fpcr = ld32(u + kUcFpcr);
    }
}

void frame_to_ucontext(const GuestFrame* f, void* uc) {
    uint8_t* u = (uint8_t*)uc;
    for (int i = 0; i < 31; ++i) st64(u + kUcRegs + 8 * i, f->x[i]);
    st64(u + kUcSp, f->sp);
    st64(u + kUcPc, f->ret_addr);
    uint32_t pstate = ld32(u + kUcPstate);
    pstate = (pstate & ~0xf0000000u) | ((uint32_t)(f->nzcv & 0xf0000000u));
    st32(u + kUcPstate, pstate);
    if (ld32(u + kUcFpMagic) == 0x46508001u) {
        memcpy(u + kUcFpRegs, f->v, 512);
        st32(u + kUcFpsr, (uint32_t)f->fpsr);
        st32(u + kUcFpcr, (uint32_t)f->fpcr);
    }
}

uint32_t mask_block(uint32_t old, int how, uint32_t set) {
    if (how == D_SIG_BLOCK) return old | set;
    if (how == D_SIG_UNBLOCK) return old & ~set;
    return set;
}

struct Start {
    Thread* kt;
    uint64_t sp;
    uint64_t regs[6];
};

void* thread_host(void* arg) {
    Start* st = (Start*)arg;
    uint64_t ktp;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(ktp));
    st->kt->ktp = ktp;
    // musl's thread start keeps SIGTRAP in the child's mask; a blocked
    // synchronous SIGTRAP is fatal for the guest, so clear the mask first.
    uint64_t empty_mask = 0;
    lx::sys4(lx::rt_sigprocmask, 2 /* SIG_SETMASK */, (long)&empty_mask, 0, 8);
    if (getenv("IK_DEBUG"))
        fprintf(stderr, "[ik] worker tid=%u ktp=%llx sp=%llx pc=%llx\n", st->kt->tid,
                (unsigned long long)ktp, (unsigned long long)st->sp,
                (unsigned long long)st->kt->proc->thread_start);
    uint64_t pc = st->kt->proc->thread_start;
    ik_enter_thread(st->kt, pc, st->sp, st->regs);
    return nullptr;   // the guest thread ends with bsdthread_terminate
}
}  // namespace

// ---- delivery -----------------------------------------------------------

int ik_default_action(Thread* kt, int sig) {
    Process& p = *kt->proc;
    p.n_sigdefault++;
    switch (sig) {
    case D_SIGCHLD: case D_SIGURG: case D_SIGWINCH: case D_SIGINFO: case D_SIGCONT:
        return 0;   // ignored by default
    case D_SIGSTOP: case D_SIGTSTP: case D_SIGTTIN: case D_SIGTTOU:
        return 0;   // no job control in this environment: treated as ignored
    default:
        ik_trace_exit(128 + sig, "signal_default");
        lx::sys1(lx::exit_group, 128 + sig);
        return 0;
    }
}

bool ik_deliver_signal(Thread* kt, int sig, const DarwinSiginfo* info, bool fault) {
    Process& p = *kt->proc;
    if (sig <= 0 || sig >= 32) return true;
    const DarwinSigaction sa = p.sigactions[sig];
    kt->pending &= ~(1u << sig);
    if (sa.handler == D_SIG_IGN && !fault) return true;
    // A fault that is ignored would re-trigger forever: xnu forces the default.
    if (sa.handler == D_SIG_DFL || sa.handler == D_SIG_IGN) {
        ik_default_action(kt, sig);
        return true;
    }
    GuestFrame* f = kt->frame;
    if (!f) return true;
    const uint32_t saved_mask = kt->sigmask;
    kt->sigmask |= sa.mask;
    if (!(sa.flags & D_SA_NODEFER)) kt->sigmask |= 1u << sig;
    kt->sigmask &= ~kUnblockable;

    uint64_t sp = f->sp;
    if ((sa.flags & D_SA_ONSTACK) && !(kt->altstack.flags & D_SS_DISABLE) && kt->altstack.sp)
        sp = kt->altstack.sp + kt->altstack.size;
    sp &= ~0xfull;
    const uint64_t need = sizeof(DarwinUcontext64) + sizeof(DarwinMcontext64) + sizeof(DarwinSiginfo) + 64;
    if (sp < need || !ik_valid(sp - need, need + 16)) {
        ik_trace_exit(128 + sig, "no_stack_for_signal");
        lx::sys1(lx::exit_group, 139);
    }
    sp = (sp - need) & ~0xfull;

    DarwinUcontext64 uc{};
    uc.sigmask = saved_mask;
    uc.ss_sp = kt->altstack.sp;
    uc.ss_size = kt->altstack.size;
    uc.ss_flags = kt->altstack.flags;
    uc.mcsize = sizeof(DarwinMcontext64);
    uc.mcontext = sp + sizeof(DarwinUcontext64);
    DarwinMcontext64 mc{};
    for (int i = 0; i < 29; ++i) mc.x[i] = f->x[i];
    mc.fp = f->x[29];
    mc.lr = f->x[30];
    mc.sp = f->sp;
    mc.pc = f->ret_addr;   // the interrupted pc, not the guest lr
    mc.cpsr = (uint32_t)(f->nzcv & 0xf0000000u);
    memcpy(mc.v, f->v, 512);
    mc.fpsr = f->fpsr;
    mc.fpcr = f->fpcr;
    DarwinSiginfo si = info ? *info : DarwinSiginfo{};
    si.signo = sig;
    if (si.pid == 0) si.pid = p.pid;

    const uint64_t info_addr = uc.mcontext + sizeof(DarwinMcontext64);
    if (!ik_write(sp, &uc, sizeof(uc)) || !ik_write(uc.mcontext, &mc, sizeof(mc)) ||
        !ik_write(info_addr, &si, sizeof(si)))
        return true;
    if (sa.flags & D_SA_RESETHAND) p.sigactions[sig].handler = D_SIG_DFL;
    if (getenv("IK_DEBUG"))
        fprintf(stderr, "[ik] deliver sig=%d handler=%llx tramp=%llx sp=%llx ret=%llx\n", sig,
                (unsigned long long)sa.handler, (unsigned long long)sa.tramp,
                (unsigned long long)sp, (unsigned long long)f->ret_addr);
    f->x[0] = (uint64_t)sig;
    f->x[1] = info_addr;
    f->x[2] = sp;
    f->x[30] = sa.tramp;     // handler lr: the trampoline ends in sigreturn
    f->ret_addr = sa.handler;
    f->sp = sp;
    kt->restore_all = 1;
    p.n_signals++;
    return true;
}

void ik_post_signal(Thread* kt, int sig) {
    if (sig > 0 && sig < 32) kt->pending |= 1u << sig;
}

void ik_check_signals(Thread* kt) {
    for (int guard = 0; guard < 64; ++guard) {
        const uint32_t ready = kt->pending & ~kt->sigmask & ~kUnblockable;
        if (!ready) return;
        const int sig = __builtin_ctz(ready);
        DarwinSiginfo si{};
        si.code = 0;   // SI_USER would carry a sender; kill() has none here
        if (!ik_deliver_signal(kt, sig, &si, false)) return;
    }
}

int ik_host_signal_c(Thread* kt, int sig, void* siginfo, void* ucontext) {
    if (!kt || kt->magic != IK_THREAD_MAGIC_VALUE || !ucontext || !g_proc) return sig;
    Process& p = *kt->proc;
    const uint8_t* u = (const uint8_t*)ucontext;
    const uint64_t pc = ld64(u + kUcPc);
    uint32_t insn = 0;
    ik_read(pc, &insn, 4);
    if (getenv("IK_DEBUG"))
        fprintf(stderr,
                "[ik] trap sig=%d pc=%llx insn=%08x sp=%llx x0=%llx x19=%llx x11=%llx x21=%llx far=%llx lr=%llx\n",
                sig,
                (unsigned long long)pc, insn, (unsigned long long)ld64(u + kUcSp),
                (unsigned long long)ld64(u + kUcRegs + 0 * 8),
                (unsigned long long)ld64(u + kUcRegs + 19 * 8),
                (unsigned long long)ld64(u + kUcRegs + 11 * 8),
                (unsigned long long)ld64(u + kUcRegs + 21 * 8),
                (unsigned long long)ld64((const uint8_t*)siginfo + 16),
                (unsigned long long)ld64(u + kUcRegs + 30 * 8));
    if (getenv("IK_DEBUG") && ((sig == 5 && insn != 0xd4201000u) || sig == 11)) {
        // stack dump for post-mortem: look for return addresses near sp
        const uint64_t spv = ld64(u + kUcSp);
        for (int i = 0; i < 40; ++i) {
            uint64_t v = 0;
            ik_read(spv + 8 * i, &v, 8);
            if (v >= 0x100000000ull && v < 0x400000000ull && (i & 1) == 1)
                fprintf(stderr, "[ik] stack[%d] = %llx\n", i, (unsigned long long)v);
        }
    }
    if (sig == 5 /* Linux SIGTRAP */ && insn == 0xd4201000u) {
        // Exception-path syscall: `brk #0x80` replaced an svc out of branch range.
        GuestFrame f{};
        frame_from_ucontext(ucontext, &f);
        f.ret_addr = pc + 4;
        kt->frame = &f;
        kt->in_kernel = 1;
        ik_syscall_from_frame(kt);
        kt->in_kernel = 0;
        frame_to_ucontext(&f, ucontext);
        p.n_brk++;
        if (getenv("IK_DEBUG"))
            fprintf(stderr, "[ik] syscall nr=%llu ret=%llu err=%u resume=%llx pstate_out=%llx\n",
                    (unsigned long long)(long)f.x[16], (unsigned long long)f.x[0], kt->err,
                    (unsigned long long)f.ret_addr, (unsigned long long)f.nzcv);
        return 0;
    }
    if (kt->in_kernel) ik_die("kernel fault", sig);
    const int dsig = linux_to_darwin_signal(sig);
    if (!dsig) ik_die("unmappable host signal", sig);
    p.n_faults++;
    DarwinSiginfo si{};
    const uint8_t* li = (const uint8_t*)siginfo;
    if (li) {
        si.code = (int32_t)ld32(li + 8);
        si.addr = ld64(li + 16);
    }
    si.pid = p.pid;
    si.uid = p.uid;
    GuestFrame f{};
    frame_from_ucontext(ucontext, &f);
    kt->frame = &f;
    ik_deliver_signal(kt, dsig, &si, true);
    frame_to_ucontext(&f, ucontext);
    return 0;
}

// ---- thread and signal syscalls -----------------------------------------

// ---- psynch: the pthread synchronization mailbox (Milestone 6) -----------
//
// xnu's pthread_synch.c implements the psynch_* calls as kernel-side wait
// queues keyed by the guest synchronization-object address; the guest's CAS
// owns the generation word and the kernel only blocks and wakes (protocol
// measured from libpthread-105.1.4: kern/synch_internal.h for the bit layout,
// src/pthread_mutex.c __mtx_droplock / __mtx_updatebits and
// src/pthread_cond.c for the return conventions). ikernel reproduces that
// contract with one host mutex/condvar pair per guest address:
//
//  - psynch_mutexwait blocks until the next mutexdrop for the same address
//    and returns its mgen (never -1; libpthread's __mtx_updatebits then CASes
//    the guest word, which the dropping thread already updated);
//  - psynch_mutexdrop records the drop generation and wakes one waiter
//    (firstfit handoff), returning the same generation (no PTH_RWL_PBIT);
//  - psynch_cvwait returns 0 when woken, or -1 with errno ETIMEDOUT through
//    the standard BSD error path when the (sec, nsec) timeout expires
//    (libsystem_kernel's wrapper converts that to -1 + errno for libpthread);
//  - psynch_cvsignal wakes one waiter, psynch_cvbroad wakes all, and
//    psynch_cvclrprepost is a no-op because ikernel never sets prepost bits;
//  - psynch_rw_* keep a kernel-side reader count and writer flag.
//
// Documented simplification: a blocked guest thread is not interruptible by
// a pending guest signal (xnu aborts psynch waits on EINTR; no real consumer
// in the tested workloads relies on it).
namespace {
struct SyncObj {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t drop_gen = 0;      // mutex: mgen of the last drop
    bool dropped = false;       // mutex: a drop is pending for the next waiter
    int waiters = 0;
    int readers = 0;            // rwlock state
    bool writer = false;
};

SyncObj* sync_obj(uint64_t addr) {
    static std::mutex map_mu;
    static std::map<uint64_t, SyncObj*> objs;
    std::lock_guard<std::mutex> lk(map_mu);
    auto it = objs.find(addr);
    if (it != objs.end()) return it->second;
    SyncObj* s = new SyncObj();
    objs[addr] = s;
    return s;
}
constexpr uint64_t kPthreadInc = 0x100;   // PTHRW_INC (libpthread-105.1.4 kern/synch_internal.h)

}  // namespace

uint64_t ik_bsd_thread(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                       uint64_t a3, uint64_t a4, uint64_t a5) {
    Process& p = *kt->proc;
    switch (nr) {
    case 46: {  // sigaction(sig, const struct __sigaction *nsa, struct __sigaction *osa)
        const int sig = (int)a0;
        if (sig <= 0 || sig >= 32) return ik_fail(kt, D_EINVAL);
        if ((a1 && !ik_valid(a1, 24)) || (a2 && !ik_valid(a2, 24))) return ik_fail(kt, D_EFAULT);
        const DarwinSigaction old = p.sigactions[sig];
        if (a1) {
            DarwinSigaction sa;
            if (!ik_read(a1, &sa, sizeof(sa))) return ik_fail(kt, D_EFAULT);
            p.sigactions[sig] = sa;
            if (sa.handler == D_SIG_IGN || sa.handler == D_SIG_DFL) kt->pending &= ~(1u << sig);
        }
        if (a2 && !ik_write(a2, &old, sizeof(old))) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 48:    // sigprocmask(how, set, oset)
    case 329: {  // __pthread_sigmask(how, set, oset, ...)
        if (a0 < D_SIG_BLOCK || a0 > D_SIG_SETMASK) return ik_fail(kt, D_EINVAL);
        if ((a1 && !ik_valid(a1, 4)) || (a2 && !ik_valid(a2, 4))) return ik_fail(kt, D_EFAULT);
        uint32_t set = 0;
        if (a1 && !ik_read(a1, &set, 4)) return ik_fail(kt, D_EFAULT);
        const uint32_t old = kt->sigmask;
        if (a1) kt->sigmask = mask_block(old, (int)a0, set) & ~kUnblockable;
        if (a2 && !ik_write(a2, &old, 4)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 52: {  // sigpending
        if (!ik_valid(a0, 4)) return ik_fail(kt, D_EFAULT);
        return ik_write(a0, &kt->pending, 4) ? 0 : ik_fail(kt, D_EFAULT);
    }
    case 53: {  // sigaltstack
        if ((a0 && !ik_valid(a0, 24)) || (a1 && !ik_valid(a1, 24))) return ik_fail(kt, D_EFAULT);
        const DarwinSigaltstack old = kt->altstack;
        if (a0) {
            uint8_t buf[24];
            if (!ik_read(a0, buf, 24)) return ik_fail(kt, D_EFAULT);
            DarwinSigaltstack ss;
            ss.sp = ld64(buf);
            ss.size = ld64(buf + 8);
            ss.flags = (int32_t)ld32(buf + 16);
            if (ss.flags & ~7u) return ik_fail(kt, D_EINVAL);
            if (!(ss.flags & D_SS_DISABLE) && ss.size < 8192) return ik_fail(kt, D_ENOMEM);
            kt->altstack = ss;
        }
        if (a1) {
            uint8_t buf[24];
            st64(buf, old.sp);
            st64(buf + 8, old.size);
            buf[16] = (uint8_t)old.flags;
            if (!ik_write(a1, buf, 24)) return ik_fail(kt, D_EFAULT);
        }
        return 0;
    }
    case 184: {  // sigreturn(ucontext_t *, int)
        if (getenv("IK_DEBUG"))
            fprintf(stderr, "[ik] sigreturn enter uc=%llx\n", (unsigned long long)a0);
        DarwinUcontext64 uc;
        DarwinMcontext64 mc;
        GuestFrame* f = kt->frame;
        if (!f || !ik_read(a0, &uc, sizeof(uc)) || !ik_read(uc.mcontext, &mc, sizeof(mc)))
            return ik_fail(kt, D_EFAULT);
        for (int i = 0; i < 29; ++i) f->x[i] = mc.x[i];
        f->x[29] = mc.fp;
        f->x[30] = mc.lr;
        f->ret_addr = mc.pc;
        f->sp = mc.sp;
        f->nzcv = mc.cpsr & 0xf0000000u;
        memcpy(f->v, mc.v, 512);
        f->fpsr = mc.fpsr;
        f->fpcr = mc.fpcr;
        kt->sigmask = uc.sigmask;
        kt->restore_all = 1;
        return 0;
    }
    case 37:    // kill(pid, sig)
        if ((int32_t)a0 != p.pid) return ik_fail(kt, D_ESRCH);
        if (a1 == 0) return 0;
        ik_post_signal(kt, (int)a1);
        return 0;
    case 328: {  // __pthread_kill(thread_port_or_tid, sig)
        // The real libpthread passes the thread's port NAME (thread_self_trap
        // mints a send right to the thread's kernel port), not the tid, so
        // both forms resolve.
        Thread* target = kt;
        if (a0 && a0 != kt->tid) {
            std::lock_guard<std::mutex> lock(p.threads_mu);
            target = nullptr;
            const uint32_t want = p.ipc.port_id((uint32_t)a0);
            for (Thread* t : p.threads)
                if (t->tid == a0 || (want && t->kport == want)) target = t;
        }
        if (!target) return ik_fail(kt, D_ESRCH);
        if (a1 == 0) return 0;
        ik_post_signal(target, (int)a1);
        return 0;
    }
    case 330:   // __sigwait(set, sig)
    case 422: {
        uint32_t set = 0;
        if (!ik_read(a0, &set, 4)) return ik_fail(kt, D_EFAULT);
        struct { long sec, nsec; } ts{0, 1000000};
        for (int i = 0; i < 5000; ++i) {
            const uint32_t hit = kt->pending & set;
            if (hit) {
                const int sig = __builtin_ctz(hit);
                kt->pending &= ~(1u << sig);
                return ik_write(a1, &sig, 4) ? 0 : ik_fail(kt, D_EFAULT);
            }
            lx::sys2(lx::nanosleep, (long)&ts, 0);
        }
        return ik_fail(kt, D_EINTR);
    }
    case 111:   // sigsuspend(mask)
    case 410: {
        const uint32_t old = kt->sigmask;
        kt->sigmask = (uint32_t)a0 & ~kUnblockable;
        struct { long sec, nsec; } ts{0, 1000000};
        for (int i = 0; i < 5000 && !(kt->pending & ~kt->sigmask); ++i)
            lx::sys2(lx::nanosleep, (long)&ts, 0);
        kt->sigmask = old;
        return ik_fail(kt, D_EINTR);
    }
    case 360: {  // bsdthread_create(func, arg, stack, pthread, flags)
        if (a4 & 0x01000000u) return ik_fail(kt, D_EAGAIN);   // PTHREAD_START_CUSTOM
        if (!p.thread_start) return ik_fail(kt, D_EAGAIN);
        uint64_t stacksize = a2 ? a2 : (512u * 1024);
        stacksize = (stacksize + 15) & ~15ull;
        const uint64_t pthreadsize = p.pthreadsize ? p.pthreadsize : 0x8000;
        const uint64_t total = kPage + stacksize + pthreadsize;
        long base = lx::sys6(lx::mmap, 0, (long)total, 3, 0x4022 /* PRIVATE|ANON|NORESERVE */, -1, 0);
        if (base < 0) return ik_fail(kt, D_EAGAIN);
        const uint64_t pthread = (uint64_t)base + kPage + stacksize;
        p.regions.add((uint64_t)base + kPage, stacksize + pthreadsize);
        Thread* kt2 = new Thread();
        kt2->proc = &p;
        kt2->kport = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
        {
            std::lock_guard<std::mutex> lock(p.threads_mu);
            kt2->tid = p.next_thread_id++;
            p.threads.push_back(kt2);
        }
        // Darwin self convention (measured from the real cerror): the TLS
        // self pointer & ~7 selects the pthread block and [self+8] holds the
        // errno pointer. libpthread fills the real struct during init; until
        // then the kernel provides a working slot.
        *(uint64_t*)(pthread + 0) = pthread + 0x80;    // secondary self pointer
        *(uint64_t*)(pthread + 8) = pthread + 0x100;   // errno int
        Start* st = new Start{kt2, pthread, {pthread, kt2->kport, a0, a1, stacksize, a4}};
        if (pthread_create(&kt2->host, nullptr, thread_host, st) != 0) {
            delete kt2;
            return ik_fail(kt, D_EAGAIN);
        }
        return pthread;
    }
    case 361: {  // bsdthread_terminate(freeaddr, freesize, port, joinsem)
        // The kernel runs on the interrupted thread's stack, so the stack
        // cannot be unmapped here. Unregister it (the guest can no longer use
        // it) and leak the pages until process exit — a documented
        // simplification of this milestone.
        if (a0 && a1) p.regions.remove(a0, a1);
        p.ipc.deallocate((uint32_t)a2);
        if (a3) p.ipc.sem_signal((uint32_t)a3, false);
        {
            std::lock_guard<std::mutex> lock(p.threads_mu);
            for (auto it = p.threads.begin(); it != p.threads.end(); ++it)
                if (*it == kt) {
                    p.threads.erase(it);
                    break;
                }
        }
        // The thread object is intentionally left in place: the trampoline
        // still reads it after this handler returns.
        pthread_exit(nullptr);
        return 0;
    }
    case 366:   // bsdthread_register(thread_start, start_wqthread, pthreadsize, ..., dq_offset)
        p.thread_start = a0;
        p.start_wqthread = a1;
        p.pthreadsize = (uint32_t)a2;
        p.dispatchqueue_offset = (uint32_t)a5;
        return 0;
    case 367:   // workq_open
        return 0;
    case 372:   // thread_selfid
        return kt->tid;
    case 368:   // workq_kernreturn
        p.n_unimplemented++;
        return ik_fail(kt, D_ENOTSUP);
    case 334: case 423: {   // __semwait_signal(cond_sem, mutex_sem, timeout, relative, sec, nsec)
        // The real kernel treats cond_sem == 0 (and mutex_sem == 0) as a pure
        // timed sleep: libsystem's usleep(10000) compiles to exactly that call
        // (measured in the running 11D257 libsystem_c), and it must return 0 —
        // the caller treats any failure as fatal.
        if (a0 == 0 && a1 == 0) {
            struct { long sec, nsec; } ts{(long)a4, (long)a5};
            lx::sys2(lx::nanosleep, (long)&ts, 0);
            return 0;
        }
        return ik_fail(kt, D_ENOTSUP);
    }
    case 362: case 363:   // kqueue, kevent
    case 301: {   // psynch_mutexwait(mutex, mgen, ugen, tid, flags)
        SyncObj* s = sync_obj(a0);
        uint64_t ret;
        {
            std::unique_lock<std::mutex> lk(s->mu);
            if (s->dropped) {
                // The drop raced ahead of the wait: the mutex word is free.
                s->dropped = false;
            } else {
                s->waiters++;
                s->cv.wait(lk);
                s->waiters--;
            }
            ret = s->drop_gen;
        }
        return ret ? ret : 1;   // never -1: updatebits does the rest in user memory
    }
    case 302: {   // psynch_mutexdrop(mutex, mgen, ugen, tid, flags)
        SyncObj* s = sync_obj(a0);
        {
            std::lock_guard<std::mutex> lk(s->mu);
            s->drop_gen = a1;
            s->dropped = true;
        }
        s->cv.notify_one();     // firstfit handoff
        return a1;              // updateval: no PTH_RWL_PBIT
    }
    case 303: {   // psynch_cvbroad(cv, cvlsgen, cvudgen, flags, mutex, mugen, tid)
        SyncObj* s = sync_obj(a0);
        s->cv.notify_all();
        return 0;
    }
    case 304: {   // psynch_cvsignal(cv, cvlsgen, cvugen, thread_port, mutex, mugen, tid, flags)
        SyncObj* s = sync_obj(a0);
        s->cv.notify_one();
        return 0;
    }
    case 305: {   // psynch_cvwait(cv, cvlsgen, cvugen, mutex, mugen, flags, sec, nsec)
        // 8 arguments: x6/x7 are read straight from the frame (ik_dispatch
        // passes six).
        const uint64_t sec = kt->frame->x[6], nsec = kt->frame->x[7];
        SyncObj* s = sync_obj(a0);
        std::unique_lock<std::mutex> lk(s->mu);
        if (sec == 0 && nsec == 0) {
            s->cv.wait(lk);      // pthread_cond_wait: no deadline
            return 0;
        }
        const auto ns = std::chrono::nanoseconds((long long)sec * 1000000000ll + (long long)(int32_t)nsec);
        if (s->cv.wait_for(lk, ns) == std::cv_status::timeout)
            return ik_fail(kt, D_ETIMEDOUT);   // libpthread reads -1 + errno
        return 0;
    }
    case 306: {   // psynch_rw_rdlock(rwlock, lgenval, ugenval, rw_wc, flags)
        SyncObj* s = sync_obj(a0);
        std::unique_lock<std::mutex> lk(s->mu);
        s->cv.wait(lk, [&] { return !s->writer; });
        s->readers++;
        return (a1 + kPthreadInc) & ~0x43ull;   // count+1, kernel bits clear
    }
    case 307: {   // psynch_rw_wrlock(rwlock, lgenval, ugenval, rw_wc, flags)
        SyncObj* s = sync_obj(a0);
        std::unique_lock<std::mutex> lk(s->mu);
        s->cv.wait(lk, [&] { return !s->writer && s->readers == 0; });
        s->writer = true;
        return (a1 + kPthreadInc) | 0x02ull;    // EBIT: exclusive held
    }
    case 308: case 309: {   // psynch_rw_unlock / unlock2(rwlock, lgenval, ugenval, rw_wc, flags)
        SyncObj* s = sync_obj(a0);
        uint64_t ret;
        {
            std::lock_guard<std::mutex> lk(s->mu);
            if (s->writer) {
                s->writer = false;
            } else if (s->readers > 0) {
                s->readers--;
            }
            ret = (a1 + kPthreadInc) & ~0x43ull;
        }
        s->cv.notify_all();
        return ret;
    }
    case 312:   // psynch_cvclrprepost(cv, ...): ikernel never sets prepost bits
        return 0;
    case 310: case 311:   // psynch_condalert / psynch_? (unused by the tested consumers)
        p.n_unimplemented++;
        return ik_fail(kt, D_ENOTSUP);
    default:
        return IK_UNHANDLED;
    }
}

}  // namespace ik
}  // namespace idroid

// The assembly shim calls the C-linkage wrapper: the real handler lives in
// the idroid::ik namespace with C++ linkage.
extern "C" int ik_host_signal_c_shim(idroid::ik::Thread* kt, int sig, void* siginfo,
                                     void* ucontext) {
    return idroid::ik::ik_host_signal_c(kt, sig, siginfo, ucontext);
}
