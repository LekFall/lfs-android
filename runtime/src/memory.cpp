#include "lfs/memory.h"

#include <algorithm>
#include <cstdio>
#include <sys/mman.h>

namespace lfs {

static uint32_t align_up(uint32_t val, uint32_t align) {
    return (val + align - 1) & ~(align - 1);
}

GuestMemory::GuestMemory() = default;

GuestMemory::~GuestMemory() {
    shutdown();
}

bool GuestMemory::init() {
    if (!regions_.empty()) return true;

    struct Spec {
        uint32_t base;
        uint32_t size;
        uint32_t perms;
    };
    const Spec specs[] = {
        {IMAGE_BASE, IMAGE_SIZE, 7}, // R|W|X initially for PE load; cpu maps code R|X, data R|W
        {SYS_BASE,   SYS_SIZE,   3}, // R|W
        {STACK_BASE, STACK_SIZE, 3}, // R|W
        {THUNK_BASE, THUNK_SIZE, 5}, // R|X
        {COM_BASE,   COM_SIZE,   3}, // R|W
        {HEAP_BASE,  HEAP_SIZE,  3}, // R|W (NO EXEC -> zero QEMU SMC overhead!)
    };

    // Reserve one contiguous 4 GiB + 64 KiB PROT_NONE virtual address arena (0 bytes physical RAM)
    // so Unicorn TCG can translate every guest load/store to 1 native [flat_base + uxtw(addr)] op,
    // with hardware MMU page-fault protection on all unmapped addresses!
    constexpr size_t ARENA_SIZE = (1ULL << 32) + 0x10000ULL;
    void* arena = mmap(nullptr, ARENA_SIZE, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (arena != MAP_FAILED) {
        flat_arena_ = static_cast<uint8_t*>(arena);
        flat_arena_size_ = ARENA_SIZE;
        for (const auto& s : specs) {
            uint8_t* p = flat_arena_ + s.base;
            if (mprotect(p, s.size, PROT_READ | PROT_WRITE) != 0) {
                std::fprintf(stderr, "[GuestMemory] mprotect failed for base=0x%08x size=0x%x\n", s.base, s.size);
                shutdown();
                return false;
            }
            regions_.push_back(MemRegion{s.base, s.size, p, s.perms});
        }
        return true;
    }

    // Fallback to separate per-region mmaps (SoftMMU mode)
    for (const auto& s : specs) {
        void* p = mmap(nullptr, s.size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            std::fprintf(stderr, "[GuestMemory] mmap failed for base=0x%08x size=0x%x\n", s.base, s.size);
            shutdown();
            return false;
        }
        regions_.push_back(MemRegion{s.base, s.size, static_cast<uint8_t*>(p), s.perms});
    }
    return true;
}

void GuestMemory::shutdown() {
    if (flat_arena_) {
        munmap(flat_arena_, flat_arena_size_);
        flat_arena_ = nullptr;
        flat_arena_size_ = 0;
    } else {
        for (auto& r : regions_) {
            if (r.host_ptr) {
                munmap(r.host_ptr, r.size);
            }
        }
    }
    regions_.clear();
    live_allocs_.clear();
    free_by_addr_.clear();
    free_by_size_.clear();
    heap_bump_ = HEAP_BASE;
    sys_cursor_ = SYS_BASE + 0x10000;
    com_cursor_ = COM_BASE;
    std::memset(thread_slots_, 0, sizeof(thread_slots_));
}

void* GuestMemory::to_host(uint32_t guest_addr, size_t len) const {
    if (guest_addr == 0) return nullptr;
    for (const auto& r : regions_) {
        if (guest_addr >= r.guest_base) {
            uint64_t off = static_cast<uint64_t>(guest_addr) - r.guest_base;
            if (off < r.size && off + len <= r.size) {
                return r.host_ptr + off;
            }
        }
    }
    return nullptr;
}

uint32_t GuestMemory::to_guest(const void* host_ptr) const {
    if (!host_ptr) return 0;
    const auto* p = static_cast<const uint8_t*>(host_ptr);
    for (const auto& r : regions_) {
        if (p >= r.host_ptr && p < r.host_ptr + r.size) {
            return r.guest_base + static_cast<uint32_t>(p - r.host_ptr);
        }
    }
    return 0;
}

std::string GuestMemory::read_cstr(uint32_t guest_addr, size_t max_len) const {
    if (!guest_addr) return {};
    const char* p = static_cast<const char*>(to_host(guest_addr, 1));
    if (!p) return {};
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        if (!to_host(guest_addr + static_cast<uint32_t>(i), 1)) break;
        char c = p[i];
        if (c == '\0') break;
        out.push_back(c);
    }
    return out;
}

std::u16string GuestMemory::read_wstr(uint32_t guest_addr, size_t max_chars) const {
    if (!guest_addr) return {};
    const uint16_t* p = static_cast<const uint16_t*>(to_host(guest_addr, 2));
    if (!p) return {};
    std::u16string out;
    out.reserve(64);
    for (size_t i = 0; i < max_chars; ++i) {
        if (!to_host(guest_addr + static_cast<uint32_t>(i * 2), 2)) break;
        uint16_t c = p[i];
        if (c == 0) break;
        out.push_back(static_cast<char16_t>(c));
    }
    return out;
}

uint32_t GuestMemory::write_cstr(uint32_t guest_addr, const std::string& s, size_t max_bytes) {
    if (!guest_addr || max_bytes == 0) return 0;
    char* dst = static_cast<char*>(to_host(guest_addr, max_bytes));
    if (!dst) return 0;
    size_t n = std::min(s.size(), max_bytes - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = '\0';
    return static_cast<uint32_t>(n);
}

uint32_t GuestMemory::alloc_sys(uint32_t size, uint32_t align) {
    std::lock_guard<std::mutex> lock(mtx_);
    uint32_t addr = align_up(sys_cursor_, align);
    if (addr + size > SYS_BASE + SYS_SIZE) return 0;
    sys_cursor_ = addr + size;
    return addr;
}

uint32_t GuestMemory::alloc_com(uint32_t size, uint32_t align) {
    std::lock_guard<std::mutex> lock(mtx_);
    uint32_t addr = align_up(com_cursor_, align);
    if (addr + size > COM_BASE + COM_SIZE) return 0;
    com_cursor_ = addr + size;
    return addr;
}

int GuestMemory::alloc_thread_slot(uint32_t& out_stack_top, uint32_t& out_teb_base) {
    std::lock_guard<std::mutex> lock(mtx_);
    for (uint32_t i = 0; i < MAX_THREADS; ++i) {
        if (!thread_slots_[i]) {
            thread_slots_[i] = true;
            uint32_t slot_base = STACK_BASE + i * STACK_STRIDE;
            // Layout within 1MB slot:
            // [slot_base + 0x00000 .. slot_base + 0xF0000): 960KB stack (grows down from +0xEFF00)
            // [slot_base + 0xF0000 .. slot_base + 0x100000): 64KB TEB
            out_stack_top = slot_base + 0xEFF00;
            out_teb_base  = slot_base + 0xF0000;
            if (void* teb = to_host(out_teb_base, 0x1000)) {
                std::memset(teb, 0, 0x1000);
            }
            return static_cast<int>(i);
        }
    }
    return -1;
}

void GuestMemory::free_thread_slot(int slot) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (slot >= 0 && slot < static_cast<int>(MAX_THREADS)) {
        thread_slots_[slot] = false;
    }
}

uint32_t GuestMemory::heap_alloc(uint32_t size, bool zero_init, uint32_t align) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (size == 0) size = 16;
    if (align < 16) align = 16;
    uint32_t actual_size = align_up(size, 16);

    // O(log N) best-fit lookup supporting both 16-byte and page-aligned (4096) allocations
    auto it = free_by_size_.lower_bound(actual_size);
    while (it != free_by_size_.end()) {
        uint32_t bsize = it->first;
        uint32_t baddr = it->second;
        uint32_t aligned_addr = align_up(baddr, align);
        uint32_t prefix = aligned_addr - baddr;
        if (prefix <= bsize && bsize - prefix >= actual_size) {
            free_by_size_.erase(it);
            free_by_addr_.erase(baddr);

            if (prefix >= 32) {
                free_by_addr_[baddr] = prefix;
                free_by_size_.emplace(prefix, baddr);
            } else if (prefix > 0) {
                // Keep tiny unaligned gap attached to the allocation base? No, must return aligned_addr.
                // Put tiny gap back in free list so coalescing recovers it later.
                free_by_addr_[baddr] = prefix;
                free_by_size_.emplace(prefix, baddr);
            }

            uint32_t rem = (bsize - prefix) - actual_size;
            if (rem >= 32) {
                uint32_t raddr = aligned_addr + actual_size;
                free_by_addr_[raddr] = rem;
                free_by_size_.emplace(rem, raddr);
            } else {
                actual_size = bsize - prefix;
            }
            live_allocs_[aligned_addr] = actual_size;
            if (zero_init) {
                if (void* p = to_host(aligned_addr, actual_size)) std::memset(p, 0, actual_size);
            }
            return aligned_addr;
        }
        // Only scan a few candidates for page-aligned allocations to stay O(log N)
        if (align == 16) break;
        ++it;
    }

    uint32_t addr = align_up(heap_bump_, align);
    if (addr + actual_size > HEAP_BASE + HEAP_SIZE || addr < heap_bump_) {
        std::fprintf(stderr, "[GuestMemory] OOM allocating %u bytes (bump=0x%08x, live=%zu, free_blocks=%zu)!\n",
                     size, heap_bump_, live_allocs_.size(), free_by_addr_.size());
        return 0;
    }
    if (addr > heap_bump_) {
        uint32_t gap = addr - heap_bump_;
        free_by_addr_[heap_bump_] = gap;
        free_by_size_.emplace(gap, heap_bump_);
    }
    heap_bump_ = addr + actual_size;
    live_allocs_[addr] = actual_size;
    if (zero_init) {
        if (void* p = to_host(addr, actual_size)) std::memset(p, 0, actual_size);
    }
    return addr;
}

uint32_t GuestMemory::heap_realloc(uint32_t old_addr, uint32_t new_size, bool zero_init) {
    if (old_addr == 0) return heap_alloc(new_size, zero_init);
    uint32_t old_size = heap_size(old_addr);
    if (old_size == 0) return heap_alloc(new_size, zero_init);
    if (new_size <= old_size) return old_addr;

    uint32_t new_addr = heap_alloc(new_size, zero_init);
    if (!new_addr) return 0;
    void* src = to_host(old_addr, old_size);
    void* dst = to_host(new_addr, old_size);
    if (src && dst) {
        std::memcpy(dst, src, old_size);
    }
    heap_free(old_addr);
    return new_addr;
}

bool GuestMemory::heap_free(uint32_t addr) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (!addr) return true;
    auto it = live_allocs_.find(addr);
    if (it == live_allocs_.end()) return false;
    uint32_t sz = it->second;
    live_allocs_.erase(it);

    auto erase_size_entry = [&](uint32_t a, uint32_t s) {
        auto range = free_by_size_.equal_range(s);
        for (auto sit = range.first; sit != range.second; ++sit) {
            if (sit->second == a) { free_by_size_.erase(sit); break; }
        }
    };

    // O(log N) immediate coalescing with neighbors
    auto next_it = free_by_addr_.lower_bound(addr);
    if (next_it != free_by_addr_.end() && addr + sz == next_it->first) {
        erase_size_entry(next_it->first, next_it->second);
        sz += next_it->second;
        next_it = free_by_addr_.erase(next_it);
    }
    if (next_it != free_by_addr_.begin()) {
        auto prev_it = std::prev(next_it);
        if (prev_it->first + prev_it->second == addr) {
            erase_size_entry(prev_it->first, prev_it->second);
            addr = prev_it->first;
            sz += prev_it->second;
            free_by_addr_.erase(prev_it);
        }
    }

    // Reclaim heap_bump_ if this coalesced block sits right at the top of the heap
    if (addr + sz == heap_bump_) {
        heap_bump_ = addr;
        return true;
    }

    free_by_addr_[addr] = sz;
    free_by_size_.emplace(sz, addr);
    return true;
}

uint32_t GuestMemory::heap_size(uint32_t addr) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = live_allocs_.find(addr);
    return it != live_allocs_.end() ? it->second : 0;
}

uint32_t GuestMemory::virtual_alloc(uint32_t /*preferred_addr*/, uint32_t size) {
    if (size == 0) size = 4096;
    uint32_t aligned = align_up(size, 4096);
    return heap_alloc(aligned, true, 4096);
}

bool GuestMemory::virtual_free(uint32_t addr) {
    return heap_free(addr);
}

} // namespace lfs
