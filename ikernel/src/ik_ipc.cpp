// ik_ipc.cpp — the Mach port namespace: rights, sets, message queues,
// semaphores and kernel-generated notifications.
//
// Semantics follow xnu's ipc/mach_port.c and ipc/mach_msg.c as far as a
// single-task compatibility kernel needs them: names are per-task, rights are
// reference counted, a port without a receive right turns its send rights into
// dead names, and destroying a receive right destroys the port. What is NOT
// implemented is cross-task IPC (there is only one guest task) and MIG.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik.h"

#include <algorithm>
#include <chrono>

namespace idroid {
namespace ik {

namespace {


template <typename T>
void put32(std::vector<uint8_t>* v, size_t at, T value) {
    for (int i = 0; i < 4; ++i) (*v)[at + i] = (uint8_t)((uint32_t)value >> (8 * i));
}
}  // namespace

uint32_t NameSpace::new_name_() {
    uint32_t index = next_index_++;
    if (next_index_ >= (1u << 24)) next_index_ = 1;
    uint32_t gen = (generations_.count(index) ? generations_[index] + 1 : 1) & 0xff;
    if (gen == 0) gen = 1;
    generations_[index] = gen;
    return (gen << 24) | index;
}

uint32_t NameSpace::add_right_locked(Port* p, uint32_t right_type) {
    uint32_t name = new_name_();
    names_[name] = Right{p->id, right_type, 1};
    return name;
}

void NameSpace::notify_locked(Port* p, uint64_t target_port, int32_t id, uint32_t name) {
    // Kernel notifications carry a header, an optional 16-byte body holding
    // the affected name, and the 8-byte minimum trailer.
    const bool with_name = id == kNotifyDeadName;
    std::vector<uint8_t> msg(with_name ? 40 : 32, 0);
    put32(&msg, 8, target_port);                       // msgh_remote_port
    put32(&msg, 12, 0);                                // msgh_local_port
    put32(&msg, 16, ++p->seqno);                       // msgh_seqno
    put32(&msg, 20, (uint32_t)id);                     // msgh_id
    if (with_name) put32(&msg, 24, name);
    put32(&msg, 0, (uint32_t)msg.size());              // msgh_size
    uint64_t queue_port = p->no_senders_port ? p->no_senders_port : p->id;
    auto it = ports_.find((uint32_t)queue_port);
    if (it != ports_.end()) {
        it->second.queue.push_back(QueuedMsg{msg, ++it->second.seqno, 0});
        cv_.notify_all();
    }
}

// The port lost its receive right: every right this task holds on it becomes
// a dead name and the port object goes away.
void NameSpace::kill_port_locked(Port* p) {
    for (auto& kv : names_) {
        if (kv.second.port == p->id && kv.second.type != D_MACH_PORT_RIGHT_DEAD_NAME &&
            kv.second.type != kRightNone) {
            kv.second = Right{0, D_MACH_PORT_RIGHT_DEAD_NAME, kv.second.urefs};
            dead_names_++;
        }
    }
    if (p->is_set) {
        // Members stop being in this set once the set is gone.
        for (uint32_t mid : p->members) {
            auto q = ports_.find(mid);
            if (q != ports_.end()) q->second.in_sets--;
        }
    }
    for (auto& kv : ports_) {
        if (kv.second.is_set) {
            auto& m = kv.second.members;
            m.erase(std::remove(m.begin(), m.end(), p->id), m.end());
        }
    }
    ports_.erase(p->id);
}

// The last user reference of a send right went away. The name disappears when
// the port still has a receiver; otherwise the port is dead and the name stays
// as a dead name, exactly as it does in xnu.
void NameSpace::drop_right_locked(Port* p, std::unordered_map<uint32_t, Right>::iterator it) {
    if (p->receive) {
        names_.erase(it);
    } else {
        it->second = Right{0, D_MACH_PORT_RIGHT_DEAD_NAME, 1};
        dead_names_++;
    }
}

void NameSpace::maybe_free_port_locked(Port* p) {
    if (p->pinned || p->receive || p->sends > 0 || p->send_once > 0 || p->in_sets > 0 ||
        p->is_set)
        return;
    ports_.erase(p->id);
}

uint32_t NameSpace::make_receive(Port** out) {
    std::lock_guard<std::mutex> lock(mu_);
    uint32_t id = next_port_++;
    Port& p = ports_[id];
    p.id = id;
    p.receive = true;
    if (out) *out = &p;
    return add_right_locked(&p, D_MACH_PORT_RIGHT_RECEIVE);
}

uint32_t NameSpace::add_kernel_port(uint32_t right_type, Port** out) {
    std::lock_guard<std::mutex> lock(mu_);
    uint32_t id = next_port_++;
    Port& p = ports_[id];
    p.id = id;
    p.pinned = true;
    p.receive = right_type != D_MACH_PORT_RIGHT_SEND_ONCE;
    if (out) *out = &p;
    return add_right_locked(&p, right_type);
}

uint32_t NameSpace::make_send(uint32_t name) {
    return insert_right(name, 19);   // MACH_MSG_TYPE_COPY_SEND
}

uint32_t NameSpace::make_send_once(uint32_t name) {
    return insert_right(name, 21);   // MACH_MSG_TYPE_MAKE_SEND_ONCE
}

uint32_t NameSpace::insert_right(uint32_t name, uint32_t disposition) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end()) return 0;
    Port* p = ports_.count(it->second.port) ? &ports_[it->second.port] : nullptr;
    const uint32_t kind = it->second.type;
    switch (disposition) {
    case 16:   // MOVE_RECEIVE
        if (kind != D_MACH_PORT_RIGHT_RECEIVE) return 0;
        it->second.type = kRightNone;
        return add_right_locked(p, D_MACH_PORT_RIGHT_RECEIVE);
    case 17:   // MOVE_SEND
        if (kind != D_MACH_PORT_RIGHT_SEND) return 0;
        it->second.type = kRightNone;
        return add_right_locked(p, D_MACH_PORT_RIGHT_SEND);
    case 18:   // MOVE_SEND_ONCE
        if (kind != D_MACH_PORT_RIGHT_SEND_ONCE) return 0;
        it->second.type = kRightNone;
        return add_right_locked(p, D_MACH_PORT_RIGHT_SEND_ONCE);
    case 19:   // COPY_SEND
        if (kind != D_MACH_PORT_RIGHT_SEND && kind != D_MACH_PORT_RIGHT_RECEIVE) return 0;
        p->sends++;
        return add_right_locked(p, D_MACH_PORT_RIGHT_SEND);
    case 20:   // MAKE_SEND
        if (kind != D_MACH_PORT_RIGHT_RECEIVE) return 0;
        p->sends++;
        return add_right_locked(p, D_MACH_PORT_RIGHT_SEND);
    case 21:   // MAKE_SEND_ONCE
        if (kind != D_MACH_PORT_RIGHT_RECEIVE) return 0;
        p->send_once++;
        return add_right_locked(p, D_MACH_PORT_RIGHT_SEND_ONCE);
    default:
        return 0;   // COPY_RECEIVE (22) is not a user operation
    }
}

uint32_t NameSpace::make_set() {
    std::lock_guard<std::mutex> lock(mu_);
    uint32_t id = next_port_++;
    Port& p = ports_[id];
    p.id = id;
    p.is_set = true;
    p.receive = true;
    return add_right_locked(&p, D_MACH_PORT_RIGHT_PORT_SET);
}

bool NameSpace::move_member(uint32_t member, uint32_t set) {
    std::lock_guard<std::mutex> lock(mu_);
    auto mit = names_.find(member);
    auto sit = names_.find(set);
    if (mit == names_.end() || sit == names_.end()) return false;
    if (mit->second.type != D_MACH_PORT_RIGHT_RECEIVE || sit->second.type != D_MACH_PORT_RIGHT_PORT_SET)
        return false;
    Port* m = ports_.count(mit->second.port) ? &ports_[mit->second.port] : nullptr;
    Port* s = ports_.count(sit->second.port) ? &ports_[sit->second.port] : nullptr;
    if (!m || !s || m->is_set) return false;
    for (auto& kv : ports_) {
        if (!kv.second.is_set) continue;
        auto& v = kv.second.members;
        auto found = std::find(v.begin(), v.end(), m->id);
        if (found != v.end()) {
            v.erase(found);
            m->in_sets--;
        }
    }
    s->members.push_back(m->id);
    m->in_sets++;
    return true;
}

bool NameSpace::insert_member(uint32_t member, uint32_t set) {
    std::lock_guard<std::mutex> lock(mu_);
    auto mit = names_.find(member);
    auto sit = names_.find(set);
    if (mit == names_.end() || sit == names_.end()) return false;
    if (mit->second.type != D_MACH_PORT_RIGHT_RECEIVE || sit->second.type != D_MACH_PORT_RIGHT_PORT_SET)
        return false;
    Port* m = ports_.count(mit->second.port) ? &ports_[mit->second.port] : nullptr;
    Port* s = ports_.count(sit->second.port) ? &ports_[sit->second.port] : nullptr;
    if (!m || !s || m->is_set) return false;
    if (m->in_sets > 0) return false;   // KERN_ALREADY_IN_SET
    s->members.push_back(m->id);
    m->in_sets++;
    return true;
}

bool NameSpace::extract_member(uint32_t member, uint32_t set) {
    std::lock_guard<std::mutex> lock(mu_);
    auto mit = names_.find(member);
    auto sit = names_.find(set);
    if (mit == names_.end() || sit == names_.end()) return false;
    Port* m = ports_.count(mit->second.port) ? &ports_[mit->second.port] : nullptr;
    Port* s = ports_.count(sit->second.port) ? &ports_[sit->second.port] : nullptr;
    if (!m || !s || !s->is_set) return false;
    auto found = std::find(s->members.begin(), s->members.end(), m->id);
    if (found == s->members.end()) return false;
    s->members.erase(found);
    m->in_sets--;
    return true;
}

bool NameSpace::guard(uint32_t name, uint64_t guard, uint64_t context) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end() || it->second.type != D_MACH_PORT_RIGHT_RECEIVE) return false;
    Port* p = ports_.count(it->second.port) ? &ports_[it->second.port] : nullptr;
    if (!p || p->guarded) return false;
    p->guarded = true;
    p->guard = guard;
    p->context = context;
    return true;
}

bool NameSpace::unguard(uint32_t name, uint64_t guard) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end() || it->second.type != D_MACH_PORT_RIGHT_RECEIVE) return false;
    Port* p = ports_.count(it->second.port) ? &ports_[it->second.port] : nullptr;
    if (!p || !p->guarded || p->guard != guard) return false;
    p->guarded = false;
    return true;
}

bool NameSpace::lookup(uint32_t name, Right* right) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end()) return false;
    if (right) *right = it->second;
    return true;
}

uint32_t NameSpace::port_id(uint32_t name) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end() || it->second.type == kRightNone) return 0;
    return it->second.port;
}

uint32_t NameSpace::type(uint32_t name) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end()) return 0;
    if (it->second.type == kRightNone) return 0;
    return 1u << (it->second.type + 16);
}

int NameSpace::refs(uint32_t name) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    return it == names_.end() ? 0 : (int)it->second.urefs;
}

size_t NameSpace::port_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return ports_.size();
}

size_t NameSpace::name_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return names_.size();
}

uint32_t NameSpace::dead_names() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dead_names_;
}

bool NameSpace::deallocate(uint32_t name) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end()) return false;
    Right r = it->second;
    if (r.type == D_MACH_PORT_RIGHT_DEAD_NAME || r.type == kRightNone) {
        if (r.type == D_MACH_PORT_RIGHT_DEAD_NAME) dead_names_--;
        names_.erase(it);
        return true;
    }
    auto pit = ports_.find(r.port);
    if (pit == ports_.end()) return false;
    Port* p = &pit->second;
    if (r.type == D_MACH_PORT_RIGHT_RECEIVE) {
        kill_port_locked(p);
        return true;
    }
    if (r.type == D_MACH_PORT_RIGHT_PORT_SET) {
        for (uint32_t mid : p->members) {
            auto q = ports_.find(mid);
            if (q != ports_.end()) q->second.in_sets--;
        }
        ports_.erase(pit);
        names_.erase(it);
        return true;
    }
    if (r.type == D_MACH_PORT_RIGHT_SEND) {
        p->sends -= (int)r.urefs;
        if (p->receive && p->sends == 0 && p->no_senders_requested)
            notify_locked(p, p->id, kNotifyNoSenders, 0);
        drop_right_locked(p, it);
    } else if (r.type == D_MACH_PORT_RIGHT_SEND_ONCE) {
        p->send_once -= (int)r.urefs;
        if (p->receive) notify_locked(p, p->id, kNotifySendOnce, 0);
        drop_right_locked(p, it);
    } else {
        return false;
    }
    maybe_free_port_locked(p);
    return true;
}

bool NameSpace::destroy(uint32_t name) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = names_.find(name);
    if (it == names_.end()) return false;
    Right r = it->second;
    if (r.type == D_MACH_PORT_RIGHT_DEAD_NAME || r.type == kRightNone) {
        if (r.type == D_MACH_PORT_RIGHT_DEAD_NAME) dead_names_--;
        names_.erase(it);
        return true;
    }
    auto pit = ports_.find(r.port);
    if (pit == ports_.end()) return false;
    kill_port_locked(&pit->second);
    return true;
}

}  // namespace ik
}  // namespace idroid
