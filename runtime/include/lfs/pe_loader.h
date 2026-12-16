#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lfs {

class GuestMemory;
class ThunkTable;

struct PeImportInfo {
    std::string dll_name;
    std::string func_name;
    uint16_t ordinal = 0;
    bool by_ordinal = false;
    uint32_t iat_va = 0;
    uint32_t thunk_va = 0;
    bool resolved = false;
};

struct LoadedPe {
    uint32_t image_base = 0;
    uint32_t entry_point_va = 0;
    uint32_t size_of_image = 0;
    uint32_t subsystem = 0;
    uint32_t resource_rva = 0;
    uint32_t resource_size = 0;
    std::vector<PeImportInfo> imports;
    uint32_t resolved_count = 0;
    uint32_t stubbed_count = 0;
};

// Normalize DLL name to uppercase (e.g. "kernel32.dll" -> "KERNEL32.DLL")
std::string normalize_dll_name(const std::string& dll);

// Format canonical thunk lookup key: "KERNEL32.DLL!CreateFileA" or "DSOUND.DLL!#11"
std::string make_import_key(const std::string& dll, const std::string& func);
std::string make_ordinal_key(const std::string& dll, uint16_t ordinal);

bool load_pe32(const std::string& path, GuestMemory& mem, ThunkTable& thunks, LoadedPe& out_pe);

} // namespace lfs
