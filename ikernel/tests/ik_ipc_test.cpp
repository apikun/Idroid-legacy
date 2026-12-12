// Host unit test for the port namespace (Milestone 4 core).
// Built with the host g++ against ik_core.cpp, ik_ipc.cpp, ik_ipc_msg.cpp.
#include "ik_kernel.h"

#include <cstdio>
#include <vector>

using idroid::ik::NameSpace;

static int fails = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) {                                                         \
            printf("ok   %s\n", msg);                                       \
        } else {                                                            \
            printf("FAIL %s\n", msg);                                       \
            fails++;                                                        \
        }                                                                   \
    } while (0)

int main() {
    NameSpace ipc;
    const uint32_t recv = ipc.make_receive();
    CHECK(recv != 0, "make_receive returns a name");
    CHECK(ipc.type(recv) == (1u << (idroid::ik::D_MACH_PORT_RIGHT_RECEIVE + 16)),
          "type() reports a receive right");

    const uint32_t send = ipc.make_send(recv);
    CHECK(send != 0 && send != recv, "make_send from the receive right");

    std::vector<uint8_t> msg(32, 0);
    msg[4] = 32;   // msgh_size
    for (int i = 24; i < 32; ++i) msg[i] = (uint8_t)(0x40 + i);
    uint32_t seqno = 99;
    int result = 99;
    CHECK(ipc.send(send, msg, -1, &seqno, &result), "send queues the message");

    std::vector<uint8_t> out;
    uint32_t seq2 = 0, from = 0;
    CHECK(ipc.receive(recv, &out, -1, &seq2, &from) == 0, "receive pops the message");
    CHECK(out.size() == 32 && out[24] == 0x40 + 24 && out[31] == 0x40 + 31, "payload intact");
    CHECK(seq2 == 0, "first message has sequence number 0");

    CHECK(ipc.send(send, msg, -1, &seqno, &result), "second send");
    CHECK(ipc.receive(recv, &out, -1, &seq2, &from) == 0 && seq2 == 1,
          "sequence number advances");

    CHECK(!ipc.send(0x03fffff0, msg, 0, &seqno, &result), "send to an unused name fails");
    CHECK(result == idroid::abi::MACH_SEND_INVALID_DEST, "result is MACH_SEND_INVALID_DEST");

    const uint32_t once = ipc.make_send_once(recv);
    CHECK(once != 0, "make_send_once");
    CHECK(ipc.send(once, msg, 0, &seqno, &result), "send-once right sends once");
    CHECK(ipc.receive(recv, &out, -1, &seq2, &from) == 0, "send-once message received");
    CHECK(!ipc.send(once, msg, 0, &seqno, &result), "send-once right is consumed");

    const uint32_t sem = ipc.make_receive();
    CHECK(ipc.sem_signal(sem, false) == 0, "semaphore_signal");
    CHECK(ipc.sem_wait(sem, 0) == 0, "semaphore_wait consumes the count");
    CHECK(ipc.sem_wait(sem, 2000000ll) != 0, "empty semaphore times out");

    const uint32_t set = ipc.make_set();
    CHECK(set != 0, "make_set");
    CHECK(ipc.insert_member(recv, set), "insert_member");
    CHECK(!ipc.insert_member(recv, set), "double insert fails");
    CHECK(ipc.extract_member(recv, set), "extract_member");

    CHECK(ipc.destroy(recv), "destroy removes all rights");
    const uint32_t dead_mask = 1u << (idroid::ik::D_MACH_PORT_RIGHT_DEAD_NAME + 16);
    const uint32_t t = ipc.type(recv);
    CHECK(t == 0 || t == dead_mask, "name is gone or a dead name");

    printf("%s (%d failure%s)\n", fails ? "FAILURES" : "ALL PASS", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
