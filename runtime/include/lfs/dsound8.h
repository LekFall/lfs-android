#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace lfs {

class GuestMemory;
class ThunkTable;
class Win32State;

struct DsBufferObj {
    uint32_t id = 0;
    uint32_t refcount = 1;
    uint32_t guest_va = 0;
    uint32_t guest_pcm_va = 0;
    uint32_t pcm_bytes = 0;
    uint32_t sample_rate = 44100;
    uint32_t channels = 1;
    uint32_t bits_per_sample = 16;
    bool is_primary = false;

    bool playing = false;
    bool looping = false;
    double play_pos_frames = 0.0;
    int32_t volume_mb = 0;     // DirectSound hundredths of dB (-10000..0)
    int32_t pan_mb = 0;        // -10000..+10000
    uint32_t freq_hz = 44100;
};

class DirectSound8Backend {
public:
    DirectSound8Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32);
    ~DirectSound8Backend();

    bool init();
    void shutdown();

    // Mix `frame_count` stereo int16 frames into `out_stereo` (called by AAudio callback or mixer thread)
    void mix_audio(int16_t* out_stereo, size_t frame_count);

private:
    uint32_t build_vtable(const std::string& name,
                          const std::vector<std::tuple<std::string, uint16_t, std::function<void(struct ThunkCall&)>, bool>>& methods);
    uint32_t alloc_com_obj(uint32_t vtable_va, uint32_t host_id);

    GuestMemory& mem_;
    ThunkTable& thunks_;
    Win32State& win32_;

    uint32_t vt_ds8_ = 0;
    uint32_t vt_buf_ = 0;
    uint32_t ds8_obj_va_ = 0;
    uint32_t next_id_ = 1;

    mutable std::mutex mtx_;
    std::unordered_map<uint32_t, std::unique_ptr<DsBufferObj>> buffers_;
    std::vector<float> mix_accum_; // Pre-allocated RT-safe audio mix buffer (no heap alloc in AAudio callback)

    std::atomic<bool> mixer_running_{false};
    std::thread mixer_thread_;
};

} // namespace lfs
