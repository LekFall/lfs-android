#include "lfs/runtime.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "stb/stb_image_write.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace lfs;

namespace {

struct HeadlessEgl {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    uint32_t w = 960, h = 540;

    bool init(uint32_t width, uint32_t height) {
        w = width; h = height;
        setenv("EGL_PLATFORM", "surfaceless", 0);
        setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY) return false;
        EGLint maj = 0, min = 0;
        if (!eglInitialize(dpy, &maj, &min)) return false;
        eglBindAPI(EGL_OPENGL_ES_API);
        const EGLint cfg_attrs[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8,
            EGL_NONE
        };
        EGLConfig cfg;
        EGLint ncfg = 0;
        if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &ncfg) || ncfg == 0) return false;
        const EGLint pb_attrs[] = { EGL_WIDTH, static_cast<EGLint>(w), EGL_HEIGHT, static_cast<EGLint>(h), EGL_NONE };
        surf = eglCreatePbufferSurface(dpy, cfg, pb_attrs);
        const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        return eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE;
    }

    void save_png(const std::string& path) {
        std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        // Flip vertically (GL bottom-left -> PNG top-left) and force alpha=255
        std::vector<uint8_t> flipped(px.size());
        size_t row_bytes = static_cast<size_t>(w) * 4;
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* src = &px[(h - 1 - y) * row_bytes];
            uint8_t* dst = &flipped[y * row_bytes];
            std::memcpy(dst, src, row_bytes);
            for (uint32_t x = 0; x < w; ++x) dst[x * 4 + 3] = 255;
        }
        stbi_write_png(path.c_str(), static_cast<int>(w), static_cast<int>(h), 4, flipped.data(), static_cast<int>(row_bytes));
        std::fprintf(stderr, "[RUNNER] Saved frame PNG: %s (%ux%u)\n", path.c_str(), w, h);
    }

    void shutdown() {
        if (dpy != EGL_NO_DISPLAY) {
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
            if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
            eglTerminate(dpy);
            dpy = EGL_NO_DISPLAY;
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    std::string game_dir = "work/LFS_run";
    std::string out_dir = "work/frames";
    std::string cmdline = "C:\\LFS\\LFS.exe";
    uint32_t max_frames = 1500;
    uint32_t stop_after_3d = 10;
    uint32_t width = 960, height = 540;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--game-dir" && i + 1 < argc) game_dir = argv[++i];
        else if (a == "--out-dir" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--cmdline" && i + 1 < argc) cmdline = argv[++i];
        else if (a == "--frames" && i + 1 < argc) max_frames = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--stop-after-3d" && i + 1 < argc) stop_after_3d = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--width" && i + 1 < argc) width = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--height" && i + 1 < argc) height = static_cast<uint32_t>(std::atoi(argv[++i]));
    }

    HeadlessEgl egl;
    LfsRuntime rt;
    auto t0 = std::chrono::steady_clock::now();
    uint32_t frames_3d = 0;

    HostPlatform plat;
    plat.screen_width = width;
    plat.screen_height = height;
    plat.game_dir = game_dir;
    plat.init_gl = [&](uint32_t w, uint32_t h) {
        return egl.init(w, h);
    };
    plat.swap_buffers = [&]() {
        eglSwapBuffers(egl.dpy, egl.surf);
    };
    plat.on_frame_presented = [&](uint32_t frame) {
        uint64_t sd = rt.shader_draws();
        if (sd > 0) ++frames_3d;
        if (frame <= 5 || (frame % 50 == 0) || frames_3d > 0 || frame == max_frames) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "[RUNNER] Frame %u (3d=%u, sdraws=%llu) at %lld ms (thunks=%llu)\n",
                         frame, frames_3d, static_cast<unsigned long long>(sd),
                         static_cast<long long>(ms), static_cast<unsigned long long>(rt.thunk_calls()));
        }
        if (frames_3d == 1 || frames_3d == 3 || frames_3d == stop_after_3d || frame == max_frames) {
            char buf[256];
            if (frames_3d > 0) std::snprintf(buf, sizeof(buf), "%s/frame_3d_%03u.png", out_dir.c_str(), frames_3d);
            else std::snprintf(buf, sizeof(buf), "%s/frame_%03u.png", out_dir.c_str(), frame);
            egl.save_png(buf);
        }
        if ((stop_after_3d > 0 && frames_3d >= stop_after_3d) || frame >= max_frames) {
            std::fprintf(stderr, "[RUNNER] Reached target (frames=%u, 3d=%u); stopping cleanly.\n", frame, frames_3d);
            rt.request_stop();
        }
    };

    if (!rt.init(plat, cmdline)) {
        std::fprintf(stderr, "[RUNNER] rt.init failed\n");
        return 1;
    }
    if (!rt.load_game(game_dir + "/LFS.exe")) {
        std::fprintf(stderr, "[RUNNER] load_game failed\n");
        return 1;
    }

    bool ok = rt.run();
    std::fprintf(stderr, "[RUNNER] Finished: ok=%d frames=%u thunks=%llu\n",
                 ok ? 1 : 0, rt.frames_presented(), static_cast<unsigned long long>(rt.thunk_calls()));
    rt.shutdown();
    egl.shutdown();
    return ok ? 0 : 1;
}
