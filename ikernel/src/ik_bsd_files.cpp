// ik_bsd.cpp — Darwin BSD syscalls: files, memory and process identity.
//
// Return convention: every handler returns the value the guest sees in x0; a
// failure calls IK_FAIL(errno), which sets the carry side channel and returns
// the positive Darwin errno, exactly what xnu's syscall return path does.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <cstring>

#include "ik_lx.h"

namespace idroid {
namespace ik {

// Linux constants used below (aarch64 generic).
namespace {
constexpr long AT_FDCWD = -100;
constexpr long AT_SYMLINK_NOFOLLOW = 0x100;
constexpr long O_CLOEXEC_LX = 0x80000;
constexpr long F_DUPFD_CLOEXEC_LX = 1020;

// An internal failure is reported as -(1000 + Darwin errno) so it cannot be
// confused with a Linux errno.
long derr(int darwin_errno) { return -1000L - darwin_errno; }

int to_errno(long r) {
    if (r >= 0) return 0;
    if (r <= -1000) return (int)(-r - 1000);
    return linux_to_darwin_errno((int)-r);
}

bool guest_cstr(uint64_t addr, std::string* out, size_t max = 4096) {
    out->clear();
    for (size_t i = 0; i < max; ++i) {
        char c;
        if (!ik_read(addr + i, &c, 1)) return false;
        if (!c) return true;
        *out += c;
    }
    return false;   // no terminator within the limit
}

// Maps a Darwin path onto the host filesystem. Empty result: not permitted.
std::string host_path(Process& p, const std::string& path) {
    if (path.empty() || path[0] != '/') return std::string();
    // Devices dyld itself needs bypass the sandbox: the real dyld opens
    // /dev/random for its UUID entropy (M3-4 trace) and the trace console
    // needs /dev/null. These are provided by the host OS, not the rootfs.
    if (path == "/dev/random" || path == "/dev/urandom" || path == "/dev/null")
        return path;
    if (p.root.empty()) return path;
    return sandbox_path(p.root, path);
}

// The Darwin path of a host path (used by F_GETPATH).
std::string guest_path(Process& p, const std::string& host) {
    if (p.root.empty()) return host;
    if (host.compare(0, p.root.size(), p.root) == 0) {
        std::string rest = host.substr(p.root.size());
        return rest.empty() ? "/" : rest;
    }
    return host;
}

long open_host(Process& p, uint64_t path_addr, int dflags, int mode) {
    std::string path;
    if (!guest_cstr(path_addr, &path)) return derr(D_EFAULT);
    const std::string host = host_path(p, path);
    if (host.empty()) return derr(D_EPERM);
    return lx::sys4(lx::openat, AT_FDCWD, (long)host.c_str(), darwin_to_linux_open(dflags) | O_CLOEXEC_LX, mode);
}

bool valid_fd(int fd) { return fd >= 0 && fd < 4096; }

int write_stat(int fd, const std::string* host, bool nofollow, uint64_t sb) {
    uint8_t ls[128];
    long r = host ? lx::sys4(lx::fstatat, AT_FDCWD, (long)host->c_str(), (long)ls, nofollow ? AT_SYMLINK_NOFOLLOW : 0)
                  : lx::sys2(lx::fstat, fd, (long)ls);
    if (r < 0) return -to_errno(r);
    uint8_t out[144];
    pack_stat64(ls, out);
    if (!ik_write(sb, out, sizeof(out))) return -D_EFAULT;
    return 0;
}

// getdirentries64: converts Linux dirent64 records to Darwin's layout
// (d_ino, d_seekoff, d_reclen, d_namlen, d_type, d_name; 8-byte aligned).
long getdirentries64(int fd, uint64_t buf, uint64_t bufsize, uint64_t basep) {
    if (!valid_fd(fd)) return derr(D_EBADF);
    if (bufsize > 65536) bufsize = 65536;
    if (bufsize < 32) return derr(D_EINVAL);
    static std::vector<uint8_t> tmp(65536);
    long got = lx::sys3(lx::getdents64, fd, (long)tmp.data(), 65536);
    if (got < 0) return derr(to_errno(got));
    uint64_t pos = lx::sys3(lx::lseek, fd, 0, 1 /* SEEK_CUR */);
    uint64_t out = 0;
    size_t off = 0;
    while (off < (size_t)got) {
        const uint8_t* e = tmp.data() + off;
        uint16_t reclen = (uint16_t)(e[16] | (e[17] << 8));
        const char* name = (const char*)e + 19;
        size_t namlen = strnlen(name, reclen - 19);
        if (namlen == 0 || (namlen == 1 && name[0] == '.')) {
            off += reclen;
            continue;
        }
        uint32_t d_reclen = (uint32_t)((21 + namlen + 1 + 7) & ~7u);
        if (out + d_reclen > bufsize) break;
        uint8_t rec[300];
        memset(rec, 0, sizeof(rec));
        for (int i = 0; i < 8; ++i) rec[i] = e[i];                       // d_ino
        for (int i = 0; i < 8; ++i) rec[8 + i] = e[8 + i];               // d_seekoff
        rec[16] = (uint8_t)d_reclen;
        rec[17] = (uint8_t)(d_reclen >> 8);
        rec[18] = (uint8_t)namlen;
        rec[19] = (uint8_t)(namlen >> 8);
        rec[20] = e[18];                                                 // d_type
        if (d_reclen > sizeof(rec)) {
            off += reclen;
            continue;
        }
        memcpy(rec + 21, name, namlen);
        if (!ik_write(buf + out, rec, d_reclen)) return derr(D_EFAULT);
        out += d_reclen;
        off += reclen;
    }
    if (out == 0 && got > 0) return derr(D_EINVAL);   // no room for even one entry
    if (!ik_write(basep, &pos, 8)) return derr(D_EFAULT);
    return (long)out;
}

int getxattr_host(int fd, const std::string* host, uint64_t name_addr, uint64_t value, uint64_t size) {
    std::string name;
    if (!guest_cstr(name_addr, &name)) return -D_EFAULT;
    long r;
    if (host) {
        r = lx::sys4(8 /* getxattr */, (long)host->c_str(), (long)name.c_str(), (long)value, (long)size);
    } else {
        r = lx::sys4(10 /* fgetxattr */, fd, (long)name.c_str(), (long)value, (long)size);
    }
    if (r < 0) return -to_errno(r);
    return (int)r;
}

int fcntl_host(Process& p, int fd, int cmd, uint64_t arg) {
    long r;
    switch (cmd) {
    case 0:   // F_DUPFD
        if (!valid_fd(fd)) return -D_EBADF;
        r = lx::sys3(lx::fcntl, fd, F_DUPFD_CLOEXEC_LX, (long)arg);
        return r < 0 ? -to_errno(r) : (int)r;
    case 1:   // F_GETFD
        return 1;
    case 2:   // F_SETFD
        return valid_fd(fd) ? 0 : -D_EBADF;
    case 3:   // F_GETFL
        r = lx::sys3(lx::fcntl, fd, 3, 0);
        return r < 0 ? -to_errno(r) : linux_to_darwin_open((int)r);
    case 4:   // F_SETFL
        r = lx::sys3(lx::fcntl, fd, 4, darwin_to_linux_open((int)arg));
        return r < 0 ? -to_errno(r) : 0;
    case 50: {  // F_GETPATH
        char link[64], target[1024];
        for (int i = 0; i < 64; ++i) link[i] = 0;
        memcpy(link, "/proc/self/fd/", 14);
        int n = 14;
        char digits[12];
        int d = 0;
        int v = fd;
        do {
            digits[d++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        while (d-- > 0) link[n++] = digits[d];
        r = lx::sys4(lx::readlinkat, AT_FDCWD, (long)link, (long)target, sizeof(target) - 1);
        if (r < 0) return -to_errno(r);
        target[r] = 0;
        const std::string g = guest_path(p, target);
        if (g.size() >= 1024) return -D_ENAMETOOLONG;
        if (!ik_write(arg, g.c_str(), g.size() + 1)) return -D_EFAULT;
        return 0;
    }
    case 42: {  // F_PREALLOCATE: reserve the byte range [0, offset_end)
        uint8_t fstore[32];
        if (!ik_read(arg, fstore, 24)) return -D_EFAULT;
        uint64_t bytes = 0;
        for (int i = 0; i < 8; ++i) bytes |= (uint64_t)fstore[16 + i] << (8 * i);
        if (bytes == 0) return 0;
        r = lx::sys6(lx::fallocate, fd, 0, 0, 0, (long)bytes, 0);
        return r < 0 ? -to_errno(r) : 0;
    }
    case 51:  // F_FULLFSYNC
    case 408:
        r = lx::sys1(lx::fdatasync, fd);
        return r < 0 ? -to_errno(r) : 0;
    case 44:  // F_RDADVISE
    case 48:  // F_NOCACHE
    case 59:  // F_ADDSIGS
    case 61:  // F_ADDFILESIGS
        // Code-signature registration is accepted and not enforced: ikernel
        // has no AMFI, so a signature can neither validate nor invalidate.
    case 85:  // F_BARRIERFSYNC
    case 92:  // F_NOCACHE_MCAN
        return valid_fd(fd) ? 0 : -D_EBADF;
    default:
        return -D_EINVAL;
    }
}
}  // namespace

uint64_t ik_bsd_files(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    Process& p = *kt->proc;
    long r = -D_ENOSYS;
    std::string path, path2;
    switch (nr) {
    case 1:    // exit
        ik_trace_exit((int)(a0 & 0xff), "exit");
        lx::sys1(lx::exit_group, (long)(a0 & 0xff));
        return 0;
    case 3:    // read
    case 396:  // read_nocancel
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        if (a2 > (1u << 30)) a2 = 1u << 30;
        if (!ik_valid(a1, a2)) return ik_fail(kt, D_EFAULT);
        r = lx::sys3(lx::read, (long)a0, (long)a1, (long)a2);
        break;
    case 4:    // write
    case 397:  // write_nocancel
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        if (a2 > (1u << 30)) a2 = 1u << 30;
        if (!ik_valid(a1, a2)) return ik_fail(kt, D_EFAULT);
        r = lx::sys3(lx::write, (long)a0, (long)a1, (long)a2);
        break;
    case 5:    // open
    case 398:  // open_nocancel
        r = open_host(p, a0, (int)a1, (int)a2);
        break;
    case 6:    // close
    case 399:  // close_nocancel
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        if (a0 <= 2) return 0;   // the trace/console descriptors stay open
        r = lx::sys1(lx::close, (long)a0);
        break;
    case 33:   // access
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = lx::sys4(lx::faccessat, AT_FDCWD, (long)path2.c_str(), (long)a1, 0);
        break;
    case 10:   // unlink
    case 137:  // rmdir
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = lx::sys3(lx::unlinkat, AT_FDCWD, (long)path2.c_str(), nr == 137 ? 0x200 : 0);
        break;
    case 136:  // mkdir
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = lx::sys3(lx::mkdirat, AT_FDCWD, (long)path2.c_str(), (long)a1);
        break;
    case 128:  // rename
        if (!guest_cstr(a0, &path) || !guest_cstr(a1, &path2)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path2);
        path = host_path(p, path);
        if (path.empty() || path2.empty()) return ik_fail(kt, D_EPERM);
        r = lx::sys4(lx::renameat, AT_FDCWD, (long)path.c_str(), AT_FDCWD, (long)path2.c_str());
        break;
    case 58:   // readlink
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        if (a2 > 4096 || !ik_valid(a1, a2)) return ik_fail(kt, D_EFAULT);
        r = lx::sys4(lx::readlinkat, AT_FDCWD, (long)path2.c_str(), (long)a1, (long)a2);
        break;
    case 41:   // dup
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        r = lx::sys1(lx::dup, (long)a0);
        break;
    case 90:   // dup2
        if (!valid_fd((int)a0) || (int)a1 < 0) return ik_fail(kt, D_EBADF);
        r = lx::sys3(24 /* dup3 */, (long)a0, (long)a1, 0);
        break;
    case 199:  // lseek
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        r = lx::sys3(lx::lseek, (long)a0, (long)a1, (long)a2);
        break;
    case 153:  // pread
    case 414:  // pread_nocancel
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        if (a2 > (1u << 30) || !ik_valid(a1, a2)) return ik_fail(kt, D_EFAULT);
        r = lx::sys6(lx::pread64, (long)a0, (long)a1, (long)a2, 0, (long)a3, (long)(a3 >> 32));
        break;
    case 154:  // pwrite
    case 415:  // pwrite_nocancel
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        if (a2 > (1u << 30) || !ik_valid(a1, a2)) return ik_fail(kt, D_EFAULT);
        r = lx::sys6(lx::pwrite64, (long)a0, (long)a1, (long)a2, 0, (long)a3, (long)(a3 >> 32));
        break;
    case 187:  // fdatasync
        r = lx::sys1(lx::fdatasync, (long)a0);
        break;
    case 201:  // ftruncate
        r = lx::sys2(lx::ftruncate, (long)a0, (long)a1);
        break;
    case 89:   // getdtablesize
        return 1024;
    case 338:  // stat64
    case 340:  // lstat64
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = write_stat(0, &path2, nr == 340, a1);
        if (r < 0) return ik_fail(kt, -r);
        return 0;
    case 339:  // fstat64
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        r = write_stat((int)a0, nullptr, false, a1);
        if (r < 0) return ik_fail(kt, -r);
        return 0;
    case 344:  // getdirentries64
        r = getdirentries64((int)a0, a1, a2, a3);
        break;
    case 234:  // getxattr
    case 240:  // listxattr
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = getxattr_host(0, &path2, nr == 240 ? 0 : a1, nr == 240 ? a1 : a2, nr == 240 ? a2 : a3);
        break;
    case 235:  // fgetxattr
    case 241:  // flistxattr
        if (!valid_fd((int)a0)) return ik_fail(kt, D_EBADF);
        r = getxattr_host((int)a0, nullptr, nr == 241 ? 0 : a1, nr == 241 ? a1 : a2, nr == 241 ? a2 : a3);
        break;
    case 92:   // fcntl
    case 406:  // fcntl_nocancel
        r = fcntl_host(p, (int)a0, (int)a1, a2);
        break;
    case 12:   // chdir
    case 348:  // __pthread_chdir
        if (!guest_cstr(a0, &path)) return ik_fail(kt, D_EFAULT);
        path2 = host_path(p, path);
        if (path2.empty()) return ik_fail(kt, D_EPERM);
        r = lx::sys1(lx::chdir, (long)path2.c_str());
        break;
    case 49: {  // getlogin
        const char* login = "mobile";
        if (a1 < 7) return ik_fail(kt, D_ENAMETOOLONG);
        if (!ik_write(a0, login, 7)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 142: {  // gethostuuid
        uint8_t zero[16] = {0};
        if (!ik_write(a0, zero, 16)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 116: {  // gettimeofday
        struct { long sec, nsec; } ts;
        lx::sys2(lx::clock_gettime, 0, (long)&ts);
        const uint64_t sec = (uint64_t)ts.sec, usec = (uint64_t)(ts.nsec / 1000);
        if (!ik_write(a0, &sec, 8) || !ik_write(a0 + 8, &usec, 8)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 194: {  // getrlimit: report unlimited
        const uint64_t inf = 0x7fffffffffffffffull;
        if (!ik_write(a1, &inf, 8) || !ik_write(a1 + 8, &inf, 8)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 169: {  // csops: report an unsigned, valid process
        if (a2 && !ik_write(a2, "\0\0\0\0", 4)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 60:   // umask
        r = lx::sys1(166, (long)a0);
        break;
    default:
        return (long)IK_UNHANDLED;
    }
    if (r < 0) return ik_fail(kt, to_errno(r));
    return (uint64_t)r;
}

}  // namespace ik
}  // namespace idroid
