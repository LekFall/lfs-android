#include "lfs/thunks.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"

#include <cstdio>
#include <cstring>

namespace lfs {

uint32_t ThunkCall::arg(uint32_t index) const {
    return mem.read<uint32_t>(esp + 4 + index * 4);
}

uint64_t ThunkCall::arg64(uint32_t index) const {
    uint64_t lo = mem.read<uint32_t>(esp + 4 + index * 4);
    uint64_t hi = mem.read<uint32_t>(esp + 8 + index * 4);
    return lo | (hi << 32);
}

float ThunkCall::arg_f32(uint32_t index) const {
    uint32_t bits = arg(index);
    float f = 0.0f;
    std::memcpy(&f, &bits, 4);
    return f;
}

double ThunkCall::arg_f64(uint32_t index) const {
    uint64_t bits = arg64(index);
    double d = 0.0;
    std::memcpy(&d, &bits, 8);
    return d;
}

void* ThunkCall::arg_ptr(uint32_t index, size_t len) const {
    return mem.to_host(arg(index), len);
}

std::string ThunkCall::arg_cstr(uint32_t index) const {
    return mem.read_cstr(arg(index));
}

std::u16string ThunkCall::arg_wstr(uint32_t index) const {
    return mem.read_wstr(arg(index));
}

void ThunkCall::set_ret(uint32_t eax) {
    cpu.set_reg(Reg32::EAX, eax);
}

void ThunkCall::set_ret64(uint64_t val) {
    cpu.set_reg(Reg32::EAX, static_cast<uint32_t>(val & 0xFFFFFFFFu));
    cpu.set_reg(Reg32::EDX, static_cast<uint32_t>(val >> 32));
}

void ThunkCall::set_ret_f32(float val) {
    // x86-32 float returns go on x87 ST(0)
    cpu.set_st0(static_cast<double>(val));
}

ThunkTable::ThunkTable(GuestMemory& mem) : mem_(mem) {}

bool ThunkTable::init() {
    std::lock_guard<std::mutex> lock(mtx_);
    entries_ = std::make_unique<ThunkEntry[]>(MAX_SLOTS);
    count_.store(0, std::memory_order_relaxed);
    by_name_.clear();

    // Slot 0: RETURN_SENTINEL (`NOP; NOP; ...`)
    uint32_t addr = GuestMemory::THUNK_BASE;
    uint8_t* p = static_cast<uint8_t*>(mem_.to_host(addr, SLOT_SIZE));
    if (!p) return false;
    std::memset(p, 0x90, SLOT_SIZE);

    ThunkEntry& sentinel = entries_[0];
    sentinel.id = 0;
    sentinel.guest_addr = addr;
    sentinel.name = "<RETURN_SENTINEL>";
    count_.store(1, std::memory_order_release);
    return true;
}

uint32_t ThunkTable::sentinel_addr() const {
    return GuestMemory::THUNK_BASE;
}

uint32_t ThunkTable::register_thunk(const std::string& name,
                                    uint16_t stdcall_args,
                                    ThunkHandler handler,
                                    bool may_callback,
                                    bool is_cdecl) {
    std::lock_guard<std::mutex> lock(mtx_);

    auto it = by_name_.find(name);
    if (it != by_name_.end()) {
        // Update existing entry in place
        ThunkEntry& e = entries_[it->second];
        e.stack_cleanup = is_cdecl ? 0 : static_cast<uint16_t>(stdcall_args * 4);
        e.may_callback = may_callback;
        e.handler = std::move(handler);
        uint8_t* p = static_cast<uint8_t*>(mem_.to_host(e.guest_addr, SLOT_SIZE));
        if (p) {
            std::memset(p, 0x90, SLOT_SIZE);
            if (e.stack_cleanup == 0) {
                p[0] = 0xC3; // RET
            } else {
                p[0] = 0xC2; // RET imm16
                p[1] = static_cast<uint8_t>(e.stack_cleanup & 0xFF);
                p[2] = static_cast<uint8_t>((e.stack_cleanup >> 8) & 0xFF);
            }
        }
        return e.guest_addr;
    }

    uint32_t id = count_.load(std::memory_order_relaxed);
    if (id >= MAX_SLOTS) {
        std::fprintf(stderr, "[ThunkTable] Out of thunk slots registering %s\n", name.c_str());
        return 0;
    }
    uint32_t addr = GuestMemory::THUNK_BASE + id * SLOT_SIZE;
    uint8_t* p = static_cast<uint8_t*>(mem_.to_host(addr, SLOT_SIZE));
    if (!p) {
        std::fprintf(stderr, "[ThunkTable] Out of thunk slots registering %s\n", name.c_str());
        return 0;
    }

    uint16_t cleanup = is_cdecl ? 0 : static_cast<uint16_t>(stdcall_args * 4);
    std::memset(p, 0x90, SLOT_SIZE);
    if (cleanup == 0) {
        p[0] = 0xC3; // RET
    } else {
        p[0] = 0xC2; // RET imm16
        p[1] = static_cast<uint8_t>(cleanup & 0xFF);
        p[2] = static_cast<uint8_t>((cleanup >> 8) & 0xFF);
    }

    ThunkEntry& e = entries_[id];
    e.id = id;
    e.guest_addr = addr;
    e.name = name;
    e.stack_cleanup = cleanup;
    e.may_callback = may_callback;
    e.handler = std::move(handler);

    by_name_[name] = id;
    count_.store(id + 1, std::memory_order_release);
    return addr;
}

uint32_t ThunkTable::find_by_name(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = by_name_.find(name);
    if (it == by_name_.end()) return 0;
    return entries_[it->second].guest_addr;
}

uint32_t ThunkTable::get_or_create_stub(const std::string& name, uint16_t stdcall_args) {
    if (uint32_t existing = find_by_name(name)) return existing;
    return register_thunk(name, stdcall_args, [name](ThunkCall& call) {
        static std::mutex log_mtx;
        static std::unordered_map<std::string, int> counts;
        std::lock_guard<std::mutex> g(log_mtx);
        int c = ++counts[name];
        if (c <= 3) {
            std::fprintf(stderr, "[STUB] %s(0x%x, 0x%x, 0x%x, 0x%x) -> 0 (ret=0x%08x)\n",
                         name.c_str(), call.arg(0), call.arg(1), call.arg(2), call.arg(3), call.ret_addr);
        }
        call.set_ret(0);
    });
}

const ThunkEntry* ThunkTable::get_by_addr(uint32_t guest_addr) const {
    if (guest_addr < GuestMemory::THUNK_BASE) return nullptr;
    uint32_t off = guest_addr - GuestMemory::THUNK_BASE;
    if ((off % SLOT_SIZE) != 0) return nullptr;
    return get_by_id(off / SLOT_SIZE);
}

const ThunkEntry* ThunkTable::get_by_id(uint32_t id) const {
    // Lock-free hot path: entries_ has fixed storage and count_ uses release/acquire.
    if (id >= count_.load(std::memory_order_acquire) || !entries_) return nullptr;
    return &entries_[id];
}

} // namespace lfs
