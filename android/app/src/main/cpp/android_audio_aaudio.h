#pragma once

#include <aaudio/AAudio.h>
#include <atomic>
#include <cstdint>
#include <functional>

namespace lfs_android {

class AAudioEngine {
public:
    using MixCallback = std::function<void(int16_t* out_stereo, size_t frames)>;

    AAudioEngine() = default;
    ~AAudioEngine() { stop(); }

    bool start(uint32_t sample_rate, MixCallback cb);
    void stop();

private:
    static aaudio_data_callback_result_t on_audio_ready(
        AAudioStream* stream, void* user_data, void* audio_data, int32_t num_frames);

    AAudioStream* stream_ = nullptr;
    MixCallback cb_;
    std::atomic<bool> running_{false};
};

} // namespace lfs_android
