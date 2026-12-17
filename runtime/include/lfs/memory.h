#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace lfs {

struct MemRegion {
    uint32_t guest_base = 0;
    uint32_t size = 0;
    uint8_t* host_ptr = nullptr;
    uint32_t perms = 0; // bitmask: 1=R, 2=W, 4=X
};

class GuestMemory {
public:
    static constexpr uint32_t IMAGE_BASE = 0x00400000;
    static constexpr uint32_t IMAGE_SIZE = 0x01000000; // 16 MB

    static constexpr uint32_t SYS_BASE   = 0x02000000;
    static constexpr uint32_t SYS_SIZE   = 0x00100000; // 1 MB (GDT, PEB, env, cmdline)

    static constexpr uint32_t STACK_BASE = 0x03000000;
    static constexpr uint32_t STACK_STRIDE = 0x00100000; // 1 MB per thread
    static constexpr uint32_t MAX_THREADS = 32;
    static constexpr uint32_t STACK_SIZE = STACK_STRIDE * MAX_THREADS; // 32 MB

    static constexpr uint32_t THUNK_BASE = 0x08000000;
    static constexpr uint32_t THUNK_SIZE = 0x00100000; // 1 MB (131072 thunks * 8B)

    static constexpr uint32_t COM_BASE   = 0x09000000;
    static constexpr uint32_t COM_SIZE   = 0x01000000; // 16 MB (COM objects, vtables, D3D lock buffers)

    static constexpr uint32_t HEAP_BASE  = 0x10000000;
    static constexpr uint32_t HEAP_SIZE  = 0x40000000; // 1024 MB (demand-paged, MAP_NORESERVE)

    GuestMemory();
    ~GuestMemory();

    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    bool init();
    void shutdown();

    const std::vector<MemRegion>& regions() const { return regions_; }
    uintptr_t flat_arena_base() const { return reinterpret_cast<uintptr_t>(flat_arena_); }

    // Fast translation from 32-bit guest VA to host pointer (nullptr if invalid).
    void* to_host(uint32_t guest_addr, size_t len = 1) const;
    uint32_t to_guest(const void* host_ptr) const;

    template <typename T>
    T* ptr(uint32_t guest_addr) const {
        return reinterpret_cast<T*>(to_host(guest_addr, sizeof(T)));
    }

    template <typename T>
    T read(uint32_t guest_addr) const {
        T val{};
        if (void* p = to_host(guest_addr, sizeof(T))) {
            std::memcpy(&val, p, sizeof(T));
        }
        return val;
    }

    template <typename T>
    bool write(uint32_t guest_addr, const T& val) {
        if (void* p = to_host(guest_addr, sizeof(T))) {
            std::memcpy(p, &val, sizeof(T));
            return true;
        }
        return false;
    }

    std::string read_cstr(uint32_t guest_addr, size_t max_len = 4096) const;
    std::u16string read_wstr(uint32_t guest_addr, size_t max_chars = 4096) const;
    uint32_t write_cstr(uint32_t guest_addr, const std::string& s, size_t max_bytes);

    // System region bump allocator (PEB, strings, env, etc.)
    uint32_t alloc_sys(uint32_t size, uint32_t align = 16);

    // COM/object region bump allocator (persistent vtables & objects)
    uint32_t alloc_com(uint32_t size, uint32_t align = 16);

    // Thread stack/TEB allocation (returns slot index 0..MAX_THREADS-1, or -1)
    int alloc_thread_slot(uint32_t& out_stack_top, uint32_t& out_teb_base);
    void free_thread_slot(int slot);

    // General guest heap allocator (supports HeapAlloc/HeapReAlloc/HeapFree/HeapSize/GlobalAlloc)
    uint32_t heap_alloc(uint32_t size, bool zero_init = false, uint32_t align = 16);
    uint32_t heap_realloc(uint32_t old_addr, uint32_t new_size, bool zero_init = false);
    bool heap_free(uint32_t addr);
    uint32_t heap_size(uint32_t addr) const;

    // Page-aligned VirtualAlloc / VirtualFree
    uint32_t virtual_alloc(uint32_t preferred_addr, uint32_t size);
    bool virtual_free(uint32_t addr);

private:
    struct Block {
        uint32_t addr = 0;
        uint32_t size = 0;
        bool free = false;
    };

    std::vector<MemRegion> regions_;
    uint8_t* flat_arena_ = nullptr;
    size_t flat_arena_size_ = 0;
    mutable std::mutex mtx_;

    uint32_t sys_cursor_ = SYS_BASE + 0x10000; // Reserve first 64KB of SYS for GDT/IDT/PEB
    uint32_t com_cursor_ = COM_BASE;
    bool thread_slots_[MAX_THREADS] = {};

    // O(log N) coalescing best-fit allocator over HEAP_BASE..HEAP_BASE+HEAP_SIZE
    uint32_t heap_bump_ = HEAP_BASE;
    std::unordered_map<uint32_t, uint32_t> live_allocs_; // addr -> usable size
    std::map<uint32_t, uint32_t> free_by_addr_;          // addr -> size
    std::multimap<uint32_t, uint32_t> free_by_size_;     // size -> addr
};

} // namespace lfs
