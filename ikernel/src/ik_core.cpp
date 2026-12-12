// ik_core.cpp — portable parts of ikernel: value translation and the Mach
// port namespace. Nothing here touches the CPU or Linux, so it is compiled
// into both the ARM64 kernel and the host unit tests.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik.h"

#include <ctime>

namespace idroid {
namespace ik {

// ---- translation --------------------------------------------------------

int linux_to_darwin_errno(int e) {
    if (e <= 0 || e >= 133) return D_EIO;
    int d = abi::kLinuxToDarwinErrno[e];
    return d ? d : D_EIO;
}

int linux_to_darwin_signal(int s) {
    return (s >= 0 && s < 32) ? abi::kSignalLinuxToDarwin[s] : 0;
}

int darwin_to_linux_signal(int s) {
    return (s >= 0 && s < 32) ? abi::kSignalDarwinToLinux[s] : 0;
}

int darwin_to_linux_open(int f) {
    // Linux aarch64 generic values. Darwin-only flags (sh/ex locks, EVTONLY,
    // SYMLINK) have no Linux equivalent and are dropped: flock-style locks are
    // not implemented in this milestone.
    static const struct { int d, l; } map[] = {
        {D_O_WRONLY, 0x1}, {D_O_RDWR, 0x2}, {D_O_NONBLOCK, 0x800},
        {D_O_APPEND, 0x400}, {D_O_CREAT, 0x40}, {D_O_TRUNC, 0x200},
        {D_O_EXCL, 0x80}, {D_O_NOFOLLOW, 0x100000}, {D_O_NOCTTY, 0x100},
        {D_O_DIRECTORY, 0x10000}, {D_O_CLOEXEC, 0x80000}, {D_O_DSYNC, 0x1000},
    };
    int out = 0;
    for (const auto& m : map)
        if (f & m.d) out |= m.l;
    if (f & D_O_SYNC) out |= 0x101000;
    return out;
}

int linux_to_darwin_open(int f) {
    int out = f & 3;
    if (f & 0x800) out |= D_O_NONBLOCK;
    if (f & 0x400) out |= D_O_APPEND;
    if (f & 0x101000) out |= D_O_SYNC;
    return out;
}

int darwin_to_linux_mmap_flags(int f) {
    int out = 0;
    if (f & D_MAP_SHARED) out |= 0x01;
    if (f & D_MAP_PRIVATE) out |= 0x02;
    if (f & D_MAP_FIXED) out |= 0x10;
    if (f & D_MAP_NORESERVE) out |= 0x4000;
    if (f & D_MAP_ANON) out |= 0x20;   // Linux MAP_ANONYMOUS
    return out;
}

bool darwin_stat_is_dir(uint16_t mode) {
    return (mode & 0170000) == 0040000;
}

namespace {
uint64_t ld64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
uint32_t ld32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
void st64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
void st32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
void st16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
}  // namespace

bool pack_stat64(const uint8_t ls[128], uint8_t out[144]) {
    if (!ls || !out) return false;
    for (int i = 0; i < 144; ++i) out[i] = 0;
    // Linux aarch64 struct stat layout.
    const uint64_t dev = ld64(ls + 0), ino = ld64(ls + 8);
    const uint32_t mode = ld32(ls + 16), nlink = ld32(ls + 20);
    const uint32_t uid = ld32(ls + 24), gid = ld32(ls + 28), rdev = ld32(ls + 32);
    const int64_t size = (int64_t)ld64(ls + 48);
    const int64_t blksize = (int64_t)ld64(ls + 56), blocks = (int64_t)ld64(ls + 64);
    const int64_t atv[2] = {(int64_t)ld64(ls + 72), (int64_t)ld64(ls + 80)};
    const int64_t mtv[2] = {(int64_t)ld64(ls + 88), (int64_t)ld64(ls + 96)};
    const int64_t ctv[2] = {(int64_t)ld64(ls + 104), (int64_t)ld64(ls + 112)};

    st32(out + 0, (uint32_t)dev);
    st16(out + 4, (uint16_t)mode);
    st16(out + 6, (uint16_t)nlink);
    st64(out + 8, ino);
    st32(out + 16, uid);
    st32(out + 20, gid);
    st32(out + 24, rdev);
    st64(out + 32, (uint64_t)atv[0]);
    st64(out + 40, (uint64_t)atv[1]);
    st64(out + 48, (uint64_t)mtv[0]);
    st64(out + 56, (uint64_t)mtv[1]);
    st64(out + 64, (uint64_t)ctv[0]);
    st64(out + 72, (uint64_t)ctv[1]);
    st64(out + 80, (uint64_t)ctv[0]);   // birthtime: Linux has none, use ctime
    st64(out + 88, (uint64_t)ctv[1]);
    st64(out + 96, (uint64_t)size);
    st64(out + 104, (uint64_t)blocks);
    st64(out + 112, (uint64_t)blksize);
    st32(out + 120, 1);                 // st_gen
    return true;
}

std::string sandbox_path(const std::string& root, const std::string& path) {
    if (path.empty() || path[0] != '/') return std::string();
    std::vector<std::string> parts;
    size_t i = 1;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        std::string part = path.substr(i, j - i);
        if (part == "..") {
            if (parts.empty()) return std::string();   // escapes the root
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        i = j + 1;
    }
    std::string out = root.empty() ? "" : "/";
    for (size_t k = 0; k < parts.size(); ++k) out += parts[k] + (k + 1 < parts.size() ? "/" : "");
    if (out.empty() && root.empty()) out = "/";
    return root + out;
}

int mach_trap_nargs(int trap) {
    for (const auto& t : abi::kMachTraps)
        if (t.number == trap) return t.nargs;
    return 0;
}

const char* mach_trap_name(int trap) {
    for (const auto& t : abi::kMachTraps)
        if (t.number == trap) return t.name;
    return "mach_trap_?";
}

const char* bsd_syscall_name(int number) {
    for (const auto& s : abi::kBsdSyscalls)
        if (s.number == number) return s.name;
    return "sys_?";
}

}  // namespace ik
}  // namespace idroid
