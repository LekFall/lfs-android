#include "lfs/runtime.h"
#include "lfs/cpu.h"
#include "lfs/d3d9.h"
#include "lfs/dinput8.h"
#include "lfs/dsound8.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <cstdio>
#include <cstring>

namespace lfs {

LfsRuntime::LfsRuntime() = default;
LfsRuntime::~LfsRuntime() { shutdown(); }

bool LfsRuntime::init(const HostPlatform& platform, const std::string& cmdline) {
    shutdown();

    mem_ = std::make_unique<GuestMemory>();
    if (!mem_->init()) return false;

    thunks_ = std::make_unique<ThunkTable>(*mem_);
    if (!thunks_->init()) return false;

    peb_base_ = mem_->alloc_sys(0x1000);
    win32_ = std::make_unique<Win32State>(*mem_, *thunks_, platform);
    if (!win32_->init(peb_base_, GuestMemory::IMAGE_BASE, cmdline)) return false;
    win32_->register_all_thunks();

    d3d9_ = std::make_unique<D3d9Backend>(*mem_, *thunks_, *win32_);
    if (!d3d9_->init()) return false;

    dinput8_ = std::make_unique<DirectInput8Backend>(*mem_, *thunks_, *win32_);
    if (!dinput8_->init()) return false;

    dsound8_ = std::make_unique<DirectSound8Backend>(*mem_, *thunks_, *win32_);
    if (!dsound8_->init()) return false;

    win32_->set_dynamic_resolver([this](const std::string& dll, const std::string& proc) -> uint32_t {
        return d3d9_->resolve_proc(dll, proc);
    });

    initialized_.store(true);
    return true;
}

bool LfsRuntime::load_game(const std::string& lfs_exe_path) {
    if (!initialized_.load()) return false;
    LoadedPe pe;
    if (!load_pe32(lfs_exe_path, *mem_, *thunks_, pe)) return false;
    entry_point_va_ = pe.entry_point_va;

    uint32_t stack_top = 0, teb_base = 0;
    if (mem_->alloc_thread_slot(stack_top, teb_base) < 0) return false;

    main_cpu_ = create_unicorn_cpu(*mem_, *thunks_);
    if (!main_cpu_->init(1, stack_top, teb_base, peb_base_)) return false;
    return true;
}

bool LfsRuntime::run() {
    if (!main_cpu_ || !entry_point_va_) return false;
    return main_cpu_->run(entry_point_va_, 0);
}

void LfsRuntime::request_stop() {
    // Non-blocking: if shutdown() already owns the lifecycle lock, stopping is
    // already under way (and taking the lock could deadlock with a host thread
    // that shutdown() is joining).
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    if (win32_) {
        win32_->set_clock_paused(false);
        win32_->set_worker_threads_paused(false);
        win32_->post_quit();
    }
    if (main_cpu_) main_cpu_->request_stop(0);
}

void LfsRuntime::set_pause_barrier(std::function<void()> on_pause_barrier) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_);
    if (main_cpu_) main_cpu_->set_pause_barrier(std::move(on_pause_barrier));
}

void LfsRuntime::request_pause(bool paused) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    if (win32_) win32_->set_worker_threads_paused(paused);
    if (main_cpu_) main_cpu_->request_pause(paused);
}

bool LfsRuntime::wait_until_paused(uint32_t timeout_ms) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock()) return true;
    if (!main_cpu_) return true;
    return main_cpu_->wait_until_paused(timeout_ms);
}

bool LfsRuntime::is_paused() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !main_cpu_) return false;
    return main_cpu_->is_paused();
}

void LfsRuntime::set_clock_paused(bool paused) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    if (win32_) win32_->set_clock_paused(paused);
}

void LfsRuntime::shutdown() {
    std::lock_guard<std::shared_timed_mutex> lock(lifecycle_mtx_);
    initialized_.store(false, std::memory_order_release);
    if (main_cpu_) main_cpu_->request_stop(0);
    if (dsound8_) dsound8_->shutdown();
    if (win32_) win32_->shutdown();
    if (d3d9_) d3d9_->shutdown();
    main_cpu_.reset();
    dsound8_.reset();
    dinput8_.reset();
    d3d9_.reset();
    win32_.reset();
    thunks_.reset();
    mem_.reset();
}

void LfsRuntime::update_input_state(const InputState& state) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !initialized_.load(std::memory_order_acquire) || !win32_) return;
    win32_->update_input_state(state);
}

void LfsRuntime::post_key_event(uint8_t vk, bool down, uint32_t char_code) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !initialized_.load(std::memory_order_acquire) || !win32_) return;
    win32_->post_key_event(vk, down, char_code);
}

void LfsRuntime::post_mouse_move(int32_t x, int32_t y) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !initialized_.load(std::memory_order_acquire) || !win32_) return;
    win32_->post_mouse_move(x, y);
}

void LfsRuntime::post_mouse_button(int button, bool down, int32_t x, int32_t y) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !initialized_.load(std::memory_order_acquire) || !win32_) return;
    win32_->post_mouse_button(button, down, x, y);
}

void LfsRuntime::mix_audio(int16_t* out_stereo, size_t frame_count) {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (lock.owns_lock() && initialized_.load(std::memory_order_acquire) && dsound8_) {
        dsound8_->mix_audio(out_stereo, frame_count);
        return;
    }
    std::memset(out_stereo, 0, frame_count * 2 * sizeof(int16_t));
}

uint32_t LfsRuntime::frames_presented() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->frames_presented();
}

uint64_t LfsRuntime::shader_draws() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->shader_draws();
}

uint64_t LfsRuntime::thunk_calls() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !main_cpu_) return 0;
    return main_cpu_->thunk_call_count();
}

uint64_t LfsRuntime::thunk_time_ns() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !main_cpu_) return 0;
    return main_cpu_->thunk_time_ns();
}

std::string LfsRuntime::last_thunk_name() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !main_cpu_ || !thunks_) return "<none>";
    uint32_t id = main_cpu_->last_thunk_id();
    const ThunkEntry* e = thunks_->get_by_id(id);
    return e ? e->name : "<unknown>";
}

uint32_t LfsRuntime::cur_frame_draws() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->cur_frame_draws();
}

uint32_t LfsRuntime::last_vs_id() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->last_vs_id();
}

uint32_t LfsRuntime::last_ps_id() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->last_ps_id();
}

uint64_t LfsRuntime::tex_vram_bytes() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return 0;
    return d3d9_->tex_vram_bytes();
}

D3d9FrameStats LfsRuntime::last_frame_stats() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !d3d9_) return {};
    return d3d9_->last_frame_stats();
}

bool LfsRuntime::is_driving_active() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !win32_) return false;
    return win32_->is_driving_active();
}

bool LfsRuntime::cursor_visible() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !win32_) return true;
    return win32_->cursor_visible();
}

bool LfsRuntime::has_active_remote_connection() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !win32_) return false;
    return win32_->has_active_remote_connection();
}

CarTelemetry LfsRuntime::car_telemetry() const {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !win32_) return {};
    return win32_->get_car_telemetry();
}

void LfsRuntime::dump_net_diagnostics() {
    std::shared_lock<std::shared_timed_mutex> lock(lifecycle_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || !win32_) return;
    win32_->dump_wsa_diagnostics();
}

} // namespace lfs
