#include "android_audio_aaudio.h"

#include <android/log.h>
#include <chrono>
#include <cstring>
#include <thread>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "LFS-AAudio", __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "LFS-AAudio", __VA_ARGS__)

namespace lfs_android {

aaudio_data_callback_result_t AAudioEngine::on_audio_ready(
    AAudioStream* /*stream*/, void* user_data, void* audio_data, int32_t num_frames) {
    auto* self = static_cast<AAudioEngine*>(user_data);
    auto* out = static_cast<int16_t*>(audio_data);
    if (!self || !self->running_.load(std::memory_order_relaxed) || !self->cb_) {
        std::memset(out, 0, static_cast<size_t>(num_frames) * 2 * sizeof(int16_t));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    self->cb_(out, static_cast<size_t>(num_frames));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

bool AAudioEngine::open_and_start_locked() {
    if (sample_rate_ == 0 || !cb_) return false;

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        ALOGE("Failed to create AAudioStreamBuilder");
        return false;
    }

    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(sample_rate_));
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, &AAudioEngine::on_audio_ready, this);

    aaudio_result_t res = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    if (res != AAUDIO_OK || !stream_) {
        ALOGE("AAudioStreamBuilder_openStream failed: %d", res);
        stream_ = nullptr;
        return false;
    }

    int32_t burst = AAudioStream_getFramesPerBurst(stream_);
    if (burst > 0) {
        AAudioStream_setBufferSizeInFrames(stream_, burst * 2);
    }

    running_.store(true, std::memory_order_release);
    res = AAudioStream_requestStart(stream_);
    if (res != AAUDIO_OK) {
        ALOGE("AAudioStream_requestStart failed: %d", res);
        close_stream_locked();
        return false;
    }

    ALOGI("AAudio started: %d Hz, 2ch, burst=%d", AAudioStream_getSampleRate(stream_), burst);
    return true;
}

void AAudioEngine::close_stream_locked() {
    running_.store(false, std::memory_order_release);
    if (stream_) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
}

bool AAudioEngine::start(uint32_t sample_rate, MixCallback cb) {
    std::lock_guard<std::mutex> lock(mtx_);
    close_stream_locked();
    sample_rate_ = sample_rate;
    cb_ = std::move(cb);
    started_ = true;
    paused_ = false;
    if (!open_and_start_locked()) {
        started_ = false;
        cb_ = nullptr;
        return false;
    }
    return true;
}

void AAudioEngine::pause() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!started_ || paused_) return;
    paused_ = true;
    close_stream_locked();
    ALOGI("AAudio paused (stream closed for background)");
}

bool AAudioEngine::resume() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!started_ || !paused_) return true;
    if (open_and_start_locked()) {
        paused_ = false;
        return true;
    }
    // Brief single retry in case Android audio routing is still settling after unlock/BT switch.
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    if (open_and_start_locked()) {
        paused_ = false;
        return true;
    }
    ALOGE("AAudio resume failed after retry; staying muted until next resume");
    return false;
}

void AAudioEngine::stop() {
    std::lock_guard<std::mutex> lock(mtx_);
    started_ = false;
    paused_ = false;
    close_stream_locked();
    cb_ = nullptr;
}

} // namespace lfs_android
