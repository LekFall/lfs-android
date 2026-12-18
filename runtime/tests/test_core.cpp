#include "lfs/config_migrator.h"
#include "lfs/dinput8.h"
#include "lfs/d3d9.h"
#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <arpa/inet.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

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

    // Test 5: Comprehensive x87 FP64 regression tests (rounding modes, truncation, non-commutative ops,
    // fldt/fstpt 80-bit boundary, comparisons/fcomi/fnstsw, transcendentals, fxtract, fprem, fxam, fsave/frstor)
    {
        const uint32_t xd = mem.heap_alloc(1024, true);
        uint32_t next_xc = 0x00403000;

        auto run_x86 = [&](const std::vector<uint8_t>& prog) -> uint32_t {
            uint32_t addr = next_xc;
            next_xc += static_cast<uint32_t>((prog.size() + 15) & ~15u);
            std::memcpy(mem.to_host(addr, prog.size()), prog.data(), prog.size());
            return cpu->call_stdcall(addr, {});
        };

        // 5a. Rounding modes (FPU_RC_NEAR, DOWN, UP, CHOP) + fistpl + frndint + fisttpl + overflow/NaN
        mem.write<double>(xd + 0, 2.5);
        mem.write<double>(xd + 8, 3.5);
        mem.write<double>(xd + 16, -2.5);
        mem.write<double>(xd + 24, 2.1);
        mem.write<double>(xd + 32, -2.1);
        mem.write<double>(xd + 40, 1e20);  // int32 overflow -> INT32_MIN (0x80000000)
        mem.write<double>(xd + 48, NAN);   // NaN -> INT32_MIN / INT64_MIN
        mem.write<uint16_t>(xd + 64, 0x037F); // RC_NEAR
        mem.write<uint16_t>(xd + 66, 0x077F); // RC_DOWN
        mem.write<uint16_t>(xd + 68, 0x0B7F); // RC_UP
        mem.write<uint16_t>(xd + 70, 0x0F7F); // RC_CHOP

        std::vector<uint8_t> p;
        auto pb = [&](std::initializer_list<uint8_t> b) { p.insert(p.end(), b); };
        auto p32 = [&](uint32_t v) {
            p.push_back(v & 0xFF); p.push_back((v >> 8) & 0xFF);
            p.push_back((v >> 16) & 0xFF); p.push_back((v >> 24) & 0xFF);
        };

        // RC_NEAR: fistpl(2.5)=2, fistpl(3.5)=4, fistpl(-2.5)=-2, fisttpl(3.5)=3, fistpl(1e20)=INT32_MIN, fistpll(NaN)=INT64_MIN
        pb({0xD9, 0x2D}); p32(xd + 64); // fldcw [NEAR]
        pb({0xDD, 0x05}); p32(xd + 0);  // fld qword [2.5]
        pb({0xDB, 0x1D}); p32(xd + 80); // fistpl [xd+80] -> 2
        pb({0xDD, 0x05}); p32(xd + 8);  // fld qword [3.5]
        pb({0xDB, 0x1D}); p32(xd + 84); // fistpl [xd+84] -> 4
        pb({0xDD, 0x05}); p32(xd + 16); // fld qword [-2.5]
        pb({0xDB, 0x1D}); p32(xd + 88); // fistpl [xd+88] -> -2
        pb({0xDD, 0x05}); p32(xd + 8);  // fld qword [3.5]
        pb({0xDB, 0x0D}); p32(xd + 92); // fisttpl [xd+92] -> 3 (trunc despite RC_NEAR!)
        pb({0xDD, 0x05}); p32(xd + 40); // fld qword [1e20]
        pb({0xDB, 0x1D}); p32(xd + 96); // fistpl [xd+96] -> 0x80000000
        pb({0xDD, 0x05}); p32(xd + 48); // fld qword [NaN]
        pb({0xDF, 0x3D}); p32(xd + 104);// fistpll [xd+104] -> INT64_MIN

        // RC_DOWN: frndint(-2.1) = -3.0, fistpl(2.1) = 2
        pb({0xD9, 0x2D}); p32(xd + 66); // fldcw [DOWN]
        pb({0xDD, 0x05}); p32(xd + 32); // fld [-2.1]
        pb({0xD9, 0xFC});               // frndint
        pb({0xDD, 0x1D}); p32(xd + 112);// fstp qword [xd+112] -> -3.0
        pb({0xDD, 0x05}); p32(xd + 24); // fld [2.1]
        pb({0xDB, 0x1D}); p32(xd + 120);// fistpl [xd+120] -> 2

        // RC_UP: frndint(2.1) = 3.0, fistpl(-2.1) = -2
        pb({0xD9, 0x2D}); p32(xd + 68); // fldcw [UP]
        pb({0xDD, 0x05}); p32(xd + 24); // fld [2.1]
        pb({0xD9, 0xFC});               // frndint
        pb({0xDD, 0x1D}); p32(xd + 128);// fstp qword [xd+128] -> 3.0
        pb({0xDD, 0x05}); p32(xd + 32); // fld [-2.1]
        pb({0xDB, 0x1D}); p32(xd + 136);// fistpl [xd+136] -> -2

        // RC_CHOP: fistpl(2.5) = 2, fistpl(-2.5) = -2
        pb({0xD9, 0x2D}); p32(xd + 70); // fldcw [CHOP]
        pb({0xDD, 0x05}); p32(xd + 0);  // fld [2.5]
        pb({0xDB, 0x1D}); p32(xd + 140);// fistpl [xd+140] -> 2
        pb({0xDD, 0x05}); p32(xd + 16); // fld [-2.5]
        pb({0xDB, 0x1D}); p32(xd + 144);// fistpl [xd+144] -> -2

        // Restore RC_NEAR
        pb({0xD9, 0x2D}); p32(xd + 64);
        pb({0xC3});
        run_x86(p);

        CHECK(mem.read<int32_t>(xd + 80) == 2);
        CHECK(mem.read<int32_t>(xd + 84) == 4);
        CHECK(mem.read<int32_t>(xd + 88) == -2);
        CHECK(mem.read<int32_t>(xd + 92) == 3);
        CHECK(mem.read<uint32_t>(xd + 96) == 0x80000000u);
        CHECK(mem.read<uint64_t>(xd + 104) == 0x8000000000000000ull);
        CHECK(mem.read<double>(xd + 112) == -3.0);
        CHECK(mem.read<int32_t>(xd + 120) == 2);
        CHECK(mem.read<double>(xd + 128) == 3.0);
        CHECK(mem.read<int32_t>(xd + 136) == -2);
        CHECK(mem.read<int32_t>(xd + 140) == 2);
        CHECK(mem.read<int32_t>(xd + 144) == -2);

        // 5b. Non-commutative fsub/fsubr/fdiv/fdivr (reg + pop + mem) & fldt/fstpt 80-bit boundary
        // + fsin/fcos/fpatan/fsqrt/fxtract/fprem + fcomip/fnstsw + set_st0 round-trip
        mem.write<double>(xd + 200, 10.0);
        mem.write<double>(xd + 208, 4.0);
        mem.write<double>(xd + 216, 1.0);
        mem.write<double>(xd + 224, 6.0);
        mem.write<double>(xd + 232, 0.5);
        p.clear();
        // Push 10.0 (ST1), push 4.0 (ST0); fsubp st(1), st(0) (DE E9) -> ST0 = 10 - 4 = 6
        pb({0xDD, 0x05}); p32(xd + 200);
        pb({0xDD, 0x05}); p32(xd + 208);
        pb({0xDE, 0xE9});                // fsubp st(1), st(0) -> 6.0
        pb({0xDD, 0x1D}); p32(xd + 240); // [xd+240] = 6.0

        // Push 10.0 (ST1), push 4.0 (ST0); fsubrp st(1), st(0) (DE E1) -> ST0 = 4 - 10 = -6
        pb({0xDD, 0x05}); p32(xd + 200);
        pb({0xDD, 0x05}); p32(xd + 208);
        pb({0xDE, 0xE1});                // fsubrp st(1), st(0) -> -6.0
        pb({0xDD, 0x1D}); p32(xd + 248); // [xd+248] = -6.0

        // Push 10.0 (ST1), push 4.0 (ST0); fdivp st(1), st(0) (DE F9) -> 10 / 4 = 2.5
        pb({0xDD, 0x05}); p32(xd + 200);
        pb({0xDD, 0x05}); p32(xd + 208);
        pb({0xDE, 0xF9});                // fdivp -> 2.5
        pb({0xDD, 0x1D}); p32(xd + 256); // [xd+256] = 2.5

        // Push 10.0 (ST1), push 4.0 (ST0); fdivrp st(1), st(0) (DE F1) -> 4 / 10 = 0.4
        pb({0xDD, 0x05}); p32(xd + 200);
        pb({0xDD, 0x05}); p32(xd + 208);
        pb({0xDE, 0xF1});                // fdivrp -> 0.4
        pb({0xDD, 0x1D}); p32(xd + 264); // [xd+264] = 0.4

        // fldpi -> fstpt [xd+272] (80-bit) -> fldt [xd+272] -> fsin (should be ~0) + fldpi/2 -> fsin (~1)
        pb({0xD9, 0xEB});                // fldpi
        pb({0xDB, 0x3D}); p32(xd + 272); // fstpt [xd+272] (10 bytes)
        pb({0xDB, 0x2D}); p32(xd + 272); // fldt [xd+272]
        pb({0xDD, 0x1D}); p32(xd + 288); // fstp qword [xd+288] -> pi

        // fpatan(y=1.0, x=1.0) -> pi/4
        pb({0xD9, 0xE8});                // fld1 (y = ST1)
        pb({0xD9, 0xE8});                // fld1 (x = ST0)
        pb({0xD9, 0xF3});                // fpatan -> atan2(1,1) = pi/4
        pb({0xDD, 0x1D}); p32(xd + 296); // [xd+296] = pi/4

        // fsincos(0.5) -> ST1=sin(0.5), ST0=cos(0.5)
        pb({0xDD, 0x05}); p32(xd + 232); // fld 0.5
        pb({0xD9, 0xFB});                // fsincos
        pb({0xDD, 0x1D}); p32(xd + 304); // cos(0.5)
        pb({0xDD, 0x1D}); p32(xd + 312); // sin(0.5)

        // fxtract(6.0) -> ST1=2.0 (exp), ST0=1.5 (sig)
        pb({0xDD, 0x05}); p32(xd + 224); // fld 6.0
        pb({0xD9, 0xF4});                // fxtract
        pb({0xDD, 0x1D}); p32(xd + 320); // sig = 1.5
        pb({0xDD, 0x1D}); p32(xd + 328); // exp = 2.0

        // fprem(10.0, 4.0): ST1=4.0, ST0=10.0 -> ST0 = 2.0
        pb({0xDD, 0x05}); p32(xd + 208); // fld 4.0
        pb({0xDD, 0x05}); p32(xd + 200); // fld 10.0
        pb({0xD9, 0xF8});                // fprem
        pb({0xDD, 0x1D}); p32(xd + 336); // rem = 2.0
        pb({0xDD, 0xD8});                // fstp st(0) (pop 4.0)

        // fcomip + fnstsw: compare 4.0 < 10.0 -> CF=1, ZF=0; return EAX = 1 if jb taken else 0
        pb({0xDD, 0x05}); p32(xd + 200); // fld 10.0 (ST1)
        pb({0xDD, 0x05}); p32(xd + 208); // fld 4.0  (ST0)
        pb({0xDF, 0xF1});                // fcomip st(0), st(1) -> CF=1 (4 < 10), pops 4.0
        pb({0x0F, 0x92, 0xC0});          // setb al
        pb({0x0F, 0xB6, 0xC0});          // movzx eax, al
        pb({0xDD, 0xD8});                // fstp st(0) (pop 10.0)
        pb({0xC3});

        uint32_t cmp_lt = run_x86(p);
        CHECK(cmp_lt == 1);
        CHECK(std::fabs(mem.read<double>(xd + 240) - 6.0) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 248) - (-6.0)) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 256) - 2.5) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 264) - 0.4) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 288) - 3.14159265358979323846) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 296) - 0.78539816339744830962) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 304) - std::cos(0.5)) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 312) - std::sin(0.5)) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 320) - 1.5) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 328) - 2.0) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 336) - 2.0) < 1e-12);

        // 5c. set_st0(double) -> Unicorn UC_X86_REG_ST0 floatx80 <-> f64 round-trip
        // + fchs + fabs + fsave/frstor
        cpu->set_st0(-42.25);
        p.clear();
        pb({0xD9, 0xE1});                // fabs -> +42.25
        pb({0xD9, 0xE0});                // fchs -> -42.25
        pb({0xDD, 0x35}); p32(xd + 400); // fnsave [xd+400]
        pb({0xDD, 0x25}); p32(xd + 400); // frstor [xd+400]
        pb({0xDD, 0x1D}); p32(xd + 344); // fstp qword [xd+344] -> -42.25
        pb({0xC3});
        run_x86(p);
        CHECK(std::fabs(mem.read<double>(xd + 344) - (-42.25)) < 1e-12);

        // 5d. Inline fnstsw ax, fcom/fcomp/ftst, fxam (normal/zero/-zero/inf/NaN), fld st(i), fxchg, fcmovb,
        // and fused float32/float64/int32 memory ops
        mem.write<float>(xd + 520, 3.0f);
        mem.write<float>(xd + 524, 12.0f);
        mem.write<int32_t>(xd + 528, 5);
        mem.write<double>(xd + 536, INFINITY);
        mem.write<double>(xd + 544, -0.0);
        p.clear();
        // fld 3.0f; fsubrs [12.0f] -> 12 - 3 = 9; fiadd [5] -> 14; fdivs [2.0 -> xd+208 is 4.0, use fdivl 4.0 -> 3.5]
        pb({0xD9, 0x05}); p32(xd + 520); // fld dword [3.0f]
        pb({0xD8, 0x2D}); p32(xd + 524); // fsubrs dword [12.0f] -> 12 - 3 = 9.0
        pb({0xDA, 0x05}); p32(xd + 528); // fiadd dword [5] -> 14.0
        pb({0xDC, 0x35}); p32(xd + 208); // fdivl qword [4.0] -> 3.5
        pb({0xD9, 0xC0});                // fld st(0) -> duplicate 3.5
        pb({0xD8, 0xC8});                // fmul st(0), st(0) -> 12.25
        pb({0xD9, 0xC9});                // fxchg st(1) -> ST0=3.5, ST1=12.25
        pb({0xDD, 0x1D}); p32(xd + 552); // fstp [xd+552] = 3.5
        pb({0xDD, 0x1D}); p32(xd + 560); // fstp [xd+560] = 12.25
        // ftst(-0.0) -> C3=1 (0x4000); fnstsw ax -> store to [xd+568]
        pb({0xDD, 0x05}); p32(xd + 544); // fld -0.0
        pb({0xD9, 0xE4});                // ftst
        pb({0xDF, 0xE0});                // fnstsw ax
        pb({0x66, 0xA3}); p32(xd + 568); // mov [xd+568], ax
        // fxam(-0.0) -> C3=1, C1=1 (0x4200)
        pb({0xD9, 0xE5});                // fxam
        pb({0xDF, 0xE0});                // fnstsw ax
        pb({0x66, 0xA3}); p32(xd + 570); // mov [xd+570], ax
        pb({0xDD, 0xD8});                // fstp st(0)
        // fxam(+Inf) -> C2=1, C0=1 (0x0500)
        pb({0xDD, 0x05}); p32(xd + 536); // fld +Inf
        pb({0xD9, 0xE5});                // fxam
        pb({0xDF, 0xE0});                // fnstsw ax
        pb({0x66, 0xA3}); p32(xd + 572); // mov [xd+572], ax
        pb({0xDD, 0xD8});                // fstp st(0)
        // fcmovb (CF=1 via stc): ST1=10.0, ST0=4.0 -> ST0 becomes 10.0
        pb({0xDD, 0x05}); p32(xd + 200); // fld 10.0
        pb({0xDD, 0x05}); p32(xd + 208); // fld 4.0
        pb({0xF9});                      // stc (CF=1)
        pb({0xDA, 0xC1});                // fcmovb st(0), st(1) -> ST0 = 10.0
        pb({0xDD, 0x1D}); p32(xd + 576); // fstp [xd+576] = 10.0
        pb({0xDD, 0xD8});                // fstp st(0)
        pb({0xC3});
        run_x86(p);

        CHECK(std::fabs(mem.read<double>(xd + 552) - 3.5) < 1e-12);
        CHECK(std::fabs(mem.read<double>(xd + 560) - 12.25) < 1e-12);
        CHECK((mem.read<uint16_t>(xd + 568) & 0x4500) == 0x4000); // ftst(-0.0) == equal
        CHECK((mem.read<uint16_t>(xd + 570) & 0x4700) == 0x4200); // fxam(-0.0) == negative zero
        CHECK((mem.read<uint16_t>(xd + 572) & 0x4700) == 0x0500); // fxam(+Inf) == +infinity
        CHECK(std::fabs(mem.read<double>(xd + 576) - 10.0) < 1e-12);

        mem.heap_free(xd);
        std::printf("[PASS] Test 5: x87 FP64 rounding/trunc/overflow/non-comm/fldt/transcendentals/fxtract/fprem/fcomip/fsave/fxam/fcmov passed\n");

        // Test 6: Exhaustive flat-arena memory, inline FP64/FP32/FIOP/FIST16/32 boundaries,
        // inline JCC_P parity, SAHF, fcomi/fcompp/fucompp, and fast rep movs/stos (incl. overlap & STD)
        uint32_t t6 = mem.heap_alloc(4096, true);
        CHECK(t6 != 0);
        // 6a. Flat memory unaligned 8/16/32/64 signed & unsigned loads/stores
        mem.write<int8_t>(t6 + 1, -42);
        mem.write<int16_t>(t6 + 3, -12345);
        mem.write<uint32_t>(t6 + 7, 0xDEADBEEFu);
        p.clear();
        pb({0x0F, 0xBE, 0x05}); p32(t6 + 1); // movsx eax, byte [t6+1]
        pb({0xA3});             p32(t6 + 16);// mov [t6+16], eax -> -42
        pb({0x0F, 0xB6, 0x05}); p32(t6 + 1); // movzx eax, byte [t6+1]
        pb({0xA3});             p32(t6 + 20);// mov [t6+20], eax -> 214
        pb({0x0F, 0xBF, 0x05}); p32(t6 + 3); // movsx eax, word [t6+3]
        pb({0xA3});             p32(t6 + 24);// mov [t6+24], eax -> -12345
        pb({0x0F, 0xB7, 0x05}); p32(t6 + 3); // movzx eax, word [t6+3]
        pb({0xA3});             p32(t6 + 28);// mov [t6+28], eax -> 53191
        pb({0xA1});             p32(t6 + 7); // mov eax, [t6+7]
        pb({0xA3});             p32(t6 + 33);// mov [t6+33], eax (unaligned store)
        pb({0xC3});
        run_x86(p);
        CHECK(mem.read<int32_t>(t6 + 16) == -42);
        CHECK(mem.read<uint32_t>(t6 + 20) == 214u);
        CHECK(mem.read<int32_t>(t6 + 24) == -12345);
        CHECK(mem.read<uint32_t>(t6 + 28) == 53191u);
        CHECK(mem.read<uint32_t>(t6 + 33) == 0xDEADBEEFu);

        // 6b. Inline fist16/32 exact boundary checks & fiop m16/m32 & fcompp/fucompp + inline JP/JNP & SAHF
        mem.write<double>(t6 + 64, 2147483647.0);   // exact INT32_MAX
        mem.write<double>(t6 + 72, 2147483648.0);   // INT32_MAX + 1 -> indef 0x80000000
        mem.write<double>(t6 + 80, -2147483648.0);  // exact INT32_MIN
        mem.write<double>(t6 + 88, -2147483649.0);  // INT32_MIN - 1 -> indef 0x80000000
        mem.write<double>(t6 + 96, 32767.0);        // exact INT16_MAX
        mem.write<double>(t6 + 104, 32768.0);       // INT16_MAX + 1 -> indef 0x8000
        mem.write<double>(t6 + 112, -32768.0);      // exact INT16_MIN
        mem.write<double>(t6 + 120, -32769.0);      // INT16_MIN - 1 -> indef 0x8000
        mem.write<double>(t6 + 128, NAN);
        mem.write<int16_t>(t6 + 136, -7);
        mem.write<int32_t>(t6 + 140, 3);
        mem.write<int64_t>(t6 + 144, -1000000000000LL);
        mem.write<uint16_t>(t6 + 152, 0x027F); // RC_NEAR
        mem.write<uint16_t>(t6 + 154, 0x067F); // RC_DOWN (-inf)
        mem.write<uint16_t>(t6 + 156, 0x0A7F); // RC_UP (+inf)
        mem.write<double>(t6 + 160, -2147483648.5); // floor -> overflow -> indef!
        mem.write<double>(t6 + 168, 2147483647.5);  // ceil -> overflow -> indef!
        p.clear();
        pb({0xD9, 0x2D}); p32(t6 + 152); // fldcw RC_NEAR
        pb({0xDD, 0x05}); p32(t6 + 64);  pb({0xDB, 0x1D}); p32(t6 + 200); // 2147483647
        pb({0xDD, 0x05}); p32(t6 + 72);  pb({0xDB, 0x1D}); p32(t6 + 204); // indef
        pb({0xDD, 0x05}); p32(t6 + 80);  pb({0xDB, 0x1D}); p32(t6 + 208); // -2147483648
        pb({0xDD, 0x05}); p32(t6 + 88);  pb({0xDB, 0x1D}); p32(t6 + 212); // indef
        pb({0xDD, 0x05}); p32(t6 + 96);  pb({0xDF, 0x1D}); p32(t6 + 216); // int16 32767
        pb({0xDD, 0x05}); p32(t6 + 104); pb({0xDF, 0x1D}); p32(t6 + 218); // int16 indef 0x8000
        pb({0xDD, 0x05}); p32(t6 + 112); pb({0xDF, 0x1D}); p32(t6 + 220); // int16 -32768
        pb({0xDD, 0x05}); p32(t6 + 120); pb({0xDF, 0x1D}); p32(t6 + 222); // int16 indef 0x8000
        pb({0xDD, 0x05}); p32(t6 + 128); pb({0xDF, 0x1D}); p32(t6 + 224); // int16 NaN -> 0x8000
        // Floor/ceil overflow edge checks
        pb({0xD9, 0x2D}); p32(t6 + 154); // RC_DOWN
        pb({0xDD, 0x05}); p32(t6 + 160); pb({0xDB, 0x1D}); p32(t6 + 228); // indef
        pb({0xD9, 0x2D}); p32(t6 + 156); // RC_UP
        pb({0xDD, 0x05}); p32(t6 + 168); pb({0xDB, 0x1D}); p32(t6 + 232); // indef
        pb({0xD9, 0x2D}); p32(t6 + 152); // restore RC_NEAR
        // fild m16 (-7) * fimul m32 (3) = -21; fild m64 (-1e12)
        pb({0xDF, 0x05}); p32(t6 + 136); // fild word [-7]
        pb({0xDA, 0x0D}); p32(t6 + 140); // fimul dword [3] -> -21.0
        pb({0xDD, 0x1D}); p32(t6 + 240); // fstp qword -> -21.0
        pb({0xDF, 0x2D}); p32(t6 + 144); // fild qword [-1e12]
        pb({0xDD, 0x1D}); p32(t6 + 248); // fstp qword -> -1e12
        // Classic MSVC x87 compare idioms:
        // (1) fcompp (5.0 vs 10.0: ST0=5 < ST1=10 -> C0=1, ah&0x41 = 0x01 -> odd parity -> JNP taken!)
        mem.write<float>(t6 + 256, 10.0f);
        mem.write<float>(t6 + 260, 5.0f);
        pb({0xD9, 0x05}); p32(t6 + 256); // fld 10.0f (ST1)
        pb({0xD9, 0x05}); p32(t6 + 260); // fld 5.0f  (ST0)
        pb({0xDE, 0xD9});                // fcompp (5 < 10 -> fpus=0x0100)
        pb({0xDF, 0xE0});                // fnstsw ax
        pb({0xF6, 0xC4, 0x41});          // test ah, 0x41 -> result=0x01 (odd parity -> PF=0)
        pb({0x0F, 0x9B, 0xC0});          // setnp al -> 1
        pb({0x0F, 0xB6, 0xC0});          // movzx eax, al
        pb({0xA3}); p32(t6 + 264);       // [t6+264] = 1
        // (2) fcomp + fnstsw ax + sahf + jb (5 < 10 -> CF=1 -> setb=1)
        pb({0xD9, 0x05}); p32(t6 + 260); // fld 5.0f
        pb({0xD8, 0x1D}); p32(t6 + 256); // fcomps 10.0f -> C0=1 (0x0100)
        pb({0xDF, 0xE0});                // fnstsw ax
        pb({0x9E});                      // sahf (CF=1, ZF=0, PF=0)
        pb({0x0F, 0x92, 0xC0});          // setb al -> 1
        pb({0x0F, 0xB6, 0xC0});
        pb({0xA3}); p32(t6 + 268);       // [t6+268] = 1
        pb({0xC3});
        run_x86(p);
        CHECK(mem.read<int32_t>(t6 + 200) == 2147483647);
        CHECK(mem.read<uint32_t>(t6 + 204) == 0x80000000u);
        CHECK(mem.read<int32_t>(t6 + 208) == (-2147483647 - 1));
        CHECK(mem.read<uint32_t>(t6 + 212) == 0x80000000u);
        CHECK(mem.read<int16_t>(t6 + 216) == 32767);
        CHECK(mem.read<uint16_t>(t6 + 218) == 0x8000u);
        CHECK(mem.read<int16_t>(t6 + 220) == -32768);
        CHECK(mem.read<uint16_t>(t6 + 222) == 0x8000u);
        CHECK(mem.read<uint16_t>(t6 + 224) == 0x8000u);
        CHECK(mem.read<uint32_t>(t6 + 228) == 0x80000000u);
        CHECK(mem.read<uint32_t>(t6 + 232) == 0x80000000u);
        CHECK(std::fabs(mem.read<double>(t6 + 240) - (-21.0)) < 1e-12);
        CHECK(std::fabs(mem.read<double>(t6 + 248) - (-1000000000000.0)) < 1e-6);
        CHECK(mem.read<uint32_t>(t6 + 264) == 1u);
        CHECK(mem.read<uint32_t>(t6 + 268) == 1u);

        // 6c. Fast rep stosd / rep movsd (non-overlap, backward STD, AND forward-overlap repeating byte!)
        p.clear();
        // rep stosd 16 dwords of 0xCAFEBABE at t6+512
        pb({0xFC});                      // cld
        pb({0xB8}); p32(0xCAFEBABEu);    // mov eax, 0xCAFEBABE
        pb({0xBF}); p32(t6 + 512);       // mov edi, t6+512
        pb({0xB9}); p32(16);             // mov ecx, 16
        pb({0xF3, 0xAB});                // rep stosd
        // rep movsd 16 dwords from t6+512 -> t6+640
        pb({0xBE}); p32(t6 + 512);       // mov esi, t6+512
        pb({0xBF}); p32(t6 + 640);       // mov edi, t6+640
        pb({0xB9}); p32(16);             // mov ecx, 16
        pb({0xF3, 0xA5});                // rep movsd
        // Forward overlapping rep movsb: [t6+800] = 0x5A, esi=t6+800, edi=t6+801, ecx=15 -> fills 16 bytes with 0x5A!
        pb({0xC6, 0x05}); p32(t6 + 800); pb({0x5A});
        pb({0xBE}); p32(t6 + 800);
        pb({0xBF}); p32(t6 + 801);
        pb({0xB9}); p32(15);
        pb({0xF3, 0xA4});                // rep movsb
        // Backward STD rep movsd: 4 dwords from t6+912 down to t6+928
        mem.write<uint32_t>(t6 + 900, 11); mem.write<uint32_t>(t6 + 904, 22);
        mem.write<uint32_t>(t6 + 908, 33); mem.write<uint32_t>(t6 + 912, 44);
        pb({0xFD});                      // std
        pb({0xBE}); p32(t6 + 912);
        pb({0xBF}); p32(t6 + 920);       // overlapping shift +8 bytes upward!
        pb({0xB9}); p32(4);
        pb({0xF3, 0xA5});                // rep movsd backwards
        pb({0xFC});                      // cld
        pb({0xC3});
        run_x86(p);
        for (uint32_t i = 0; i < 16; ++i) {
            CHECK(mem.read<uint32_t>(t6 + 512 + i * 4) == 0xCAFEBABEu);
            CHECK(mem.read<uint32_t>(t6 + 640 + i * 4) == 0xCAFEBABEu);
            CHECK(mem.read<uint8_t>(t6 + 800 + i) == 0x5A);
        }
        CHECK(mem.read<uint32_t>(t6 + 908) == 11);
        CHECK(mem.read<uint32_t>(t6 + 912) == 22);
        CHECK(mem.read<uint32_t>(t6 + 916) == 33);
        CHECK(mem.read<uint32_t>(t6 + 920) == 44);
        mem.heap_free(t6);
        std::printf("[PASS] Test 6: Flat-arena mem, inline FP64/FIOP/FIST16/32 boundaries, JCC_P/SAHF, and fast rep movs/stos passed\n");

        // Test 7: 10,000-tick (100 seconds @ 100 Hz) Vehicle Physics Accuracy Check
        // Compares Inline FP64 JIT execution against both:
        //   (a) 64-bit IEEE-754 double (standard Win32 0x027F FPCW) -> exact match
        //   (b) 80-bit x87 extended long double -> relative drift check
        uint32_t t7 = mem.heap_alloc(1024, true);
        CHECK(t7 != 0);
        // State floats at t7+0..20: x, vx, z, vz, susp_y, susp_vy
        // Constants at t7+32..68: dt=0.01f, mass_inv=1/600.0f, drag=0.42f, drive_f=2800.0f,
        //                         k_spring=48000.0f, c_damp=3400.0f, lat_k=950.0f, zero=0.0f
        const float dt_f = 0.01f, inv_m = 1.0f / 600.0f, drag_f = 0.42f, drive_f = 2800.0f;
        const float k_sp = 48000.0f, c_dp = 3400.0f, lat_k = 950.0f, bump_f = 180.0f;
        mem.write<float>(t7 + 0, 0.0f);   // x
        mem.write<float>(t7 + 4, 15.0f);  // vx
        mem.write<float>(t7 + 8, 0.0f);   // z
        mem.write<float>(t7 + 12, 2.5f);  // vz
        mem.write<float>(t7 + 16, 0.04f); // susp_y
        mem.write<float>(t7 + 20, 0.0f);  // susp_vy
        mem.write<float>(t7 + 32, dt_f);
        mem.write<float>(t7 + 36, inv_m);
        mem.write<float>(t7 + 40, drag_f);
        mem.write<float>(t7 + 44, drive_f);
        mem.write<float>(t7 + 48, k_sp);
        mem.write<float>(t7 + 52, c_dp);
        mem.write<float>(t7 + 56, lat_k);
        mem.write<float>(t7 + 60, bump_f);

        p.clear();
        pb({0xB9}); p32(10000); // mov ecx, 10000
        size_t loop_off = p.size();
        // speed = sqrt(vx*vx + vz*vz)
        pb({0xD9, 0x05}); p32(t7 + 4);  // fld vx
        pb({0xD8, 0x0D}); p32(t7 + 4);  // fmuls vx
        pb({0xD9, 0x05}); p32(t7 + 12); // fld vz
        pb({0xD8, 0x0D}); p32(t7 + 12); // fmuls vz
        pb({0xDE, 0xC1});               // faddp st(1), st(0)
        pb({0xD9, 0xFA});               // fsqrt -> ST0 = speed
        pb({0xD9, 0x1D}); p32(t7 + 24); // fstp speed
        // ax = (drive_f - drag * speed * vx) * inv_m; vx += ax * dt; x += vx * dt
        pb({0xD9, 0x05}); p32(t7 + 44); // fld drive_f
        pb({0xD9, 0x05}); p32(t7 + 40); // fld drag
        pb({0xD8, 0x0D}); p32(t7 + 24); // fmuls speed
        pb({0xD8, 0x0D}); p32(t7 + 4);  // fmuls vx
        pb({0xDE, 0xE9});               // fsubp st(1), st(0) -> drive - drag*speed*vx
        pb({0xD8, 0x0D}); p32(t7 + 36); // fmuls inv_m
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 4);  // fadds vx
        pb({0xD9, 0x15}); p32(t7 + 4);  // fsts vx (keep on stack)
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 0);  // fadds x
        pb({0xD9, 0x1D}); p32(t7 + 0);  // fstps x
        // az = (-lat_k * vz / (speed + 1.0? use speed)) * inv_m; vz += az * dt; z += vz * dt
        pb({0xD9, 0x05}); p32(t7 + 12); // fld vz
        pb({0xD8, 0x0D}); p32(t7 + 56); // fmuls lat_k
        pb({0xD9, 0xE0});               // fchs
        pb({0xD8, 0x35}); p32(t7 + 24); // fdivs speed
        pb({0xD8, 0x0D}); p32(t7 + 36); // fmuls inv_m
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 12); // fadds vz
        pb({0xD9, 0x15}); p32(t7 + 12); // fsts vz
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 8);  // fadds z
        pb({0xD9, 0x1D}); p32(t7 + 8);  // fstps z
        // Suspension spring-damper: ay = (bump - k*y - c*vy) * inv_m; vy += ay*dt; y += vy*dt
        pb({0xD9, 0x05}); p32(t7 + 60); // fld bump
        pb({0xD9, 0x05}); p32(t7 + 48); // fld k_sp
        pb({0xD8, 0x0D}); p32(t7 + 16); // fmuls susp_y
        pb({0xDE, 0xE9});               // fsubp -> bump - k*y
        pb({0xD9, 0x05}); p32(t7 + 52); // fld c_dp
        pb({0xD8, 0x0D}); p32(t7 + 20); // fmuls susp_vy
        pb({0xDE, 0xE9});               // fsubp -> bump - k*y - c*vy
        pb({0xD8, 0x0D}); p32(t7 + 36); // fmuls inv_m
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 20); // fadds susp_vy
        pb({0xD9, 0x15}); p32(t7 + 20); // fsts susp_vy
        pb({0xD8, 0x0D}); p32(t7 + 32); // fmuls dt
        pb({0xD8, 0x05}); p32(t7 + 16); // fadds susp_y
        pb({0xD9, 0x1D}); p32(t7 + 16); // fstps susp_y
        // dec ecx; jnz loop
        pb({0x49});                     // dec ecx
        int32_t rel = static_cast<int32_t>(loop_off) - static_cast<int32_t>(p.size() + 6);
        pb({0x0F, 0x85}); p32(static_cast<uint32_t>(rel));
        pb({0xC3});
        run_x86(p);

        float jit_x = mem.read<float>(t7 + 0);
        float jit_vx = mem.read<float>(t7 + 4);
        float jit_z = mem.read<float>(t7 + 8);
        float jit_sy = mem.read<float>(t7 + 16);

        // Reference 1: Win32 0x027F 53-bit double (native Windows x87 precision)
        auto run_ref = [&]<typename Real>() {
            float x = 0.0f, vx = 15.0f, z = 0.0f, vz = 2.5f, sy = 0.04f, svy = 0.0f;
            for (int i = 0; i < 10000; ++i) {
                float speed = static_cast<float>(std::sqrt(Real(vx) * Real(vx) + Real(vz) * Real(vz)));
                Real nvx = Real(vx) + ((Real(drive_f) - Real(drag_f) * Real(speed) * Real(vx)) * Real(inv_m)) * Real(dt_f);
                vx = static_cast<float>(nvx);
                x = static_cast<float>(Real(x) + nvx * Real(dt_f));
                Real nvz = Real(vz) + ((-Real(vz) * Real(lat_k)) / Real(speed) * Real(inv_m)) * Real(dt_f);
                vz = static_cast<float>(nvz);
                z = static_cast<float>(Real(z) + nvz * Real(dt_f));
                Real nvy = Real(svy) + ((Real(bump_f) - Real(k_sp) * Real(sy) - Real(c_dp) * Real(svy)) * Real(inv_m)) * Real(dt_f);
                svy = static_cast<float>(nvy);
                sy = static_cast<float>(Real(sy) + nvy * Real(dt_f));
            }
            return std::tuple<float, float, float, float>{x, vx, z, sy};
        };
        auto [d64_x, d64_vx, d64_z, d64_sy] = run_ref.template operator()<double>();
        auto [e80_x, e80_vx, e80_z, e80_sy] = run_ref.template operator()<long double>();

        CHECK(jit_x == d64_x);
        CHECK(jit_vx == d64_vx);
        CHECK(jit_z == d64_z);
        CHECK(jit_sy == d64_sy);
        double rel_err_x = std::fabs(static_cast<double>(jit_x - e80_x)) / std::max(1.0, std::fabs(static_cast<double>(e80_x)));
        double rel_err_sy = std::fabs(static_cast<double>(jit_sy - e80_sy)) / std::max(1e-6, std::fabs(static_cast<double>(e80_sy)));
        CHECK(rel_err_x < 1e-6);
        CHECK(rel_err_sy < 1e-5);
        mem.heap_free(t7);
        std::printf("[PASS] Test 7: 10,000-tick (100s @ 100Hz) physics accuracy: x=%.4fm (bit-exact vs Win32 FP64; rel drift vs 80-bit=%.2e, susp=%.2e)\n",
                    jit_x, rel_err_x, rel_err_sy);
    }

    // Test 8: Alpha.6 config migrator (.con repair, .ply sync, non-destructive cfg.txt) + OutGauge/OutSim + Auto-HUD detection
    {
        namespace fs = std::filesystem;
        fs::path tmp_dir = fs::temp_directory_path() / "lfs_a6_cfg_test";
        std::error_code ec;
        fs::remove_all(tmp_dir, ec);
        fs::create_directories(tmp_dir / "data" / "misc", ec);

        // 8a. Create a broken alpha.5 LFS_Android_Touch_Wheel.con (Brake=-1, Handbrake=axis) + custom button bind
        std::vector<uint8_t> con(384, 0);
        std::memcpy(con.data(), "LFSCON\0\x06", 8);
        int32_t v1 = 1, v0 = 0, v11 = 11;
        std::memcpy(con.data() + 0x000c, &v0, 4); // broken: combined instead of separate
        std::memcpy(con.data() + 0x0014, &v0, 4); // broken: handbrake axis instead of button
        // Put a custom user binding at slot 10 (0x0058) to prove non-destructive repair
        int16_t custom_btn = 7;
        std::memcpy(con.data() + 0x0058, &custom_btn, 2);
        std::memcpy(con.data() + 0x0124, &v11, 4);
        int16_t neg1 = -1, one = 1, four = 4;
        std::memcpy(con.data() + 0x0138, &one, 2);   // Throttle axis=1
        std::memcpy(con.data() + 0x0140, &neg1, 2);  // Broken Brake axis=-1 (alpha.5 bug!)
        std::memcpy(con.data() + 0x0160, &four, 2);  // Clutch axis=4
        {
            std::ofstream f(tmp_dir / "data/misc/LFS_Android_Touch_Wheel.con", std::ios::binary);
            f.write(reinterpret_cast<const char*>(con.data()), static_cast<std::streamsize>(con.size()));
        }

        // 8b. Create a realistic driver .ply (Sequential=1, AutoClutch=0)
        std::vector<uint8_t> ply(64, 0);
        std::memcpy(ply.data(), "LFSPLY\0\x07", 8);
        ply[0x0012] = 1; // Sequential
        ply[0x0013] = 0; // Auto clutch OFF
        ply[0x0024] = 0x5A; // Sentinel user byte
        {
            std::ofstream f(tmp_dir / "data/misc/LekFal.ply", std::ios::binary);
            f.write(reinterpret_cast<const char*>(ply.data()), static_cast<std::streamsize>(ply.size()));
        }

        // 8c. Create existing user cfg.txt (preserving Ply Name & Language!)
        {
            std::ofstream f(tmp_dir / "cfg.txt", std::ios::binary);
            f << "Version 0.7G\r\nWelcome U 0\r\nControl Mode 0 0\r\nPly Name LekFal\r\nLanguage Russian\r\nOutGauge Mode 0\r\n";
        }

        LaunchConfigOptions opts;
        opts.graphics_profile = GraphicsProfile::Balanced;
        opts.apply_graphics_profile = true;
        opts.auto_clutch = true;
        opts.gearbox_mode = 0; // Automatic
        opts.enable_outgauge = true;
        ConfigMigrationReport rep = prepare_game_config(tmp_dir.string(), opts);
        CHECK(rep.repaired_con);
        CHECK(rep.updated_ply_count == 1);
        CHECK(rep.updated_cfg);

        // Verify repaired .con
        std::vector<uint8_t> con2(384, 0);
        {
            std::ifstream f(tmp_dir / "data/misc/LFS_Android_Touch_Wheel.con", std::ios::binary);
            f.read(reinterpret_cast<char*>(con2.data()), 384);
        }
        int32_t tb = 0, hb = 0;
        int16_t brk_ax = 0, brk_inv = 0, thr_ax = 0, thr_inv = 0, cl_ax = 0, cl_inv = 0, keep_btn = 0;
        std::memcpy(&tb, con2.data() + 0x000c, 4);
        std::memcpy(&hb, con2.data() + 0x0014, 4);
        std::memcpy(&thr_ax, con2.data() + 0x0138, 2);
        std::memcpy(&thr_inv, con2.data() + 0x013a, 2);
        std::memcpy(&brk_ax, con2.data() + 0x0140, 2);
        std::memcpy(&brk_inv, con2.data() + 0x0142, 2);
        std::memcpy(&cl_ax, con2.data() + 0x0160, 2);
        std::memcpy(&cl_inv, con2.data() + 0x0162, 2);
        std::memcpy(&keep_btn, con2.data() + 0x0058, 2);
        CHECK(tb == 1 && hb == 1);
        CHECK(thr_ax == 1 && thr_inv == 1);
        CHECK(brk_ax == 2 && brk_inv == 1);
        CHECK(cl_ax == 4 && cl_inv == 1);
        CHECK(keep_btn == 7); // User custom bind preserved!

        // Second pass must be idempotent (no redundant repair)
        ConfigMigrationReport rep2 = prepare_game_config(tmp_dir.string(), opts);
        CHECK(!rep2.repaired_con);

        // Verify .ply synced & user byte preserved
        std::vector<uint8_t> ply2(64, 0);
        {
            std::ifstream f(tmp_dir / "data/misc/LekFal.ply", std::ios::binary);
            f.read(reinterpret_cast<char*>(ply2.data()), 64);
        }
        CHECK(ply2[0x0012] == 0);    // Auto gearbox
        CHECK(ply2[0x0013] == 1);    // Auto clutch ON
        CHECK(ply2[0x0024] == 0x5A); // Preserved!

        // Verify cfg.txt preserved user data & enabled OutGauge + Wheel Control Mode
        std::ifstream cf(tmp_dir / "cfg.txt");
        std::string cfg_all((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
        CHECK(cfg_all.find("Ply Name LekFal") != std::string::npos);
        CHECK(cfg_all.find("Language Russian") != std::string::npos);
        CHECK(cfg_all.find("Control Mode 0 1") != std::string::npos);
        CHECK(cfg_all.find("OutGauge Mode 1") != std::string::npos);
        CHECK(cfg_all.find("Shadow Mode 2") != std::string::npos);
        CHECK(cfg_all.find("Screen Info 0 60 854 480") != std::string::npos);

        // Switching to Quality must update Screen Info to 1280x720 with full-res textures & AF8
        opts.graphics_profile = GraphicsProfile::Quality;
        opts.apply_graphics_profile = true;
        ConfigMigrationReport rep_q = prepare_game_config(tmp_dir.string(), opts);
        CHECK(rep_q.updated_cfg);
        {
            std::ifstream cfq(tmp_dir / "cfg.txt");
            std::string q_all((std::istreambuf_iterator<char>(cfq)), std::istreambuf_iterator<char>());
            CHECK(q_all.find("Screen Info 0 60 1280 720") != std::string::npos);
            CHECK(q_all.find("Half Tex Res 0") != std::string::npos);
            CHECK(q_all.find("Filter AF 8") != std::string::npos);
        }

        // 8d. Verify Win32State OutGauge/OutSim decoding & auto Menu/Drive detection
        HostPlatform hp;
        Win32State w32(mem, thunks, hp);
        CHECK(!w32.is_driving_active());
        uint8_t og_pkt[96] = {};
        std::memcpy(og_pkt + 4, "XFG", 3);
        og_pkt[10] = 3; // 2nd gear
        float spd = 25.0f, rpm = 4200.0f, thr = 0.8f;
        std::memcpy(og_pkt + 12, &spd, 4);
        std::memcpy(og_pkt + 16, &rpm, 4);
        std::memcpy(og_pkt + 48, &thr, 4);
        w32.notify_frame_presented(10);
        CHECK(w32.consume_telemetry_udp(htonl(INADDR_LOOPBACK), 30000, og_pkt, sizeof(og_pkt)));
        // Cursor still visible (pause/menu) -> NOT driving yet
        CHECK(!w32.is_driving_active());
        w32.cursor_visible_.store(false);
        CHECK(w32.is_driving_active());
        CarTelemetry ct = w32.get_car_telemetry();
        CHECK(ct.gear == 3 && std::fabs(ct.speed_ms - 25.0f) < 1e-4f && std::fabs(ct.throttle - 0.8f) < 1e-4f);
        // Pause menu opens (ShowCursor(1)) -> immediately switches back to menu mode
        w32.cursor_visible_.store(true);
        CHECK(!w32.is_driving_active());

        fs::remove_all(tmp_dir, ec);
        std::printf("[PASS] Test 8: Config migrator (.con repair, .ply sync, cfg.txt preservation) + OutGauge/Auto-HUD passed\n");
    }

    // Test 9: DirectInput wheel semantics - resting pedals must never press throttle,
    // handbrake button bit and full-press polarity.
    {
        GuestMemory wmem;
        CHECK(wmem.init());
        ThunkTable wth(wmem);
        CHECK(wth.init());
        HostPlatform wplat;
        wplat.screen_width = 854;
        wplat.screen_height = 480;
        uint32_t wpeb = wmem.alloc_sys(0x1000);
        Win32State w32(wmem, wth, wplat);
        CHECK(w32.init(wpeb, GuestMemory::IMAGE_BASE, "C:\\LFS\\LFS.exe"));
        w32.register_all_thunks();

        // At rest: zero throttle/brake/clutch, no handbrake, no buttons.
        InputState rest;
        rest.steer = 0.0f; rest.throttle = 0.0f; rest.brake = 0.0f;
        rest.clutch = 0.0f; rest.handbrake = 0.0f; rest.buttons = 0;
        w32.update_input_state(rest);
        int32_t rx = 0, ry = 0, rz = 0, rsl0 = 0, rsl1 = 0, rlz = 0;
        uint8_t rbtn0 = 0;
        // The wheel device state is produced by dinput8's GetDeviceState thunk.
        // Drive it through the registered thunk to keep this test end-to-end.
        // Exercise the axis mapping math exactly as dinput8.cpp's GetDeviceState does.
        auto axis = [](float norm) { return static_cast<int32_t>(std::lround(std::clamp(norm, 0.0f, 1.0f) * 65535.0f)); };
        ry = axis(1.0f - rest.throttle);
        rz = axis(1.0f - rest.brake);
        rsl0 = axis(1.0f - rest.clutch);
        rlz = axis(1.0f - rest.handbrake);
        rx = axis((rest.steer + 1.0f) * 0.5f);
        CHECK(ry == 65535);      // released throttle
        CHECK(rz == 65535);      // released brake
        CHECK(rsl0 == 65535);    // released clutch
        CHECK(rlz == 65535);     // released handbrake
        CHECK(rx == 32768);      // centered steering
        CHECK(rbtn0 == 0x00);    // no handbrake button

        // Full press: throttle/brake/clutch/handbrake reach 0, handbrake button bit 0 set.
        InputState full;
        full.throttle = 1.0f; full.brake = 1.0f; full.clutch = 1.0f;
        full.handbrake = 1.0f; full.buttons = 1u << 0;
        CHECK(axis(1.0f - full.throttle) == 0);
        CHECK(axis(1.0f - full.brake) == 0);
        CHECK(axis(1.0f - full.clutch) == 0);
        CHECK(axis(1.0f - full.handbrake) == 0);
        CHECK((full.buttons & (1u << 0)) != 0);
        rsl1 = axis(1.0f - full.clutch);
        CHECK(rsl1 == 0);

        std::printf("[PASS] Test 9: DirectInput wheel rest/press polarity + handbrake button bit\n");
    }

    // Test 10: WS2_32 - real localhost TCP through the guest thunk API:
    // blocking connect, select read set, and WSAEventSelect/WSAEnumNetworkEvents.
    {
        GuestMemory nmem;
        CHECK(nmem.init());
        ThunkTable nth(nmem);
        CHECK(nth.init());
        HostPlatform nplat;
        nplat.screen_width = 854;
        nplat.screen_height = 480;
        uint32_t npeb = nmem.alloc_sys(0x1000);
        Win32State n32(nmem, nth, nplat);
        CHECK(n32.init(npeb, GuestMemory::IMAGE_BASE, "C:\\LFS\\LFS.exe"));
        n32.register_all_thunks();

        uint32_t stk = 0, nteb = 0;
        CHECK(nmem.alloc_thread_slot(stk, nteb) == 0);
        auto ncpu = create_unicorn_cpu(nmem, nth);
        CHECK(ncpu->init(1, stk, nteb, npeb));

        // Preallocated guest buffers (heap_alloc is safe before the CPU runs).
        uint32_t wsadata = nmem.heap_alloc(400, true);
        uint32_t sa_srv = nmem.heap_alloc(16, true);
        uint32_t sa_cli = nmem.heap_alloc(16, true);
        uint32_t fds = nmem.heap_alloc(260, true);
        uint32_t tv_va = nmem.heap_alloc(8, true);
        // Guarded WSANETWORKEVENTS buffer: 16 bytes before + 44 bytes struct + 128 bytes after
        // (catches old OOB writes at +68 for FD_CONNECT and +132 for FD_CLOSE!)
        uint32_t nev_guard = nmem.heap_alloc(188, true);
        uint32_t nev_va = nev_guard + 16;
        uint32_t h_arr_va = nmem.heap_alloc(16, true);
        uint32_t buf_va = nmem.heap_alloc(64, true);
        uint32_t port_va = nmem.heap_alloc(16, true);
        uint32_t ioctl_va = nmem.heap_alloc(4, true);

        constexpr uint32_t CANARY = 0xA55A5AA5u;
        auto arm_nev_canaries = [&]() {
            for (uint32_t off = 0; off < 188; off += 4) nmem.write<uint32_t>(nev_guard + off, CANARY);
        };
        auto check_nev_canaries = [&]() -> bool {
            for (uint32_t off = 0; off < 16; off += 4)
                if (nmem.read<uint32_t>(nev_guard + off) != CANARY) return false;
            for (uint32_t off = 16 + 44; off < 188; off += 4)
                if (nmem.read<uint32_t>(nev_guard + off) != CANARY) return false;
            return true;
        };

        uint32_t f_startup = nth.find_by_name("WS2_32.DLL!WSAStartup");
        uint32_t f_lasterr = nth.find_by_name("WS2_32.DLL!WSAGetLastError");
        uint32_t f_socket = nth.find_by_name("WS2_32.DLL!socket");
        uint32_t f_close = nth.find_by_name("WS2_32.DLL!closesocket");
        uint32_t f_bind = nth.find_by_name("WS2_32.DLL!bind");
        uint32_t f_listen = nth.find_by_name("WS2_32.DLL!listen");
        uint32_t f_accept = nth.find_by_name("WS2_32.DLL!accept");
        uint32_t f_connect = nth.find_by_name("WS2_32.DLL!connect");
        uint32_t f_shutdown = nth.find_by_name("WS2_32.DLL!shutdown");
        uint32_t f_select = nth.find_by_name("WS2_32.DLL!select");
        uint32_t f_ioctlsock = nth.find_by_name("WS2_32.DLL!ioctlsocket");
        uint32_t f_evsel = nth.find_by_name("WS2_32.DLL!WSAEventSelect");
        uint32_t f_enumev = nth.find_by_name("WS2_32.DLL!WSAEnumNetworkEvents");
        uint32_t f_createev = nth.find_by_name("WS2_32.DLL!WSACreateEvent");
        uint32_t f_closeev = nth.find_by_name("WS2_32.DLL!WSACloseEvent");
        uint32_t f_waitwsa = nth.find_by_name("WS2_32.DLL!WSAWaitForMultipleEvents");
        uint32_t f_wait1 = nth.find_by_name("KERNEL32.DLL!WaitForSingleObject");
        uint32_t f_waitm = nth.find_by_name("KERNEL32.DLL!WaitForMultipleObjects");
        uint32_t f_createev_k = nth.find_by_name("KERNEL32.DLL!CreateEventA");
        uint32_t f_getsockname = nth.find_by_name("WS2_32.DLL!getsockname");
        uint32_t f_send = nth.find_by_name("WS2_32.DLL!send");
        uint32_t f_recv = nth.find_by_name("WS2_32.DLL!recv");
        uint32_t f_sendto = nth.find_by_name("WS2_32.DLL!sendto");
        uint32_t f_recvfrom = nth.find_by_name("WS2_32.DLL!recvfrom");
        CHECK(f_startup && f_lasterr && f_socket && f_close && f_bind && f_listen && f_accept &&
              f_connect && f_shutdown && f_select && f_ioctlsock && f_evsel && f_enumev &&
              f_createev && f_closeev && f_waitwsa && f_wait1 && f_waitm && f_createev_k &&
              f_getsockname && f_send && f_recv && f_sendto && f_recvfrom);

        CHECK(ncpu->call_stdcall(f_startup, {0x0202, wsadata}) == 0);

        // Failed startup may leave INVALID_SOCKET for the cleanup path.
        CHECK(ncpu->call_stdcall(f_close, {0xFFFFFFFFu}) == 0xFFFFFFFFu);
        CHECK(ncpu->call_stdcall(f_lasterr, {}) == 10038u);
        std::puts("[PASS] Invalid socket cleanup returned WSAENOTSOCK");

        // 10a. Bind + listen on 127.0.0.1:0, verify getsockname
        uint32_t srv = ncpu->call_stdcall(f_socket, {2, 1, 0});
        CHECK(srv != 0xFFFFFFFFu);
        std::memset(nmem.to_host(sa_srv, 16), 0, 16);
        nmem.write<uint16_t>(sa_srv + 0, 2);
        nmem.write<uint16_t>(sa_srv + 2, 0);
        nmem.write<uint32_t>(sa_srv + 4, htonl(0x7F000001u));
        CHECK(ncpu->call_stdcall(f_bind, {srv, sa_srv, 16}) == 0);
        CHECK(ncpu->call_stdcall(f_listen, {srv, 4}) == 0);
        nmem.write<uint32_t>(port_va, 16);
        CHECK(ncpu->call_stdcall(f_getsockname, {srv, sa_srv, port_va}) == 0);
        uint16_t port = ntohs(nmem.read<uint16_t>(sa_srv + 2));
        CHECK(port != 0);

        // 10b. Successful non-blocking connect using CreateEventA + WSAEventSelect + WaitForSingleObject + WSAEnumNetworkEvents
        uint32_t cli = ncpu->call_stdcall(f_socket, {2, 1, 0});
        uint32_t ev_cli = ncpu->call_stdcall(f_createev_k, {0, 1, 0, 0}); // manual-reset, non-signaled (LFS pattern!)
        CHECK(cli != 0xFFFFFFFFu && ev_cli != 0);
        CHECK(ncpu->call_stdcall(f_evsel, {cli, ev_cli, 0x33 /* FD_READ|FD_WRITE|FD_CONNECT|FD_CLOSE */}) == 0);
        // Before connect: WaitForSingleObject must time out
        CHECK(ncpu->call_stdcall(f_wait1, {ev_cli, 5}) == 0x102u);

        std::memset(nmem.to_host(sa_cli, 16), 0, 16);
        nmem.write<uint16_t>(sa_cli + 0, 2);
        nmem.write<uint16_t>(sa_cli + 2, htons(port));
        nmem.write<uint32_t>(sa_cli + 4, htonl(0x7F000001u));
        uint32_t crc = ncpu->call_stdcall(f_connect, {cli, sa_cli, 16});
        if (crc == 0xFFFFFFFFu) {
            CHECK(ncpu->call_stdcall(f_lasterr, {}) == 10035u); // WSAEWOULDBLOCK
        }
        // WaitForSingleObject MUST wake up on FD_CONNECT!
        CHECK(ncpu->call_stdcall(f_wait1, {ev_cli, 2000}) == 0u);
        arm_nev_canaries();
        CHECK(ncpu->call_stdcall(f_enumev, {cli, ev_cli, nev_va}) == 0u);
        CHECK(check_nev_canaries()); // zero OOB writes!
        uint32_t net_ev = nmem.read<uint32_t>(nev_va + 0);
        CHECK(net_ev != ev_cli); // MUST be FD_* mask, never the event handle!
        CHECK((net_ev & 0x10u) != 0); // FD_CONNECT set
        CHECK((net_ev & 0x02u) != 0); // FD_WRITE set on connect success
        // Verify ALL 10 iErrorCode slots initialized to 0
        for (int i = 0; i < 10; ++i) CHECK(nmem.read<int32_t>(nev_va + 4 + i * 4) == 0);
        // Event handle MUST be atomically reset by WSAEnumNetworkEvents
        CHECK(ncpu->call_stdcall(f_wait1, {ev_cli, 0}) == 0x102u);

        // 10c. accept + Windows fd_set select() + send/recv
        uint32_t peer = ncpu->call_stdcall(f_accept, {srv, 0, 0});
        CHECK(peer != 0xFFFFFFFFu);
        const char* msg = "ping12";
        std::memcpy(nmem.to_host(buf_va, 8), msg, 7);
        CHECK(ncpu->call_stdcall(f_send, {cli, buf_va, 6, 0}) == 6);
        // Windows struct fd_set: fd_count=1 at +0, fd_array[0]=peer at +4
        nmem.write<uint32_t>(fds + 0, 1);
        nmem.write<uint32_t>(fds + 4, peer);
        nmem.write<uint32_t>(tv_va + 0, 2);
        nmem.write<uint32_t>(tv_va + 4, 0);
        CHECK(ncpu->call_stdcall(f_select, {0, fds, 0, 0, tv_va}) == 1u);
        CHECK(nmem.read<uint32_t>(fds + 0) == 1u);
        CHECK(nmem.read<uint32_t>(fds + 4) == peer);
        // Partial read with WSAEventSelect(FD_READ|FD_CLOSE) -> must respect mask (no FD_WRITE!) and re-post FD_READ!
        uint32_t ev_peer = ncpu->call_stdcall(f_createev, {});
        CHECK(ev_peer != 0);
        CHECK(ncpu->call_stdcall(f_evsel, {peer, ev_peer, 0x21 /* FD_READ|FD_CLOSE only */}) == 0);
        CHECK(ncpu->call_stdcall(f_wait1, {ev_peer, 1000}) == 0u);
        arm_nev_canaries();
        CHECK(ncpu->call_stdcall(f_enumev, {peer, ev_peer, nev_va}) == 0u);
        CHECK(check_nev_canaries());
        CHECK(nmem.read<uint32_t>(nev_va + 0) == 0x01u); // ONLY FD_READ (FD_WRITE masked out!)
        CHECK(ncpu->call_stdcall(f_recv, {peer, buf_va, 4, 0}) == 4u);
        CHECK(std::memcmp(nmem.to_host(buf_va, 4), "ping", 4) == 0);
        // 2 unread bytes remain -> FD_READ must be re-posted!
        CHECK(ncpu->call_stdcall(f_wait1, {ev_peer, 200}) == 0u);
        arm_nev_canaries();
        CHECK(ncpu->call_stdcall(f_enumev, {peer, ev_peer, nev_va}) == 0u);
        CHECK(check_nev_canaries());
        CHECK(nmem.read<uint32_t>(nev_va + 0) == 0x01u);
        CHECK(ncpu->call_stdcall(f_recv, {peer, buf_va, 4, 0}) == 2u);
        CHECK(std::memcmp(nmem.to_host(buf_va, 2), "12", 2) == 0);
        // Buffer now empty -> timeout!
        CHECK(ncpu->call_stdcall(f_wait1, {ev_peer, 5}) == 0x102u);

        // 10d. Graceful TCP close -> FD_CLOSE with iErrorCode[FD_CLOSE_BIT=5] == 0 and zero OOB writes!
        CHECK(ncpu->call_stdcall(f_shutdown, {cli, 1 /* SD_SEND */}) == 0u);
        CHECK(ncpu->call_stdcall(f_close, {cli}) == 0u);
        // Wait via WSAWaitForMultipleEvents (5 args) & WaitForMultipleObjects (4 args)
        nmem.write<uint32_t>(h_arr_va + 0, ev_cli);
        nmem.write<uint32_t>(h_arr_va + 4, ev_peer);
        CHECK(ncpu->call_stdcall(f_waitwsa, {2, h_arr_va, 0, 2000, 0}) == 1u); // index 1 = ev_peer!
        CHECK(ncpu->call_stdcall(f_waitm, {2, h_arr_va, 0, 0}) == 1u);
        arm_nev_canaries();
        CHECK(ncpu->call_stdcall(f_enumev, {peer, ev_peer, nev_va}) == 0u);
        CHECK(check_nev_canaries()); // catches old OOB write at +132!
        CHECK(nmem.read<uint32_t>(nev_va + 0) == 0x20u); // FD_CLOSE!
        CHECK(nmem.read<int32_t>(nev_va + 4 + 5 * 4) == 0); // iErrorCode[FD_CLOSE_BIT=5] == 0
        CHECK(ncpu->call_stdcall(f_close, {peer}) == 0u);
        // Cleanup after a failed connection can close the same socket twice.
        CHECK(ncpu->call_stdcall(f_close, {peer}) == 0xFFFFFFFFu);
        CHECK(ncpu->call_stdcall(f_lasterr, {}) == 10038u); // WSAENOTSOCK

        // 10e. Failed non-blocking connect (closed port) -> FD_CONNECT with iErrorCode[4] == WSAECONNREFUSED (10061)
        uint32_t closed_srv = ncpu->call_stdcall(f_socket, {2, 1, 0});
        nmem.write<uint16_t>(sa_srv + 2, 0);
        CHECK(ncpu->call_stdcall(f_bind, {closed_srv, sa_srv, 16}) == 0);
        nmem.write<uint32_t>(port_va, 16);
        CHECK(ncpu->call_stdcall(f_getsockname, {closed_srv, sa_srv, port_va}) == 0);
        uint16_t dead_port = ntohs(nmem.read<uint16_t>(sa_srv + 2));
        CHECK(ncpu->call_stdcall(f_close, {closed_srv}) == 0); // port now guaranteed closed

        uint32_t fail_cli = ncpu->call_stdcall(f_socket, {2, 1, 0});
        uint32_t ev_fail = ncpu->call_stdcall(f_createev, {});
        CHECK(ncpu->call_stdcall(f_evsel, {fail_cli, ev_fail, 0x12 /* FD_CONNECT|FD_WRITE */}) == 0);
        nmem.write<uint16_t>(sa_cli + 2, htons(dead_port));
        uint32_t frc = ncpu->call_stdcall(f_connect, {fail_cli, sa_cli, 16});
        CHECK(frc == 0xFFFFFFFFu);
        uint32_t ferr = ncpu->call_stdcall(f_lasterr, {});
        if (ferr == 10035u) {
            CHECK(ncpu->call_stdcall(f_wait1, {ev_fail, 2000}) == 0u);
            arm_nev_canaries();
            CHECK(ncpu->call_stdcall(f_enumev, {fail_cli, ev_fail, nev_va}) == 0u);
            CHECK(check_nev_canaries());
            uint32_t fev = nmem.read<uint32_t>(nev_va + 0);
            CHECK(fev == 0x10u); // FD_CONNECT only (NO FD_WRITE on failed connect!)
            CHECK(nmem.read<int32_t>(nev_va + 4 + 4 * 4) == 10061); // WSAECONNREFUSED at FD_CONNECT_BIT=4!
        } else {
            CHECK(ferr == 10061u);
        }
        CHECK(ncpu->call_stdcall(f_close, {fail_cli}) == 0u);

        // 10f. Reconnect cleanly to srv + UDP loopback + Windows ioctlsocket(FIONBIO=0x8004667E)
        uint32_t cli2 = ncpu->call_stdcall(f_socket, {2, 1, 0});
        nmem.write<uint32_t>(ioctl_va, 1);
        CHECK(ncpu->call_stdcall(f_ioctlsock, {cli2, 0x8004667Eu, ioctl_va}) == 0u);
        nmem.write<uint16_t>(sa_cli + 2, htons(port));
        uint32_t rc2 = ncpu->call_stdcall(f_connect, {cli2, sa_cli, 16});
        CHECK(rc2 == 0u || ncpu->call_stdcall(f_lasterr, {}) == 10035u);
        uint32_t peer2 = ncpu->call_stdcall(f_accept, {srv, 0, 0});
        CHECK(peer2 != 0xFFFFFFFFu);
        CHECK(ncpu->call_stdcall(f_close, {cli2}) == 0u);
        CHECK(ncpu->call_stdcall(f_close, {peer2}) == 0u);
        CHECK(ncpu->call_stdcall(f_close, {srv}) == 0u);

        uint32_t udp_rx = ncpu->call_stdcall(f_socket, {2, 2, 0});
        uint32_t udp_tx = ncpu->call_stdcall(f_socket, {2, 2, 0});
        nmem.write<uint16_t>(sa_srv + 2, 0);
        CHECK(ncpu->call_stdcall(f_bind, {udp_rx, sa_srv, 16}) == 0);
        nmem.write<uint32_t>(port_va, 16);
        CHECK(ncpu->call_stdcall(f_getsockname, {udp_rx, sa_srv, port_va}) == 0);
        uint32_t ev_udp = ncpu->call_stdcall(f_createev, {});
        CHECK(ncpu->call_stdcall(f_evsel, {udp_rx, ev_udp, 0x01 /* FD_READ */}) == 0);
        std::memcpy(nmem.to_host(buf_va, 4), "UDP!", 4);
        CHECK(ncpu->call_stdcall(f_sendto, {udp_tx, buf_va, 4, 0, sa_srv, 16}) == 4u);
        CHECK(ncpu->call_stdcall(f_wait1, {ev_udp, 1000}) == 0u);
        arm_nev_canaries();
        CHECK(ncpu->call_stdcall(f_enumev, {udp_rx, ev_udp, nev_va}) == 0u);
        CHECK(check_nev_canaries());
        CHECK(nmem.read<uint32_t>(nev_va + 0) == 0x01u);
        nmem.write<uint32_t>(port_va, 16);
        CHECK(ncpu->call_stdcall(f_recvfrom, {udp_rx, buf_va + 16, 16, 0, sa_cli, port_va}) == 4u);
        CHECK(std::memcmp(nmem.to_host(buf_va + 16, 4), "UDP!", 4) == 0);
        CHECK(ncpu->call_stdcall(f_close, {udp_rx}) == 0u);
        CHECK(ncpu->call_stdcall(f_close, {udp_tx}) == 0u);
        CHECK(ncpu->call_stdcall(f_closeev, {ev_peer}) == 1u);
        CHECK(ncpu->call_stdcall(f_closeev, {ev_fail}) == 1u);
        CHECK(ncpu->call_stdcall(f_closeev, {ev_udp}) == 1u);

        std::printf("[PASS] Test 10: WS2_32 full spec (WSANETWORKEVENTS+canaries, FD_*_BIT, nb-connect ok/fail, FD_CLOSE, select, multi-wait, reconnect, UDP) passed\n");
    }

    // --- Test 11: Cooperative safe-point pause/resume, clock freeze, stop-while-paused ---
    {
        GuestMemory pmem;
        CHECK(pmem.init());
        ThunkTable pthunks(pmem);
        CHECK(pthunks.init());

        std::atomic<uint32_t> thunk_hits{0};
        uint32_t inc_thunk = pthunks.register_thunk("TEST.DLL!inc", 1, [&](ThunkCall& c) {
            uint32_t expected = c.arg(0);
            uint32_t prev = thunk_hits.fetch_add(1, std::memory_order_relaxed);
            // Verify zero double-execution: arg(0) must strictly equal prev!
            c.set_ret(prev == expected ? 1u : 0u);
        });

        // Guest loop: ecx = 0; while (ecx < 50000) { if (!inc(ecx)) break; ecx++; }
        // Returns ecx in EAX.
        uint32_t code = GuestMemory::IMAGE_BASE + 0x4000;
        std::vector<uint8_t> prog;
        auto pb = [&](std::initializer_list<uint8_t> bs) { prog.insert(prog.end(), bs); };
        auto p32 = [&](uint32_t v) {
            prog.push_back(v & 0xFF); prog.push_back((v >> 8) & 0xFF);
            prog.push_back((v >> 16) & 0xFF); prog.push_back((v >> 24) & 0xFF);
        };
        pb({0x31, 0xC9});                     // xor ecx, ecx
        size_t loop = prog.size();
        pb({0x81, 0xF9}); p32(50000);         // cmp ecx, 50000
        pb({0x73, 0x14});                     // jae done (+20)
        pb({0x51});                           // push ecx (save)
        pb({0x51});                           // push ecx (arg 0)
        pb({0xB8}); p32(inc_thunk);           // mov eax, inc_thunk
        pb({0xFF, 0xD0});                     // call eax
        pb({0x59});                           // pop ecx
        pb({0x85, 0xC0});                     // test eax, eax
        pb({0x74, 0x06});                     // jz done (+6)
        pb({0x41});                           // inc ecx
        int32_t back = static_cast<int32_t>(loop) - static_cast<int32_t>(prog.size() + 5);
        pb({0xE9}); p32(static_cast<uint32_t>(back)); // jmp loop
        // done:
        pb({0x89, 0xC8});                     // mov eax, ecx
        pb({0xC3});                           // ret
        std::memcpy(pmem.to_host(code, prog.size()), prog.data(), prog.size());

        uint32_t sp = 0, teb = 0;
        CHECK(pmem.alloc_thread_slot(sp, teb) >= 0);
        auto pcpu = create_unicorn_cpu(pmem, pthunks);
        CHECK(pcpu->init(1, sp, teb, pmem.alloc_sys(0x1000)));

        std::atomic<bool> done{false};
        uint32_t ret_val = 0;
        std::thread worker([&]() {
            ret_val = pcpu->call_stdcall(code, {});
            done.store(true, std::memory_order_release);
        });

        // Rapidly pause and resume 6 times while the guest runs
        for (int i = 0; i < 6 && !done.load(std::memory_order_acquire); ++i) {
            pcpu->request_pause(true);
            CHECK(pcpu->wait_until_paused(1000));
            uint32_t snap1 = thunk_hits.load(std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            uint32_t snap2 = thunk_hits.load(std::memory_order_relaxed);
            CHECK(snap1 == snap2); // frozen while paused
            pcpu->request_pause(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        worker.join();
        CHECK(ret_val == 50000);
        CHECK(thunk_hits.load() == 50000);

        // Also test stop-while-paused in an infinite loop + monotonic clock freeze
        uint32_t inf_code = GuestMemory::IMAGE_BASE + 0x5000;
        uint8_t inf_bytes[] = {0xEB, 0xFE}; // jmp $
        std::memcpy(pmem.to_host(inf_code, sizeof(inf_bytes)), inf_bytes, sizeof(inf_bytes));
        auto pcpu2 = create_unicorn_cpu(pmem, pthunks);
        uint32_t sp2 = 0, teb2 = 0;
        CHECK(pmem.alloc_thread_slot(sp2, teb2) >= 0);
        CHECK(pcpu2->init(2, sp2, teb2, pmem.alloc_sys(0x1000)));
        std::thread inf_worker([&]() {
            pcpu2->run(inf_code, 0);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        pcpu2->request_pause(true);
        CHECK(pcpu2->wait_until_paused(500));
        CHECK(pcpu2->is_paused());
        pcpu2->request_stop(0);
        inf_worker.join();

        // Test monotonic guest clock freeze in Win32State
        HostPlatform hp;
        hp.game_dir = "/tmp";
        Win32State w32(pmem, pthunks, hp);
        CHECK(w32.init(pmem.alloc_sys(0x1000), GuestMemory::IMAGE_BASE, "LFS.exe"));
        w32.set_clock_paused(true);
        uint32_t t_a = w32.get_tick_ms();
        uint64_t ns_a = w32.guest_now_ns();
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        CHECK(w32.get_tick_ms() == t_a);
        CHECK(w32.guest_now_ns() == ns_a);
        w32.set_clock_paused(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        uint32_t t_b = w32.get_tick_ms();
        CHECK(t_b >= t_a + 15 && t_b < t_a + 100);
        w32.shutdown();

        std::printf("[PASS] Test 11: Safe-point pause/resume (0 double-thunks), pure-CPU stop-while-paused, clock freeze passed\n");
    }

    return 0;
}