// ik_ipc_msg.cpp — port reference counting, message queues and semaphores
// (the second half of idroid::ik::NameSpace; ik_ipc.cpp holds the rights).
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik.h"

#include <chrono>

namespace idroid {
namespace ik {

bool NameSpace::mod_refs(uint32_t name, uint32_t right_type, int delta) {
    std::unique_lock<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end() || it->second.type != right_type) return false;
    if (delta == 0) return true;
    if (right_type == D_MACH_PORT_RIGHT_DEAD_NAME) {
        long refs = (long)it->second.urefs + delta;
        if (refs > 0) {
            it->second.urefs = (uint32_t)refs;
            return true;
        }
        dead_names_--;
        names_.erase(it);
        return true;
    }
    if (right_type == D_MACH_PORT_RIGHT_RECEIVE || right_type == D_MACH_PORT_RIGHT_PORT_SET) {
        if (delta > 0 || (long)it->second.urefs + delta > 0) return true;
        // The last receive reference: the port (or set) is destroyed.
        auto pit = ports_.find(it->second.port);
        if (pit == ports_.end()) return false;
        kill_port_locked(&pit->second);
        return true;
    }
    if (right_type != D_MACH_PORT_RIGHT_SEND && right_type != D_MACH_PORT_RIGHT_SEND_ONCE)
        return false;
    long refs = (long)it->second.urefs + delta;
    if (refs < 0) return false;
    auto pit = ports_.find(it->second.port);
    if (pit == ports_.end()) return false;
    Port* p = &pit->second;
    it->second.urefs = (uint32_t)refs;
    if (right_type == D_MACH_PORT_RIGHT_SEND) p->sends += delta;
    else p->send_once += delta;
    if (refs > 0) return true;
    if (right_type == D_MACH_PORT_RIGHT_SEND) {
        if (p->receive && p->sends == 0 && p->no_senders_requested)
            notify_locked(p, p->id, kNotifyNoSenders, 0);
    } else if (p->receive) {
        notify_locked(p, p->id, kNotifySendOnce, 0);
    }
    drop_right_locked(p, it);
    maybe_free_port_locked(p);
    return true;
}

bool NameSpace::send(uint32_t name, const std::vector<uint8_t>& msg, int timeout_ms,
                     uint32_t* seqno, int* result) {
    std::unique_lock<std::mutex> lock(mu_);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        auto it = names_.find(name);
        *result = abi::MACH_SEND_INVALID_DEST;
        if (it == names_.end()) return false;
        const Right r = it->second;
        if (r.type != D_MACH_PORT_RIGHT_SEND && r.type != D_MACH_PORT_RIGHT_SEND_ONCE &&
            r.type != D_MACH_PORT_RIGHT_RECEIVE)
            return false;   // RECEIVE also accepted: an implicit send right, as in xnu
        auto pit = ports_.find(r.port);
        if (pit == ports_.end()) return false;
        Port* p = &pit->second;
        if (p->is_set || !p->receive) return false;

        // Semaphores and timers are "sent to" by making them runnable.
        if (p->is_semaphore || p->is_timer) {
            p->sem_count++;
            consume_send_once_locked(p, it);
            cv_.notify_all();
            *seqno = 0;
            return true;
        }
        if (p->queue.size() >= kQueueLimit) {
            if (timeout_ms == 0) {
                *result = abi::MACH_SEND_TIMED_OUT;
                return false;
            }
            if (timeout_ms < 0) {
                cv_.wait(lock);
            } else if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
                *result = abi::MACH_SEND_TIMED_OUT;
                return false;
            }
            continue;
        }
        *seqno = p->seqno++;   // xnu: the first message on a port has seqno 0
        p->queue.push_back(QueuedMsg{msg, *seqno, 0});
        consume_send_once_locked(p, it);
        cv_.notify_all();
        return true;
    }
}

// A send-once right is consumed by the send that uses it.
void NameSpace::consume_send_once_locked(Port* p, std::unordered_map<uint32_t, Right>::iterator it) {
    if (it->second.type != D_MACH_PORT_RIGHT_SEND_ONCE) return;
    p->send_once -= (int)it->second.urefs;
    drop_right_locked(p, it);
}

bool NameSpace::take_message_locked(const std::vector<uint32_t>& ids, std::vector<uint8_t>* msg,
                                    uint32_t* seqno, uint32_t* from) {
    for (uint32_t id : ids) {
        auto it = ports_.find(id);
        if (it == ports_.end() || it->second.queue.empty()) continue;
        const QueuedMsg& q = it->second.queue.front();
        *msg = q.bytes;
        *seqno = q.seqno;
        *from = q.from;
        it->second.queue.pop_front();
        cv_.notify_all();   // a blocked sender may now have room
        return true;
    }
    return false;
}

int NameSpace::receive(uint32_t name, std::vector<uint8_t>* msg, int timeout_ms,
                       uint32_t* seqno, uint32_t* from) {
    std::unique_lock<std::mutex> lock(mu_);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        auto it = names_.find(name);
        if (it == names_.end()) {
            if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] rcv %x: no such name\n", name);
            return abi::MACH_RCV_INVALID_NAME;
        }
        const uint32_t kind = it->second.type;
        if (kind != D_MACH_PORT_RIGHT_RECEIVE && kind != D_MACH_PORT_RIGHT_PORT_SET) {
            if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] rcv %x: wrong type %u\n", name, kind);
            return abi::MACH_RCV_INVALID_NAME;
        }
        auto pit = ports_.find(it->second.port);
        if (pit == ports_.end()) return abi::MACH_RCV_INVALID_NAME;
        Port* p = &pit->second;
        bool got;
        if (kind == D_MACH_PORT_RIGHT_PORT_SET) {
            got = take_message_locked(p->members, msg, seqno, from);
        } else {
            got = take_message_locked(std::vector<uint32_t>{p->id}, msg, seqno, from);
        }
        if (got) return 0;
        if (timeout_ms == 0) return abi::MACH_RCV_TIMED_OUT;
        if (timeout_ms < 0) {
            cv_.wait(lock);
        } else if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            return abi::MACH_RCV_TIMED_OUT;
        }
    }
}

int NameSpace::sem_signal(uint32_t name, bool all) {
    std::unique_lock<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end())
        return abi::KERN_INVALID_NAME;
    if (it->second.type != D_MACH_PORT_RIGHT_SEND &&
        it->second.type != D_MACH_PORT_RIGHT_RECEIVE)
        return abi::KERN_INVALID_RIGHT;
    auto pit = ports_.find(it->second.port);
    if (pit == ports_.end()) return abi::KERN_INVALID_RIGHT;
    Port* p = &pit->second;
    if (!p->is_semaphore) {
        // Single-task simplification: the first semaphore op claims the port.
        // A port that already queues messages cannot become a semaphore.
        if (!p->queue.empty()) return abi::KERN_INVALID_ARGUMENT;
        p->is_semaphore = true;
    }
    p->sem_count++;
    if (all) p->sem_count++;   // no waiter accounting in the single-task kernel
    cv_.notify_all();
    return abi::KERN_SUCCESS;
}

int NameSpace::sem_wait(uint32_t name, long long timeout_ns) {
    std::unique_lock<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end())
        return abi::KERN_INVALID_NAME;
    if (it->second.type != D_MACH_PORT_RIGHT_SEND &&
        it->second.type != D_MACH_PORT_RIGHT_RECEIVE)
        return abi::KERN_INVALID_RIGHT;
    auto pit = ports_.find(it->second.port);
    if (pit == ports_.end()) return abi::KERN_INVALID_RIGHT;
    Port* p = &pit->second;
    if (!p->is_semaphore) return abi::KERN_INVALID_RIGHT;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::nanoseconds(timeout_ns > 0 ? timeout_ns : 0);
    for (;;) {
        if (p->sem_count > 0) {
            p->sem_count--;
            return abi::KERN_SUCCESS;
        }
        if (timeout_ns == 0) return abi::KERN_OPERATION_TIMED_OUT;
        if (timeout_ns < 0) {
            cv_.wait(lock);
        } else if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            return abi::KERN_OPERATION_TIMED_OUT;
        }
    }
}

}  // namespace ik
}  // namespace idroid
