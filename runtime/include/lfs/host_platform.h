#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace lfs {

// Platform callbacks supplied by Linux headless/SDL runner or Android JNI/SurfaceView
struct HostPlatform {
    uint32_t screen_width = 960;
    uint32_t screen_height = 540;
    bool cap_large_textures = false; // Drop mip 0 on >=2048 DDS textures (saves VRAM on lower profiles)
    std::string game_dir;       // Path containing LFS.exe and data/
    std::string font_path;      // Path to TTF font for GDI32 rasterization
    std::string cache_dir;      // Writable cache directory (shader cache, etc.)

    // Graphics surface lifecycle (EGL / GLES 3.2)
    std::function<bool(uint32_t w, uint32_t h)> init_gl;
    std::function<void()> swap_buffers;
    std::function<void(uint32_t frame_num)> on_frame_presented;

    // Audio output (PCM 16-bit stereo 44100 Hz)
    std::function<bool(uint32_t sample_rate, uint32_t channels)> init_audio;
    std::function<void(const int16_t* samples, size_t frame_count)> push_audio;

    // Optional URL open / MessageBox / process exit / logging
    std::function<void(const std::string& url)> open_url;
    std::function<int(const std::string& caption, const std::string& text, uint32_t flags)> on_message_box;
    std::function<void(uint32_t exit_code)> on_process_exit;
    std::function<void(int level, const std::string& msg)> log;
};

// Racing input state updated asynchronously by Android touch UI / gyro / gamepad / Linux test harness
struct InputState {
    // Analog axes normalized:
    // steer:    -1.0 (full left) .. +1.0 (full right)
    // throttle:  0.0 .. 1.0
    // brake:     0.0 .. 1.0
    // clutch:    0.0 .. 1.0
    // handbrake: 0.0 .. 1.0
    float steer = 0.0f;
    float throttle = 0.0f;
    float brake = 0.0f;
    float clutch = 0.0f;
    float handbrake = 0.0f;

    // DirectInput wheel button bitmask (matches LFS default wheel bindings):
    // bit 0 (btn 1): handbrake, bit 1 (btn 2): horn,
    // bit 4 (btn 5): shift up,  bit 5 (btn 6): shift down,
    // bit 6 (btn 7): look right, bit 7 (btn 8): look left
    uint32_t buttons = 0;

    // Virtual mouse / menu touch state (in guest client coordinates)
    int32_t mouse_x = 0;
    int32_t mouse_y = 0;
    bool mouse_left = false;
    bool mouse_right = false;

    // Key state bitmap (Win32 VK_ codes 0..255)
    uint8_t vk_down[256] = {};
};

// Live telemetry decoded passively from official LFS OutGauge / OutSim UDP packets
struct CarTelemetry {
    // OutGauge (sent by LFS while in-car on track)
    uint32_t og_time_ms = 0;
    uint32_t og_last_host_ms = 0;
    uint32_t og_packets = 0;
    char car[5] = {};
    uint16_t flags = 0;
    uint8_t gear = 1;       // 0=R, 1=N, 2=1st, 3=2nd, ...
    uint8_t plid = 0;
    float speed_ms = 0.0f;  // m/s (multiply by 3.6 for km/h)
    float rpm = 0.0f;
    float throttle = 0.0f;  // 0..1 as seen by LFS physics
    float brake = 0.0f;     // 0..1 as seen by LFS physics
    float clutch = 0.0f;    // 0..1 as seen by LFS physics

    // OutSim (optional physics coordinates & attitude)
    uint32_t os_time_ms = 0;
    uint32_t os_last_host_ms = 0;
    uint32_t os_packets = 0;
    float pos_x = 0.0f;     // World meters (int32 / 65536.0)
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float vel_x = 0.0f;     // World m/s
    float vel_y = 0.0f;
    float vel_z = 0.0f;
    float heading = 0.0f;   // Radians
    float pitch = 0.0f;
    float roll = 0.0f;
};

} // namespace lfs
