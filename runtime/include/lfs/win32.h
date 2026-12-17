#pragma once

#include "lfs/host_platform.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lfs {

class CpuContext;
class GuestMemory;
class ThunkTable;

struct Win32Msg {
    uint32_t hwnd = 0;
    uint32_t message = 0;
    uint32_t wparam = 0;
    uint32_t lparam = 0;
    uint32_t time = 0;
    int32_t pt_x = 0;
    int32_t pt_y = 0;
};

struct Win32Window {
    uint32_t hwnd = 0;
    std::string class_name;
    std::string title;
    uint32_t wndproc = 0;
    uint32_t style = 0;
    uint32_t ex_style = 0;
    int32_t x = 0, y = 0;
    int32_t width = 960, height = 540;
    uint32_t userdata = 0;
    bool visible = true;
};

enum class HandleKind {
    None,
    File,
    Event,
    Thread,
    Find,
    RegKey,
    Module,
};

struct Win32File {
    int fd = -1;
    std::string host_path;
    bool is_std = false;
};

struct Win32Event {
    std::mutex mtx;
    std::condition_variable cv;
    bool manual_reset = false;
    bool signaled = false;
};

struct Win32Thread {
    uint32_t tid = 0;
    uint32_t entry_fn = 0;
    uint32_t param = 0;
    int stack_slot = -1;
    uint32_t stack_top = 0;
    uint32_t teb_base = 0;
    bool suspended = false;
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    std::atomic<uint32_t> exit_code{0};
    std::mutex start_mtx;
    std::condition_variable start_cv;
    std::thread host_thread;
    std::unique_ptr<CpuContext> cpu;
};

struct Win32Find {
    std::vector<std::filesystem::directory_entry> entries;
    size_t index = 0;
};

struct Win32Handle {
    HandleKind kind = HandleKind::None;
    std::shared_ptr<Win32File> file;
    std::shared_ptr<Win32Event> event;
    std::shared_ptr<Win32Thread> thread;
    std::shared_ptr<Win32Find> find;
    std::string reg_path;
};

// GDI objects
enum class GdiObjKind { None, Bitmap, Font, Brush, Pen, DC };

struct GdiBitmap {
    int width = 1;
    int height = 1;
    int bpp = 32;
    std::vector<uint32_t> pixels; // ARGB8888 (0xAARRGGBB), top-down
};

struct GdiFont {
    int height = 16;
    int weight = 400;
    bool italic = false;
    std::string face;
};

struct GdiDC {
    uint32_t selected_bitmap = 0;
    uint32_t selected_font = 0;
    uint32_t selected_brush = 0;
    uint32_t text_color = 0x00FFFFFF; // COLORREF (0x00BBGGRR)
    uint32_t bk_color = 0x00000000;
    int bk_mode = 2; // OPAQUE
};

struct GdiObject {
    GdiObjKind kind = GdiObjKind::None;
    std::shared_ptr<GdiBitmap> bitmap;
    std::shared_ptr<GdiFont> font;
    uint32_t brush_color = 0;
    std::shared_ptr<GdiDC> dc;
};

// Dynamic DLL resolver callback (used for D3D9.dll, D3DX9_43.dll, etc.)
using DynamicProcResolver = std::function<uint32_t(const std::string& dll_upper, const std::string& proc_name)>;

class Win32State {
public:
    Win32State(GuestMemory& mem, ThunkTable& thunks, const HostPlatform& platform);
    ~Win32State();

    bool init(uint32_t peb_base, uint32_t image_base, const std::string& cmdline);
    void shutdown();

    void register_all_thunks();
    void set_dynamic_resolver(DynamicProcResolver resolver) { dyn_resolver_ = std::move(resolver); }

    // Path helpers (Windows path -> case-insensitive host path inside game_dir)
    std::string resolve_path(const std::string& win_path, bool for_write = false) const;
    std::string current_dir_win() const;
    bool set_current_dir(const std::string& win_path);

    // Handle management
    uint32_t alloc_handle(Win32Handle h);
    Win32Handle* get_handle(uint32_t handle);
    bool close_handle(uint32_t handle);

    // Monotonic timer (ms since runtime start); freezes while suspended
    uint32_t get_tick_ms() const;
    uint64_t guest_now_ns() const;
    void set_clock_paused(bool paused);
    void set_worker_threads_paused(bool paused);

    // Input & message queue (thread-safe, called from Android UI / Linux harness)
    void post_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam);
    void post_key_event(uint8_t vk, bool down, uint32_t char_code = 0);
    void post_mouse_move(int32_t x, int32_t y);
    void post_mouse_button(int button, bool down, int32_t x, int32_t y);
    void post_quit();

    void update_input_state(const InputState& st);
    InputState get_input_state() const;

    // Live driving state & passive OutGauge/OutSim telemetry
    bool cursor_visible() const { return cursor_visible_.load(std::memory_order_relaxed); }
    void notify_frame_presented(uint32_t frame) { cur_frame_.store(frame, std::memory_order_relaxed); }
    bool is_driving_active() const;
    CarTelemetry get_car_telemetry() const;
    bool has_active_remote_connection() const;
    void poll_wsa_events(int timeout_ms = 0, uint32_t filter_event = 0);
    uint32_t wait_for_handles(const uint32_t* handles, uint32_t count, bool wait_all, uint32_t timeout_ms);
    bool consume_telemetry_udp(uint32_t ip_be, uint16_t port_host, const void* buf, size_t len);

    uint32_t main_hwnd() const { return main_hwnd_; }
    uint32_t peb_base() const { return peb_base_; }
    uint32_t image_base() const { return image_base_; }
    const HostPlatform& platform() const { return platform_; }
    GuestMemory& mem() { return mem_; }
    ThunkTable& thunks() { return thunks_; }

    // Per-thread Win32 last error
    uint32_t get_last_error(uint32_t tid) const;
    void set_last_error(uint32_t tid, uint32_t err);

    // TLS management
    uint32_t tls_alloc();
    bool tls_set(uint32_t tid, uint32_t idx, uint32_t val);
    uint32_t tls_get(uint32_t tid, uint32_t idx) const;

    // GDI font rendering init
    bool init_gdi_font(const std::string& ttf_path);

    // Internal registration helpers split across cpp files
    void register_kernel32();
    void register_user32();
    void register_gdi32();
    void register_misc();

    // Shared internal state accessed by the 4 win32_*.cpp modules
    GuestMemory& mem_;
    ThunkTable& thunks_;
    HostPlatform platform_;
    DynamicProcResolver dyn_resolver_;

    uint32_t peb_base_ = 0;
    uint32_t image_base_ = 0;
    uint32_t cmdline_a_addr_ = 0;
    uint32_t env_a_addr_ = 0;
    uint32_t env_w_addr_ = 0;
    uint64_t start_time_ns_ = 0;
    std::atomic<uint64_t> clock_frozen_at_ns_{0};
    std::atomic<uint64_t> clock_paused_total_ns_{0};
    std::atomic<bool> workers_paused_{false};

    mutable std::mutex mtx_;
    std::string cwd_host_;
    uint32_t next_handle_ = 0x100;
    std::unordered_map<uint32_t, Win32Handle> handles_;

    // Loaded DLLs (pseudo-HMODULE -> normalized DLL name)
    uint32_t next_hmodule_ = 0x70000000;
    std::unordered_map<uint32_t, std::string> loaded_modules_;
    std::unordered_map<std::string, uint32_t> modules_by_name_;

    // Threads
    uint32_t next_tid_ = 2;
    std::vector<std::shared_ptr<Win32Thread>> threads_;
    std::atomic<bool> has_worker_threads_{false};

    // TLS + LastError
    uint32_t next_tls_ = 0;
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, uint32_t>> tls_values_;
    std::unordered_map<uint32_t, uint32_t> last_errors_;

    // Critical sections (guest CS addr -> host recursive_mutex)
    std::unordered_map<uint32_t, std::unique_ptr<std::recursive_mutex>> crit_secs_;

    // Atoms
    uint16_t next_atom_ = 0xC000;
    std::unordered_map<uint16_t, std::string> atoms_;

    // Windows & messages
    std::unordered_map<std::string, uint32_t> window_classes_; // class name -> wndproc
    std::unordered_map<uint32_t, Win32Window> windows_;
    uint32_t next_hwnd_ = 0x00010000;
    uint32_t main_hwnd_ = 0;
    std::deque<Win32Msg> msg_queue_;
    std::string clipboard_text_;
    int cursor_show_count_ = 0;
    std::atomic<bool> cursor_visible_{true};

    // Input state
    mutable std::mutex input_mtx_;
    InputState input_;

    // Passive OutGauge / OutSim telemetry (thread-safe)
    mutable std::mutex telem_mtx_;
    CarTelemetry car_telem_;
    std::atomic<uint32_t> cur_frame_{0};
    uint32_t og_last_frame_ = 0;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint16_t>> socket_peers_; // guest SOCKET -> (ip_be, port_host)

    // GDI objects + TrueType font data
    uint32_t next_gdi_ = 0x00200000;
    std::unordered_map<uint32_t, GdiObject> gdi_objects_;
    std::vector<uint8_t> ttf_data_;
    bool ttf_loaded_ = false;
    void* stb_font_info_ = nullptr; // stbtt_fontinfo*

    // Winsock sockets (guest SOCKET -> host fd & Microsoft Winsock2 event state)
    struct WsaSocket {
        int fd = -1;
        int sock_type = 1; // SOCK_STREAM(1) or SOCK_DGRAM(2)
        bool non_blocking = false;
        bool listening = false;
        bool connect_pending = false;
        bool connected = false;
        bool close_reported = false;
        bool read_armed = true;
        bool write_armed = false;
        bool accept_armed = true;
        uint32_t event_handle = 0;       // WSAEventSelect event object (guest HANDLE)
        uint32_t event_mask = 0;         // requested lNetworkEvents mask
        uint32_t latched_events = 0;     // latched FD_* mask (masked by event_mask)
        int32_t latched_errors[10] = {}; // Winsock error codes indexed by FD_*_BIT (0..9)
        int64_t connect_started_ms = -1;
        uint32_t peer_ip_be = 0;
        uint16_t peer_port = 0;
    };
    std::unordered_map<uint32_t, WsaSocket> sockets_;
    uint32_t next_socket_ = 0x400;
    std::unordered_map<uint32_t, int> last_wsa_errors_; // per-thread WSAGetLastError
    uint32_t hostent_buf_addr_ = 0;
    uint32_t inet_ntoa_buf_addr_ = 0;
    int get_wsa_error(uint32_t tid) const;
    void set_wsa_error(uint32_t tid, int err);

    // Winsock diagnostics (no payloads, no credentials): counters + peer list
    struct WsaDiag {
        std::atomic<uint64_t> dns_calls{0}, dns_fail{0};
        std::atomic<uint64_t> connect_calls{0}, connect_fail{0}, connect_pending{0};
        std::atomic<uint64_t> send_calls{0}, send_fail{0}, recv_calls{0}, recv_fail{0};
        std::atomic<uint64_t> select_calls{0}, event_select_calls{0}, enum_events_calls{0};
        std::atomic<uint64_t> bytes_sent{0}, bytes_recv{0};
        std::atomic<int> last_error{0};
    } wsa_diag_;
    struct WsaPeerLog { uint32_t ip_be; uint16_t port; };
    mutable std::mutex wsa_log_mtx_;
    std::vector<WsaPeerLog> wsa_peers_; // distinct peers seen, capped
    std::string wsa_log_;              // recent network events (no payloads/credentials)
    void wsa_log_peer(uint32_t ip_be, uint16_t port);
    void wsa_log_event(const char* fmt, ...);
    void dump_wsa_diagnostics();
};

} // namespace lfs
