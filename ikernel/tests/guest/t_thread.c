// t_thread — Milestone 3 guest test: the libpthread thread contract.
// bsdthread_register + bsdthread_create + thread_start + bsdthread_terminate,
// joined through a Mach semaphore.
// Freestanding arm64 Mach-O; entry point `start`. Exit code is the verdict.
#include "syscall.h"

long g_errno;
unsigned int g_carry;

struct Ctx {
    unsigned sem;
};

volatile long ran_in_thread;

static long worker(struct Ctx* c) {
    SYS(4, 2, (long)"thread\n", 7);
    ran_in_thread = 1;
    TRAP(-33, c->sem, 0, 0, 0, 0, 0);   // semaphore_signal
    return 0;
}

// libpthread 105 thread_start contract: (self, kport, fun, arg, stacksize, flags)
__attribute__((used, noinline)) static long thread_start(long self, long kport, long fun, long arg,
                                                         long stacksize, long flags) {
    (void)kport;
    (void)flags;
    long r = ((long (*)(long))fun)(arg);
    // free [self - stacksize, stacksize + pthreadsize), hand back the port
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
    if (SYS(366, (long)thread_start, 0, 0x1000, 0, 0, 0) != 0) die("register", 61);

    unsigned sem = 0;
    if (TRAP(-24, 0, 0x80000000u, 0, (long)&sem, 0, 0) != 0 || !sem) die("construct", 62);

    struct Ctx ctx;
    ctx.sem = sem;

    long pthread = SYS(360, (long)worker, (long)&ctx, 0x80000 /* stacksize */, 0, 0);
    if (pthread <= 0) die("create", 63);

    // join: block until the worker signals the semaphore
    if (TRAP(-36, sem, 0, 0, 0, 0, 0) != 0) die("join_wait", 64);   // -36 = semaphore_wait_trap
    if (!ran_in_thread) die("not_run", 65);

    long tid = SYS(372);   // thread_selfid
    if (tid == 0) die("selfid", 66);

    SYS(4, 2, (long)"thread-ok\n", 10);
    SYS(1, 61);
    for (;;) {
    }
}
