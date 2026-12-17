#pragma once

#include <aaudio/AAudio.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace lfs_android {

class AAudioEngine {
public:
    using MixCallback = std::function<void(int16_t* out_stereo, size_t frames)>;

    AAudioEngine() = default;
    ~AAudioEngine() { stop(); }

    bool start(uint32_t sample_rate, MixCallback cb);
    void pause();
    bool resume();
    void stop();

private:
    bool open_and_start_locked();
    void close_stream_locked();

    static aaudio_data_callback_result_t on_audio_ready(
        AAudioStream* stream, void* user_data, void* audio_data, int32_t num_frames);

    std::mutex mtx_;
    AAudioStream* stream_ = nullptr;
    MixCallback cb_;
    uint32_t sample_rate_ = 0;
    bool started_ = false;
    bool paused_ = false;
    std::atomic<bool> running_{false};
};

} // namespace lfs_android
