#include "android_audio_aaudio.h"
#include "lfs/runtime.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "LFS-JNI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "LFS-JNI", __VA_ARGS__)

namespace {

struct AndroidSession {
    std::unique_ptr<lfs::LfsRuntime> runtime;
    lfs_android::AAudioEngine audio;
    std::thread game_thread;
    std::atomic<bool> running{false};
    std::atomic<float> fps{0.0f};
    std::atomic<uint32_t> frames{0};

    ANativeWindow* window = nullptr;
    EGLDisplay egl_dpy = EGL_NO_DISPLAY;
    EGLSurface egl_surf = EGL_NO_SURFACE;
    EGLContext egl_ctx = EGL_NO_CONTEXT;
    uint32_t render_w = 800;
    uint32_t render_h = 450;

    bool init_egl(uint32_t w, uint32_t h) {
        if (!window) return false;
        ANativeWindow_setBuffersGeometry(window, static_cast<int32_t>(w), static_cast<int32_t>(h), 0);

        egl_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (egl_dpy == EGL_NO_DISPLAY) return false;
        EGLint maj = 0, min = 0;
        if (!eglInitialize(egl_dpy, &maj, &min)) return false;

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
            LOGE("eglChooseConfig failed");
            return false;
        }
        egl_surf = eglCreateWindowSurface(egl_dpy, cfg, window, nullptr);
        if (egl_surf == EGL_NO_SURFACE) {
            LOGE("eglCreateWindowSurface failed");
            return false;
        }
        const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        egl_ctx = eglCreateContext(egl_dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        if (egl_ctx == EGL_NO_CONTEXT) {
            LOGE("eglCreateContext failed");
            return false;
        }
        if (!eglMakeCurrent(egl_dpy, egl_surf, egl_surf, egl_ctx)) {
            LOGE("eglMakeCurrent failed");
            return false;
        }
        // Disable swap interval lock if desired; 1 = smooth 60 Hz vsync on Mali-G57
        eglSwapInterval(egl_dpy, 1);
        std::fprintf(stderr, "[EGL] %d.%d ready (%ux%u) GL=%s Renderer=%s Vendor=%s\n",
                     maj, min, w, h,
                     reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                     reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
                     reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
        LOGI("EGL %d.%d ready (%ux%u) GL=%s Renderer=%s",
             maj, min, w, h, glGetString(GL_VERSION), glGetString(GL_RENDERER));
        return true;
    }

    void shutdown_egl() {
        if (egl_dpy != EGL_NO_DISPLAY) {
            eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (egl_ctx != EGL_NO_CONTEXT) eglDestroyContext(egl_dpy, egl_ctx);
            if (egl_surf != EGL_NO_SURFACE) eglDestroySurface(egl_dpy, egl_surf);
            eglTerminate(egl_dpy);
            egl_dpy = EGL_NO_DISPLAY;
            egl_surf = EGL_NO_SURFACE;
            egl_ctx = EGL_NO_CONTEXT;
        }
    }
};

std::mutex g_mtx;
std::unique_ptr<AndroidSession> g_session;

std::string jstr_to_cpp(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

} // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_lfsandroid_LfsNative_nativeStart(JNIEnv* env, jclass,
                                          jobject surface,
                                          jstring j_game_dir,
                                          jstring j_cache_dir,
                                          jint width,
                                          jint height) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_session && g_session->running.load()) {
        return JNI_FALSE;
    }

    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (!win) {
        LOGE("ANativeWindow_fromSurface failed");
        return JNI_FALSE;
    }

    std::string game_dir = jstr_to_cpp(env, j_game_dir);
    std::string cache_dir = jstr_to_cpp(env, j_cache_dir);

    auto sess = std::make_unique<AndroidSession>();
    sess->window = win;
    sess->render_w = static_cast<uint32_t>(width > 0 ? width : 800);
    sess->render_h = static_cast<uint32_t>(height > 0 ? height : 450);
    sess->runtime = std::make_unique<lfs::LfsRuntime>();
    sess->running.store(true);

    AndroidSession* raw = sess.get();
    sess->game_thread = std::thread([raw, game_dir, cache_dir]() {
        // Persist all native stderr diagnostics to <cache_dir>/lfs_runtime.log for 1-tap in-app export
        std::string log_path = cache_dir + "/lfs_runtime.log";
        std::FILE* log_fp = std::freopen(log_path.c_str(), "w", stderr);
        if (log_fp) {
            std::setvbuf(stderr, nullptr, _IOLBF, 0);
        }
        std::fprintf(stderr, "=== LFS-Android Native Runtime Log ===\n");
        std::fprintf(stderr, "GameDir: %s\nResolution: %ux%u\n",
                     game_dir.c_str(), raw->render_w, raw->render_h);
        LOGI("Starting LFS runtime thread (dir=%s, %ux%u, log=%s)",
             game_dir.c_str(), raw->render_w, raw->render_h, log_path.c_str());

        auto fps_t0 = std::chrono::steady_clock::now();
        uint32_t fps_frames = 0;

        lfs::HostPlatform plat;
        plat.screen_width = raw->render_w;
        plat.screen_height = raw->render_h;
        plat.game_dir = game_dir;
        plat.cache_dir = cache_dir;
        plat.font_path = "/system/fonts/Roboto-Regular.ttf";

        plat.init_gl = [raw](uint32_t w, uint32_t h) {
            return raw->init_egl(w, h);
        };
        plat.swap_buffers = [raw]() {
            if (raw->egl_dpy != EGL_NO_DISPLAY && raw->egl_surf != EGL_NO_SURFACE) {
                eglSwapBuffers(raw->egl_dpy, raw->egl_surf);
            }
        };
        plat.on_frame_presented = [raw, &fps_t0, &fps_frames](uint32_t total_frames) {
            raw->frames.store(total_frames, std::memory_order_relaxed);
            ++fps_frames;
            auto now = std::chrono::steady_clock::now();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - fps_t0).count();
            if (ms >= 500) {
                raw->fps.store(static_cast<float>(fps_frames) * 1000.0f / static_cast<float>(ms),
                               std::memory_order_relaxed);
                fps_frames = 0;
                fps_t0 = now;
            }
        };
        plat.init_audio = [raw](uint32_t rate, uint32_t /*ch*/) {
            return raw->audio.start(rate, [raw](int16_t* out, size_t frames) {
                if (raw->runtime) raw->runtime->mix_audio(out, frames);
            });
        };

        if (raw->runtime->init(plat, "C:\\LFS\\LFS.exe") &&
            raw->runtime->load_game(game_dir + "/LFS.exe")) {
            raw->runtime->run();
        } else {
            LOGE("Failed to initialize/load LFS.exe from %s", game_dir.c_str());
        }

        raw->audio.stop();
        raw->runtime->shutdown();
        raw->shutdown_egl();
        if (raw->window) {
            ANativeWindow_release(raw->window);
            raw->window = nullptr;
        }
        raw->running.store(false);
        LOGI("LFS runtime thread exited cleanly");
    });

    g_session = std::move(sess);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeStop(JNIEnv*, jclass) {
    std::unique_ptr<AndroidSession> sess;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        sess = std::move(g_session);
    }
    if (sess) {
        if (sess->runtime) sess->runtime->request_stop();
        if (sess->game_thread.joinable()) sess->game_thread.join();
    }
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeUpdateControls(JNIEnv*, jclass,
                                                   jfloat steer, jfloat throttle,
                                                   jfloat brake, jfloat clutch,
                                                   jfloat handbrake, jint buttons) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (!g_session || !g_session->runtime) return;
    lfs::InputState st;
    st.steer = steer;
    st.throttle = throttle;
    st.brake = brake;
    st.clutch = clutch;
    st.handbrake = handbrake;
    st.buttons = static_cast<uint32_t>(buttons);
    g_session->runtime->update_input_state(st);
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeMouseEvent(JNIEnv*, jclass,
                                               jint action, jint x, jint y, jint button) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (!g_session || !g_session->runtime) return;
    if (action == 0) g_session->runtime->post_mouse_button(button, true, x, y);
    else if (action == 1) g_session->runtime->post_mouse_button(button, false, x, y);
    else g_session->runtime->post_mouse_move(x, y);
}

JNIEXPORT void JNICALL
Java_com_lfsandroid_LfsNative_nativeKeyEvent(JNIEnv*, jclass,
                                             jint vk, jboolean down, jint char_code) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (!g_session || !g_session->runtime) return;
    g_session->runtime->post_key_event(static_cast<uint8_t>(vk & 0xFF),
                                       down == JNI_TRUE,
                                       static_cast<uint32_t>(char_code));
}

JNIEXPORT jfloat JNICALL
Java_com_lfsandroid_LfsNative_nativeGetFps(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mtx);
    return g_session ? g_session->fps.load(std::memory_order_relaxed) : 0.0f;
}

JNIEXPORT jint JNICALL
Java_com_lfsandroid_LfsNative_nativeGetFrames(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mtx);
    return g_session ? static_cast<jint>(g_session->frames.load(std::memory_order_relaxed)) : 0;
}

} // extern "C"
