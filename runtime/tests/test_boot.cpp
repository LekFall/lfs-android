#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <cstdio>

using namespace lfs;

int main() {
    GuestMemory mem;
    if (!mem.init()) return 1;

    ThunkTable thunks(mem);
    if (!thunks.init()) return 1;

    HostPlatform plat;
    plat.screen_width = 960;
    plat.screen_height = 540;
    plat.game_dir = "work/LFS_run";

    Win32State win32(mem, thunks, plat);
    uint32_t peb_base = mem.alloc_sys(0x1000);
    win32.init(peb_base, 0x00400000, "C:\\LFS\\LFS.exe");
    win32.register_all_thunks();

    // Register temporary DINPUT8/DSOUND placeholders just to see boot trace
    thunks.register_thunk(make_import_key("DINPUT8.DLL", "DirectInput8Create"), 5, [](ThunkCall& c) {
        std::fprintf(stderr, "[BOOT] DirectInput8Create called!\n");
        c.set_ret(0x80004001u); // E_NOTIMPL for boot probe
    });
    thunks.register_thunk(make_ordinal_key("DSOUND.DLL", 2), 3, [](ThunkCall& c) {
        std::fprintf(stderr, "[BOOT] DSOUND!#2 (DirectSoundEnumerateA) called!\n");
        c.set_ret(0);
    });
    thunks.register_thunk(make_ordinal_key("DSOUND.DLL", 11), 3, [](ThunkCall& c) {
        std::fprintf(stderr, "[BOOT] DSOUND!#11 (DirectSoundCreate8) called!\n");
        c.set_ret(0x80004001u);
    });

    // Dynamic resolver probe to see what LFS requests from D3D9 / D3DX9
    win32.set_dynamic_resolver([&](const std::string& dll, const std::string& proc) -> uint32_t {
        std::fprintf(stderr, "[BOOT-DYN] Requested %s!%s\n", dll.c_str(), proc.c_str());
        if (dll == "D3D9.DLL" && proc == "Direct3DCreate9") {
            return thunks.register_thunk(dll + "!" + proc, 1, [](ThunkCall& c) {
                std::fprintf(stderr, "[BOOT] Direct3DCreate9(SDKVersion=0x%x) REACHED! Stopping boot probe cleanly.\n", c.arg(0));
                c.set_ret(0);
                c.cpu.request_stop(0);
            });
        }
        return 0;
    });

    LoadedPe pe;
    if (!load_pe32("work/LFS_run/LFS.exe", mem, thunks, pe)) return 1;

    if (pe.stubbed_count > 0) {
        std::fprintf(stderr, "Unresolved imports:\n");
        for (const auto& imp : pe.imports) {
            if (!imp.resolved) std::fprintf(stderr, "  %s!%s\n", imp.dll_name.c_str(), imp.func_name.c_str());
        }
    }

    uint32_t stack_top = 0, teb_base = 0;
    if (mem.alloc_thread_slot(stack_top, teb_base) < 0) return 1;

    auto cpu = create_unicorn_cpu(mem, thunks);
    if (!cpu->init(1, stack_top, teb_base, peb_base)) return 1;

    std::fprintf(stderr, "[BOOT] Starting real LFS.exe at EIP=0x%08x...\n", pe.entry_point_va);
    bool ok = cpu->run(pe.entry_point_va, 0);
    std::fprintf(stderr, "[BOOT] Done: ok=%d thunk_calls=%llu\n",
                 ok ? 1 : 0, static_cast<unsigned long long>(cpu->thunk_call_count()));
    return ok ? 0 : 1;
}
