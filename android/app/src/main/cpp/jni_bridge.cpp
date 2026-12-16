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
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<float> fps{0.0f};
    std::atomic<uint32_t> frames{0};
    std::atomic<uint32_t> exit_code{0};

    ANativeWindow* window = nullptr;
    EGLDisplay egl_dpy = EGL_NO_DISPLAY;
    EGLSurface egl_surf = EGL_NO_SURFACE;
    EGLContext egl_ctx = EGL_NO_CONTEXT;
    uint32_t render_w = 854;
    uint32_t render_h = 480;
    bool egl_initialized = false;

    bool init_egl(uint32_t w, uint32_t h) {
        if (egl_initialized) {
            if (w != render_w || h != render_h) {
                render_w = w;
                render_h = h;
                if (window) {
                    ANativeWindow_setBuffersGeometry(window, static_cast<int32_t>(w), static_cast<int32_t>(h), 0);
                }
            }
            return true;
        }
        if (!window) return false;
        render_w = w;
        render_h = h;
        ANativeWindow_setBuffersGeometry(window, static_cast<int32_t>(w), static_cast<int32_t>(h), 0);

        egl_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (egl_dpy == EGL_NO_DISPLAY) {
            std::fprintf(stderr, "[EGL] eglGetDisplay failed\n");
            return false;
        }
        EGLint maj = 0, min = 0;
        if (!eglInitialize(egl_dpy, &maj, &min)) {
            std::fprintf(stderr, "[EGL] eglInitialize failed: 0x%x\n", eglGetError());
            return false;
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
            return false;
        }
        egl_surf = eglCreateWindowSurface(egl_dpy, cfg, window, nullptr);
        if (egl_surf == EGL_NO_SURFACE) {
            std::fprintf(stderr, "[EGL] eglCreateWindowSurface failed: 0x%x\n", eglGetError());
            LOGE("eglCreateWindowSurface failed");
            return false;
        }
        const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        egl_ctx = eglCreateContext(egl_dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        if (egl_ctx == EGL_NO_CONTEXT) {
            std::fprintf(stderr, "[EGL] eglCreateContext failed: 0x%x\n", eglGetError());
            LOGE("eglCreateContext failed");
            return false;
        }
        if (!eglMakeCurrent(egl_dpy, egl_surf, egl_surf, egl_ctx)) {
            std::fprintf(stderr, "[EGL] eglMakeCurrent failed: 0x%x\n", eglGetError());
            LOGE("eglMakeCurrent failed");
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

        egl_initialized = true;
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
        egl_initialized = false;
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
    sess->render_w = static_cast<uint32_t>(width > 0 ? width : 854);
    sess->render_h = static_cast<uint32_t>(height > 0 ? height : 480);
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
        std::fprintf(stderr, "=== LFS-Android Native Runtime Log (v0.1.0-alpha.3) ===\n");
        std::fprintf(stderr, "GameDir: %s\nRequested Resolution: %ux%u\n",
                     game_dir.c_str(), raw->render_w, raw->render_h);
        LOGI("Starting LFS runtime thread (dir=%s, %ux%u, log=%s)",
             game_dir.c_str(), raw->render_w, raw->render_h, log_path.c_str());

        // Pre-initialize EGL early so GPU/EGL/GLES parameters are always logged in diagnostics
        // even if LFS exits prior to CreateDevice.
        raw->init_egl(raw->render_w, raw->render_h);

        auto fps_t0 = std::chrono::steady_clock::now();
        uint32_t fps_frames = 0;
        std::string exit_reason = "LFS exited";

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
        auto run_t0 = std::chrono::steady_clock::now();
        plat.on_frame_presented = [raw, &fps_t0, &fps_frames, run_t0](uint32_t total_frames) {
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
            if (total_frames == 1 || (total_frames % 200 == 0)) {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - run_t0).count();
                uint64_t sd = raw->runtime ? raw->runtime->shader_draws() : 0;
                std::fprintf(stderr, "[RUNTIME] Frame %u | elapsed=%lldms | fps=%.1f | shader_draws=%llu\n",
                             total_frames, static_cast<long long>(elapsed),
                             raw->fps.load(std::memory_order_relaxed),
                             static_cast<unsigned long long>(sd));
            }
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

        if (raw->runtime->init(plat, "C:\\LFS\\LFS.exe") &&
            raw->runtime->load_game(game_dir + "/LFS.exe")) {
            raw->runtime->run();
        } else {
            exit_reason = "Failed to initialize or load LFS.exe";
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
        std::fflush(stderr);
        LOGI("LFS runtime thread exited cleanly (code=%u, frames=%u)",
             raw->exit_code.load(), raw->frames.load());

        if (!raw->stop_requested.load(std::memory_order_relaxed)) {
            notify_java_exit(raw->exit_code.load(), exit_reason);
        }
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
        sess->stop_requested.store(true, std::memory_order_relaxed);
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
