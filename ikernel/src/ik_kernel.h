// ik_kernel.h — kernel-side state and entry points (ARM64 build only).
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#pragma once

#include "ik_asm_offsets.h"

#include <atomic>
#include <map>
#include <mutex>
#include <pthread.h>

#include "ik.h"

namespace idroid {
namespace ik {

// Thread-field offsets that arch_aarch64.S depends on. ik_offsets are checked
// against the real struct by static_assert in ik_kernel.cpp.

struct Process;

struct Thread {
    uint64_t magic = IK_THREAD_MAGIC_VALUE;      // 0
    uint64_t ktp = 0;                            // 8  kernel (musl) thread pointer
    GuestFrame* frame = nullptr;                 // 16 live register frame
    uint32_t err = 0;                            // 24 Darwin errno => carry set
    uint8_t restore_all = 0;                     // 28 frame rewritten: restore sp/pc too
    uint8_t in_kernel = 0;                       // 29 set while kernel C code runs
    uint64_t guest_tp = 0;                       // 32 tpidr_el0 saved at a host signal

    Process* proc = nullptr;
    uint32_t tid = 0;                            // Darwin thread id
    uint32_t kport = 0;                          // name of this thread's kernel port
    uint32_t sigmask = 0;                        // Darwin blocked signals
    uint32_t pending = 0;                        // Darwin pending signals
    DarwinSigaltstack altstack{};
    uint64_t stack_base = 0;                     // kernel-allocated thread stack
    uint64_t stack_size = 0;
    pthread_t host = 0;
};

// Ordered registry of guest address ranges: what the guest may read and
// write. Every mapping the kernel makes for the guest is registered here, and
// every pointer the guest hands to a syscall is checked against it.
class Regions {
public:
    void add(uint64_t start, uint64_t len);
    void remove(uint64_t start, uint64_t len);
    bool valid(uint64_t addr, uint64_t len) const;
    size_t size() const { return ranges_.size(); }

private:
    mutable std::mutex mu_;
    std::map<uint64_t, uint64_t> ranges_;   // start -> end (exclusive)
};

struct Process {
    std::string root;                 // sandbox root; "" = no sandbox
    int trace_fd = -1;
    std::mutex trace_mu;
    uint64_t trace_seq = 0;
    std::mutex count_mu;
    uint64_t n_bsd = 0, n_traps = 0, n_fast = 0, n_brk = 0, n_faults = 0;
    uint64_t n_commpage = 0;   // commpage pointer sequences rewritten to the shadow page
    uint64_t n_tpidrro = 0;    // tpidrro_el0 reads redirected to tpidr_el0
    uint64_t n_unimplemented = 0, n_signals = 0, n_sigdefault = 0;
    std::map<long, uint64_t> by_number;   // syscall/trap number -> count

    Regions regions;
    NameSpace ipc;
    uint32_t task_port = 0, host_port = 0;
    uint32_t bootstrap_port = 0;      // answers liblaunch's bootstrap queries
    uint32_t io_master_port = 0;      // host_get_io_master replies (MIG 206)
    uint64_t cache_base = 0;          // shared cache base address, 0 = none
    std::string exe_path;             // Darwin path of the main executable
    uint64_t exe_mh = 0;              // its Mach header address
    uint64_t dyld_mh = 0;             // dyld's own header, 0 when not booting dyld
    uint64_t dyld_entry = 0;          // dyld's entry point (--dyld-file mode)
    bool as_dyld = false;             // --dyld: dyld itself is the app image
    bool boot_dyld = false;           // --dyld-file: the app boots through dyld

    uint64_t thread_start = 0, start_wqthread = 0;   // __bsdthread_register
    uint32_t pthreadsize = 0, dispatchqueue_offset = 0;
    uint32_t next_thread_id = 1;

    int32_t pid = 1, ppid = 0;
    uint32_t uid = 501, euid = 501, gid = 501, egid = 501;   // mobile on iOS

    std::mutex threads_mu;
    std::vector<Thread*> threads;
    DarwinSigaction sigactions[32]{};   // SIG_DFL for every signal
};

extern Process* g_proc;

// Assembly entry points (arch_aarch64.S).
extern "C" {
void ik_enter_guest(Thread* kt, uint64_t pc, uint64_t sp, uint64_t tp);
extern char ik_svc_tramp[];
extern char ik_svc_tramp_end[];
}

// Sentinel: a handler does not claim this syscall number.
constexpr uint64_t IK_UNHANDLED = 1ull << 62;
// Kernel-private mach_port_construct flag: make a semaphore port whose
// initial count is the `context` argument (MIG is not implemented).
constexpr uint32_t IK_MPO_SEMAPHORE = 0x80000000u;

// Address ranges the kernel itself occupies: the guest may never map over them.
class KernelRanges {
public:
    void add(uint64_t start, uint64_t end) { ranges_.emplace_back(start, end); }
    bool overlaps(uint64_t addr, uint64_t len) const {
        for (const auto& r : ranges_)
            if (addr < r.second && addr + len > r.first) return true;
        return false;
    }
private:
    std::vector<std::pair<uint64_t, uint64_t>> ranges_;
};
extern KernelRanges g_kernel_ranges;

uint64_t ik_bsd_files(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);
uint64_t ik_bsd_thread(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                       uint64_t a3, uint64_t a4, uint64_t a5);
// Guest program loading (ik_world.cpp).
int ik_world_load(const std::string& file, uint64_t* entry, uint64_t* mh, std::string* err);
int ik_world_load_dylinker(const std::string& file, uint64_t* entry, uint64_t* mh, std::string* err);
int ik_world_map_cache(const std::string& file, std::string* err);
int ik_world_map_commpage(std::string* err);
uint64_t ik_world_build_stack(const std::vector<std::string>& args);
void ik_world_protect_kernel();
bool ik_world_fixed_ok(uint64_t addr, uint64_t len);

extern "C" {
extern char ik_svc_tramp_end[];
void ik_enter_thread(Thread* kt, uint64_t pc, uint64_t sp, const uint64_t regs[6]);
}

uint64_t ik_dispatch(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                     uint64_t a3, uint64_t a4, uint64_t a5);
void ik_syscall_from_frame(Thread* kt);

// BSD and Mach halves.
uint64_t ik_bsd(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                uint64_t a3, uint64_t a4, uint64_t a5);
uint64_t ik_mach(Thread* kt, int trap, uint64_t a0, uint64_t a1, uint64_t a2,
                 uint64_t a3, uint64_t a4, uint64_t a5);

// Signals.
void ik_check_signals(Thread* kt);
bool ik_deliver_signal(Thread* kt, int sig, const DarwinSiginfo* info, bool fault = false);
void ik_post_signal(Thread* kt, int sig);
int ik_default_action(Thread* kt, int sig);
// Host signal handler body. Returns 0 when the guest context was rewritten
// and execution should resume, otherwise the Darwin signal to terminate with.
int ik_host_signal_c(Thread* kt, int sig, void* siginfo, void* ucontext);

// C-linkage wrapper the assembly shim calls.
extern "C" int ik_host_signal_c_shim(Thread* kt, int sig, void* siginfo, void* ucontext);

// Guest memory.
bool ik_read(uint64_t addr, void* dst, size_t n);
bool ik_write(uint64_t addr, const void* src, size_t n);
inline bool ik_valid(uint64_t addr, uint64_t n) { return g_proc->regions.valid(addr, n); }

// Bookkeeping.
void ik_trace(Thread* kt, const char* kind, long nr, const uint64_t* args, int nargs,
              uint64_t ret, int err);
void ik_trace_exit(int status, const char* reason);
void ik_die(const char* why, long code);     // traces and exits the whole process
inline uint64_t ik_fail(Thread* kt, int darwin_errno) {
    kt->err = (uint32_t)darwin_errno;
    return (uint64_t)darwin_errno;
}

}  // namespace ik
}  // namespace idroid
