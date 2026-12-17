#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>

namespace lfs {

class GuestMemory;
class ThunkTable;

enum class Reg32 {
    EAX, EBX, ECX, EDX,
    ESI, EDI, EBP, ESP,
    EIP, EFLAGS
};

// Abstract CPU execution context for one guest Win32 thread.
// Designed so Unicorn (QEMU TCG JIT) or a future custom ARM64 dynarec can plug in cleanly.
class CpuContext {
public:
    virtual ~CpuContext() = default;

    virtual bool init(uint32_t thread_id, uint32_t stack_top, uint32_t teb_base, uint32_t peb_base) = 0;
    virtual void shutdown() = 0;

    virtual uint32_t get_reg(Reg32 r) const = 0;
    virtual void set_reg(Reg32 r, uint32_t val) = 0;
    virtual void set_st0(double val) = 0;

    virtual uint32_t thread_id() const = 0;
    virtual uint32_t teb_base() const = 0;

    // Run guest code starting at start_eip until stop_addr is reached or stop is requested.
    virtual bool run(uint32_t start_eip, uint32_t stop_addr = 0) = 0;

    // Call a guest __stdcall function synchronously from host code (safe for nested callbacks).
    virtual uint32_t call_stdcall(uint32_t guest_fn, std::initializer_list<uint32_t> args) = 0;

    virtual void request_stop(uint32_t exit_code = 0) = 0;
    virtual bool is_stop_requested() const = 0;
    virtual uint32_t exit_code() const = 0;

    // Cooperative safe-point pause/resume (for Android background suspend).
    // If on_pause_barrier is set, it runs on the CPU thread at a safe point
    // (outside any thunk or GLES call) and should block until resumed or stopped.
    // Otherwise the CPU thread parks internally until request_pause(false).
    virtual void set_pause_barrier(std::function<void()> on_pause_barrier) = 0;
    virtual void request_pause(bool paused) = 0;
    virtual bool is_paused() const = 0;
    virtual bool wait_until_paused(uint32_t timeout_ms) = 0;

    virtual uint64_t thunk_call_count() const = 0;
    virtual uint64_t thunk_time_ns() const = 0;
    virtual uint32_t last_thunk_id() const = 0;
    virtual void dump_regs() const = 0;
};

std::unique_ptr<CpuContext> create_unicorn_cpu(GuestMemory& mem, ThunkTable& thunks);

} // namespace lfs
