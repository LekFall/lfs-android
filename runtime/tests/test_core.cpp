#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace lfs;

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #cond); return 1; } } while (0)

int main() {
    GuestMemory mem;
    CHECK(mem.init());

    ThunkTable thunks(mem);
    CHECK(thunks.init());

    // Register a normal stdcall thunk: add2(a, b) -> a + b
    uint32_t thunk_add2 = thunks.register_thunk("TEST.DLL!add2", 2, [](ThunkCall& c) {
        uint32_t a = c.arg(0);
        uint32_t b = c.arg(1);
        c.set_ret(a + b);
    });

    // Register a callback-capable thunk: invoke_cb(fn, x) -> fn(x) * 2
    uint32_t thunk_cb = thunks.register_thunk("TEST.DLL!invoke_cb", 2, [](ThunkCall& c) {
        uint32_t fn = c.arg(0);
        uint32_t x = c.arg(1);
        uint32_t res = c.cpu.call_stdcall(fn, {x});
        c.set_ret(res * 2);
    }, /*may_callback=*/true);

    uint32_t stack_top = 0, teb_base = 0;
    int slot = mem.alloc_thread_slot(stack_top, teb_base);
    CHECK(slot == 0);
    uint32_t peb_base = mem.alloc_sys(0x1000);

    auto cpu = create_unicorn_cpu(mem, thunks);
    CHECK(cpu->init(1, stack_top, teb_base, peb_base));

    // Place a tiny x86-32 callback function at 0x00402000:
    //   mov eax, [esp+4]   ; 8B 44 24 04
    //   add eax, 10        ; 83 C0 0A
    //   ret 4              ; C2 04 00
    const uint32_t cb_addr = 0x00402000;
    const uint8_t cb_code[] = {0x8B, 0x44, 0x24, 0x04, 0x83, 0xC0, 0x0A, 0xC2, 0x04, 0x00};
    std::memcpy(mem.to_host(cb_addr, sizeof(cb_code)), cb_code, sizeof(cb_code));

    // Test 1: call_stdcall directly
    uint32_t r1 = cpu->call_stdcall(cb_addr, {32});
    CHECK(r1 == 42);
    std::printf("[PASS] Test 1: direct call_stdcall(32) = %u\n", r1);

    // Test 2: FS:[0x18] TEB read + thunk call + nested callback thunk + x87 FPU!
    // Writable data in heap (since 0x00400000..0x00587000 is properly W^X R|X!)
    const uint32_t data_addr = mem.heap_alloc(64, true);
    mem.write<float>(data_addr + 0, 3.5f);
    mem.write<float>(data_addr + 4, 2.0f);
    mem.write<float>(data_addr + 8, 0.0f);
    mem.write<uint32_t>(data_addr + 12, 0); // fs:[0x18] result

    // Code at 0x00401000:
    //   mov eax, fs:[0x18]         ; 64 A1 18 00 00 00
    //   mov [data_addr+12], eax    ; A3 <addr>
    //   fld dword ptr [data_addr]  ; D9 05 <addr>
    //   fmul dword ptr [data_addr+4]; D8 0D <addr+4>
    //   fstp dword ptr [data_addr+8]; D9 1D <addr+8>
    //   push 17                    ; 6A 11
    //   push 25                    ; 6A 19
    //   mov eax, thunk_add2        ; B8 <thunk_add2>
    //   call eax                   ; FF D0
    //   push eax                   ; 50           (42)
    //   push cb_addr               ; 68 <cb_addr>
    //   mov ecx, thunk_cb          ; B9 <thunk_cb>
    //   call ecx                   ; FF D1        ((42 + 10) * 2 = 104)
    //   ret                        ; C3
    std::vector<uint8_t> code;
    auto emit = [&](std::initializer_list<uint8_t> b) { code.insert(code.end(), b); };
    auto emit32 = [&](uint32_t v) {
        code.push_back(v & 0xFF); code.push_back((v >> 8) & 0xFF);
        code.push_back((v >> 16) & 0xFF); code.push_back((v >> 24) & 0xFF);
    };

    emit({0x64, 0xA1, 0x18, 0x00, 0x00, 0x00});
    emit({0xA3}); emit32(data_addr + 12);
    emit({0xD9, 0x05}); emit32(data_addr + 0);
    emit({0xD8, 0x0D}); emit32(data_addr + 4);
    emit({0xD9, 0x1D}); emit32(data_addr + 8);
    emit({0x6A, 0x11, 0x6A, 0x19});
    emit({0xB8}); emit32(thunk_add2);
    emit({0xFF, 0xD0});
    emit({0x50});
    emit({0x68}); emit32(cb_addr);
    emit({0xB9}); emit32(thunk_cb);
    emit({0xFF, 0xD1});
    emit({0xC3});

    const uint32_t main_addr = 0x00401000;
    std::memcpy(mem.to_host(main_addr, code.size()), code.data(), code.size());

    uint32_t r2 = cpu->call_stdcall(main_addr, {});
    uint32_t teb_read = mem.read<uint32_t>(data_addr + 12);
    float fpu_res = mem.read<float>(data_addr + 8);

    CHECK(teb_read == teb_base);
    CHECK(std::fabs(fpu_res - 7.0f) < 1e-5f);
    CHECK(r2 == 104);
    std::printf("[PASS] Test 2: FS:[0x18]=0x%08x (TEB=0x%08x), x87 3.5*2.0=%.1f, nested_cb=%u\n",
                teb_read, teb_base, fpu_res, r2);

    // Test 3: Load real LFS.exe PE32 image
    LoadedPe pe;
    bool ok = load_pe32("work/game/LFS.exe", mem, thunks, pe);
    CHECK(ok);
    CHECK(pe.image_base == 0x00400000);
    CHECK(pe.entry_point_va == 0x005633C4);
    CHECK(pe.imports.size() == 220);
    std::printf("[PASS] Test 3: Loaded real LFS.exe (entry=0x%08x, %zu imports)\n",
                pe.entry_point_va, pe.imports.size());

    // Test 4: GuestMemory 4KB page-aligned reuse & top heap_bump reclamation (prevents OOM during track rebuild)
    uint32_t v1 = mem.virtual_alloc(0, 64 * 1024);
    CHECK(v1 != 0 && (v1 & 0xFFFu) == 0);
    CHECK(mem.virtual_free(v1));
    uint32_t v2 = mem.virtual_alloc(0, 64 * 1024);
    CHECK(v2 == v1); // Must reclaim/reuse freed 4KB-aligned block instead of leaking bump pointer
    CHECK(mem.virtual_free(v2));
    // Stress 256 x 4MB virtual_alloc/free cycles (1 GB total) inside 1 GB arena without OOM
    for (int i = 0; i < 256; ++i) {
        uint32_t blk = mem.virtual_alloc(0, 4 * 1024 * 1024);
        CHECK(blk != 0 && (blk & 0xFFFu) == 0);
        CHECK(mem.virtual_free(blk));
    }
    std::printf("[PASS] Test 4: GuestMemory 4KB VirtualAlloc reuse & 1GB churn passed without OOM\n");

    return 0;
}
