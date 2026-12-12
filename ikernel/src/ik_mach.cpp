// ik_mach.cpp — Mach traps and mach_msg (Milestone 4).
//
// One task, so the port namespace is per process and rights carried in a
// message are transferred when the message is sent. Out-of-line data is copied
// at send time and mapped into the guest afresh when the message is received.
//
// UNVERIFIED against real libsystem_kernel (no decrypted firmware). The LP64
// descriptor layout follows osfmk/mach/message.h; the trap numbers follow the
// M2 notes (docs/reports/syscalls-11D257.json) and xnu-2422 syscall_sw.h.
// mach_timebase_info reports the A7 ratio 125/3 (assumption, not measured).
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <cstring>

#include "ik_lx.h"

namespace idroid {
namespace ik {
namespace {
constexpr uint64_t kPage = 0x1000;
constexpr uint32_t kComplex = 0x80000000u;
// Port descriptors carry a disposition in 16..22 (MACH_MSG_TYPE_MOVE_RECEIVE
// .. COPY_RECEIVE) and a type of 0, 16, 17 or 18. Other descriptors are 20
// bytes and start with a guest address.
bool is_port_desc(const uint8_t* d) {
    const uint16_t disp = (uint16_t)(d[0] | (d[1] << 8));
    const uint16_t type = (uint16_t)(d[2] | (d[3] << 8));
    const uint32_t pad = (uint32_t)d[4] | ((uint32_t)d[5] << 8) | ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 24);
    return disp >= 16 && disp <= 22 && (type == 0 || (type >= 16 && type <= 18)) && pad == 0;
}
uint16_t ld16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t ld32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t ld64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
void st16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void st32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
void st64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

uint64_t vm_alloc(uint64_t size) {
    long r = lx::sys6(lx::mmap, 0, (long)size, 3, 0x22 /* PRIVATE|ANON */, -1, 0);
    if (r < 0) return 0;
    g_proc->regions.add((uint64_t)r, size);
    return (uint64_t)r;
}

// Translates the rights a message carries into names in this namespace and
// appends out-of-line data to `tail`. Returns a mach_msg result code.
uint32_t process_descriptors(Thread* kt, std::vector<uint8_t>* body, std::vector<uint8_t>* tail,
                             bool sending) {
    NameSpace& ipc = kt->proc->ipc;
    if (body->size() < 4) return abi::MACH_SEND_INVALID_HEADER;
    const uint32_t count = ld32(body->data());
    size_t off = 4;
    for (uint32_t i = 0; i < count; ++i) {
        if (off + 12 > body->size()) return abi::MACH_SEND_INVALID_MEMORY;
        uint8_t* d = body->data() + off;
        const size_t dsize = is_port_desc(d) ? 12 : 20;
        if (off + dsize > body->size()) return abi::MACH_SEND_INVALID_MEMORY;
        if (dsize == 12) {
            if (!sending) return 0;   // rights were fixed up when the message was sent
            const uint16_t disp = ld16(d);
            const uint32_t name = ipc.insert_right(ld32(d + 8), disp);
            if (!name) return abi::MACH_SEND_INVALID_RIGHT;
            st16(d, disp);                       // disposition is left as the sender wrote it
            st16(d + 2, disp == 16 || disp == 22 ? 16 : (disp == 18 || disp == 21 ? 18 : 17));
            st32(d + 8, name);
        } else {
            const uint64_t addr = ld64(d);
            const uint32_t count_or_size = ld32(d + 8);
            const bool ports = ld16(d + 16) != 0;   // 0: out-of-line data; other: port array
            const uint64_t bytes = ports ? (uint64_t)count_or_size * 4 : count_or_size;
            if (sending) {
                if (bytes && !ik_valid(addr, bytes)) return abi::MACH_SEND_INVALID_MEMORY;
                const size_t at = tail->size();
                tail->resize(at + bytes);
                ik_read(addr, tail->data() + at, (size_t)bytes);
                st64(d, at);                   // offset of the data behind the message
            } else {
                const uint64_t mem = bytes ? vm_alloc((bytes + kPage - 1) & ~(kPage - 1)) : 0;
                if (bytes && !mem) return abi::MACH_RCV_INVALID_NAME;
                if (bytes) memcpy((void*)mem, tail->data() + addr, (size_t)bytes);
                st64(d, mem);
            }
        }
        off = (off + dsize + 3) & ~(size_t)3;
    }
    return 0;
}

// The MIG NDR record, copied byte-for-byte from the real 11D257
// libsystem_kernel (cache file offset 0x1105b018).
const uint8_t kMigNdr[8] = {0, 0, 0, 0, 1, 0, 0, 0};

// Builds a MIG reply and queues it on the request's reply port. Reply
// conventions measured from the real 11D257 libsystem_kernel client stubs:
//  - simple reply: id = req + 100, size = 36 (Head + NDR + RetCode), RetCode
//    at +32 (mach_port_type's stub checks id 0xce5 and size 0x24 exactly);
//  - port-returning reply (task_get_special_port): COMPLEX, id = req + 100,
//    size = 40, body count 1 at +24, the K64 port descriptor with the name's
//    low word at +28 and {pad2:16, disposition:MAKE_SEND(17), type:0} at +36,
//    success implied — the client validates the descriptor and copies the
//    name from +28.
void mig_reply(Thread* kt, uint32_t reply_port, uint32_t req_id, uint32_t ret_code,
               const uint32_t* outs, int n_outs) {
    const uint32_t size = 24u + 8u + 4u + 4u * (uint32_t)n_outs;
    std::vector<uint8_t> r(size);
    st32(r.data() + 0, 19);   // MACH_MSGH_BITS(COPY_SEND, 0): non-negative, not complex
    st32(r.data() + 4, size);
    st32(r.data() + 8, reply_port);
    st32(r.data() + 12, 0);   // local: kernel
    st32(r.data() + 16, 0);   // voucher
    st32(r.data() + 20, req_id + 100);
    memcpy(r.data() + 24, kMigNdr, 8);
    st32(r.data() + 32, ret_code);
    for (int i = 0; i < n_outs; ++i) st32(r.data() + 36 + 4 * i, outs[i]);
    if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] mig_reply simple -> port %x size %u rc=%x\n",
                                    reply_port, size, ret_code);
    uint32_t seqno = 0;
    int rc = 0;
    kt->proc->ipc.send(reply_port, r, 0, &seqno, &rc);
}

// Complex reply carrying one port right (MAKE_SEND disposition), the K64
// 12-byte descriptor wire format (name at +28, meta at +36, size 40).
void mig_port_reply(Thread* kt, uint32_t reply_port, uint32_t req_id, uint32_t port) {
    std::vector<uint8_t> r(40);
    st32(r.data() + 0, 0x80000013u);   // COMPLEX | MACH_MSGH_BITS(COPY_SEND, 0)
    st32(r.data() + 4, 40);
    st32(r.data() + 8, reply_port);
    st32(r.data() + 12, 0);
    st32(r.data() + 16, 0);
    st32(r.data() + 20, req_id + 100);
    st32(r.data() + 24, 1);            // msgh_body: one descriptor
    st32(r.data() + 28, port);         // descriptor name (low word of the K64 8-byte name)
    st32(r.data() + 32, 0);            // name high word
    st32(r.data() + 36, 0x00110000u);  // pad2:16=0, disposition=17 (MAKE_SEND), type=0
    if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] mig_reply port -> %x name %x\n", reply_port, port);
    uint32_t seqno = 0;
    int rc = 0;
    kt->proc->ipc.send(reply_port, r, 0, &seqno, &rc);
}

// Answers the kernel-port RPCs real libSystem makes at startup. Requests
// arrive as mach_msg to the task/host ports; xnu answers them with MIG
// handlers, which ikernel reproduces for the calls observed in the real runs.
// Returns true when the request was handled.
bool answer_kernel_rpc(Thread* kt, uint32_t dest, const uint8_t* hdr, const std::vector<uint8_t>& body) {
    Process& p = *kt->proc;
    const uint32_t zero_out = 0;   // MACH_PORT_NULL for special-port queries
    // task_self_trap / host_self_trap mint NEW names for the same kernel port
    // on every call, so route on the port behind the name, not the name.
    const uint32_t dp = p.ipc.port_id(dest);
    if (dp == 0) return false;
    const bool is_task = dp == p.ipc.port_id(p.task_port);
    const bool is_host = dp == p.ipc.port_id(p.host_port);
    if (!is_task && !is_host) return false;
    const uint32_t id = ld32(hdr + 20);
    const uint32_t reply_port = ld32(hdr + 12);
    if (getenv("IK_DEBUG"))
        fprintf(stderr, "[ik] rpc id=%u arg=%x\n", id, ld32(body.data() + 32));
    // body layout: NDR record (8) then in args
    if (id == 200 && is_host) {   // host_info(host, flavor, OUT info, CountInOut)
        const uint32_t flavor = ld32(body.data() + 32);
        if (flavor == 1) {   // HOST_BASIC_INFO (xnu-2422 host_info.h: 12 integers)
            const uint32_t info[12] = {
                1,            // max_cpus
                1,            // avail_cpus
                0x40000000,   // memory_size: 1 GiB, an ikernel constant
                0x0100000c,   // cpu_type: arm64, from the real binaries
                0,            // cpu_subtype: ARM64_ALL
                0,            // cpu_threadtype
                1,            // physical_cpu
                1,            // physical_cpu_max
                1,            // logical_cpu
                1,            // logical_cpu_max
                0x40000000, 0x40000000,   // max_mem (64-bit, as two words)
            };
            const uint32_t outs[13] = {12, info[0], info[1], info[2], info[3], info[4],
                                       info[5], info[6], info[7], info[8], info[9],
                                       info[10], info[11]};
            mig_reply(kt, reply_port, id, 0 /* KERN_SUCCESS */, outs, 13);
            return true;
        }
        if (flavor == 5) {   // HOST_PRIORITY_INFO (xnu-2422 osfmk/kern/host.c,
            // filled from osfmk/kern/sched.h constants). libpthread's
            // __pthread_init reads user_priority, minimum_priority and
            // maximum_priority and PTHREAD_ABORTs when the call fails.
            const uint32_t outs[9] = {8,
                80,   // kernel_priority  = MINPRI_KERNEL
                80,   // system_priority  = MINPRI_KERNEL
                64,   // server_priority  = MINPRI_RESERVED
                31,   // user_priority    = BASEPRI_DEFAULT
                0,    // depress_priority = DEPRESSPRI
                0,    // idle_priority    = IDLEPRI
                0,    // minimum_priority = MINPRI_USER
                79};  // maximum_priority = MAXPRI_RESERVED
            mig_reply(kt, reply_port, id, 0 /* KERN_SUCCESS */, outs, 9);
            return true;
        }
        mig_reply(kt, reply_port, id, abi::KERN_INVALID_ARGUMENT, nullptr, 0);
        return true;
    }
    if (id == 202 && is_host) {   // host_page_size(host, OUT pagesize)
        const uint32_t outs[1] = {4096};
        mig_reply(kt, reply_port, id, 0 /* KERN_SUCCESS */, outs, 1);
        return true;
    }
    if (id == 206 && is_host) {   // host_get_io_master(host, OUT io_master)
        // Routine order in osfmk/mach/mach_host.defs (subsystem base 200):
        // 200 host_info, 201 kernel_version, 202 page_size, 203 _page_size,
        // 204 memory_entry, 205 processor_info, 206 get_io_master. The
        // 11D257 libSystem init queries it and retries in a sleep loop
        // (libsystem_c __semwait_signal(0,0,1,1)) until it succeeds.
        if (!p.io_master_port) p.io_master_port = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
        mig_port_reply(kt, reply_port, id, p.io_master_port);
        return true;
    }
    if (id == 207 && is_host) {   // host_get_clock_service(host, clock, OUT port)
        const uint32_t port = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
        mig_port_reply(kt, reply_port, id, port);
        return true;
    }
    if (id == 3418 && is_task) {   // task.defs semaphore_create(task, OUT name, policy, value)
        // The libSystem initializer creates its semaphore through the MIG
        // route (40-byte message: NDR + policy + value), not the trap.
        const uint32_t value = ld32(body.data() + 36);
        Port* port = nullptr;
        const uint32_t name = p.ipc.make_receive(&port);
        if (!name) {
            mig_reply(kt, reply_port, id, abi::KERN_FAILURE, nullptr, 0);
            return true;
        }
        if (port) {
            port->is_semaphore = true;
            port->sem_count = (int)(int32_t)value;
        }
        mig_port_reply(kt, reply_port, id, name);
        return true;
    }
    if (id == 3409 && is_task) {
        // task_get_special_port(task, which, OUT port). On the real 11D257
        // arm64 kernel this routine is 3409 (measured: the running guest
        // queried it with which=TASK_BOOTSTRAP_PORT=4); the opensource
        // xnu-2422 x86 table has it at 3404 — Apple renumbered the MIG ids for
        // arm64. liblaunch aborts when the bootstrap port is NULL, so the
        // kernel hands out its own bootstrap port name.
        uint32_t which = ld32(body.data() + 32);
        uint32_t port = 0;
        if (which == 4) port = p.bootstrap_port;          // TASK_BOOTSTRAP_PORT
        else if (which == 1) port = p.task_port;          // TASK_KERNEL_PORT
        else if (which == 2) port = p.host_port;          // TASK_HOST_PORT
        else {
            mig_reply(kt, reply_port, id, abi::KERN_INVALID_ARGUMENT, nullptr, 0);
            return true;
        }
        mig_port_reply(kt, reply_port, id, port);
        return true;
    }
    if (id == 3201 && is_task) {   // mach_port_type(task, name, OUT ptype)
        const uint32_t name = ld32(body.data() + 32);
        const uint32_t type = p.ipc.type(name);
        if (!type) {
            mig_reply(kt, reply_port, id, abi::KERN_INVALID_NAME, nullptr, 0);
            return true;
        }
        mig_reply(kt, reply_port, id, 0 /* KERN_SUCCESS */, &type, 1);
        return true;
    }
    // Every other kernel-port RPC: a MIG error reply keeps the client's
    // unpacking path well-defined (RetCode != KERN_SUCCESS).
    mig_reply(kt, reply_port, id, abi::KERN_NOT_SUPPORTED, nullptr, 0);
    return true;
}

uint32_t msg_send(Thread* kt, uint64_t msg, uint32_t send_size, int timeout_ms) {
    // xnu-2422 osfmk/ipc/mach_msg.c ipc_kmsg_get(): the send size comes from
    // the mach_msg send_size argument, and the kernel rewrites the header's
    // msgh_size with it ("kmsg->ikm_header->msgh_size = send_size;"). The real
    // MIG stubs never store msgh_size, so the header field is garbage here.
    if (send_size < 24 || (send_size & 3) || send_size > (1u << 20))
        return abi::MACH_SEND_MSG_TOO_SMALL;
    if (!ik_valid(msg, send_size)) return abi::MACH_SEND_INVALID_MEMORY;
    std::vector<uint8_t> body(send_size);
    ik_read(msg, body.data(), send_size);
    if (getenv("IK_DEBUG"))
        fprintf(stderr, "[ik] msg_send size=%u bits=%x remote=%x local=%x id=%x\n", send_size,
                ld32(body.data()), ld32(body.data() + 8), ld32(body.data() + 12),
                ld32(body.data() + 20));
    std::vector<uint8_t> tail;
    if (ld32(body.data()) & kComplex) {
        std::vector<uint8_t> desc(body.begin() + 24, body.end());
        const uint32_t rc = process_descriptors(kt, &desc, &tail, true);
        if (rc) return rc;
        memcpy(body.data() + 24, desc.data(), desc.size());
    }
    body.insert(body.end(), tail.begin(), tail.end());
    // msgh_bits low byte: MAKE_SEND / MAKE_SEND_ONCE create the right from a
    // receive right and move it into the message; the receiver's view of the
    // destination stays the receive-right name it holds.
    uint32_t dest = ld32(body.data() + 8);
    const uint32_t disp = ld32(body.data()) & 0xff;
    uint32_t kernel_right = 0;
    if (disp == 20 /* MAKE_SEND */) kernel_right = kt->proc->ipc.make_send(dest);
    else if (disp == 21 /* MAKE_SEND_ONCE */) kernel_right = kt->proc->ipc.make_send_once(dest);
    if (disp == 20 || disp == 21) {
        if (!kernel_right) return abi::MACH_SEND_INVALID_DEST;   // xnu: bad destination name
        st32(body.data() + 8, dest);
    }
    uint32_t seqno = 0;
    int result = 0;
    // Kernel-port RPCs (task/host ports) are answered by the kernel itself,
    // never queued: the reply goes straight onto the request's reply port so
    // the client's receive phase finds it.
    if (answer_kernel_rpc(kt, dest, body.data(), body)) return 0;
    const bool ok = kt->proc->ipc.send(kernel_right ? kernel_right : dest, body, timeout_ms,
                                       &seqno, &result);
    if (disp == 20) kt->proc->ipc.deallocate(kernel_right);   // moved with the message
    return ok ? 0 : (uint32_t)result;
}

uint32_t msg_receive(Thread* kt, uint64_t msg, uint32_t rcv_size, uint32_t local, int timeout_ms) {
    std::vector<uint8_t> m;
    uint32_t seqno = 0, from = 0;
    const int rc = kt->proc->ipc.receive(local, &m, timeout_ms, &seqno, &from);
    if (rc) return (uint32_t)rc;
    const uint32_t size = ld32(m.data() + 4);
    st32(m.data() + 12, local);
    st32(m.data() + 16, seqno);
    if ((ld32(m.data()) & kComplex) && m.size() > size) {
        std::vector<uint8_t> desc(m.begin() + 24, m.begin() + size);
        std::vector<uint8_t> tail(m.begin() + size, m.end());
        const uint32_t failed = process_descriptors(kt, &desc, &tail, false);
        if (failed) return failed;
        memcpy(m.data() + 24, desc.data(), desc.size());
    }
    const uint32_t total = size + 8;   // message plus the minimal trailer
    if (total > rcv_size) {
        st32(m.data() + 4, total);
        ik_write(msg, m.data(), 24);
        return abi::MACH_RCV_TOO_LARGE;
    }
    // The delivered message keeps the SENDER's msgh_size (40 for the MIG
    // replies): the real client stubs check it exactly (task_get_special_port
    // requires 0x28), and xnu's ipc_kmsg_put preserves the field. The 8-byte
    // trailer is appended after the message body.
    const uint8_t trailer[8] = {8, 0, 0, 0, 0, 0, 0, 0};
    if (getenv("IK_DEBUG") && m.size() >= 40)
        fprintf(stderr, "[ik] rcv reply: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
                ld32(m.data()), ld32(m.data() + 4), ld32(m.data() + 8), ld32(m.data() + 12),
                ld32(m.data() + 16), ld32(m.data() + 20), ld32(m.data() + 24),
                ld32(m.data() + 28), ld32(m.data() + 32), ld32(m.data() + 36));
    if (!ik_write(msg, m.data(), size) || !ik_write(msg + size, trailer, 8)) {
        if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] rcv write failed size=%u\n", size);
        return abi::MACH_RCV_INVALID_NAME;
    }
    return 0;
}

uint32_t mach_msg(Thread* kt, uint64_t msg, uint32_t option, uint32_t send_size, uint32_t rcv_size,
                  uint32_t rcv_name, int timeout) {
    if (!ik_valid(msg, 24)) return abi::MACH_SEND_INVALID_MEMORY;
    uint32_t local = rcv_name;
    if (!local) {
        uint8_t hdr[24];
        ik_read(msg, hdr, 24);
        local = ld32(hdr + 12);
    }
    if (option & abi::MACH_SEND_MSG) {
        const uint32_t rc = msg_send(kt, msg, send_size,
                                     (option & abi::MACH_SEND_TIMEOUT) ? timeout : -1);
        if (rc) return rc;
    }
    if (option & abi::MACH_RCV_MSG) {
        if (!local) return abi::MACH_RCV_INVALID_NAME;
        const uint32_t rc = msg_receive(kt, msg, rcv_size, local,
                                        (option & abi::MACH_RCV_TIMEOUT) ? timeout : -1);
        if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] rcv phase done rc=%x\n", rc);
        return rc;
    }
    return 0;
}

uint32_t write_name(Thread*, uint64_t addr, uint32_t name) {
    return ik_write(addr, &name, 4) ? abi::KERN_SUCCESS : abi::KERN_INVALID_ARGUMENT;
}
}  // namespace

uint64_t ik_mach(Thread* kt, int trap, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                 uint64_t a4, uint64_t a5) {
    (void)a0;   // every trap takes the task/port first; this is a single task
    Process& p = *kt->proc;
    NameSpace& ipc = p.ipc;
    switch (trap) {
    case -26: return ipc.make_receive();                      // mach_reply_port
    case -27: return ipc.make_send(kt->kport);                // thread_self
    case -28: return ipc.make_send(p.task_port);              // task_self
    case -29: return ipc.make_send(p.host_port);              // host_self
    case -10: {  // mach_vm_allocate_trap(task, &address, size, flags)
        uint64_t size = (a2 + kPage - 1) & ~(kPage - 1);
        if (!size) size = kPage;
        uint64_t want = 0;
        if (!(a3 & 1 /* MACH_VM_FLAGS_ANYWHERE */)) {
            if (!ik_read(a1, &want, 8)) return abi::KERN_INVALID_ARGUMENT;
            long r = lx::sys6(lx::mmap, (long)want, (long)size, 3, 0x32 /* FIXED|PRIVATE|ANON */, -1, 0);
            if (r < 0) return abi::KERN_NO_SPACE;
            p.regions.add(want, size);
            return abi::KERN_SUCCESS;
        }
        const uint64_t mem = vm_alloc(size);
        if (!ik_write(a1, &mem, 8)) {
            lx::sys2(lx::munmap, (long)mem, (long)size);
            p.regions.remove(mem, size);
            return abi::KERN_INVALID_ARGUMENT;
        }
        return abi::KERN_SUCCESS;
    }
    case -12:  // mach_vm_deallocate_trap(task, address, size) — arm64 number (xnu-2422 syscall_sw.h:87)
        if (a1 && a2 && !g_kernel_ranges.overlaps(a1, a2)) {
            const uint64_t len = (a2 + kPage - 1) & ~(kPage - 1);
            lx::sys2(lx::munmap, (long)a1, (long)len);
            p.regions.remove(a1, len);
        }
        return abi::KERN_SUCCESS;
    case -14:  // mach_vm_protect_trap(task, address, size, set_maximum, new_protection) — arm64 -14 (syscall_sw.h:88)
        return lx::sys3(lx::mprotect, (long)a1, (long)a2, (long)(a4 & 7)) < 0 ? abi::KERN_PROTECTION_FAILURE
                                                                             : abi::KERN_SUCCESS;
    case -15: {  // mach_vm_map_trap(task, &address, size, mask, flags, cur_prot) — arm64 -15 (syscall_sw.h:89); real pthread TSD/stack allocation
        const uint64_t mask = a3;
        const uint64_t span = mask ? (a2 + mask) : a2;
        long got = lx::sys6(lx::mmap, 0, (long)span, 3, 0x22, -1, 0);
        if (got < 0) return abi::KERN_NO_SPACE;
        const uint64_t lo = mask ? (((uint64_t)got + mask) & ~mask) : (uint64_t)got;
        if (lo != (uint64_t)got) lx::sys2(lx::munmap, got, (long)(lo - (uint64_t)got));
        if (lo + a2 < (uint64_t)got + span)
            lx::sys2(lx::munmap, (long)(lo + a2), (long)((uint64_t)got + span - lo - a2));
        p.regions.add(lo, a2);
        return ik_write(a1, &lo, 8) ? abi::KERN_SUCCESS : abi::KERN_INVALID_ARGUMENT;
    }
    case -16: {  // mach_port_allocate_trap(task, &name, right)
        uint32_t name = 0;
        if (a2 == 1) name = ipc.make_receive();
        else if (a2 == 4) name = ipc.make_set();
        else return abi::KERN_INVALID_ARGUMENT;
        return write_name(kt, a1, name);
    }
    case -17: return ipc.destroy((uint32_t)a1) ? abi::KERN_SUCCESS : abi::KERN_INVALID_NAME;
    case -18: return ipc.deallocate((uint32_t)a1) ? abi::KERN_SUCCESS : abi::KERN_INVALID_NAME;
    case -19:  // mach_port_mod_refs_trap(task, name, right, delta)
        return ipc.mod_refs((uint32_t)a1, (uint32_t)a2, (int)(int32_t)a3) ? abi::KERN_SUCCESS
                                                                          : abi::KERN_INVALID_RIGHT;
    case -20:  // mach_port_move_member_trap(task, member, after, set)
        return ipc.move_member((uint32_t)a1, (uint32_t)a3) ? abi::KERN_SUCCESS : abi::KERN_INVALID_ARGUMENT;
    case -22:  // mach_port_insert_right_trap: not implemented without MIG semantics
        return abi::KERN_NOT_SUPPORTED;
    case -24: {  // mach_port_construct_trap(task, options, context, &name); IK_MPO_SEMAPHORE flag
        Port* port = nullptr;
        const uint32_t name = ipc.make_receive(&port);
        if (!name) return abi::KERN_FAILURE;
        if (a1 & IK_MPO_SEMAPHORE) {
            if (!port) return abi::KERN_FAILURE;
            port->is_semaphore = true;
            port->sem_count = (int)(int32_t)a2;
        }
        if (!ik_write(a3, &name, 4)) {
            ipc.destroy(name);
            return abi::KERN_INVALID_ARGUMENT;
        }
        return abi::KERN_SUCCESS;
    }
    case -25:  // mach_port_destruct_trap(task, name, srefs, guard)
        return ipc.destroy((uint32_t)a1) ? abi::KERN_SUCCESS : abi::KERN_INVALID_NAME;
    case -31:  // mach_msg_trap
    case -32:  // mach_msg_overwrite
        return mach_msg(kt, a0, (uint32_t)a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4, (int)(int32_t)a5);
    // Trap -3: on the real 11D257 kernel (xnu-2422.115.4, osfmk/kern/syscall_sw.c
    // entry 3) this is kern_invalid. The real libsystem_kernel keeps one `svc`
    // fallback there — the commpage-degenerate path of mach_absolute_time
    // (0x18e279a94 in the cache text, taken when the commpage generation byte
    // is 0). ikernel maps the commpage zeroed, so real guests take this path;
    // the kernel answers with host monotonic time in A7 ticks (1 tick = 125/3
    // ns, the ratio reported by trap -89) so timing consumers keep working.
    // This is a deliberate deviation from the real kernel, documented in
    // docs/ARCHITECTURE-MILESTONE-5.md.
    case -3: {  // mach_absolute_time (commpage-degenerate fallback)
        struct { long sec, nsec; } now{0, 0};
        lx::sys2(lx::clock_gettime, 1 /* CLOCK_MONOTONIC */, (long)&now);
        const long long ns = (long long)now.sec * 1000000000ll + now.nsec;
        return (uint64_t)(ns * 3 / 125);
    }
    case -33: return (uint64_t)(uint32_t)ipc.sem_signal((uint32_t)a0, false);   // semaphore_signal
    case -34: return (uint64_t)(uint32_t)ipc.sem_signal((uint32_t)a0, true);    // semaphore_signal_all
    case -35:  // semaphore_signal_thread: thread selection is not modelled in a
               // single-task kernel; the signal is delivered to the semaphore
        return (uint64_t)(uint32_t)ipc.sem_signal((uint32_t)a0, false);
    case -36:  // semaphore_wait_trap(wait) — xnu-2422.115.4 syscall_sw.h:111
        return (uint64_t)(uint32_t)ipc.sem_wait((uint32_t)a0, -1);
    case -37:  // semaphore_wait_signal_trap(wait, signal) — syscall_sw.h:112
        if (ipc.sem_signal((uint32_t)a1, false) != 0) return abi::KERN_INVALID_NAME;
        return (uint64_t)(uint32_t)ipc.sem_wait((uint32_t)a0, -1);
    case -38:  // semaphore_timedwait_trap(wait, tv_sec, tv_nsec) — syscall_sw.h:114
        return (uint64_t)(uint32_t)ipc.sem_wait((uint32_t)a0,
                                                (long long)a1 * 1000000000ll + (long long)a2);
    case -39:  // semaphore_timedwait_signal_trap(wait, signal, tv_sec, tv_nsec) — :114
        if (ipc.sem_signal((uint32_t)a1, false) != 0) return abi::KERN_INVALID_NAME;
        return (uint64_t)(uint32_t)ipc.sem_wait((uint32_t)a0,
                                                (long long)a2 * 1000000000ll + (long long)a3);
    case -21:  // mach_port_notify_trap: no notifications are generated for this port
        return abi::KERN_NOT_SUPPORTED;
    case -59: case -60: case -61:   // swtch, swtch_pri: yield
        lx::sys0(124 /* sched_yield */);
        return abi::KERN_SUCCESS;
    case -62: {  // clock_sleep(clock, flags, sec, nsec, result)
        struct { long sec, nsec; } ts{(long)(int64_t)a2, (long)(int64_t)a3};
        lx::sys2(lx::nanosleep, (long)&ts, 0);
        uint64_t zero = 0;
        if (a4) ik_write(a4, &zero, 8);
        return abi::KERN_SUCCESS;
    }
    case -89: {  // mach_timebase_info(&tb)
        const uint32_t tb[2] = {125, 3};
        return ik_write(a0, tb, 8) ? abi::KERN_SUCCESS : abi::KERN_INVALID_ARGUMENT;
    }
    case -90: {  // mach_wait_until(deadline in ticks)
        struct { long sec, nsec; } now{0, 0};
        lx::sys2(lx::clock_gettime, 1 /* CLOCK_MONOTONIC */, (long)&now);
        const long long now_ticks = ((long long)now.sec * 1000000000ll + now.nsec) * 3 / 125;
        long long ns = ((long long)a0 - now_ticks) * 125 / 3;
        if (ns > 0) {
            struct { long sec, nsec; } ts{ns / 1000000000ll, ns % 1000000000ll};
            lx::sys2(lx::nanosleep, (long)&ts, 0);
        }
        return abi::KERN_SUCCESS;
    }
    default:
        p.n_unimplemented++;
        return abi::KERN_NOT_SUPPORTED;
    }
}

}  // namespace ik
}  // namespace idroid
