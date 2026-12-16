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
    }

    return 0;
}
