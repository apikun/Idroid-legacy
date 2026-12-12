// ik_main.cpp — ikernel entry point (Milestones 3 and 4).
//
// ikernel runs as a static ARM64 Linux program (under qemu-user or on an
// Android device). It installs host signal handlers, maps the guest Mach-O and
// optional dyld shared cache, builds the guest stack and enters the guest.
// From then on the kernel lives behind the patched `svc #0x80` sites and the
// host fault handlers.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <vector>

extern "C" {
void ik_host_signal_entry(int sig, void* info, void* uc);   // arch_aarch64.S
}

namespace idroid {
namespace ik {

int ik_main(int argc, char** argv) {
    std::string root, trace, cache, dyld_file;
    bool as_dyld = false;
    const char* image = nullptr;
    std::vector<std::string> extra;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) root = argv[++i];
        else if (a == "--trace" && i + 1 < argc) trace = argv[++i];
        else if (a == "--cache" && i + 1 < argc) cache = argv[++i];
        else if (a == "--dyld-file" && i + 1 < argc) dyld_file = argv[++i];
        else if (a == "--dyld") as_dyld = true;
        else if (!image) image = argv[i];
        else extra.push_back(argv[i]);
    }
    if (!image) {
        fprintf(stderr,
                "usage: ikernel [--root DIR] [--trace FILE] [--cache FILE] [--dyld] image [args...]\n");
        return 2;
    }

    static Process p;
    g_proc = &p;
    p.root = root;
    p.as_dyld = as_dyld;
    p.boot_dyld = !dyld_file.empty();
    if (!trace.empty())
        p.trace_fd = open(trace.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    p.task_port = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
    p.host_port = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
    // liblaunch aborts at startup when the bootstrap special port is NULL
    // (measured: task_get_special_port(TASK_BOOTSTRAP_PORT) then abort). Give
    // it a real kernel port; messages it sends are answered as MIG errors.
    p.bootstrap_port = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);

    // Faults raised by the guest run here first: the asm shim installs the
    // kernel thread pointer, then ik_host_signal_c decides syscall-vs-fault
    // and either continues the guest or delivers a Darwin signal.
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = (void (*)(int, siginfo_t*, void*))ik_host_signal_entry;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigaction(s, &sa, nullptr);
    // musl's sigaction() leaves the installed signal in the thread mask; a
    // blocked synchronous SIGTRAP would be fatal for the guest.
    uint64_t empty_mask = 0;
    sigset_t none;
    memset(&none, 0, sizeof(none));
    sigprocmask(SIG_SETMASK, &none, nullptr);
    (void)empty_mask;

    if (!cache.empty()) {
        std::string err;
        if (ik_world_map_cache(cache, &err)) {
            fprintf(stderr, "ikernel: %s\n", err.c_str());
            return 1;
        }
    }
    if (p.boot_dyld) {
        std::string err;
        if (ik_world_map_commpage(&err)) {
            fprintf(stderr, "ikernel: %s\n", err.c_str());
            return 1;
        }
    }
    ik_world_protect_kernel();

    uint64_t entry = 0, mh = 0;
    std::string err;
    if (ik_world_load(image, &entry, &mh, &err)) {
        fprintf(stderr, "ikernel: %s\n", err.c_str());
        return 1;
    }
    if (p.boot_dyld) {
        // Milestone 5 boot path: the app is already mapped; map the real dyld
        // file as the dylinker and enter ITS entry point (0x120001010 for
        // 11D257). dyld reads the app mach header from sp[0], rebases and
        // binds the app from its LC_DYLD_INFO opcodes, links the cache dylibs,
        // and finally jumps to the app's LC_MAIN entry point.
        uint64_t dentry = 0, dmh = 0;
        if (ik_world_load_dylinker(dyld_file, &dentry, &dmh, &err)) {
            fprintf(stderr, "ikernel: %s\n", err.c_str());
            return 1;
        }
        entry = dentry;
    }

    std::vector<std::string> args;
    args.push_back(image);
    for (const auto& a : extra) args.push_back(a);
    const uint64_t sp = ik_world_build_stack(args);

    Thread kt;
    kt.proc = &p;
    uint64_t ktp;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(ktp));
    kt.ktp = ktp;   // the main thread's musl thread pointer
    kt.kport = p.ipc.add_kernel_port(D_MACH_PORT_RIGHT_SEND);
    kt.tid = p.next_thread_id++;
    kt.guest_tp = 0x160000010ull;   // matches the TLS page ik_world maps
    {
        // Darwin arm64 self convention, measured from the real cerror
        // (0x18e278.. region: mrs tpidrro_el0; and ~7; ldr [x8,#8]; str w0):
        // the TLS register & ~7 selects the pthread block and [self+8] holds
        // the errno pointer. The main thread has no libpthread yet, so the
        // kernel provides the slot in the TLS page (zero-filled, writable).
        const uint64_t base = kt.guest_tp & ~7ull;
        *(uint64_t*)(base + 0) = base + 0x80;    // secondary self pointer
        *(uint64_t*)(base + 8) = base + 0x100;   // errno int
    }
    {
        std::lock_guard<std::mutex> lock(p.threads_mu);
        p.threads.push_back(&kt);
    }

    ik_enter_guest(&kt, entry, sp, kt.guest_tp);
    // The guest normally ends with exit_group inside a syscall handler; if it
    // returns, treat it as exit status of x0 clamped to the summary path.
    ik_trace_exit(0, "guest_returned");
    return 0;
}

}  // namespace ik
}  // namespace idroid

int main(int argc, char** argv) { return idroid::ik::ik_main(argc, argv); }
