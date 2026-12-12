// t_pthread — Milestone 6 guest test: the psynch synchronization contract.
// Two real guest threads (bsdthread_create) drive the libpthread-105.1.4
// psynch protocol by hand: the CAS generation word of a psynch mutex
// (kern/synch_internal.h bit layout), a contended psynch_mutexwait/mutexdrop
// handoff, a psynch_cvwait/cvsignal wake, a timed cvwait that must return
// ETIMEDOUT, and the psynch_rw reader/writer round trip.
// Freestanding arm64 Mach-O; entry point `start`. Exit code is the verdict.
#include "syscall.h"

typedef unsigned long uint64_t;
typedef unsigned int uint32_t;

long g_errno;
unsigned int g_carry;

// ---- the shared synchronization objects ------------------------------------
volatile uint64_t mtx_seq = 0x80;   // (ugen << 32) | lgen; PTHRW_RWL_INIT = IBIT
volatile uint64_t mtx_tid = 0;
volatile uint64_t cvar = 0x80;      // the condition variable (address is the key)
volatile uint64_t rw_seq = 0x80;    // rwlock generation word

volatile long stage = 0;            // handshakes between the two threads
volatile long cv_seen = 0;

// PTHRW bits (libpthread-105.1.4 kern/synch_internal.h)
#define PTHRW_INC      0x100u
#define PTH_RWL_KBIT   0x01u
#define PTH_RWL_EBIT   0x02u

static inline int cas64(volatile uint64_t* p, uint64_t old, uint64_t new) {
    uint32_t ok;
    __asm__ volatile("ldxr x4, [%2]\n\t"
                     "cmp x4, %3\n\t"
                     "b.ne 1f\n\t"
                     "stxr w5, %4, [%2]\n\t"
                     "cmp w5, #0\n\t"
                     "cset %w0, eq\n\t"
                     "b 2f\n\t"
                     "1: mov %w0, wzr\n\t"
                     "2:"
                     : "=r"(ok)
                     : "0"(ok), "r"(p), "r"(old), "r"(new)
                     : "x4", "x5", "memory");
    return ok;
}

static void spin_until(long want) {
    while (stage < want) {
        struct { long sec, nsec; } ts = {0, 2000000};   // 2 ms poll
        SYS(423, 0, 0, 1, 1, ts.sec, ts.nsec);       // semwait_signal(0,0,...): sleep
    }
}

static long worker(void* unused) {
    (void)unused;
    long mytid = SYS(372);

    // Content: record ownership of the mutex the way libpthread does — CAS
    // lgen += INC with E|K set (the owner keeps the count; the word shows a
    // pending waiter).
    uint64_t old = mtx_seq;
    uint64_t newv = (old & 0xffffffff00000000ull) | (((uint32_t)old + PTHRW_INC) | PTH_RWL_EBIT | PTH_RWL_KBIT);
    cas64(&mtx_seq, old, newv);
    stage = 1;   // A may drop now

    // Block: psynch_mutexwait(mutex, mgen=lgen, ugen, tid=owner_tid, flags)
    uint64_t r = SYS(301, (long)&mtx_seq, (uint32_t)newv, (uint32_t)(old >> 32), mtx_tid, 0);
    if (r == (uint64_t)-1) return 1;

    // __mtx_updatebits: the dropped word has K|E clear; CAS them back in and
    // take ownership of the tid word.
    old = mtx_seq;
    newv = (old & 0xffffffff00000000ull) | (((uint32_t)old) | PTH_RWL_EBIT | PTH_RWL_KBIT);
    if (!cas64(&mtx_seq, old, newv)) return 2;
    cas64(&mtx_tid, 0, (uint64_t)mytid);
    SYS(4, 2, (long)"b-took\n", 7);
    stage = 2;

    // Timed cvwait with nobody signaling: must return -1 with errno ETIMEDOUT.
    uint64_t w = SYS8(305, (long)&cvar, 0x180u, 0x100u, 0, 0, 0, 0, 200000000u);
    if (w != (uint64_t)-1 || g_errno != 60) return 3;   // 60 = ETIMEDOUT

    // Release the mutex: unlock gen +1, clear K|E, clear the tid.
    old = mtx_seq;
    newv = (((old >> 32) + PTHRW_INC) << 32) | (((uint32_t)old) & ~(PTH_RWL_KBIT | PTH_RWL_EBIT));
    cas64(&mtx_seq, old, newv);
    cas64(&mtx_tid, mtx_tid, 0);
    r = SYS(302, (long)&mtx_seq, (uint32_t)newv, (uint32_t)(newv >> 32), 0, 0);
    if (r == (uint64_t)-1) return 4;

    SYS(4, 2, (long)"b-cvtime\n", 9);
    // Wake A out of its cvwait.
    cv_seen = 99;
    r = SYS(304, (long)&cvar, 0x180u, 0x100u, 0, 0, 0, 0);
    if (r == (uint64_t)-1) return 5;

    SYS(4, 2, (long)"b-rw\n", 6);
    // rwlock: one writer pass.
    old = rw_seq;
    uint64_t wr = SYS(307, (long)&rw_seq, (uint32_t)old, (uint32_t)(old >> 32), 0, 0);
    if (wr == (uint64_t)-1) return 6;
    uint64_t un = SYS(308, (long)&rw_seq, (uint32_t)wr, (uint32_t)(wr >> 32), 0, 0);
    if (un == (uint64_t)-1) return 7;
    stage = 4;
    return 0;
}

__attribute__((used, noinline)) static long thread_start(long self, long kport, long fun, long arg,
                                                         long stacksize, long flags) {
    (void)kport;
    (void)flags;
    long r = ((long (*)(long))fun)(arg);
    SYS(361, self - stacksize, stacksize + 0x1000, kport, 0);
    return r;
}

__attribute__((used, noinline)) static void die(const char* why, long code) {
    SYS(4, 2, (long)why, 24);
    SYS(1, (int)code);
    for (;;) {
    }
}

__attribute__((used, noinline)) void start(void) {
    if (SYS(366, (long)thread_start, 0, 0x1000, 0, 0, 0) != 0) die("register", 71);

    // A takes the mutex first: lgen 0x80 + INC with E|K, ugen 0.
    mtx_seq = (uint64_t)PTHRW_INC | PTH_RWL_EBIT | PTH_RWL_KBIT;
    mtx_tid = (uint64_t)SYS(372);

    long pthread = SYS(360, (long)worker, 0, 0x80000, 0, 0);
    if (pthread <= 0) die("create", 72);

    spin_until(1);   // B recorded contention and is blocked in mutexwait

    // A drops: unlock gen += INC, clear K|E, clear the tid word.
    uint64_t old = mtx_seq;
    uint64_t newv = (((old >> 32) + PTHRW_INC) << 32) | (((uint32_t)old) & ~(PTH_RWL_KBIT | PTH_RWL_EBIT));
    cas64(&mtx_seq, old, newv);
    cas64(&mtx_tid, mtx_tid, 0);
    uint64_t r = SYS(302, (long)&mtx_seq, (uint32_t)newv, (uint32_t)(newv >> 32), 0, 0);
    if (r == (uint64_t)-1) die("drop", 73);

    spin_until(2);   // B took the lock (its tid is in the tid word)
    SYS(4, 2, (long)"a-saw2\n", 8);
    if (mtx_tid == 0) die("handoff", 74);

    // A blocks on the cv; B wakes it after cv_seen = 99.
    r = SYS8(305, (long)&cvar, 0x180u, 0x100u, 0, 0, 0, 0, 0);
    if (r != 0 || cv_seen != 99) die("cvwake", 75);

    // rwlock: readers and a writer must exclude each other.
    spin_until(4);   // B finished its writer pass
    old = rw_seq;
    uint64_t rd = SYS(306, (long)&rw_seq, (uint32_t)old, (uint32_t)(old >> 32), 0, 0);
    if (rd == (uint64_t)-1) die("rdlock", 76);
    uint64_t un = SYS(308, (long)&rw_seq, (uint32_t)rd, (uint32_t)(rd >> 32), 0, 0);
    if (un == (uint64_t)-1) die("rdunlock", 77);
    r = SYS(307, (long)&rw_seq, (uint32_t)old, (uint32_t)(old >> 32), 0, 0);
    if (r == (uint64_t)-1) die("wrlock", 78);
    un = SYS(308, (long)&rw_seq, (uint32_t)r, (uint32_t)(r >> 32), 0, 0);
    if (un == (uint64_t)-1) die("wrunlock", 79);

    SYS(4, 2, (long)"psynch-ok\n", 10);
    SYS(1, 71);
    for (;;) {
    }
}
