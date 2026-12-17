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
    std::lock_guard<std::mutex> lock(lifecycle_mtx_);
    if (win32_) win32_->post_quit();
    if (main_cpu_) main_cpu_->request_stop(0);
}

void LfsRuntime::shutdown() {
    initialized_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(lifecycle_mtx_);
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
    if (!initialized_.load(std::memory_order_acquire)) return;
    if (win32_) win32_->update_input_state(state);
}

void LfsRuntime::post_key_event(uint8_t vk, bool down, uint32_t char_code) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    if (win32_) win32_->post_key_event(vk, down, char_code);
}

void LfsRuntime::post_mouse_move(int32_t x, int32_t y) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    if (win32_) win32_->post_mouse_move(x, y);
}

void LfsRuntime::post_mouse_button(int button, bool down, int32_t x, int32_t y) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    if (win32_) win32_->post_mouse_button(button, down, x, y);
}

void LfsRuntime::mix_audio(int16_t* out_stereo, size_t frame_count) {
    if (!initialized_.load(std::memory_order_acquire)) {
        std::memset(out_stereo, 0, frame_count * 2 * sizeof(int16_t));
        return;
    }
    if (dsound8_) dsound8_->mix_audio(out_stereo, frame_count);
}

uint32_t LfsRuntime::frames_presented() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->frames_presented() : 0;
}

uint64_t LfsRuntime::shader_draws() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->shader_draws() : 0;
}

uint64_t LfsRuntime::thunk_calls() const {
    return (initialized_.load(std::memory_order_acquire) && main_cpu_) ? main_cpu_->thunk_call_count() : 0;
}

uint64_t LfsRuntime::thunk_time_ns() const {
    return (initialized_.load(std::memory_order_acquire) && main_cpu_) ? main_cpu_->thunk_time_ns() : 0;
}

std::string LfsRuntime::last_thunk_name() const {
    if (!initialized_.load(std::memory_order_acquire) || !main_cpu_ || !thunks_) return "<none>";
    uint32_t id = main_cpu_->last_thunk_id();
    const ThunkEntry* e = thunks_->get_by_id(id);
    return e ? e->name : "<unknown>";
}

uint32_t LfsRuntime::cur_frame_draws() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->cur_frame_draws() : 0;
}

uint32_t LfsRuntime::last_vs_id() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->last_vs_id() : 0;
}

uint32_t LfsRuntime::last_ps_id() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->last_ps_id() : 0;
}

uint64_t LfsRuntime::tex_vram_bytes() const {
    return (initialized_.load(std::memory_order_acquire) && d3d9_) ? d3d9_->tex_vram_bytes() : 0;
}

D3d9FrameStats LfsRuntime::last_frame_stats() const {
    if (!initialized_.load(std::memory_order_acquire) || !d3d9_) return {};
    return d3d9_->last_frame_stats();
}

bool LfsRuntime::is_driving_active() const {
    return (initialized_.load(std::memory_order_acquire) && win32_) ? win32_->is_driving_active() : false;
}

bool LfsRuntime::cursor_visible() const {
    return (initialized_.load(std::memory_order_acquire) && win32_) ? win32_->cursor_visible() : true;
}

CarTelemetry LfsRuntime::car_telemetry() const {
    if (!initialized_.load(std::memory_order_acquire) || !win32_) return {};
    return win32_->get_car_telemetry();
}

} // namespace lfs
