// t_mach — Milestone 4 guest test: mach_msg round trip, semaphores, traps.
// Freestanding arm64 Mach-O; entry point `start`. Exit code is the verdict.
#include "syscall.h"

long g_errno;
unsigned int g_carry;

struct Msg {
    unsigned bits;
    unsigned size;
    unsigned remote;
    unsigned local;
    unsigned seqno;
    unsigned id;
    long payload;
};

__attribute__((used, noinline)) static void die(const char* why, long code) {
    SYS(4, 2, (long)why, 24);
    SYS(4, 2, (long)&code, 8);
    SYS(1, (int)code);
    for (;;) {
    }
}

__attribute__((used, noinline)) void start(void) {
    // 1. mach_reply_port: a receive right under a fresh name.
    long port = TRAP(-26);
    if (port == 0) die("reply_port", 11);   // names are opaque, generation may be anywhere

    // 2. mach_msg send to ourselves. MAKE_SEND (20) in the bits low byte:
    //    the destination name only holds a receive right.
    struct Msg m;
    m.bits = 20u << 0;   // remote disposition MAKE_SEND, local none
    m.size = sizeof(m);
    m.remote = (unsigned)port;
    m.local = 0;
    m.seqno = 0;
    m.id = 0x100;
    m.payload = 0x12345678;
    long rc = TRAP(-31, (long)&m, 1 /* MACH_SEND_MSG */, sizeof(m), 0, 0, 0);
    if (rc != 0) die("send", 12);

    // 3. receive it back (the buffer carries the message plus its trailer,
    //    and must not overlap m: the kernel writes rcv_size bytes here).
    struct { struct Msg m; unsigned char pad[16]; } r;
    __builtin_memset(&r, 0, sizeof(r));
    rc = TRAP(-31, (long)&r, 2 /* MACH_RCV_MSG */, 0, sizeof(r) + 16 /* + trailer */, (unsigned)port, 0);
    if (rc != 0) die("receive", 13);
    if (r.m.id != 0x100 || r.m.payload != 0x12345678) die("payload", 14);
    if (r.m.local != (unsigned)port) die("local_port", 15);
    if (r.m.seqno != 0) die("seqno0", 16);

    // 4. a second send/receive shows the queue sequence number advancing.
    m.seqno = 0;
    m.id = 0x101;
    if (TRAP(-31, (long)&m, 1, sizeof(m), 0, 0, 0) != 0) die("send2", 17);
    __builtin_memset(&r, 0, sizeof(r));
    if (TRAP(-31, (long)&r, 2, 0, sizeof(r) + 16, (unsigned)port, 0) != 0) die("receive2", 18);
    if (r.m.id != 0x101 || r.m.seqno != 1) die("seqno1", 19);

    // 5. send to a name that holds nothing: MACH_SEND_INVALID_DEST.
    struct Msg bad = m;
    bad.remote = 0x03fffff0;   // unused name space
    if (TRAP(-31, (long)&bad, 1, sizeof(bad), 0, 0, 0) != 0x10000003) die("invalid_dest", 20);

    // 6. semaphore through mach_port_construct (kernel-private flag).
    unsigned sem = 0;
    if (TRAP(-24, 0, 0x80000000u, 0, (long)&sem, 0, 0) != 0 || !sem) die("construct", 21);
    if (TRAP(-33, sem, 0, 0, 0, 0, 0) != 0) die("sem_signal", 22);
    if (TRAP(-36, sem, 0, 0, 0, 0, 0) != 0) die("sem_wait", 23);   // xnu-2422.115.4: -36 = wait
    // 6b. wait_signal pair: prime sem2 with one count, then trap -37 waits on
    // sem2 while signaling sem (the extra count on sem is harmless).
    unsigned sem2 = 0;
    if (TRAP(-24, 0, 0x80000000u, 0, (long)&sem2, 0, 0) != 0 || !sem2) die("construct2", 231);
    if (TRAP(-33, sem2, 0, 0, 0, 0, 0) != 0) die("prime", 232);
    if (TRAP(-37, sem2, sem, 0, 0, 0, 0) != 0) die("wait_signal", 233);

    // 7. timebase: A7 ratio 125/3 per the M4 assumption.
    unsigned tb[2] = {0, 0};
    if (TRAP(-89, (long)tb, 0, 0, 0, 0, 0) != 0) die("timebase", 24);
    if (tb[0] != 125 || tb[1] != 3) die("timebase_value", 25);

    // 8. port allocate + destroy.
    unsigned p2 = 0;
    if (TRAP(-16, 0, (long)&p2, 1 /* RECEIVE */, 0, 0, 0) != 0 || !p2) die("alloc", 26);
    if (TRAP(-17, 0, p2, 0, 0, 0, 0) != 0) die("destroy", 27);   // (task, name)

    SYS(4, 2, (long)"mach-ok\n", 8);
    SYS(1, 42);
    for (;;) {
    }
}
