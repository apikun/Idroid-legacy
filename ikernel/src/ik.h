// ik.h — shared declarations for ikernel, the Darwin compatibility kernel.
//
// ikernel is a native ARM64 Linux program that maps an arm64 Mach-O image,
// patches its `svc #0x80` sites and then runs the guest's code directly on the
// CPU. Every Darwin interface the guest sees is implemented here on top of
// Linux. Constants come from the public xnu source (tag xnu-2422.115.4, the
// kernel generation of iOS 7.1.2) or were measured in the 11D257 firmware in
// Milestone 2; nothing is taken from a newer SDK.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#pragma once

#include <sys/types.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "abi_tables.h"

namespace idroid {
namespace ik {

// ---- Darwin errno (xnu bsd/sys/errno.h) --------------------------------
enum : int {
    D_EPERM = 1, D_ENOENT = 2, D_ESRCH = 3, D_EINTR = 4, D_EIO = 5,
    D_ENXIO = 6, D_E2BIG = 7, D_ENOEXEC = 8, D_EBADF = 9, D_ECHILD = 10,
    D_EAGAIN = 35, D_ENOMEM = 12, D_EACCES = 13, D_EFAULT = 14, D_ENOTBLK = 15,
    D_EBUSY = 16, D_EEXIST = 17, D_EXDEV = 18, D_ENODEV = 19, D_ENOTDIR = 20,
    D_EISDIR = 21, D_EINVAL = 22, D_ENFILE = 23, D_EMFILE = 24, D_ENOTTY = 25,
    D_ETXTBSY = 26, D_EFBIG = 27, D_ENOSPC = 28, D_ESPIPE = 29, D_EROFS = 30,
    D_EMLINK = 31, D_EPIPE = 32, D_EDOM = 33, D_ERANGE = 34,
    D_EINPROGRESS = 36, D_EALREADY = 37, D_ENOTSUP = 45, D_EADDRINUSE = 48,
    D_ENETUNREACH = 51, D_ETIMEDOUT = 60, D_ECONNREFUSED = 61, D_ELOOP = 62,
    D_ENAMETOOLONG = 63, D_EHOSTUNREACH = 65, D_ENOTEMPTY = 66, D_EDQUOT = 69,
    D_ENOLCK = 77, D_ENOSYS = 78, D_EOVERFLOW = 84, D_EBADEXEC = 85,
    D_EBADARCH = 86, D_ESHLIBVERS = 87, D_EBADMACHO = 88, D_ECANCELED = 89,
    D_EIDRM = 90, D_ENOMSG = 91, D_EILSEQ = 92, D_ENOATTR = 93,
};

// ---- open(2) flags (xnu bsd/sys/fcntl.h) --------------------------------
enum : int {
    D_O_RDONLY = 0x0000, D_O_WRONLY = 0x0001, D_O_RDWR = 0x0002,
    D_O_NONBLOCK = 0x0004, D_O_APPEND = 0x0008, D_O_SHLOCK = 0x0010,
    D_O_EXLOCK = 0x0020, D_O_ASYNC = 0x0040, D_O_SYNC = 0x0080,
    D_O_NOFOLLOW = 0x0100, D_O_CREAT = 0x0200, D_O_TRUNC = 0x0400,
    D_O_EXCL = 0x0800, D_O_EVTONLY = 0x8000, D_O_NOCTTY = 0x20000,
    D_O_DIRECTORY = 0x100000, D_O_SYMLINK = 0x200000, D_O_DSYNC = 0x400000,
    D_O_CLOEXEC = 0x1000000,
};

// ---- mmap(2) (xnu bsd/sys/mman.h) ---------------------------------------
enum : int {
    D_MAP_SHARED = 0x0001, D_MAP_PRIVATE = 0x0002, D_MAP_FIXED = 0x0010,
    D_MAP_NORESERVE = 0x0040, D_MAP_HASSEMAPHORE = 0x0200,
    D_MAP_ANON = 0x1000,
    D_MADV_FREE = 5,
    D_MS_SYNC = 0x10,
};

// ---- signals (xnu bsd/sys/signal.h) -------------------------------------
enum : int {
    D_SIGHUP = 1, D_SIGINT = 2, D_SIGQUIT = 3, D_SIGILL = 4, D_SIGTRAP = 5,
    D_SIGABRT = 6, D_SIGEMT = 7, D_SIGFPE = 8, D_SIGKILL = 9, D_SIGBUS = 10,
    D_SIGSEGV = 11, D_SIGSYS = 12, D_SIGPIPE = 13, D_SIGALRM = 14,
    D_SIGTERM = 15, D_SIGURG = 16, D_SIGSTOP = 17, D_SIGTSTP = 18,
    D_SIGCONT = 19, D_SIGCHLD = 20, D_SIGTTIN = 21, D_SIGTTOU = 22,
    D_SIGIO = 23, D_SIGXCPU = 24, D_SIGXFSZ = 25, D_SIGVTALRM = 26,
    D_SIGPROF = 27, D_SIGWINCH = 28, D_SIGINFO = 29, D_SIGUSR1 = 30,
    D_SIGUSR2 = 31, D_NSIG = 32,
    D_SIG_DFL = 0, D_SIG_IGN = 1,
    D_SA_ONSTACK = 0x0001, D_SA_RESTART = 0x0002, D_SA_RESETHAND = 0x0004,
    D_SA_NOCLDSTOP = 0x0008, D_SA_NODEFER = 0x0010, D_SA_NOCLDWAIT = 0x0020,
    D_SA_SIGINFO = 0x0040, D_SA_USERTRAMP = 0x0100,
    D_SIG_BLOCK = 1, D_SIG_UNBLOCK = 2, D_SIG_SETMASK = 3,
    D_SS_ONSTACK = 1, D_SS_DISABLE = 4,
};

// ---- Mach port rights (xnu osfmk/mach/port.h, mach/port.h) --------------
enum : uint32_t {
    D_MACH_PORT_RIGHT_SEND = 0,
    D_MACH_PORT_RIGHT_RECEIVE = 1,
    D_MACH_PORT_RIGHT_SEND_ONCE = 2,
    D_MACH_PORT_RIGHT_PORT_SET = 3,
    D_MACH_PORT_RIGHT_DEAD_NAME = 4,
};
// vm_map flags (osfmk/mach/vm_map.h): FIXED is 0, ANYWHERE is the low bit.
constexpr uint64_t D_VM_FLAGS_FIXED = 0;
constexpr uint64_t D_VM_FLAGS_ANYWHERE = 0x1;

// ---- Mach-O entry / stack ----------------------------------------------
constexpr uint64_t kGuestStackTop = 0x170000000ull;   // below dyld (0x120000000), above PIE images
constexpr uint64_t kGuestStackSize = 32ull * 1024 * 1024;

// The register frame the trampoline saves. The layout is fixed by
// arch_aarch64.S (offsets in bytes are given in the comments).
struct GuestFrame {
    uint64_t x[31];      // 0   x0..x30
    uint64_t sp;         // 248
    uint64_t nzcv;       // 256
    uint64_t tp;         // 264 guest tpidr_el0 (kernel swaps in its own)
    uint8_t v[512];      // 272 v0..v31
    uint32_t fpsr;       // 784
    uint32_t fpcr;       // 788
    uint64_t ret_addr;   // 792 where execution resumes: after the patched site,
                         // the signal handler, or the sigreturn target
};
static_assert(sizeof(GuestFrame) == 800, "GuestFrame layout is shared with assembly");
constexpr uint64_t kFrameSize = sizeof(GuestFrame);

// ---- signal context handed to a Darwin handler -------------------------
// siginfo_t is 104 bytes on LP64 Darwin (xnu bsd/sys/signal.h: six 32-bit
// fields, three 64-bit fields and seven pad words), not the 128 of Linux.
// `struct __darwin_ucontext64` and `__darwin_mcontext64` as the iOS 7 arm64
// userland sees them. NOTE: the public xnu drops contain no arm64 sources, so
// these layouts are taken from the published SDK structure and are flagged
// UNVERIFIED against real libsystem until decrypted firmware can be run.
struct DarwinMcontext64 {
    uint64_t far;            // exception state
    uint64_t esr;
    uint32_t exception;
    uint32_t pad0;
    uint64_t x[29];          // thread state: x0..x28
    uint64_t fp;
    uint64_t lr;
    uint64_t sp;
    uint64_t pc;
    uint32_t cpsr;
    uint32_t pad1;
    uint8_t v[32][16];       // user floating point state
    uint32_t fpsr;
    uint32_t fpcr;
};
static_assert(sizeof(DarwinMcontext64) == 816, "unexpected __darwin_mcontext64 size");

struct DarwinUcontext64 {
    int32_t onstack;
    uint32_t sigmask;
    uint64_t ss_sp;
    uint64_t ss_size;
    int32_t ss_flags;
    uint32_t pad0;
    uint64_t link;
    uint64_t mcsize;
    uint64_t mcontext;       // pointer to DarwinMcontext64
};
static_assert(sizeof(DarwinUcontext64) == 56, "unexpected __darwin_ucontext64 size");

struct DarwinSiginfo {
    int32_t signo;
    int32_t errno_;
    int32_t code;
    int32_t pid;
    uint32_t uid;
    int32_t status;
    uint64_t addr;
    uint64_t value;
    int64_t band;
    uint64_t pad[7];
};
static_assert(sizeof(DarwinSiginfo) == 104, "unexpected siginfo size");

// `struct __sigaction` as it crosses the kernel boundary.
struct DarwinSigaction {
    uint64_t handler;        // union: handler / sigaction
    uint64_t tramp;
    uint32_t mask;
    uint32_t flags;
};
static_assert(sizeof(DarwinSigaction) == 24, "unexpected __sigaction size");

struct DarwinSigaltstack {
    uint64_t sp;
    uint64_t size;
    int32_t flags;
    int32_t pad;
};

// ---- Mach IPC (portable; unit-tested on the host) ----------------------
constexpr uint32_t kMachMsgHeaderSize = 24;

struct QueuedMsg {
    std::vector<uint8_t> bytes;   // header + body, descriptors already applied
    uint32_t seqno = 0;
    uint32_t from = 0;            // port id the message came from
};

// Notification message ids (xnu osfmk/mach/notify.h, octal in the source).
constexpr int32_t kNotifyNoSenders = 0100 + 006;
constexpr int32_t kNotifySendOnce = 0100 + 007;
constexpr int32_t kNotifyDeadName = 0100 + 010;

// A name whose right was moved away (xnu leaves an empty name behind).
constexpr uint32_t kRightNone = 0xffffffffu;
constexpr size_t kQueueLimit = 5;   // MACH_PORT_QLIMIT_DEFAULT (osfmk/mach/port.h)

struct Port {
    uint32_t id = 0;
    bool receive = false;        // a receive right exists
    int sends = 0;               // send rights held
    int send_once = 0;           // send-once rights held
    uint32_t seqno = 0;          // last sequence number handed out
    bool guarded = false;
    uint64_t guard = 0;
    uint64_t context = 0;
    bool is_set = false;
    std::vector<uint32_t> members;     // port ids (sets only)
    int in_sets = 0;                   // sets that list this port
    bool is_semaphore = false;
    int sem_count = 0;
    bool is_timer = false;
    bool pinned = false;               // kernel object: never garbage-collected
    bool no_senders_requested = false;
    uint64_t no_senders_port = 0;      // port id to notify, 0 => the port itself
    std::deque<QueuedMsg> queue;
};

struct Right {
    uint32_t port = 0;           // port id, not a name
    uint32_t type = 0;           // D_MACH_PORT_RIGHT_*, or kRightNone
    uint32_t urefs = 1;          // user references held through this name
};

// One task's port namespace. Names are 32 bits: low 24 bits index, high 8
// bits generation, so a stale name cannot alias a new right (the same trick
// xnu uses). All methods take the namespace lock internally.
class NameSpace {
public:
    // Rights. Every maker returns the new name, or 0 on an invalid argument.
    uint32_t make_receive(Port** out = nullptr);
    uint32_t make_send(uint32_t name);                    // from a receive or send right
    uint32_t make_send_once(uint32_t name);
    // Applies a message descriptor disposition (MACH_MSG_TYPE_MOVE_RECEIVE 16
    // ... MACH_MSG_TYPE_COPY_RECEIVE 22) to the port named `name`, as
    // mach_port_insert_right does, and returns the new name.
    uint32_t insert_right(uint32_t name, uint32_t disposition);
    uint32_t make_set();
    bool move_member(uint32_t member, uint32_t set);
    bool insert_member(uint32_t member, uint32_t set);
    bool extract_member(uint32_t member, uint32_t set);
    bool guard(uint32_t name, uint64_t guard, uint64_t context);
    bool unguard(uint32_t name, uint64_t guard);

    bool lookup(uint32_t name, Right* right) const;
    uint32_t type(uint32_t name) const;                   // MACH_PORT_TYPE_* mask
    uint32_t port_id(uint32_t name) const;                // internal port behind a name, 0 = none
    int refs(uint32_t name) const;                        // user refs of this name's right
    bool deallocate(uint32_t name);                       // one user reference
    bool destroy(uint32_t name);                          // every right on the port
    bool mod_refs(uint32_t name, uint32_t right_type, int delta);

    // Ports that the kernel itself owns (task, host, thread, timer ports).
    uint32_t add_kernel_port(uint32_t right_type, Port** out = nullptr);

    // Messages.
    // timeout_ms < 0 blocks while the queue is full (qlimit 5, xnu default).
    // Returns true, or false with *result set to a MACH_SEND_* code.
    bool send(uint32_t name, const std::vector<uint8_t>& msg, int timeout_ms,
             uint32_t* seqno, int* result);
    // Receives from a port or every member of a set. timeout_ms < 0 waits
    // forever. Returns 0, MACH_RCV_TIMED_OUT or MACH_RCV_INVALID_NAME.
    int receive(uint32_t name, std::vector<uint8_t>* msg, int timeout_ms,
                uint32_t* seqno, uint32_t* from_port);
    void wake() { cv_.notify_all(); }

    // Semaphores.
    int sem_signal(uint32_t name, bool all);
    int sem_wait(uint32_t name, long long timeout_ns);

    // Counts used by the tests to check that rights are really released.
    size_t port_count() const;
    size_t name_count() const;
    uint32_t dead_names() const;

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::unordered_map<uint32_t, Right> names_;
    std::unordered_map<uint32_t, Port> ports_;   // keyed by port id
    std::unordered_map<uint32_t, uint32_t> generations_;
    uint32_t next_index_ = 1;                    // low 24 bits
    uint32_t next_port_ = 1;
    uint32_t dead_names_ = 0;

    uint32_t new_name_();
    uint32_t add_right_locked(Port* p, uint32_t right_type);
    void kill_port_locked(Port* p);              // no receive right remains
    void maybe_free_port_locked(Port* p);
    void drop_right_locked(Port* p, std::unordered_map<uint32_t, Right>::iterator it);
    void consume_send_once_locked(Port* p, std::unordered_map<uint32_t, Right>::iterator it);
    void notify_locked(Port* p, uint64_t target_port, int32_t id, uint32_t name);
    bool take_message_locked(const std::vector<uint32_t>& ids, std::vector<uint8_t>* msg,
                             uint32_t* seqno, uint32_t* from);
};

// ---- translation helpers (portable; unit-tested on the host) -----------
int linux_to_darwin_errno(int linux_errno);
int darwin_to_linux_signal(int darwin_sig);
int linux_to_darwin_signal(int linux_sig);
int darwin_to_linux_open(int darwin_flags);
int linux_to_darwin_open(int linux_flags);
int darwin_to_linux_mmap_flags(int darwin_flags);
bool darwin_stat_is_dir(uint16_t mode);

// Packs a Linux aarch64 `struct stat` (128 bytes) into Darwin `struct stat64`
// (144 bytes). Returns false on a null buffer.
bool pack_stat64(const uint8_t linux_stat[128], uint8_t out[144]);

// Resolves a Darwin path against the sandbox root. Returns an empty string
// when the path escapes the root.
std::string sandbox_path(const std::string& root, const std::string& path);

// The number of arguments a measured Mach trap takes (0 when unknown).
int mach_trap_nargs(int trap);
const char* mach_trap_name(int trap);
const char* bsd_syscall_name(int number);

}  // namespace ik
}  // namespace idroid
