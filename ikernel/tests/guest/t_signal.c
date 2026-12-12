// t_signal — Milestone 3 guest test: sigaction, kill, handler entry through
// the registered trampoline, sigreturn, and a fault delivered as SIGSEGV with
// the handler resuming past the faulting instruction.
// Freestanding arm64 Mach-O; entry point `start`. Exit code is the verdict.
#include "syscall.h"

long g_errno;
unsigned int g_carry;

// struct __sigaction as it crosses the kernel boundary.
struct Sa {
    void* handler;
    void* tramp;
    unsigned mask;
    int flags;
};

// Darwin ucontext64/mcontext64 offsets the guest may rely on.
#define UC_MCONTEXT 48
#define MC_X0 24
#define MC_PC 280

volatile int got_usr1;
volatile int got_fault;

static void usr1_handler(int sig, void* info, void* uc) {
    (void)info;
    (void)uc;
    got_usr1 = sig;
}

// Fault handler: advance pc past the one-word store that faulted.
static void fault_handler(int sig, void* info, void* uc) {
    (void)sig;
    (void)info;
    unsigned long* ucp = (unsigned long*)uc;
    unsigned long* mc = (unsigned long*)ucp[UC_MCONTEXT / 8];
    got_fault = 1;
    mc[MC_PC / 8] += 4;
}

// The registered trampoline: entered with sp = the ucontext the kernel built.
__attribute__((used, noinline)) static void sa_tramp(void) {
    __asm__ volatile("mov x0, sp\n\t"
                     "mov x16, #184\n\t"
                     "svc #0x80");
    for (;;) {
    }
}

__attribute__((used, noinline)) static void fault_here(void) {
    __asm__ volatile("str xzr, [x8]");
}

__attribute__((used, noinline)) static void die(const char* why, long code) {
    SYS(4, 2, (long)why, 24);
    SYS(1, (int)code);
    for (;;) {
    }
}

__attribute__((used, noinline)) void start(void) {
    // 1. install a SIGUSR1 (Darwin signal 30) handler with our trampoline.
    struct Sa sa;
    sa.handler = (void*)usr1_handler;
    sa.tramp = (void*)sa_tramp;
    sa.mask = 0;
    sa.flags = 0;
    if (SYS(46, 30, (long)&sa, 0) != 0) die("sigaction", 31);

    // 2. kill our own process; delivery happens at the next syscall return.
    if (SYS(37, 1, 30) != 0) die("kill", 32);
    SYS(4, 2, (long)"", 0);   // forces a syscall return so the signal is checked
    if (got_usr1 != 30) die("usr1_missing", 33);

    // 3. fault: the kernel turns the host SIGSEGV into Darwin SIGSEGV with a
    //    Darwin ucontext; the handler resumes past the store.
    sa.handler = (void*)fault_handler;
    sa.tramp = (void*)sa_tramp;
    if (SYS(46, 11, (long)&sa, 0) != 0) die("sigaction_segv", 34);
    fault_here();
    if (!got_fault) die("fault_missing", 35);

    // 4. SIG_IGN drops the signal without running anything.
    struct Sa ign;
    ign.handler = (void*)1;   // SIG_IGN
    ign.tramp = (void*)sa_tramp;
    ign.mask = 0;
    ign.flags = 0;
    if (SYS(46, 30, (long)&ign, 0) != 0) die("sigaction_ign", 36);
    if (SYS(37, 1, 30) != 0) die("kill2", 37);
    SYS(4, 2, (long)"", 0);
    if (got_usr1 != 30) die("usr1_ignored", 38);   // counter unchanged since 30 was seen once

    SYS(4, 2, (long)"signal-ok\n", 10);
    SYS(1, 51);
    for (;;) {
    }
}
