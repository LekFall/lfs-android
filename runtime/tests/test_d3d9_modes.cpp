#include "lfs/cpu.h"
#include "lfs/d3d9.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/runtime.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace lfs;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] Line %d: %s\n", __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static bool test_d3d9_api_contracts(uint32_t req_w, uint32_t req_h, uint32_t exp_w, uint32_t exp_h) {
    GuestMemory mem;
    if (!mem.init()) return false;
    ThunkTable thunks(mem);
    if (!thunks.init()) return false;

    HostPlatform plat;
    plat.screen_width = req_w;
    plat.screen_height = req_h;
    plat.game_dir = "work/LFS_run";

    uint32_t peb = mem.alloc_sys(0x1000);
    Win32State win32(mem, thunks, plat);
    if (!win32.init(peb, GuestMemory::IMAGE_BASE, "C:\\LFS\\LFS.exe")) return false;
    win32.register_all_thunks();

    D3d9Backend d3d9(mem, thunks, win32);
    if (!d3d9.init()) return false;

    uint32_t stack_top = 0, teb = 0;
    if (mem.alloc_thread_slot(stack_top, teb) < 0) return false;
    auto cpu = create_unicorn_cpu(mem, thunks);
    if (!cpu->init(1, stack_top, teb, peb)) return false;

    // 1. Call Direct3DCreate9(32)
    uint32_t fn_create = d3d9.resolve_proc("D3D9.DLL", "Direct3DCreate9");
    if (!fn_create) return false;
    uint32_t p_d3d = cpu->call_stdcall(fn_create, {32});
    if (!p_d3d) return false;
    uint32_t vt = mem.read<uint32_t>(p_d3d);
    auto vcall = [&](uint32_t slot, std::initializer_list<uint32_t> args) {
        return cpu->call_stdcall(mem.read<uint32_t>(vt + slot * 4), args);
    };

    // 2. GetAdapterModeCount: X8R8G8B8(22) > 0, X1R5G5B5(24) == 0, invalid adapter 1 == 0
    uint32_t cnt_x8 = vcall(6, {p_d3d, 0, 22});
    uint32_t cnt_15 = vcall(6, {p_d3d, 0, 24});
    uint32_t cnt_bad = vcall(6, {p_d3d, 1, 22});
    if (cnt_x8 == 0 || cnt_15 != 0 || cnt_bad != 0) return false;

    // 3. GetAdapterDisplayMode must match expected >= 640x480 desktop mode
    uint32_t mode_va = mem.heap_alloc(16, true);
    if (vcall(8, {p_d3d, 0, mode_va}) != 0) return false;
    uint32_t dw = mem.read<uint32_t>(mode_va + 0);
    uint32_t dh = mem.read<uint32_t>(mode_va + 4);
    uint32_t dr = mem.read<uint32_t>(mode_va + 8);
    uint32_t df = mem.read<uint32_t>(mode_va + 12);
    if (dw != exp_w || dh != exp_h || dr != 60 || df != 22) {
        std::fprintf(stderr, "[FAIL] DisplayMode %ux%u@%u fmt=%u != expected %ux%u\n", dw, dh, dr, df, exp_w, exp_h);
        return false;
    }

    // 4. Every EnumAdapterModes entry must be >= 640x480, never exceed the
    //    requested/platform desktop size, and out-of-range must fail
    bool found_desktop = false;
    for (uint32_t i = 0; i < cnt_x8; ++i) {
        if (vcall(7, {p_d3d, 0, 22, i, mode_va}) != 0) return false;
        uint32_t mw = mem.read<uint32_t>(mode_va + 0);
        uint32_t mh = mem.read<uint32_t>(mode_va + 4);
        uint32_t mf = mem.read<uint32_t>(mode_va + 12);
        if (mw < 640 || mh < 480 || mf != 22) return false;
        if (mw > exp_w || mh > exp_h) {
            std::fprintf(stderr, "[FAIL] Enumerated mode %ux%u exceeds requested desktop %ux%u\n",
                         mw, mh, exp_w, exp_h);
            return false;
        }
        if (mw == exp_w && mh == exp_h) found_desktop = true;
    }
    if (!found_desktop) return false;
    if (vcall(7, {p_d3d, 0, 22, cnt_x8, mode_va}) == 0) return false; // out of range must fail
    if (vcall(7, {p_d3d, 0, 24, 0, mode_va}) == 0) return false;      // unsupported format must fail

    // 4b. CreateDevice must reject a backbuffer larger than the platform surface
    //     (regression: LFS's persisted cfg mode 854x480 overriding Performance 640x480)
    {
        uint32_t pp_va = mem.heap_alloc(64, true);
        memset(mem.to_host(pp_va, 64), 0, 64);
        mem.write<uint32_t>(pp_va + 0, exp_w + 200);
        mem.write<uint32_t>(pp_va + 4, exp_h + 200);
        uint32_t out_va = mem.heap_alloc(8, true);
        uint32_t hr = vcall(16, {p_d3d, 0, 1, 0x10010, 0, pp_va, out_va});
        if (hr == 0) {
            std::fprintf(stderr, "[FAIL] CreateDevice accepted oversized backbuffer %ux%u on %ux%u surface\n",
                         exp_w + 200, exp_h + 200, exp_w, exp_h);
            return false;
        }
    }

    // 5. CheckDeviceType: valid vs unsupported formats
    if (vcall(9, {p_d3d, 0, 1, 22, 22, 1}) != 0) return false; // X8R8G8B8 OK
    if (vcall(9, {p_d3d, 0, 1, 22, 21, 1}) != 0) return false; // A8R8G8B8 OK
    if (vcall(9, {p_d3d, 0, 1, 24, 24, 1}) == 0) return false; // X1R5G5B5 rejected
    if (vcall(9, {p_d3d, 1, 1, 22, 22, 1}) == 0) return false; // bad adapter rejected

    // 6. CheckDeviceFormat (slot 10): D3DFMT_G16R16(34) RT shadow format OK; CheckDepthStencilMatch: D24S8(75) OK
    if (vcall(10, {p_d3d, 0, 1, 22, 1, 1, 34}) != 0) return false; // G16R16 RENDERTARGET supported
    if (vcall(10, {p_d3d, 0, 1, 22, 1, 1, 999}) == 0) return false; // bogus format rejected
    if (vcall(12, {p_d3d, 0, 1, 22, 22, 75}) != 0) return false;
    if (vcall(12, {p_d3d, 0, 1, 22, 22, 999}) == 0) return false;

    // 6b. GetDeviceCaps (slot 14) must advertise MaxAnisotropy >= 8 even before CreateDevice
    {
        uint32_t caps_va = mem.heap_alloc(304, true);
        if (vcall(14, {p_d3d, 0, 1, caps_va}) != 0) return false;
        uint32_t max_aniso = mem.read<uint32_t>(caps_va + 108);
        if (max_aniso < 8) {
            std::fprintf(stderr, "[FAIL] GetDeviceCaps MaxAnisotropy=%u (< 8) before CreateDevice\n", max_aniso);
            return false;
        }
    }

    // 7. USER32 MonitorFromRect + GetMonitorInfoA consistency
    uint32_t fn_mfr = thunks.find_by_name("USER32.DLL!MonitorFromRect");
    uint32_t fn_gmi = thunks.find_by_name("USER32.DLL!GetMonitorInfoA");
    if (!fn_mfr || !fn_gmi) return false;
    uint32_t rect_va = mem.heap_alloc(16, true);
    uint32_t hmon = cpu->call_stdcall(fn_mfr, {rect_va, 2});
    if (!hmon) return false;
    uint32_t mi_va = mem.heap_alloc(72, true);
    mem.write<uint32_t>(mi_va, 72);
    if (cpu->call_stdcall(fn_gmi, {hmon, mi_va}) == 0) return false;
    if (mem.read<uint32_t>(mi_va + 12) != exp_w || mem.read<uint32_t>(mi_va + 16) != exp_h) return false;

    std::printf("[PASS] D3D9/Monitor API contracts for req=%ux%u -> desktop=%ux%u (%u modes)\n",
                req_w, req_h, exp_w, exp_h, cnt_x8);
    return true;
}

static bool test_real_lfs_boot_mode(uint32_t req_w, uint32_t req_h) {
    setenv("EGL_PLATFORM", "surfaceless", 0);
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);

    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    bool msgbox_triggered = false;
    std::string msgbox_text;
    bool presented = false;

    LfsRuntime rt;
    HostPlatform plat;
    plat.screen_width = req_w;
    plat.screen_height = req_h;
    plat.game_dir = "work/LFS_run";
    plat.init_gl = [&](uint32_t w, uint32_t h) {
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY) return false;
        EGLint maj = 0, min = 0;
        if (!eglInitialize(dpy, &maj, &min)) return false;
        eglBindAPI(EGL_OPENGL_ES_API);
        const EGLint cfg_attrs[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE
        };
        EGLConfig cfg; EGLint ncfg = 0;
        if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &ncfg) || ncfg == 0) return false;
        const EGLint pb_attrs[] = { EGL_WIDTH, static_cast<EGLint>(w), EGL_HEIGHT, static_cast<EGLint>(h), EGL_NONE };
        surf = eglCreatePbufferSurface(dpy, cfg, pb_attrs);
        const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        return eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE;
    };
    plat.swap_buffers = [&]() { eglSwapBuffers(dpy, surf); };
    plat.on_frame_presented = [&](uint32_t f) {
        if (f >= 1) {
            presented = true;
            rt.request_stop();
        }
    };
    plat.on_message_box = [&](const std::string& cap, const std::string& txt, uint32_t) {
        msgbox_triggered = true;
        msgbox_text = cap + ": " + txt;
        return 1;
    };

    bool ok = rt.init(plat, "C:\\LFS\\LFS.exe") && rt.load_game("work/LFS_run/LFS.exe") && rt.run();
    rt.shutdown();
    if (dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
        eglTerminate(dpy);
    }

    if (!ok || !presented || msgbox_triggered) {
        std::fprintf(stderr, "[FAIL] Real LFS boot at %ux%u: ok=%d presented=%d msgbox='%s'\n",
                     req_w, req_h, ok ? 1 : 0, presented ? 1 : 0, msgbox_text.c_str());
        return false;
    }
    std::printf("[PASS] Real LFS.exe booted & presented Frame 1 cleanly at requested %ux%u (0 MessageBox errors)\n",
                req_w, req_h);
    return true;
}

int main() {
    // API unit checks across sub-480p legacy presets & all valid presets
    CHECK(test_d3d9_api_contracts(640, 360, 854, 480));  // 16:9 scaled up to >= 480p
    CHECK(test_d3d9_api_contracts(800, 450, 854, 480));  // Exact Infinix X676C alpha.1 failing preset -> fixed!
    CHECK(test_d3d9_api_contracts(640, 480, 640, 480));
    CHECK(test_d3d9_api_contracts(854, 480, 854, 480));
    CHECK(test_d3d9_api_contracts(960, 540, 960, 540));
    CHECK(test_d3d9_api_contracts(1280, 720, 1280, 720));

    // Real unmodified LFS.exe boot regression at the exact failing 800x450 AND new default 854x480!
    CHECK(test_real_lfs_boot_mode(800, 450));
    CHECK(test_real_lfs_boot_mode(854, 480));

    std::printf("ALL D3D9 MODE REGRESSION TESTS PASSED!\n");
    return 0;
}
