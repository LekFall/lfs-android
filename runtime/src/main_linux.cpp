#include "lfs/config_migrator.h"
#include "lfs/runtime.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "stb/stb_image_write.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>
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
    std::string cache_dir;
    std::string cmdline = "C:\\LFS\\LFS.exe";
    uint32_t max_frames = 1500;
    uint32_t stop_after_3d = 10;
    uint32_t width = 960, height = 540;
    bool save_pngs = true;
    bool run_prepare_cfg = false;
    LaunchConfigOptions cfg_opts;
    std::vector<uint32_t> esc_at_3d_list;
    struct ScheduledClick { uint32_t at_3d = 0; int32_t x = 0; int32_t y = 0; };
    struct ScheduledType { uint32_t at_3d = 0; std::string text; };
    struct ScheduledCtrl {
        uint32_t at_3d = 0;
        float steer = 0.0f, thr = 0.0f, brk = 0.0f, cl = 0.0f, hbrk = 0.0f;
        uint32_t btns = 0;
    };
    std::vector<ScheduledClick> clicks;
    std::vector<ScheduledType> types;
    std::vector<ScheduledCtrl> ctrls;
    std::vector<uint32_t> save_3d_list;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--game-dir" && i + 1 < argc) game_dir = argv[++i];
        else if (a == "--out-dir" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--cache-dir" && i + 1 < argc) cache_dir = argv[++i];
        else if (a == "--cmdline" && i + 1 < argc) cmdline = argv[++i];
        else if (a == "--frames" && i + 1 < argc) max_frames = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--stop-after-3d" && i + 1 < argc) stop_after_3d = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--width" && i + 1 < argc) width = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--height" && i + 1 < argc) height = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--no-png") save_pngs = false;
        else if (a == "--prepare-config") run_prepare_cfg = true;
        else if (a == "--profile" && i + 1 < argc) {
            cfg_opts.graphics_profile = static_cast<GraphicsProfile>(std::atoi(argv[++i]));
            cfg_opts.apply_graphics_profile = true;
        } else if (a == "--gearbox" && i + 1 < argc) {
            cfg_opts.gearbox_mode = std::atoi(argv[++i]);
        } else if (a == "--enable-outsim") {
            cfg_opts.enable_outsim = true;
            run_prepare_cfg = true;
        } else if (a == "--esc-at-3d" && i + 1 < argc) {
            esc_at_3d_list.push_back(static_cast<uint32_t>(std::atoi(argv[++i])));
        } else if (a == "--click-at-3d" && i + 3 < argc) {
            ScheduledClick sc;
            sc.at_3d = static_cast<uint32_t>(std::atoi(argv[++i]));
            sc.x = std::atoi(argv[++i]);
            sc.y = std::atoi(argv[++i]);
            clicks.push_back(sc);
        } else if (a == "--type-at-3d" && i + 2 < argc) {
            ScheduledType st;
            st.at_3d = static_cast<uint32_t>(std::atoi(argv[++i]));
            st.text = argv[++i];
            types.push_back(st);
        } else if (a == "--ctrl-at-3d" && i + 7 < argc) {
            ScheduledCtrl c;
            c.at_3d = static_cast<uint32_t>(std::atoi(argv[++i]));
            c.steer = static_cast<float>(std::atof(argv[++i]));
            c.thr = static_cast<float>(std::atof(argv[++i]));
            c.brk = static_cast<float>(std::atof(argv[++i]));
            c.cl = static_cast<float>(std::atof(argv[++i]));
            c.hbrk = static_cast<float>(std::atof(argv[++i]));
            c.btns = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
            ctrls.push_back(c);
        } else if (a == "--save-3d" && i + 1 < argc) {
            save_3d_list.push_back(static_cast<uint32_t>(std::atoi(argv[++i])));
        }
    }

    if (run_prepare_cfg) {
        prepare_game_config(game_dir, cfg_opts);
    }

    auto read_rss_mb = []() -> double {
        std::ifstream f("/proc/self/statm");
        long total_pages = 0, rss_pages = 0;
        if (f >> total_pages >> rss_pages) {
            long ps = sysconf(_SC_PAGESIZE);
            return static_cast<double>(rss_pages) * static_cast<double>(ps) / (1024.0 * 1024.0);
        }
        return 0.0;
    };

    HeadlessEgl egl;
    LfsRuntime rt;
    auto t0 = std::chrono::steady_clock::now();
    auto last_frame_tp = t0;
    std::atomic<uint64_t> last_present_ms{0};
    std::atomic<bool> wd_stop{false};
    uint64_t last_thunk_ns = 0;
    uint64_t last_thunks = 0;
    uint32_t frames_3d = 0;

    HostPlatform plat;
    plat.screen_width = width;
    plat.screen_height = height;
    plat.cap_large_textures = (cfg_opts.graphics_profile != GraphicsProfile::Quality);
    plat.game_dir = game_dir;
    plat.cache_dir = cache_dir;
    plat.init_gl = [&](uint32_t w, uint32_t h) {
        return egl.init(w, h);
    };
    plat.swap_buffers = [&]() {
        eglSwapBuffers(egl.dpy, egl.surf);
    };
    plat.on_frame_presented = [&](uint32_t frame) {
        auto now = std::chrono::steady_clock::now();
        last_present_ms.store(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count()),
            std::memory_order_relaxed);
        double wall_ms = std::chrono::duration<double, std::milli>(now - last_frame_tp).count();
        last_frame_tp = now;

        uint64_t cur_thunk_ns = rt.thunk_time_ns();
        double thunk_ms = static_cast<double>(cur_thunk_ns - last_thunk_ns) / 1e6;
        last_thunk_ns = cur_thunk_ns;

        uint64_t cur_thunks = rt.thunk_calls();
        uint64_t dthunks = cur_thunks - last_thunks;
        last_thunks = cur_thunks;

        D3d9FrameStats st = rt.last_frame_stats();
        double guest_cpu_ms = std::max(0.0, wall_ms - thunk_ms);

        uint64_t sd = rt.shader_draws();
        if (sd > 0) ++frames_3d;
        if (frame <= 5 || (frame % 50 == 0) || frames_3d > 0 || frame == max_frames) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count();
            std::fprintf(stderr,
                "[TELEM] f=%u (3d=%u) t=%lldms wall=%.1fms cpu=%.1fms thunk=%.1fms(n=%llu) "
                "gl=%.1fms buf=%.1fKB(%u) link=%.1fms(hit=%u,miss=%u) swap=%.1fms "
                "draws=%u(sh=%u) fbo=%u tex=%.1fMB rss=%.1fMB\n",
                frame, frames_3d, static_cast<long long>(ms), wall_ms, guest_cpu_ms, thunk_ms,
                static_cast<unsigned long long>(dthunks),
                st.gl_draw_ms, static_cast<double>(st.gl_bufdata_bytes) / 1024.0, st.gl_bufdata_calls,
                st.gl_link_ms, st.cache_hits, st.cache_misses, st.swap_ms,
                st.draws, st.shader_draws, st.fbo_switches,
                static_cast<double>(st.tex_vram_bytes) / (1024.0 * 1024.0), read_rss_mb());
        }
        if (frames_3d > 0) {
            CarTelemetry ct = rt.car_telemetry();
            if (ct.og_packets > 0 || ct.os_packets > 0) {
                std::fprintf(stderr,
                    "[DRIVE] 3d=%u drv=%d cur=%d og=%u car=%s gear=%u spd=%.2fkm/h rpm=%.0f "
                    "thr=%.2f brk=%.2f cl=%.2f | os=%u pos=(%.2f,%.2f,%.2f) vel=(%.2f,%.2f) hdg=%.3f\n",
                    frames_3d, rt.is_driving_active() ? 1 : 0, rt.cursor_visible() ? 1 : 0,
                    ct.og_packets, ct.car, static_cast<unsigned>(ct.gear), ct.speed_ms * 3.6f,
                    ct.rpm, ct.throttle, ct.brake, ct.clutch,
                    ct.os_packets, ct.pos_x, ct.pos_y, ct.pos_z, ct.vel_x, ct.vel_y, ct.heading);
            }
        }
        bool extra_save = false;
        for (uint32_t s3 : save_3d_list) {
            if (frames_3d == s3) { extra_save = true; break; }
        }
        if (save_pngs && (frames_3d == 1 || frames_3d == 3 || frames_3d == 5 || frames_3d == stop_after_3d || frame == max_frames || extra_save)) {
            char buf[256];
            if (frames_3d > 0) std::snprintf(buf, sizeof(buf), "%s/frame_3d_%03u.png", out_dir.c_str(), frames_3d);
            else std::snprintf(buf, sizeof(buf), "%s/frame_%03u.png", out_dir.c_str(), frame);
            egl.save_png(buf);
        }
        for (uint32_t ea : esc_at_3d_list) {
            if (frames_3d == ea) {
                std::fprintf(stderr, "[RUNNER] Injecting VK_ESCAPE down at 3d=%u\n", frames_3d);
                rt.post_key_event(0x1B, true, 0);
            } else if (frames_3d == ea + 1) {
                rt.post_key_event(0x1B, false, 0);
            }
        }
        for (const auto& sc : clicks) {
            if (frames_3d == sc.at_3d) {
                std::fprintf(stderr, "[RUNNER] Injecting click (%d,%d) down at 3d=%u\n", sc.x, sc.y, frames_3d);
                rt.post_mouse_button(0, true, sc.x, sc.y);
            } else if (frames_3d == sc.at_3d + 1) {
                rt.post_mouse_button(0, false, sc.x, sc.y);
            }
        }
        for (const auto& st : types) {
            if (frames_3d == st.at_3d) {
                std::fprintf(stderr, "[RUNNER] Injecting text '%s' + Enter at 3d=%u\n", st.text.c_str(), frames_3d);
                for (unsigned char ch : st.text) {
                    uint8_t vk = (ch >= 'a' && ch <= 'z') ? static_cast<uint8_t>(ch - 'a' + 'A') : ch;
                    rt.post_key_event(vk, true, ch);
                    rt.post_key_event(vk, false, 0);
                }
                rt.post_key_event(0x0D, true, 0x0D);
                rt.post_key_event(0x0D, false, 0);
            }
        }
        for (const auto& c : ctrls) {
            if (frames_3d == c.at_3d) {
                InputState ist;
                ist.steer = c.steer;
                ist.throttle = c.thr;
                ist.brake = c.brk;
                ist.clutch = c.cl;
                ist.handbrake = c.hbrk;
                ist.buttons = c.btns;
                std::fprintf(stderr, "[RUNNER] Set controls at 3d=%u: steer=%.2f thr=%.2f brk=%.2f cl=%.2f hbrk=%.2f btns=0x%x\n",
                             frames_3d, c.steer, c.thr, c.brk, c.cl, c.hbrk, c.btns);
                rt.update_input_state(ist);
            }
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

    std::thread wd([&]() {
        while (!wd_stop.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            if (wd_stop.load(std::memory_order_relaxed)) break;
            uint64_t now_ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            uint64_t lp = last_present_ms.load(std::memory_order_relaxed);
            if (now_ms > lp + 5000) {
                std::fprintf(stderr, "[WD] STALL %llus f=%u draws=%u thunks=%llu last=%s vs=%u ps=%u rss=%.1fMB\n",
                             static_cast<unsigned long long>((now_ms - lp) / 1000),
                             rt.frames_presented(), rt.cur_frame_draws(),
                             static_cast<unsigned long long>(rt.thunk_calls()),
                             rt.last_thunk_name().c_str(), rt.last_vs_id(), rt.last_ps_id(), read_rss_mb());
                std::fflush(stderr);
            }
        }
    });

    bool ok = rt.run();
    rt.dump_net_diagnostics();
    wd_stop.store(true, std::memory_order_relaxed);
    if (wd.joinable()) wd.join();
    std::fprintf(stderr, "[RUNNER] Finished: ok=%d frames=%u thunks=%llu\n",
                 ok ? 1 : 0, rt.frames_presented(), static_cast<unsigned long long>(rt.thunk_calls()));
    rt.shutdown();
    egl.shutdown();
    return ok ? 0 : 1;
}
