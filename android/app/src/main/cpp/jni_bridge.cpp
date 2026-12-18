#include "android_audio_aaudio.h"
#include "crash_handler.h"
#include "lfs/config_migrator.h"
#include "lfs/runtime.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "LFS-JNI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "LFS-JNI", __VA_ARGS__)

namespace {

// Serializes EGL display operations across sessions (init vs terminate).
// EGLDisplay is process-global.
std::mutex g_egl_display_mtx;

JavaVM* g_jvm = nullptr;
jclass g_lfs_native_cls = nullptr;
jmethodID g_mid_on_msgbox = nullptr;
jmethodID g_mid_on_exit = nullptr;

struct ScopedJniEnv {
    JNIEnv* env = nullptr;
    bool attached = false;
    ScopedJniEnv() {
        if (!g_jvm) return;
        jint rc = g_jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
        if (rc == JNI_EDETACHED) {
            if (g_jvm->AttachCurrentThread(&env, nullptr) == JNI_OK) attached = true;
        }
    }
    ~ScopedJniEnv() {
        if (attached && g_jvm) g_jvm->DetachCurrentThread();
    }
};

struct AndroidSession {
    std::unique_ptr<lfs::LfsRuntime> runtime;
    lfs_android::AAudioEngine audio;
    std::thread game_thread;
    std::thread watchdog_thread;
    std::mutex wd_mtx;
    std::condition_variable wd_cv;
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<float> fps{0.0f};
    std::atomic<uint32_t> frames{0};
    std::atomic<uint32_t> exit_code{0};
    std::atomic<uint64_t> last_present_ns{0};
    std::atomic<uint32_t> phase{0}; // 0=boot, 1=2d/rebuild, 2=3d
    std::atomic<int32_t> stall_seconds{0};

    std::mutex egl_mtx;
    std::atomic<bool> surface_alive{true};
    ANativeWindow* pending_window = nullptr; // new Surface waiting to be bound on game_thread
    ANativeWindow* egl_window = nullptr;     // window the active EGLSurface belongs to
    EGLDisplay egl_dpy = EGL_NO_DISPLAY;
    EGLConfig egl_cfg = nullptr;
    EGLSurface egl_surf = EGL_NO_SURFACE;
    EGLContext egl_ctx = EGL_NO_CONTEXT;
    std::atomic<bool> egl_context_lost{false};
    uint32_t render_w = 854;
    uint32_t render_h = 480;
    bool egl_initialized = false;

    // Background suspend/resume coordination
    std::mutex ctrl_mtx;
    std::condition_variable ctrl_cv;
    bool suspended = false;
    bool want_detach_egl = false;
    bool want_attach_egl = false;
    bool surface_detached_ack = false;
    bool in_pause_barrier = false;
    std::atomic<bool> suspended_atomic{false};
    std::atomic<uint32_t> resume_epoch{0};

    // Unbinds and destroys ONLY the EGLSurface while preserving EGLContext & all GLES
    // textures/VBOs/shaders so resuming from background is instant. Caller holds egl_mtx.
    void detach_egl_surface_locked() {
        if (egl_dpy != EGL_NO_DISPLAY) {
            std::lock_guard<std::mutex> glock(g_egl_display_mtx);
            eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (egl_surf != EGL_NO_SURFACE) {
                eglDestroySurface(egl_dpy, egl_surf);
                egl_surf = EGL_NO_SURFACE;
            }
        }
        if (egl_window) {
            ANativeWindow_release(egl_window);
            egl_window = nullptr;
        }
        LOGI("EGL surface detached (context preserved)");
        std::fprintf(stderr, "[EGL] Surface detached (context preserved)\n");
    }

    // Re-creates EGLSurface for pending_window and rebinds the preserved EGLContext.
    // Caller holds egl_mtx on the EGL (game) thread.
    bool reattach_egl_surface_locked() {
        if (!pending_window) {
            return egl_surf != EGL_NO_SURFACE;
        }
        if (!egl_initialized || egl_dpy == EGL_NO_DISPLAY || egl_ctx == EGL_NO_CONTEXT || !egl_cfg) {
            return init_egl(render_w, render_h);
        }
        if (egl_surf != EGL_NO_SURFACE) {
            detach_egl_surface_locked();
        }
        ANativeWindow* win = pending_window;
        pending_window = nullptr;
        ANativeWindow_setBuffersGeometry(win, static_cast<int32_t>(render_w), static_cast<int32_t>(render_h), 0);

        EGLSurface surf = EGL_NO_SURFACE;
        {
            std::lock_guard<std::mutex> glock(g_egl_display_mtx);
            surf = eglCreateWindowSurface(egl_dpy, egl_cfg, win, nullptr);
            if (surf == EGL_NO_SURFACE) {
                EGLint err = eglGetError();
                std::fprintf(stderr, "[EGL] reattach eglCreateWindowSurface failed: 0x%x\n", err);
                LOGE("reattach eglCreateWindowSurface failed: 0x%x", err);
                ANativeWindow_release(win);
                return false;
            }
            if (!eglMakeCurrent(egl_dpy, surf, surf, egl_ctx)) {
                EGLint err = eglGetError();
                std::fprintf(stderr, "[EGL] reattach eglMakeCurrent failed: 0x%x\n", err);
                LOGE("reattach eglMakeCurrent failed: 0x%x", err);
                if (err == EGL_CONTEXT_LOST) {
                    egl_context_lost.store(true, std::memory_order_release);
                }
                eglDestroySurface(egl_dpy, surf);
                ANativeWindow_release(win);
                return false;
            }
            eglSwapInterval(egl_dpy, 1);
        }
        egl_surf = surf;
        egl_window = win;
        LOGI("EGL surface reattached cleanly (%ux%u, context preserved)", render_w, render_h);
        std::fprintf(stderr, "[EGL] Surface reattached (%ux%u, context preserved)\n", render_w, render_h);
        return true;
    }

    // Caller must hold egl_mtx (or own the EGL thread exclusively).
    void destroy_egl_locked() {
        if (egl_dpy != EGL_NO_DISPLAY) {
            std::lock_guard<std::mutex> glock(g_egl_display_mtx);
            eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (egl_ctx != EGL_NO_CONTEXT) eglDestroyContext(egl_dpy, egl_ctx);
            if (egl_surf != EGL_NO_SURFACE) eglDestroySurface(egl_dpy, egl_surf);
            eglTerminate(egl_dpy);
            egl_dpy = EGL_NO_DISPLAY;
            egl_cfg = nullptr;
            egl_surf = EGL_NO_SURFACE;
            egl_ctx = EGL_NO_CONTEXT;
        }
        if (egl_window) {
            ANativeWindow_release(egl_window);
            egl_window = nullptr;
        }
        if (pending_window) {
            ANativeWindow_release(pending_window);
            pending_window = nullptr;
        }
        egl_initialized = false;
    }

    bool init_egl(uint32_t w, uint32_t h) {
        if (egl_initialized) {
            render_w = w;
            render_h = h;
            if (pending_window) {
                return reattach_egl_surface_locked();
            }
            if (egl_surf != EGL_NO_SURFACE) {
                if (egl_window) {
                    ANativeWindow_setBuffersGeometry(egl_window, static_cast<int32_t>(w), static_cast<int32_t>(h), 0);
                }
                return true;
            }
            return false;
        }
        if (!pending_window) return false;
        ANativeWindow* win = pending_window;
        pending_window = nullptr;
        render_w = w;
        render_h = h;
        ANativeWindow_setBuffersGeometry(win, static_cast<int32_t>(w), static_cast<int32_t>(h), 0);

        EGLint maj = 0, min = 0;
        {
            std::lock_guard<std::mutex> glock(g_egl_display_mtx);
            egl_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (egl_dpy == EGL_NO_DISPLAY) {
                std::fprintf(stderr, "[EGL] eglGetDisplay failed\n");
                ANativeWindow_release(win);
                return false;
            }
            if (!eglInitialize(egl_dpy, &maj, &min)) {
                std::fprintf(stderr, "[EGL] eglInitialize failed: 0x%x\n", eglGetError());
                egl_dpy = EGL_NO_DISPLAY;
                ANativeWindow_release(win);
                return false;
            }
        }

        const EGLint cfg_attrs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8,
            EGL_NONE
        };
        EGLConfig cfg = nullptr;
        EGLint ncfg = 0;
        if (!eglChooseConfig(egl_dpy, cfg_attrs, &cfg, 1, &ncfg) || ncfg == 0) {
            std::fprintf(stderr, "[EGL] eglChooseConfig failed: 0x%x\n", eglGetError());
            LOGE("eglChooseConfig failed");
            ANativeWindow_release(win);
            destroy_egl_locked();
            return false;
        }
        egl_cfg = cfg;
        egl_surf = eglCreateWindowSurface(egl_dpy, cfg, win, nullptr);
        if (egl_surf == EGL_NO_SURFACE) {
            std::fprintf(stderr, "[EGL] eglCreateWindowSurface failed: 0x%x\n", eglGetError());
            LOGE("eglCreateWindowSurface failed");
            ANativeWindow_release(win);
            destroy_egl_locked();
            return false;
        }
        const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        egl_ctx = eglCreateContext(egl_dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        if (egl_ctx == EGL_NO_CONTEXT) {
            std::fprintf(stderr, "[EGL] eglCreateContext failed: 0x%x\n", eglGetError());
            LOGE("eglCreateContext failed");
            ANativeWindow_release(win);
            destroy_egl_locked();
            return false;
        }
        if (!eglMakeCurrent(egl_dpy, egl_surf, egl_surf, egl_ctx)) {
            std::fprintf(stderr, "[EGL] eglMakeCurrent failed: 0x%x\n", eglGetError());
            LOGE("eglMakeCurrent failed");
            ANativeWindow_release(win);
            destroy_egl_locked();
            return false;
        }
        eglSwapInterval(egl_dpy, 1);

        EGLint surf_w = 0, surf_h = 0, r_sz = 0, g_sz = 0, b_sz = 0, d_sz = 0, s_sz = 0;
        eglQuerySurface(egl_dpy, egl_surf, EGL_WIDTH, &surf_w);
        eglQuerySurface(egl_dpy, egl_surf, EGL_HEIGHT, &surf_h);
        eglGetConfigAttrib(egl_dpy, cfg, EGL_RED_SIZE, &r_sz);
        eglGetConfigAttrib(egl_dpy, cfg, EGL_GREEN_SIZE, &g_sz);
        eglGetConfigAttrib(egl_dpy, cfg, EGL_BLUE_SIZE, &b_sz);
        eglGetConfigAttrib(egl_dpy, cfg, EGL_DEPTH_SIZE, &d_sz);
        eglGetConfigAttrib(egl_dpy, cfg, EGL_STENCIL_SIZE, &s_sz);
        GLint max_tex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);

        const char* gl_ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* gl_ren = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const char* gl_ven = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const char* glsl_ver = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));

        std::fprintf(stderr,
            "[EGL] Initialized EGL %d.%d | Surface=%dx%d (req %ux%u) | RGB=%d%d%d D=%d S=%d\n"
            "[GPU] Vendor=%s | Renderer=%s\n"
            "[GPU] GL=%s | GLSL=%s | GL_MAX_TEXTURE_SIZE=%d\n",
            maj, min, surf_w, surf_h, w, h, r_sz, g_sz, b_sz, d_sz, s_sz,
            gl_ven ? gl_ven : "?", gl_ren ? gl_ren : "?",
            gl_ver ? gl_ver : "?", glsl_ver ? glsl_ver : "?", max_tex);
        LOGI("EGL %d.%d ready (%dx%d) GL=%s Renderer=%s", maj, min, surf_w, surf_h,
             gl_ver ? gl_ver : "?", gl_ren ? gl_ren : "?");

        egl_window = win;
        egl_initialized = true;
        return true;
    }

    void shutdown_egl() {
        std::lock_guard<std::mutex> lock(egl_mtx);
        destroy_egl_locked();
    }
};

uint64_t monotonic_ns() {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t).count());
}

double read_process_rss_mb() {
    std::ifstream f("/proc/self/statm");
    long total_pages = 0, rss_pages = 0;
    if (f >> total_pages >> rss_pages) {
        long ps = sysconf(_SC_PAGESIZE);
        return static_cast<double>(rss_pages) * static_cast<double>(ps) / (1024.0 * 1024.0);
    }
    return 0.0;
}

int read_big_core_mhz() {
    static const char* paths[] = {
        "/sys/devices/system/cpu/cpu7/cpufreq/scaling_cur_freq",
        "/sys/devices/system/cpu/cpu6/cpufreq/scaling_cur_freq",
        "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"
    };
    for (const char* p : paths) {
        std::ifstream f(p);
        long khz = 0;
        if (f >> khz && khz > 0) {
            return static_cast<int>(khz / 1000);
        }
    }
    return -1;
}

// g_mtx only guards the g_session pointer itself: UI-thread callers copy the
// shared_ptr and release the lock immediately, so they never wait for teardown.
std::mutex g_mtx;
std::shared_ptr<AndroidSession> g_session;
// Serializes start/stop for their whole duration (including thread joins).
// Never taken from the UI hot path, so a slow teardown cannot ANR the UI.
std::mutex g_lifecycle_mtx;

std::shared_ptr<AndroidSession> acquire_session() {
    std::lock_guard<std::mutex> lock(g_mtx);
    return g_session;
}

std::string jstr_to_cpp(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

int notify_java_message_box(const std::string& caption, const std::string& text, uint32_t flags) {
    if (!g_jvm || !g_lfs_native_cls || !g_mid_on_msgbox) return 1;
    ScopedJniEnv jni;
    if (!jni.env) return 1;
    jstring jcap = jni.env->NewStringUTF(caption.c_str());
    jstring jtxt = jni.env->NewStringUTF(text.c_str());
    jint res = jni.env->CallStaticIntMethod(g_lfs_native_cls, g_mid_on_msgbox, jcap, jtxt, static_cast<jint>(flags));
    if (jni.env->ExceptionCheck()) jni.env->ExceptionClear();
    jni.env->DeleteLocalRef(jcap);
    jni.env->DeleteLocalRef(jtxt);
    return static_cast<int>(res);
}

void notify_java_exit(uint32_t code, const std::string& reason) {
    if (!g_jvm || !g_lfs_native_cls || !g_mid_on_exit) return;
    ScopedJniEnv jni;
    if (!jni.env) return;
    jstring jreason = jni.env->NewStringUTF(reason.c_str());
    jni.env->CallStaticVoidMethod(g_lfs_native_cls, g_mid_on_exit, static_cast<jint>(code), jreason);
    if (jni.env->ExceptionCheck()) jni.env->ExceptionClear();
    jni.env->DeleteLocalRef(jreason);
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_jvm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) {
        return JNI_ERR;
    }
    jclass cls = env->FindClass("com/lfsandroid/LfsNative");
    if (cls) {
        g_lfs_native_cls = reinterpret_cast<jclass>(env->NewGlobalRef(cls));
        g_mid_on_msgbox = env->GetStaticMethodID(g_lfs_native_cls, "onNativeMessageBox",
                                                 "(Ljava/lang/String;Ljava/lang/String;I)I");
        g_mid_on_exit = env->GetStaticMethodID(g_lfs_native_cls, "onNativeExit",
                                               "(ILjava/lang/String;)V");
        env->DeleteLocalRef(cls);
    }
    return JNI_VERSION_1_6;
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeStart(JNIEnv* env, jclass,
                                          jobject surface,
                                          jstring j_game_dir,
                                          jstring j_cache_dir,
                                          jint width,
                                          jint height,
                                          jint graphics_profile,
                                          jboolean apply_graphics_profile,
                                          jboolean auto_clutch,
                                          jint gearbox_mode) {
    std::lock_guard<std::mutex> lifecycle(g_lifecycle_mtx);
    {
        std::shared_ptr<AndroidSession> old_sess;
        {
            std::lock_guard<std::mutex> lock(g_mtx);
            if (g_session && g_session->running.load(std::memory_order_acquire)) {
                return JNI_FALSE;
            }
            old_sess = std::exchange(g_session, nullptr);
        }
        if (old_sess) {
            if (old_sess->game_thread.joinable()) old_sess->game_thread.join();
            if (old_sess->watchdog_thread.joinable()) old_sess->watchdog_thread.join();
        }
    }

    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (!win) {
        LOGE("ANativeWindow_fromSurface failed");
        return JNI_FALSE;
    }

    std::string game_dir = jstr_to_cpp(env, j_game_dir);
    std::string cache_dir = jstr_to_cpp(env, j_cache_dir);

    lfs::LaunchConfigOptions cfg_opts;
    cfg_opts.graphics_profile = static_cast<lfs::GraphicsProfile>(
        graphics_profile < 0 ? 0 : (graphics_profile > 2 ? 2 : graphics_profile));
    cfg_opts.apply_graphics_profile = (apply_graphics_profile == JNI_TRUE);
    cfg_opts.auto_clutch = (auto_clutch == JNI_TRUE);
    cfg_opts.gearbox_mode = static_cast<int>(gearbox_mode);
    cfg_opts.enable_outgauge = true;
    cfg_opts.enable_outsim = false;

    auto sess = std::make_shared<AndroidSession>();
    sess->pending_window = win;
    sess->render_w = static_cast<uint32_t>(width > 0 ? width : 854);
    sess->render_h = static_cast<uint32_t>(height > 0 ? height : 480);
    sess->runtime = std::make_unique<lfs::LfsRuntime>();
    sess->running.store(true);
    sess->last_present_ns.store(monotonic_ns(), std::memory_order_relaxed);

    std::shared_ptr<AndroidSession> owner = sess; // keeps thread state alive past nativeStop
    AndroidSession* raw = owner.get();

    // Lightweight watchdog thread (1s tick; warns every 3s if no frame presented for >=3s)
    sess->watchdog_thread = std::thread([raw]() {
        uint32_t last_warn_bucket = 0;
        while (raw->running.load(std::memory_order_acquire) &&
               !raw->stop_requested.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lk(raw->wd_mtx);
            raw->wd_cv.wait_for(lk, std::chrono::seconds(1), [raw]() {
                return !raw->running.load(std::memory_order_acquire) ||
                       raw->stop_requested.load(std::memory_order_acquire);
            });
            if (!raw->running.load(std::memory_order_acquire) ||
                raw->stop_requested.load(std::memory_order_acquire)) {
                break;
            }
            if (raw->suspended_atomic.load(std::memory_order_acquire)) {
                raw->stall_seconds.store(0, std::memory_order_relaxed);
                last_warn_bucket = 0;
                continue;
            }
            uint64_t now = monotonic_ns();
            uint64_t prev = raw->last_present_ns.load(std::memory_order_relaxed);
            uint64_t delta_ms = (now > prev) ? ((now - prev) / 1000000ULL) : 0;
            int32_t stall_s = static_cast<int32_t>(delta_ms / 1000ULL);
            if (delta_ms >= 3000) {
                raw->stall_seconds.store(stall_s, std::memory_order_relaxed);
                uint32_t bucket = static_cast<uint32_t>(stall_s / 3);
                if (bucket != last_warn_bucket) {
                    last_warn_bucket = bucket;
                    uint32_t ph = raw->phase.load(std::memory_order_relaxed);
                    const char* ph_str = (ph == 2) ? "3D" : (ph == 1 ? "2D/REBUILD" : "BOOT");
                    uint32_t fr = raw->frames.load(std::memory_order_relaxed);
                    uint32_t dr = raw->runtime ? raw->runtime->cur_frame_draws() : 0;
                    uint32_t vs = raw->runtime ? raw->runtime->last_vs_id() : 0;
                    uint32_t ps = raw->runtime ? raw->runtime->last_ps_id() : 0;
                    std::string lt = raw->runtime ? raw->runtime->last_thunk_name() : "<none>";
                    double tex_mb = raw->runtime ? static_cast<double>(raw->runtime->tex_vram_bytes()) / (1024.0 * 1024.0) : 0.0;
                    double rss_mb = read_process_rss_mb();
                    std::fprintf(stderr,
                        "[WATCHDOG] STALL %ds | frame=%u | phase=%s | draws=%u | vs=%u ps=%u | last_thunk=%s | tex=%.1fMB | rss=%.1fMB\n",
                        stall_s, fr, ph_str, dr, vs, ps, lt.c_str(), tex_mb, rss_mb);
                    std::fflush(stderr);
                    LOGE("WATCHDOG STALL %ds frame=%u phase=%s draws=%u vs=%u ps=%u thunk=%s tex=%.1fMB rss=%.1fMB",
                         stall_s, fr, ph_str, dr, vs, ps, lt.c_str(), tex_mb, rss_mb);
                }
            } else {
                raw->stall_seconds.store(0, std::memory_order_relaxed);
                last_warn_bucket = 0;
            }
        }
    });

    sess->game_thread = std::thread([raw, game_dir, cache_dir, cfg_opts]() {
        // Rotate previous meaningful log (>2KB) to lfs_runtime_prev.log so a quick relaunch never loses 3D telemetry!
        std::string log_path = cache_dir + "/lfs_runtime.log";
        std::string prev_log_path = cache_dir + "/lfs_runtime_prev.log";
        {
            std::error_code ec;
            auto sz = std::filesystem::file_size(log_path, ec);
            if (!ec && sz > 2048) {
                std::filesystem::copy_file(log_path, prev_log_path,
                                           std::filesystem::copy_options::overwrite_existing, ec);
            }
        }
        std::FILE* log_fp = std::freopen(log_path.c_str(), "w", stderr);
        if (log_fp) {
            std::setvbuf(stderr, nullptr, _IOLBF, 0);
        }
        // Session identity: unique per runtime start, echoed by every log line's
        // header so an archive can be matched to a build and a launch.
        char session_id[64];
        {
            auto t = std::time(nullptr);
            std::tm tmv{};
            gmtime_r(&t, &tmv);
            char stamp[32];
            std::strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &tmv);
            std::snprintf(session_id, sizeof(session_id), "%s-%d", stamp, static_cast<int>(::getpid()));
        }
        std::fprintf(stderr,
            "=== LFS-Android Native Runtime Log (v%s) ===\n"
            "Session: %s | Build: %s (%d) | Started: %s\n"
            "GameDir: %s\nCacheDir: %s\n"
            "Requested Resolution: %ux%u | Profile: %d | AutoClutch: %d | Gearbox: %d\n",
            LFS_ANDROID_VERSION, session_id, LFS_ANDROID_VERSION, LFS_ANDROID_VERSION_CODE,
            session_id, game_dir.c_str(), cache_dir.c_str(), raw->render_w, raw->render_h,
            static_cast<int>(cfg_opts.graphics_profile),
            cfg_opts.auto_clutch ? 1 : 0, cfg_opts.gearbox_mode);
        lfs::prepare_game_config(game_dir, cfg_opts);
        LOGI("Starting LFS runtime thread (session=%s, dir=%s, %ux%u, profile=%d, log=%s)",
             session_id, game_dir.c_str(), raw->render_w, raw->render_h,
             static_cast<int>(cfg_opts.graphics_profile), log_path.c_str());

        // Pre-initialize EGL early so GPU/EGL/GLES parameters are always logged in diagnostics
        // even if LFS exits prior to CreateDevice.
        {
            std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
            if (raw->surface_alive.load(std::memory_order_acquire)) {
                raw->init_egl(raw->render_w, raw->render_h);
            }
        }

        auto fps_t0 = std::chrono::steady_clock::now();
        uint32_t fps_frames = 0;
        std::string exit_reason = "LFS exited";

        lfs::HostPlatform plat;
        plat.screen_width = raw->render_w;
        plat.screen_height = raw->render_h;
        // Quality (1280x720) loads full 2048px DDS textures; lower profiles cap >=2048px to 1024px to save VRAM.
        plat.cap_large_textures = (cfg_opts.graphics_profile != lfs::GraphicsProfile::Quality);
        plat.game_dir = game_dir;
        plat.cache_dir = cache_dir;
        plat.font_path = "/system/fonts/Roboto-Regular.ttf";

        plat.init_gl = [raw](uint32_t w, uint32_t h) {
            std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
            if (!raw->surface_alive.load(std::memory_order_acquire)) return false;
            return raw->init_egl(w, h);
        };
        plat.swap_buffers = [raw, &exit_reason, recovering = false]() mutable {
            std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
            if (!raw->surface_alive.load(std::memory_order_acquire)) return;
            if (raw->pending_window) {
                // This frame was drawn on the old surface. Wait for a complete
                // frame on the replacement before presenting its backbuffer.
                if (raw->reattach_egl_surface_locked()) {
                    recovering = false;
                    return;
                }
            } else if (raw->egl_dpy != EGL_NO_DISPLAY && raw->egl_surf != EGL_NO_SURFACE) {
                if (eglSwapBuffers(raw->egl_dpy, raw->egl_surf)) {
                    recovering = false;
                    return;
                }
                const EGLint err = eglGetError();
                std::fprintf(stderr, "[EGL] swap failed at frame %u: 0x%x\n",
                             raw->frames.load(std::memory_order_relaxed), err);
                // A stale EGLSurface can leave the last loading frame on screen
                // while the game keeps running. Keep the context and retry once
                // on the next frame, without reading back or copying any pixels.
                if (!recovering && err == EGL_BAD_SURFACE && raw->egl_window) {
                    recovering = true;
                    ANativeWindow_acquire(raw->egl_window);
                    raw->pending_window = raw->egl_window;
                    if (raw->reattach_egl_surface_locked()) return;
                }
                if (err == EGL_CONTEXT_LOST) {
                    raw->egl_context_lost.store(true, std::memory_order_release);
                }
            }
            exit_reason = "Unable to present the game surface (EGL). Please restart the game.";
            LOGE("%s", exit_reason.c_str());
            if (raw->runtime) raw->runtime->request_stop();
        };
        auto run_t0 = std::chrono::steady_clock::now();
        auto last_frame_tp = run_t0;
        uint32_t seen_resume_epoch = 0;
        uint64_t last_thunk_ns = 0;
        uint64_t last_thunks = 0;
        uint32_t frames_3d = 0;
        double prev_wall_ms = 0.0;

        plat.on_frame_presented = [raw, &fps_t0, &fps_frames, run_t0, &last_frame_tp,
                                   &seen_resume_epoch, &last_thunk_ns, &last_thunks,
                                   &frames_3d, &prev_wall_ms](uint32_t total_frames) {
            auto now = std::chrono::steady_clock::now();
            uint32_t cur_epoch = raw->resume_epoch.load(std::memory_order_acquire);
            if (cur_epoch != seen_resume_epoch) {
                seen_resume_epoch = cur_epoch;
                last_frame_tp = now;
                fps_t0 = now;
                fps_frames = 0;
            }
            double wall_ms = std::chrono::duration<double, std::milli>(now - last_frame_tp).count();
            last_frame_tp = now;

            raw->frames.store(total_frames, std::memory_order_relaxed);
            raw->last_present_ns.store(monotonic_ns(), std::memory_order_relaxed);
            raw->stall_seconds.store(0, std::memory_order_relaxed);
            ++fps_frames;

            // Periodic network diagnostics (counters/peers only, no payloads/credentials).
            static uint64_t last_net_dump_ns = 0;
            uint64_t now_net = monotonic_ns();
            if (now_net - last_net_dump_ns >= 30'000'000'000ull) {
                last_net_dump_ns = now_net;
                if (raw->runtime) raw->runtime->dump_net_diagnostics();
            }

            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - fps_t0).count();
            if (ms >= 500) {
                raw->fps.store(static_cast<float>(fps_frames) * 1000.0f / static_cast<float>(ms),
                               std::memory_order_relaxed);
                fps_frames = 0;
                fps_t0 = now;
            }

            uint64_t cur_thunk_ns = raw->runtime ? raw->runtime->thunk_time_ns() : 0;
            double thunk_ms = static_cast<double>(cur_thunk_ns - last_thunk_ns) / 1e6;
            last_thunk_ns = cur_thunk_ns;

            uint64_t cur_thunks = raw->runtime ? raw->runtime->thunk_calls() : 0;
            uint64_t dthunks = cur_thunks - last_thunks;
            last_thunks = cur_thunks;

            lfs::D3d9FrameStats st = raw->runtime ? raw->runtime->last_frame_stats() : lfs::D3d9FrameStats{};
            if (st.shader_draws > 0) {
                ++frames_3d;
                raw->phase.store(2, std::memory_order_relaxed);
            } else {
                raw->phase.store(1, std::memory_order_relaxed);
            }

            bool should_log = (total_frames == 1) ||
                              (frames_3d >= 1 && frames_3d <= 20) ||
                              (frames_3d > 0 && frames_3d % 30 == 0) ||
                              (wall_ms >= 150.0) ||
                              (total_frames % 60 == 0);
            if (should_log) {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - run_t0).count();
                double guest_cpu_ms = std::max(0.0, wall_ms - thunk_ms);
                double p_ratio = (prev_wall_ms > 1.0) ? (guest_cpu_ms / prev_wall_ms) : 0.0;
                double tex_mb = static_cast<double>(st.tex_vram_bytes) / (1024.0 * 1024.0);
                double rss_mb = read_process_rss_mb();
                int mhz = read_big_core_mhz();
                std::fprintf(stderr,
                    "[TELEM] f=%u(3d=%u) t=%lldms fps=%.1f wall=%.1fms cpu=%.1fms(p=%.2f) thunk=%.1fms(n=%llu) "
                    "gl=%.1fms buf=%.1fKB(%u) link=%.1fms(hit=%u,miss=%u) swap=%.1fms "
                    "draws=%u(sh=%u) fbo=%u tex=%.1fMB rss=%.1fMB mhz=%d\n",
                    total_frames, frames_3d, static_cast<long long>(elapsed),
                    raw->fps.load(std::memory_order_relaxed), wall_ms, guest_cpu_ms, p_ratio, thunk_ms,
                    static_cast<unsigned long long>(dthunks),
                    st.gl_draw_ms, static_cast<double>(st.gl_bufdata_bytes) / 1024.0, st.gl_bufdata_calls,
                    st.gl_link_ms, st.cache_hits, st.cache_misses, st.swap_ms,
                    st.draws, st.shader_draws, st.fbo_switches, tex_mb, rss_mb, mhz);
                std::fflush(stderr);
                LOGI("TELEM f=%u(3d=%u) fps=%.1f wall=%.1fms cpu=%.1fms(p=%.2f) gl=%.1fms buf=%.0fKB link=%.1fms(h=%u/m=%u) swap=%.1fms sh=%u tex=%.0fMB rss=%.0fMB mhz=%d",
                     total_frames, frames_3d, raw->fps.load(std::memory_order_relaxed),
                     wall_ms, guest_cpu_ms, p_ratio, st.gl_draw_ms,
                     static_cast<double>(st.gl_bufdata_bytes) / 1024.0,
                     st.gl_link_ms, st.cache_hits, st.cache_misses, st.swap_ms,
                     st.shader_draws, tex_mb, rss_mb, mhz);
            }
            prev_wall_ms = wall_ms;
        };
        plat.init_audio = [raw](uint32_t rate, uint32_t /*ch*/) {
            return raw->audio.start(rate, [raw](int16_t* out, size_t frames) {
                if (raw->runtime) raw->runtime->mix_audio(out, frames);
            });
        };
        plat.on_message_box = [raw, &exit_reason](const std::string& cap, const std::string& txt, uint32_t flags) -> int {
            exit_reason = txt;
            if (raw->stop_requested.load(std::memory_order_relaxed)) return 1;
            return notify_java_message_box(cap.empty() ? "Live for Speed" : cap, txt, flags);
        };
        plat.on_process_exit = [raw](uint32_t code) {
            raw->exit_code.store(code, std::memory_order_relaxed);
        };

        auto pause_barrier = [raw]() {
            LOGI("Entering safe-point suspend barrier");
            std::fprintf(stderr, "[LIFECYCLE] Entering safe-point suspend barrier\n");
            std::fflush(stderr);

            if (raw->runtime) raw->runtime->set_clock_paused(true);
            raw->audio.pause();

            bool detached_now = false;
            {
                std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
                if (!raw->surface_alive.load(std::memory_order_acquire) && raw->egl_surf != EGL_NO_SURFACE) {
                    raw->detach_egl_surface_locked();
                    detached_now = true;
                }
            }
            if (detached_now) {
                std::lock_guard<std::mutex> clk(raw->ctrl_mtx);
                raw->want_detach_egl = false;
                raw->surface_detached_ack = true;
                raw->ctrl_cv.notify_all();
            }

            for (;;) {
                bool need_detach = false;
                bool need_attach = false;
                bool should_resume = false;
                bool should_stop = false;
                {
                    std::unique_lock<std::mutex> lk(raw->ctrl_mtx);
                    raw->in_pause_barrier = true;
                    raw->ctrl_cv.notify_all();
                    raw->ctrl_cv.wait(lk, [raw]() {
                        if (raw->stop_requested.load(std::memory_order_acquire)) return true;
                        if (raw->want_detach_egl) return true;
                        if (!raw->suspended && raw->surface_alive.load(std::memory_order_acquire)) return true;
                        return false;
                    });
                    should_stop = raw->stop_requested.load(std::memory_order_acquire);
                    if (raw->want_detach_egl) {
                        raw->want_detach_egl = false;
                        need_detach = true;
                    } else if (!should_stop && !raw->suspended && raw->surface_alive.load(std::memory_order_acquire)) {
                        need_attach = raw->want_attach_egl;
                        raw->want_attach_egl = false;
                        should_resume = true;
                    }
                }

                if (should_stop) {
                    std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
                    raw->in_pause_barrier = false;
                    raw->ctrl_cv.notify_all();
                    return;
                }

                if (need_detach) {
                    {
                        std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
                        raw->detach_egl_surface_locked();
                    }
                    std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
                    raw->surface_detached_ack = true;
                    raw->ctrl_cv.notify_all();
                    continue;
                }

                if (should_resume) {
                    bool egl_ok = true;
                    if (need_attach) {
                        std::lock_guard<std::mutex> egl_lk(raw->egl_mtx);
                        egl_ok = raw->reattach_egl_surface_locked();
                    }
                    if (!egl_ok) {
                        if (raw->egl_context_lost.load(std::memory_order_acquire)) {
                            LOGE("EGL context lost while suspended; stopping session cleanly");
                            std::fprintf(stderr, "[LIFECYCLE] EGL_CONTEXT_LOST on resume -> clean stop\n");
                            raw->stop_requested.store(true, std::memory_order_release);
                            if (raw->runtime) raw->runtime->request_stop();
                            std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
                            raw->in_pause_barrier = false;
                            raw->ctrl_cv.notify_all();
                            return;
                        }
                        // Transient surface creation failure: stay safely parked until a new surface arrives.
                        {
                            std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
                            raw->suspended = true;
                        }
                        raw->surface_alive.store(false, std::memory_order_release);
                        raw->suspended_atomic.store(true, std::memory_order_release);
                        continue;
                    }

                    {
                        std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
                        if (raw->suspended || raw->want_detach_egl) continue;
                        raw->in_pause_barrier = false;
                        raw->ctrl_cv.notify_all();
                    }

                    raw->resume_epoch.fetch_add(1, std::memory_order_release);
                    raw->last_present_ns.store(monotonic_ns(), std::memory_order_relaxed);
                    raw->stall_seconds.store(0, std::memory_order_relaxed);
                    if (raw->runtime) raw->runtime->set_clock_paused(false);
                    raw->audio.resume();
                    LOGI("Resumed from safe-point suspend barrier");
                    std::fprintf(stderr, "[LIFECYCLE] Resumed from suspend barrier\n");
                    std::fflush(stderr);
                    return;
                }
            }
        };

        if (raw->runtime->init(plat, "C:\\LFS\\LFS.exe") &&
            raw->runtime->load_game(game_dir + "/LFS.exe")) {
            raw->runtime->set_pause_barrier(pause_barrier);
            if (raw->suspended_atomic.load(std::memory_order_acquire)) {
                raw->runtime->request_pause(true);
            }
            raw->runtime->run();
        } else {
            exit_reason = "Failed to initialize or load LFS.exe";
            LOGE("Failed to initialize/load LFS.exe from %s", game_dir.c_str());
        }

        raw->running.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(raw->ctrl_mtx);
            raw->surface_detached_ack = true;
            raw->ctrl_cv.notify_all();
        }
        raw->wd_cv.notify_all();
        raw->audio.stop();
        raw->runtime->shutdown();
        // Join the watchdog only after the runtime is gone: the watchdog takes
        // shared lifecycle locks (try_lock) and must never race with shutdown().
        if (raw->watchdog_thread.joinable()) raw->watchdog_thread.join();
        raw->shutdown_egl();
        std::fflush(stderr);
        LOGI("LFS runtime thread exited cleanly (code=%u, frames=%u)",
             raw->exit_code.load(), raw->frames.load());

        if (!raw->stop_requested.load(std::memory_order_relaxed)) {
            notify_java_exit(raw->exit_code.load(), exit_reason);
        }
    });

    {
        std::lock_guard<std::mutex> lock(g_mtx);
        g_session = owner;
    }
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeIsRunning(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return (sess && sess->running.load(std::memory_order_acquire)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeIsSuspended(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return (sess && sess->running.load(std::memory_order_acquire) &&
            sess->suspended_atomic.load(std::memory_order_acquire)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeSuspend(JNIEnv*, jclass) {
    // Pause guest CPU, monotonic clock, and AAudio without killing the session or EGL context.
    auto sess = acquire_session();
    if (!sess || !sess->running.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(sess->ctrl_mtx);
        sess->suspended = true;
    }
    sess->suspended_atomic.store(true, std::memory_order_release);
    if (sess->runtime) sess->runtime->request_pause(true);
    sess->audio.pause();
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeResume(JNIEnv*, jclass) {
    // Resume when the existing Surface was never destroyed (e.g., overlay / notification shade).
    auto sess = acquire_session();
    if (!sess || !sess->running.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(sess->ctrl_mtx);
        sess->suspended = false;
    }
    sess->suspended_atomic.store(false, std::memory_order_release);
    if (sess->runtime) sess->runtime->request_pause(false);
    sess->ctrl_cv.notify_all();
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeDetachSurface(JNIEnv*, jclass) {
    // Called synchronously from SurfaceHolder.surfaceDestroyed() on UI thread:
    // pauses guest CPU and detaches EGLSurface (preserving EGLContext & all GLES resources!)
    // without stopping the game session.
    auto sess = acquire_session();
    if (!sess || !sess->running.load(std::memory_order_acquire)) return;

    bool has_active_egl_surf = false;
    {
        std::lock_guard<std::mutex> egl_lk(sess->egl_mtx);
        sess->surface_alive.store(false, std::memory_order_release);
        if (sess->pending_window) {
            ANativeWindow_release(sess->pending_window);
            sess->pending_window = nullptr;
        }
        has_active_egl_surf = (sess->egl_surf != EGL_NO_SURFACE);
    }

    {
        std::lock_guard<std::mutex> lk(sess->ctrl_mtx);
        sess->suspended = true;
        sess->want_attach_egl = false;
        sess->want_detach_egl = has_active_egl_surf;
        sess->surface_detached_ack = !has_active_egl_surf;
    }
    sess->suspended_atomic.store(true, std::memory_order_release);
    if (sess->runtime) sess->runtime->request_pause(true);
    sess->audio.pause();
    sess->ctrl_cv.notify_all();

    if (has_active_egl_surf) {
        // Wait briefly (bounded, well below ANR threshold) for game_thread to unbind & destroy
        // the dying EGLSurface before SurfaceHolder.surfaceDestroyed() returns.
        if (sess->runtime) sess->runtime->wait_until_paused(350);
        std::unique_lock<std::mutex> lk(sess->ctrl_mtx);
        sess->ctrl_cv.wait_for(lk, std::chrono::milliseconds(350), [&]() {
            return sess->surface_detached_ack ||
                   !sess->running.load(std::memory_order_acquire) ||
                   sess->stop_requested.load(std::memory_order_acquire);
        });
    }
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeAttachSurfaceAndResume(JNIEnv* env, jclass, jobject surface) {
    auto sess = acquire_session();
    if (!sess || !sess->running.load(std::memory_order_acquire) ||
        sess->egl_context_lost.load(std::memory_order_acquire)) {
        return JNI_FALSE;
    }
    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (!win) {
        LOGE("nativeAttachSurfaceAndResume: ANativeWindow_fromSurface failed");
        return JNI_FALSE;
    }

    {
        std::lock_guard<std::mutex> egl_lk(sess->egl_mtx);
        if (sess->pending_window) {
            ANativeWindow_release(sess->pending_window);
        }
        sess->pending_window = win;
        sess->surface_alive.store(true, std::memory_order_release);
    }

    {
        std::lock_guard<std::mutex> lk(sess->ctrl_mtx);
        sess->want_detach_egl = false;
        sess->want_attach_egl = true;
        sess->suspended = false;
    }
    sess->suspended_atomic.store(false, std::memory_order_release);
    if (sess->runtime) sess->runtime->request_pause(false);
    sess->ctrl_cv.notify_all();
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeStop(JNIEnv*, jclass) {
    // Serialize with nativeStart for the whole teardown (joins included). The UI
    // thread never waits here: input/telemetry calls only hold g_mtx briefly.
    std::lock_guard<std::mutex> lifecycle(g_lifecycle_mtx);
    std::shared_ptr<AndroidSession> sess;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        sess = std::exchange(g_session, nullptr);
    }
    if (sess) {
        {
            std::lock_guard<std::mutex> egl_lk(sess->egl_mtx);
            sess->surface_alive.store(false, std::memory_order_release);
        }
        sess->stop_requested.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(sess->ctrl_mtx);
            sess->suspended = false;
            sess->want_detach_egl = false;
            sess->want_attach_egl = false;
        }
        sess->suspended_atomic.store(false, std::memory_order_release);
        sess->ctrl_cv.notify_all();
        sess->wd_cv.notify_all();
        if (sess->runtime) sess->runtime->request_stop();
        if (sess->game_thread.joinable()) sess->game_thread.join();
        // The game thread joins the watchdog before runtime shutdown; join here
        // only as a fallback for sessions whose game thread never started.
        if (sess->watchdog_thread.joinable()) sess->watchdog_thread.join();
    }
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeUpdateControls(JNIEnv*, jclass,
                                                   jfloat steer, jfloat throttle,
                                                   jfloat brake, jfloat clutch,
                                                   jfloat handbrake, jint buttons) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return;
    lfs::InputState st;
    st.steer = steer;
    st.throttle = throttle;
    st.brake = brake;
    st.clutch = clutch;
    st.handbrake = handbrake;
    st.buttons = static_cast<uint32_t>(buttons);
    sess->runtime->update_input_state(st);
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeMouseEvent(JNIEnv*, jclass,
                                               jint action, jint x, jint y, jint button) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return;
    if (action == 0) sess->runtime->post_mouse_button(button, true, x, y);
    else if (action == 1) sess->runtime->post_mouse_button(button, false, x, y);
    else sess->runtime->post_mouse_move(x, y);
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeKeyEvent(JNIEnv*, jclass,
                                             jint vk, jboolean down, jint char_code) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return;
    sess->runtime->post_key_event(static_cast<uint8_t>(vk & 0xFF),
                                  down == JNI_TRUE,
                                  static_cast<uint32_t>(char_code));
}

JNIEXPORT jfloat JNICALL
Java_com_lfsandroid_LfsNative_nativeGetFps(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return sess ? sess->fps.load(std::memory_order_relaxed) : 0.0f;
}

JNIEXPORT jint JNICALL
Java_com_lfsandroid_LfsNative_nativeGetFrames(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return sess ? static_cast<jint>(sess->frames.load(std::memory_order_relaxed)) : 0;
}

JNIEXPORT jint JNICALL
Java_com_lfsandroid_LfsNative_nativeGetStallSeconds(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return sess ? static_cast<jint>(sess->stall_seconds.load(std::memory_order_relaxed)) : 0;
}

JNIEXPORT jint JNICALL
Java_com_lfsandroid_LfsNative_nativeGetPhase(JNIEnv*, jclass) {
    auto sess = acquire_session();
    return sess ? static_cast<jint>(sess->phase.load(std::memory_order_relaxed)) : 0;
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeIsDrivingMode(JNIEnv*, jclass) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return JNI_FALSE;
    return sess->runtime->is_driving_active() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeHasActiveRemoteConnection(JNIEnv*, jclass) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return JNI_FALSE;
    return sess->runtime->has_active_remote_connection() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jfloat JNICALL
Java_com_lfsandroid_LfsNative_nativeGetSpeedKmh(JNIEnv*, jclass) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return 0.0f;
    return sess->runtime->car_telemetry().speed_ms * 3.6f;
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeInstallCrashHandler(JNIEnv* env, jclass, jstring j_dir) {
    std::string dir = jstr_to_cpp(env, j_dir);
    if (!dir.empty()) lfs_android::install_crash_handler(dir);
}

JNIEXPORT jint JNICALL
Java_com_lfsandroid_LfsNative_nativeGetGear(JNIEnv*, jclass) {
    auto sess = acquire_session();
    if (!sess || !sess->runtime) return 1;
    return static_cast<jint>(sess->runtime->car_telemetry().gear);
}

} // extern "C"
