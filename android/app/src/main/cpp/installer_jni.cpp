// JNI binding for the native NSIS installer extractor (see runtime/src/nsis_extract.cpp).
#include "lfs/nsis_extract.h"

#include <android/log.h>
#include <jni.h>

#include <string>

namespace {

std::string ToStd(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return r;
}

}  // namespace

extern "C" {

// Returns "" on success, "CANCELLED" if the listener asked to stop, otherwise an error text.
JNIEXPORT jstring JNICALL Java_com_lfsandroid_InstallerNative_nativeExtract(
    JNIEnv* env, jclass, jstring j_archive, jstring j_dest, jlong min_free, jobject listener) {
    lfs::nsis::Options opt;
    opt.archive_path = ToStd(env, j_archive);
    opt.dest_dir = ToStd(env, j_dest);
    opt.min_free_bytes = min_free > 0 ? uint64_t(min_free) : 0;
    opt.skip_existing = true;
    opt.progress_interval_ms = 250;

    jclass cls = env->GetObjectClass(listener);
    jmethodID mid = env->GetMethodID(cls, "onProgress", "(JJJIILjava/lang/String;)Z");
    env->DeleteLocalRef(cls);
    if (!mid) {
        env->ExceptionClear();
        return env->NewStringUTF("Internal error: listener method not found");
    }
    bool java_failed = false;
    opt.on_progress = [&](const lfs::nsis::Progress& p) {
        jstring cur = env->NewStringUTF(p.current_file ? p.current_file : "");
        jboolean go = env->CallBooleanMethod(
            listener, mid, jlong(p.input_done), jlong(p.input_total), jlong(p.bytes_written),
            jint(p.files_done), jint(p.files_total), cur);
        if (cur) env->DeleteLocalRef(cur);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            java_failed = true;
            return false;
        }
        return go == JNI_TRUE;
    };

    lfs::nsis::Result r = lfs::nsis::Extract(opt);
    if (r.ok) return env->NewStringUTF("");
    if (r.cancelled) return env->NewStringUTF(java_failed ? "Internal error: listener failed" : "CANCELLED");
    __android_log_print(ANDROID_LOG_ERROR, "LfsInstaller", "extract failed: %s", r.error.c_str());
    return env->NewStringUTF(r.error.empty() ? "Unknown error" : r.error.c_str());
}

}  // extern "C"
