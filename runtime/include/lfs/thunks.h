#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace lfs {

class CpuContext;
class GuestMemory;

struct ThunkCall {
    CpuContext& cpu;
    GuestMemory& mem;
    uint32_t esp = 0;      // ESP at entry to thunk (points to return address)
    uint32_t ret_addr = 0; // [ESP]

    uint32_t arg(uint32_t index) const; // 0-based: [ESP + 4 + index*4]
    uint64_t arg64(uint32_t index) const;
    float arg_f32(uint32_t index) const;
    double arg_f64(uint32_t index) const;
    void* arg_ptr(uint32_t index, size_t len = 1) const;
    std::string arg_cstr(uint32_t index) const;
    std::u16string arg_wstr(uint32_t index) const;

    void set_ret(uint32_t eax);
    void set_ret64(uint64_t val);
    void set_ret_f32(float val);
};

using ThunkHandler = std::function<void(ThunkCall&)>;

struct ThunkEntry {
    uint32_t id = 0;
    uint32_t guest_addr = 0;
    std::string name;
    uint16_t stack_cleanup = 0; // bytes popped by RET imm16 (stdcall = nargs*4, cdecl = 0)
    bool may_callback = false;  // true if handler invokes cpu.call_stdcall()
    ThunkHandler handler;
};

class ThunkTable {
public:
    static constexpr uint32_t SLOT_SIZE = 8;
    static constexpr uint32_t MAX_SLOTS = 8192; // 0x10000 / 8
    // Slot 0 is reserved as the RETURN_SENTINEL for host->guest call_stdcall()
    static constexpr uint32_t RETURN_SENTINEL_ID = 0;

    explicit ThunkTable(GuestMemory& mem);

    bool init();

    uint32_t sentinel_addr() const;

    // Register a thunk and write `RET imm16` (or `RET`) into its guest slot.
    uint32_t register_thunk(const std::string& name,
                            uint16_t stdcall_args,
                            ThunkHandler handler,
                            bool may_callback = false,
                            bool is_cdecl = false);

    // Lookup existing thunk by exact key (e.g. "KERNEL32.dll!CreateFileA")
    uint32_t find_by_name(const std::string& name) const;

    // Get or create a default logging stub for an unimplemented import
    uint32_t get_or_create_stub(const std::string& name, uint16_t stdcall_args = 0);

    const ThunkEntry* get_by_addr(uint32_t guest_addr) const;
    const ThunkEntry* get_by_id(uint32_t id) const;

private:
    GuestMemory& mem_;
    mutable std::mutex mtx_;
    // Fixed-capacity backing storage so lock-free get_by_id() never races with vector reallocation
    std::unique_ptr<ThunkEntry[]> entries_;
    std::atomic<uint32_t> count_{0};
    std::unordered_map<std::string, uint32_t> by_name_;
};

} // namespace lfs
