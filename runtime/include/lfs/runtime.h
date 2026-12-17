#pragma once

#include "lfs/d3d9.h"
#include "lfs/host_platform.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>

namespace lfs {

class CpuContext;
class D3d9Backend;
class DirectInput8Backend;
class DirectSound8Backend;
class GuestMemory;
class ThunkTable;
class Win32State;

class LfsRuntime {
public:
    LfsRuntime();
    ~LfsRuntime();

    bool init(const HostPlatform& platform, const std::string& cmdline = "");
    bool load_game(const std::string& lfs_exe_path);

    // Run LFS.exe main loop on calling thread (MUST be called on the thread owning the EGL context!)
    bool run();
    void request_stop();
    void shutdown();

    // Cooperative safe-point suspend/resume (for background mode).
    void set_pause_barrier(std::function<void()> on_pause_barrier);
    void request_pause(bool paused);
    bool wait_until_paused(uint32_t timeout_ms);
    bool is_paused() const;
    void set_clock_paused(bool paused);

    // Thread-safe input & audio APIs for Android JNI / Linux test harness
    void update_input_state(const InputState& state);
    void post_key_event(uint8_t vk, bool down, uint32_t char_code = 0);
    void post_mouse_move(int32_t x, int32_t y);
    void post_mouse_button(int button, bool down, int32_t x, int32_t y);
    void mix_audio(int16_t* out_stereo, size_t frame_count);

    uint32_t frames_presented() const;
    uint64_t shader_draws() const;
    uint64_t thunk_calls() const;
    uint64_t thunk_time_ns() const;
    std::string last_thunk_name() const;
    uint32_t cur_frame_draws() const;
    uint32_t last_vs_id() const;
    uint32_t last_ps_id() const;
    uint64_t tex_vram_bytes() const;
    D3d9FrameStats last_frame_stats() const;
    bool is_driving_active() const;
    bool cursor_visible() const;
    bool has_active_remote_connection() const;
    CarTelemetry car_telemetry() const;
    // Prints Winsock counters/peers/recent events (never payloads or credentials).
    void dump_net_diagnostics();

private:
    // Shared/exclusive: telemetry/input callers take shared (they only read the
    // pointer set), shutdown() takes exclusive, so no reader ever touches a
    // partially-destroyed backend and shutdown() is not starved.
    mutable std::shared_timed_mutex lifecycle_mtx_;
    std::unique_ptr<GuestMemory> mem_;
    std::unique_ptr<ThunkTable> thunks_;
    std::unique_ptr<Win32State> win32_;
    std::unique_ptr<D3d9Backend> d3d9_;
    std::unique_ptr<DirectInput8Backend> dinput8_;
    std::unique_ptr<DirectSound8Backend> dsound8_;
    std::unique_ptr<CpuContext> main_cpu_;

    uint32_t entry_point_va_ = 0;
    uint32_t peb_base_ = 0;
    std::atomic<bool> initialized_{false};
};

} // namespace lfs
