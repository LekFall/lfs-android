#include "lfs/pe_loader.h"
#include "lfs/memory.h"
#include "lfs/thunks.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace lfs {

std::string normalize_dll_name(const std::string& dll) {
    std::string s = dll;
    // Strip any path prefix
    auto slash = s.find_last_of("\\/");
    if (slash != std::string::npos) s = s.substr(slash + 1);
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (s.size() < 4 || s.substr(s.size() - 4) != ".DLL") {
        s += ".DLL";
    }
    return s;
}

std::string make_import_key(const std::string& dll, const std::string& func) {
    return normalize_dll_name(dll) + "!" + func;
}

std::string make_ordinal_key(const std::string& dll, uint16_t ordinal) {
    return normalize_dll_name(dll) + "!#" + std::to_string(ordinal);
}

namespace {

template <typename T>
bool read_buf(const std::vector<uint8_t>& buf, size_t off, T& out) {
    if (off + sizeof(T) > buf.size()) return false;
    std::memcpy(&out, buf.data() + off, sizeof(T));
    return true;
}

struct ImageFileHeader {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
};

struct ImageDataDirectory {
    uint32_t VirtualAddress;
    uint32_t Size;
};

struct ImageOptionalHeader32 {
    uint16_t Magic;
    uint8_t  MajorLinkerVersion;
    uint8_t  MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint32_t BaseOfData;
    uint32_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint32_t SizeOfStackReserve;
    uint32_t SizeOfStackCommit;
    uint32_t SizeOfHeapReserve;
    uint32_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    ImageDataDirectory DataDirectory[16];
};

struct ImageSectionHeader {
    char     Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
};

struct ImageImportDescriptor {
    uint32_t OriginalFirstThunk;
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t Name;
    uint32_t FirstThunk;
};

} // namespace

bool load_pe32(const std::string& path, GuestMemory& mem, ThunkTable& thunks, LoadedPe& out_pe) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        std::fprintf(stderr, "[PE] Failed to open %s\n", path.c_str());
        return false;
    }
    auto file_size = static_cast<size_t>(ifs.tellg());
    ifs.seekg(0);
    std::vector<uint8_t> raw(file_size);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(file_size))) {
        std::fprintf(stderr, "[PE] Failed to read %s\n", path.c_str());
        return false;
    }

    uint16_t mz = 0;
    uint32_t pe_off = 0;
    if (!read_buf(raw, 0, mz) || mz != 0x5A4D || !read_buf(raw, 0x3C, pe_off)) {
        std::fprintf(stderr, "[PE] Invalid DOS header in %s\n", path.c_str());
        return false;
    }

    uint32_t pe_sig = 0;
    if (!read_buf(raw, pe_off, pe_sig) || pe_sig != 0x00004550) {
        std::fprintf(stderr, "[PE] Invalid PE signature in %s\n", path.c_str());
        return false;
    }

    ImageFileHeader fh{};
    ImageOptionalHeader32 opt{};
    if (!read_buf(raw, pe_off + 4, fh) || !read_buf(raw, pe_off + 24, opt)) {
        std::fprintf(stderr, "[PE] Truncated PE headers in %s\n", path.c_str());
        return false;
    }

    if (fh.Machine != 0x014C || opt.Magic != 0x010B) {
        std::fprintf(stderr, "[PE] Expected PE32 i386, got machine=0x%x magic=0x%x\n", fh.Machine, opt.Magic);
        return false;
    }

    uint32_t base = opt.ImageBase;
    if (base < GuestMemory::IMAGE_BASE || base + opt.SizeOfImage > GuestMemory::IMAGE_BASE + GuestMemory::IMAGE_SIZE) {
        std::fprintf(stderr, "[PE] Image [0x%08x..0x%08x] outside IMAGE region\n",
                     base, base + opt.SizeOfImage);
        return false;
    }

    void* img_host = mem.to_host(base, opt.SizeOfImage);
    if (!img_host) return false;
    std::memset(img_host, 0, opt.SizeOfImage);

    // Copy headers
    uint32_t hdr_copy = std::min<uint32_t>(opt.SizeOfHeaders, static_cast<uint32_t>(raw.size()));
    std::memcpy(img_host, raw.data(), hdr_copy);

    // Copy sections
    size_t sec_off = pe_off + 24 + fh.SizeOfOptionalHeader;
    for (uint16_t i = 0; i < fh.NumberOfSections; ++i) {
        ImageSectionHeader sh{};
        if (!read_buf(raw, sec_off + i * sizeof(ImageSectionHeader), sh)) return false;
        if (sh.SizeOfRawData > 0 && sh.PointerToRawData < raw.size()) {
            uint32_t to_copy = std::min<uint32_t>(sh.SizeOfRawData,
                                                  static_cast<uint32_t>(raw.size() - sh.PointerToRawData));
            if (sh.VirtualAddress + to_copy <= opt.SizeOfImage) {
                std::memcpy(static_cast<uint8_t*>(img_host) + sh.VirtualAddress,
                            raw.data() + sh.PointerToRawData, to_copy);
            }
        }
    }

    out_pe = LoadedPe{};
    out_pe.image_base = base;
    out_pe.entry_point_va = base + opt.AddressOfEntryPoint;
    out_pe.size_of_image = opt.SizeOfImage;
    out_pe.subsystem = opt.Subsystem;
    out_pe.resource_rva = opt.DataDirectory[2].VirtualAddress;
    out_pe.resource_size = opt.DataDirectory[2].Size;

    // Resolve Import Table (directory index 1)
    const auto& imp_dir = opt.DataDirectory[1];
    if (imp_dir.VirtualAddress != 0) {
        uint32_t desc_va = base + imp_dir.VirtualAddress;
        while (true) {
            ImageImportDescriptor desc = mem.read<ImageImportDescriptor>(desc_va);
            if (desc.Name == 0 && desc.FirstThunk == 0) break;

            std::string dll = normalize_dll_name(mem.read_cstr(base + desc.Name));
            uint32_t ilt_va = base + (desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk);
            uint32_t iat_va = base + desc.FirstThunk;

            while (true) {
                uint32_t entry = mem.read<uint32_t>(ilt_va);
                if (entry == 0) break;

                PeImportInfo info;
                info.dll_name = dll;
                info.iat_va = iat_va;

                std::string key;
                if (entry & 0x80000000u) {
                    info.by_ordinal = true;
                    info.ordinal = static_cast<uint16_t>(entry & 0xFFFFu);
                    info.func_name = "#" + std::to_string(info.ordinal);
                    key = make_ordinal_key(dll, info.ordinal);
                } else {
                    info.by_ordinal = false;
                    info.func_name = mem.read_cstr(base + entry + 2);
                    key = make_import_key(dll, info.func_name);
                }

                uint32_t thunk_va = thunks.find_by_name(key);
                if (thunk_va != 0) {
                    info.resolved = true;
                    out_pe.resolved_count++;
                } else {
                    info.resolved = false;
                    thunk_va = thunks.get_or_create_stub(key, 0);
                    out_pe.stubbed_count++;
                }
                info.thunk_va = thunk_va;
                mem.write<uint32_t>(iat_va, thunk_va);
                out_pe.imports.push_back(std::move(info));

                ilt_va += 4;
                iat_va += 4;
            }
            desc_va += sizeof(ImageImportDescriptor);
        }
    }

    std::fprintf(stderr, "[PE] Loaded %s: base=0x%08x entry=0x%08x size=0x%x imports=%zu (resolved=%u stubbed=%u)\n",
                 path.c_str(), out_pe.image_base, out_pe.entry_point_va, out_pe.size_of_image,
                 out_pe.imports.size(), out_pe.resolved_count, out_pe.stubbed_count);
    return true;
}

} // namespace lfs
