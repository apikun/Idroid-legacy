// macho.cpp — implementation of the bounds-checked Mach-O loader core.
//
// Rules of engagement (see macho.h): nothing is trusted from the file. A
// truncated or hostile image yields `Error`, never a partially filled object.
// All reads go through bounds-checked helpers, and every derived value (entry
// point, mapping plan) is validated against the segments that were parsed.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).

#include "macho.h"

#include <sys/mman.h>

#include <cstdio>

namespace idroid {
namespace macho {

namespace {

uint32_t rd32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

uint64_t rd64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

// Fat headers are big-endian on disk regardless of the host.
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

bool range_ok(size_t size, uint64_t off, uint64_t len) {
    return off <= size && len <= size && off + len <= size;
}

// NUL-terminated string inside a buffer; rejects offsets/overruns instead of
// running off the end (a classic parser bug on untrusted input).
Error read_cstr(const uint8_t* base, size_t size, uint32_t off, std::string* out) {
    if (off >= size) return {"string offset out of range"};
    const uint8_t* start = base + off;
    const uint8_t* end = static_cast<const uint8_t*>(std::memchr(start, 0, size - off));
    if (!end) return {"unterminated string"};
    out->assign(reinterpret_cast<const char*>(start), end - start);
    return {};
}

}  // namespace

Error parse_fat(const uint8_t* data, size_t size, std::vector<int32_t>* cputypes,
               std::vector<uint64_t>* offsets, std::vector<uint64_t>* sizes) {
    if (size < 8) return {"file too small for a fat header"};
    // On-disk bytes are CA FE BA BE; a little-endian host reads 0xBEBAFECA.
    if (be32(data) != FAT_MAGIC) return {"not a fat Mach-O"};
    uint32_t nfat = be32(data + 4);
    if (nfat == 0 || nfat > 32) return {"implausible fat architecture count"};
    if (size < 8 + 20ull * nfat) return {"fat header truncated"};
    for (uint32_t i = 0; i < nfat; ++i) {
        const uint8_t* e = data + 8 + 20 * i;
        int32_t cpu = static_cast<int32_t>(be32(e));
        uint64_t off = be32(e + 8);
        uint64_t sz = be32(e + 12);
        if (!range_ok(size, off, sz)) return {"fat slice out of range"};
        if (cputypes) cputypes->push_back(cpu);
        if (offsets) offsets->push_back(off);
        if (sizes) sizes->push_back(sz);
    }
    return {};
}

Error select_arm64_slice(const uint8_t* data, size_t size,
                         std::vector<uint8_t>* storage,
                         const uint8_t** slice, size_t* slice_size) {
    if (size >= 4 && be32(data) == FAT_MAGIC) {
        std::vector<int32_t> cpus;
        std::vector<uint64_t> offs, sizes;
        Error e = parse_fat(data, size, &cpus, &offs, &sizes);
        if (!e.ok()) return e;
        for (size_t i = 0; i < cpus.size(); ++i) {
            if (cpus[i] == CPU_ARM64) {
                storage->assign(data + offs[i], data + offs[i] + sizes[i]);
                *slice = storage->data();
                *slice_size = storage->size();
                return {};
            }
        }
        return {"fat Mach-O has no arm64 slice"};
    }
    *slice = data;
    *slice_size = size;
    return {};
}

uint32_t macho_prot_to_linux(uint32_t machprot) {
    uint32_t p = 0;
    if (machprot & VM_PROT_READ) p |= PROT_READ;
    if (machprot & VM_PROT_WRITE) p |= PROT_WRITE;
    if (machprot & VM_PROT_EXECUTE) p |= PROT_EXEC;
    return p;
}

Error parse_entry(const uint8_t* data, size_t size, const Image& img, Entry* out) {
    out->kind = "none";
    out->valid = false;
    uint64_t off = img.header_size;
    uint64_t end = off + img.sizeofcmds;
    for (uint32_t i = 0; i < img.ncmds; ++i) {
        if (off + 8 > end || off + 8 > size) return {"load command overruns"};
        uint32_t cmd = rd32(data + off);
        uint32_t cmdsize = rd32(data + off + 4);
        if (cmdsize < 8 || off + cmdsize > end) return {"bad load command size"};
        if (cmd == LC_MAIN) {
            if (cmdsize < 24) return {"LC_MAIN too small"};
            // LC_MAIN's entryoff is a file offset from the mach_header, not a
            // virtual address: dyld 210 converts it with the __TEXT vmaddr.
            out->kind = "LC_MAIN";
            out->pc = rd64(data + off + 8);
            out->stacksize = rd64(data + off + 16);
            out->valid = true;
        } else if (cmd == LC_UNIXTHREAD) {
            if (cmdsize < 16) return {"LC_UNIXTHREAD too small"};
            uint32_t flavour = rd32(data + off + 8);
            uint32_t count = rd32(data + off + 12);
            if (flavour != ARM_THREAD_STATE64) {
                return {"LC_UNIXTHREAD flavour is not ARM_THREAD_STATE64"};
            }
            if (count != ARM_THREAD_STATE_COUNT) {
                return {"LC_UNIXTHREAD has an unexpected state word count"};
            }
            if (cmdsize < 8 + 8 + 4ull * count) return {"LC_UNIXTHREAD state truncated"};
            // arm_thread_state64 after flavour+count: x[29] u64, fp, lr, sp, pc,
            // cpsr u32, pad u32. pc is therefore at byte 264 of the body.
            out->kind = "LC_UNIXTHREAD";
            out->sp = rd64(data + off + 8 + 8 + 29 * 8 + 2 * 8);
            out->pc = rd64(data + off + 8 + 8 + 29 * 8 + 3 * 8);
            out->valid = true;
        }
        off += cmdsize;
    }
    if (out->valid) {
        // An entry point must live inside the image's executable mapping, or we
        // would hand the CPU a wild address.
        const Segment* text = nullptr;
        for (const auto& s : img.segments) {
            if (s.name == "__TEXT") { text = &s; break; }
        }
        if (!text) return {"entry point but no __TEXT segment"};
        if (out->kind == "LC_MAIN") out->pc += text->vmaddr;
        if (out->pc < text->vmaddr || out->pc >= text->vmaddr + text->vmsize) {
            return {"entry point lies outside __TEXT"};
        }
        if (out->kind == "LC_UNIXTHREAD" && out->sp != 0 && (out->sp & 0xF)) {
            return {"LC_UNIXTHREAD stack pointer is not 16-byte aligned"};
        }
    }
    return {};
}

Error parse_image(const uint8_t* data, size_t size, Image* out) {
    if (!out) return {"null output image"};
    *out = Image{};
    if (size < 28) return {"file too small for a Mach-O header"};
    uint32_t magic = rd32(data);
    if (magic != MH_MAGIC && magic != MH_MAGIC_64) {
        return "not a Mach-O image";
    }
    out->magic = magic;
    out->is64 = (magic == MH_MAGIC_64);
    out->header_size = out->is64 ? 32 : 28;
    if (size < out->header_size) return {"truncated Mach-O header"};
    out->cputype = static_cast<int32_t>(rd32(data + 4));
    out->cpusubtype = rd32(data + 8);
    out->filetype = rd32(data + 12);
    out->ncmds = rd32(data + 16);
    out->sizeofcmds = rd32(data + 20);
    out->flags = rd32(data + 24);
    out->bytes = data;
    out->size = size;

    if (out->cputype != CPU_ARM64 && out->cputype != CPU_ARM64E) {
        return "not an arm64 image (use select_arm64_slice on a fat file)";
    }
    if (!out->is64) return "arm64 image with a 32-bit header";
    uint64_t end = out->header_size + uint64_t(out->sizeofcmds);
    if (end > size) return "load commands run past the end of the file";
    if (out->ncmds > 4096) return "implausible load command count";

    uint64_t off = out->header_size;
    for (uint32_t i = 0; i < out->ncmds; ++i) {
        if (off + 8 > end) return {"load command overruns sizeofcmds"};
        uint32_t cmd = rd32(data + off);
        uint32_t cmdsize = rd32(data + off + 4);
        if (cmdsize < 8 || (cmdsize & 7) != 0) return {"load command size is not a multiple of 8"};
        if (off + cmdsize > end) return {"load command overruns sizeofcmds"};
        const uint8_t* body = data + off;

        if (cmd == LC_SEGMENT_64) {
            if (cmdsize < 72) return {"LC_SEGMENT_64 too small"};
            Segment seg;
            Error e = read_cstr(body, cmdsize, 8, &seg.name);
            if (!e.ok()) return {"segment name: " + e.message};
            seg.vmaddr = rd64(body + 24);
            seg.vmsize = rd64(body + 32);
            seg.fileoff = rd64(body + 40);
            seg.filesize = rd64(body + 48);
            seg.maxprot = rd32(body + 56);
            seg.initprot = rd32(body + 60);
            uint32_t nsects = rd32(body + 64);
            seg.flags = rd32(body + 68);
            if (cmdsize < 72 + 80ull * nsects) return {"sections overruns segment command"};
            if (seg.filesize > 0 && !range_ok(size, seg.fileoff, seg.filesize)) {
                return "segment " + seg.name + " maps file data outside the image";
            }
            for (uint32_t s = 0; s < nsects; ++s) {
                const uint8_t* sb = body + 72 + 80 * s;
                Section sect;
                e = read_cstr(sb, cmdsize - (72 + 80 * s), 0, &sect.sectname);
                if (!e.ok()) return {"section name: " + e.message};
                e = read_cstr(sb, cmdsize - (72 + 80 * s), 16, &sect.segname);
                if (!e.ok()) return {"section segment name: " + e.message};
                sect.addr = rd64(sb + 32);
                sect.size = rd64(sb + 40);
                sect.offset = rd32(sb + 48);
                sect.align = rd32(sb + 52);
                sect.reloff = rd32(sb + 56);
                sect.nreloc = rd32(sb + 60);
                sect.flags = rd32(sb + 64);
                if (sect.offset != 0 && !range_ok(size, sect.offset, sect.size)) {
                    return "section " + sect.sectname + " maps file data outside the image";
                }
                seg.sections.push_back(sect);
            }
            // Mapping plan: only real file-backed content; zerofill segments
            // (filesize 0) become anonymous mappings of vmsize bytes.
            // The mapping must cover the whole VM range: the file data plus
            // the zero-filled tail (BSS). mmap rounds the length up to a page.
            seg.map_offset = seg.fileoff;
            seg.map_size = seg.vmsize ? seg.vmsize : seg.filesize;
            seg.prot = macho_prot_to_linux(seg.initprot);
            out->segments.push_back(std::move(seg));
        } else if (cmd == LC_SYMTAB) {
            if (cmdsize < 24) return {"LC_SYMTAB too small"};
            out->symtab.symoff = rd32(body + 8);
            out->symtab.nsyms = rd32(body + 12);
            out->symtab.stroff = rd32(body + 16);
            out->symtab.strsize = rd32(body + 20);
            out->symtab.present = true;
            if (out->symtab.nsyms > 0x400000) return {"implausible symbol count"};
            if (out->symtab.nsyms &&
                !range_ok(size, out->symtab.symoff, 16ull * out->symtab.nsyms)) {
                return "symbol table outside the image";
            }
            if (!range_ok(size, out->symtab.stroff, out->symtab.strsize)) {
                return "string table outside the image";
            }
        } else if (cmd == LC_CODE_SIGNATURE) {
            if (cmdsize < 16) return {"LC_CODE_SIGNATURE too small"};
            out->codesig.dataoff = rd32(body + 8);
            out->codesig.datasize = rd32(body + 12);
            out->codesig.present = true;
            if (!range_ok(size, out->codesig.dataoff, out->codesig.datasize)) {
                return "code signature blob outside the image";
            }
        } else if (cmd == LC_ENCRYPTION_INFO || cmd == LC_ENCRYPTION_INFO_64) {
            if (cmdsize < 20) return {"encryption info too small"};
            out->encryption_cmd = cmd;
        } else if (cmd == LC_LOAD_DYLIB || cmd == LC_LOAD_WEAK_DYLIB ||
                   cmd == LC_REEXPORT_DYLIB || cmd == LC_LOAD_UPWARD_DYLIB) {
            if (cmdsize < 24) return {"dylib command too small"};
            Dylib d;
            d.cmd = cmd;
            d.kind = (cmd == LC_LOAD_DYLIB) ? "LC_LOAD_DYLIB" :
                     (cmd == LC_LOAD_WEAK_DYLIB) ? "LC_LOAD_WEAK_DYLIB" :
                     (cmd == LC_REEXPORT_DYLIB) ? "LC_REEXPORT_DYLIB" :
                                                  "LC_LOAD_UPWARD_DYLIB";
            d.timestamp = rd32(body + 12);
            d.current_version = rd32(body + 16);
            d.compat_version = rd32(body + 20);
            Error e = read_cstr(body, cmdsize, rd32(body + 8), &d.name);
            if (!e.ok()) return {"dylib name: " + e.message};
            out->dylibs.push_back(std::move(d));
        } else if (cmd == LC_LOAD_DYLINKER || cmd == LC_ID_DYLINKER) {
            if (cmdsize < 12) return {"dylinker command too small"};
            std::string name;
            Error e = read_cstr(body, cmdsize, rd32(body + 8), &name);
            if (!e.ok()) return {"dylinker name: " + e.message};
            out->dylinkers.push_back(name);
        } else if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
            if (cmdsize < 48) return {"LC_DYLD_INFO too small"};
            out->dyldinfo.rebase_off = rd32(body + 8);
            out->dyldinfo.rebase_size = rd32(body + 12);
            out->dyldinfo.bind_off = rd32(body + 16);
            out->dyldinfo.bind_size = rd32(body + 20);
            out->dyldinfo.weak_off = rd32(body + 24);
            out->dyldinfo.weak_size = rd32(body + 28);
            out->dyldinfo.lazy_off = rd32(body + 32);
            out->dyldinfo.lazy_size = rd32(body + 36);
            out->dyldinfo.export_off = rd32(body + 40);
            out->dyldinfo.export_size = rd32(body + 44);
            out->dyldinfo.present = true;
            // Every stream must stay inside the image.
            const uint32_t pairs[10] = {
                out->dyldinfo.rebase_off, out->dyldinfo.rebase_size,
                out->dyldinfo.bind_off, out->dyldinfo.bind_size,
                out->dyldinfo.weak_off, out->dyldinfo.weak_size,
                out->dyldinfo.lazy_off, out->dyldinfo.lazy_size,
                out->dyldinfo.export_off, out->dyldinfo.export_size};
            for (int i = 0; i < 10; i += 2) {
                if (pairs[i + 1] && !range_ok(size, pairs[i], pairs[i + 1])) {
                    return "LC_DYLD_INFO stream outside the image";
                }
            }
        } else if (cmd == LC_VERSION_MIN_IPHONEOS) {
            if (cmdsize < 16) return {"version command too small"};
            out->version_min = rd32(body + 8);
        }
        off += cmdsize;
    }

    Error entry_err = parse_entry(data, size, *out, &out->entry);
    if (!entry_err.ok()) return entry_err;
    return {};
}

Error parse_symbols(const uint8_t* data, size_t size, const Image& img,
                    std::vector<std::string>* names, std::vector<uint64_t>* values) {
    if (!names) return {"null names"};
    if (!img.symtab.present || img.symtab.nsyms == 0) return {};
    names->clear();
    for (uint32_t i = 0; i < img.symtab.nsyms; ++i) {
        uint64_t base = uint64_t(img.symtab.symoff) + 16ull * i;
        if (!range_ok(size, base, 16)) return {"symbol entry outside the image"};
        uint32_t strx = rd32(data + base);
        uint64_t value = rd64(data + base + 8);
        std::string name;
        if (strx != 0) {
            if (strx >= img.symtab.strsize) return {"symbol string index out of range"};
            Error e = read_cstr(data, size, uint64_t(img.symtab.stroff) + strx, &name);
            if (!e.ok()) return {"symbol name: " + e.message};
        }
        names->push_back(name);
        if (values) values->push_back(value);
    }
    return {};
}

const Section* find_section(const Image& img, const std::string& segname,
                           const std::string& sectname) {
    for (const auto& seg : img.segments) {
        if (seg.name != segname) continue;
        for (const auto& sect : seg.sections) {
            if (sect.sectname == sectname) return &sect;
        }
    }
    return nullptr;
}

std::string describe(const Image& img) {
    char buf[256];
    std::string out;
    snprintf(buf, sizeof(buf),
             "Mach-O %s cputype=0x%x filetype=%u ncmds=%u flags=0x%x size=%zu\n",
             img.is64 ? "64" : "32", img.cputype, img.filetype, img.ncmds,
             img.flags, img.size);
    out += buf;
    for (const auto& seg : img.segments) {
        snprintf(buf, sizeof(buf),
                 "  seg %-16s vm 0x%016llx +0x%llx  file 0x%llx +0x%llx  prot=%u\n",
                 seg.name.c_str(), (unsigned long long)seg.vmaddr,
                 (unsigned long long)seg.vmsize, (unsigned long long)seg.fileoff,
                 (unsigned long long)seg.filesize, seg.initprot);
        out += buf;
    }
    if (img.entry.valid) {
        snprintf(buf, sizeof(buf), "  entry %s pc=0x%llx sp=0x%llx\n",
                 img.entry.kind.c_str(), (unsigned long long)img.entry.pc,
                 (unsigned long long)img.entry.sp);
        out += buf;
    } else {
        out += "  entry none\n";
    }
    snprintf(buf, sizeof(buf), "  dylibs=%zu dylinkers=%zu syms=%u codesig=%s "
             "encrypted=%s dyldinfo=%s\n",
             img.dylibs.size(), img.dylinkers.size(), img.symtab.nsyms,
             img.codesig.present ? "yes" : "no", img.encrypted() ? "yes" : "no",
             img.dyldinfo.present ? "yes" : "no");
    out += buf;
    return out;
}

}  // namespace macho
}  // namespace idroid
