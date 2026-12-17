#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/thunks.h"

#include <unicorn/unicorn.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace lfs {

namespace {

int to_uc_reg(Reg32 r) {
    switch (r) {
        case Reg32::EAX:    return UC_X86_REG_EAX;
        case Reg32::EBX:    return UC_X86_REG_EBX;
        case Reg32::ECX:    return UC_X86_REG_ECX;
        case Reg32::EDX:    return UC_X86_REG_EDX;
        case Reg32::ESI:    return UC_X86_REG_ESI;
        case Reg32::EDI:    return UC_X86_REG_EDI;
        case Reg32::EBP:    return UC_X86_REG_EBP;
        case Reg32::ESP:    return UC_X86_REG_ESP;
        case Reg32::EIP:    return UC_X86_REG_EIP;
        case Reg32::EFLAGS: return UC_X86_REG_EFLAGS;
    }
    return UC_X86_REG_EAX;
}

uint64_t make_gdt_entry(uint32_t base, uint32_t limit, uint8_t access, uint8_t flags) {
    uint64_t desc = 0;
    desc |= (limit & 0xFFFFull);
    desc |= (static_cast<uint64_t>(base & 0xFFFFFFu) << 16);
    desc |= (static_cast<uint64_t>(access) << 40);
    desc |= (static_cast<uint64_t>((limit >> 16) & 0xFu) << 48);
    desc |= (static_cast<uint64_t>(flags & 0xFu) << 52);
    desc |= (static_cast<uint64_t>((base >> 24) & 0xFFu) << 56);
    return desc;
}

class UnicornCpuContext final : public CpuContext {
public:
    UnicornCpuContext(GuestMemory& mem, ThunkTable& thunks)
        : mem_(mem), thunks_(thunks) {}

    ~UnicornCpuContext() override {
        shutdown();
    }

    bool init(uint32_t thread_id, uint32_t stack_top, uint32_t teb_base, uint32_t peb_base) override {
        thread_id_ = thread_id;
        teb_base_ = teb_base;

        uc_err err = uc_open(UC_ARCH_X86, UC_MODE_32, &uc_);
        if (err != UC_ERR_OK) {
            std::fprintf(stderr, "[Unicorn] uc_open failed: %s\n", uc_strerror(err));
            return false;
        }

        // Enable flat 4 GiB direct-memory TCG fast-path (1-insn [x28, wAddr, UXTW] on ARM64)
        // unless explicitly disabled via LFS_NO_FLAT_MEM=1 for A/B benchmarking.
        const char* no_flat = std::getenv("LFS_NO_FLAT_MEM");
        uintptr_t flat_base = (no_flat && no_flat[0] == '1') ? 0 : mem_.flat_arena_base();
        if (flat_base != 0) {
            uc_set_flat_mem_base(uc_, flat_base);
            if (thread_id == 1) {
                std::fprintf(stderr, "[CPU] Flat 4 GiB direct-memory arena + native FP64 TCG JIT active (base=0x%llx)\n",
                             static_cast<unsigned long long>(flat_base));
            }
        } else if (thread_id == 1) {
            std::fprintf(stderr, "[CPU] SoftMMU fallback mode active (flat_arena=0)\n");
        }

        // Map all shared guest memory regions directly backed by host pointers (zero copy!)
        for (const auto& r : mem_.regions()) {
            if (r.guest_base == GuestMemory::IMAGE_BASE) {
                // Split PE image into R|X code (.text <= 0x187000) and R|W data (rest)
                // so writes to LFS globals in .data never trigger QEMU SMC checks!
                constexpr uint32_t CODE_SPLIT = 0x00187000;
                err = uc_mem_map_ptr(uc_, r.guest_base, CODE_SPLIT, UC_PROT_READ | UC_PROT_EXEC, r.host_ptr);
                if (err != UC_ERR_OK) return false;
                err = uc_mem_map_ptr(uc_, r.guest_base + CODE_SPLIT, r.size - CODE_SPLIT,
                                     UC_PROT_READ | UC_PROT_WRITE, r.host_ptr + CODE_SPLIT);
                if (err != UC_ERR_OK) return false;
                continue;
            }
            uint32_t uc_perms = UC_PROT_NONE;
            if (r.perms & 1) uc_perms |= UC_PROT_READ;
            if (r.perms & 2) uc_perms |= UC_PROT_WRITE;
            if (r.perms & 4) uc_perms |= UC_PROT_EXEC;

            err = uc_mem_map_ptr(uc_, r.guest_base, r.size, uc_perms, r.host_ptr);
            if (err != UC_ERR_OK) {
                std::fprintf(stderr, "[Unicorn] uc_mem_map_ptr(0x%08x, 0x%x) failed: %s\n",
                             r.guest_base, r.size, uc_strerror(err));
                return false;
            }
        }

        // Initialize Windows TEB fields at teb_base
        mem_.write<uint32_t>(teb_base + 0x00, 0xFFFFFFFFu); // SEH list head
        mem_.write<uint32_t>(teb_base + 0x04, stack_top);   // StackBase
        mem_.write<uint32_t>(teb_base + 0x08, stack_top - 0xE0000); // StackLimit
        mem_.write<uint32_t>(teb_base + 0x18, teb_base);    // Self (NtCurrentTeb)
        mem_.write<uint32_t>(teb_base + 0x20, 1000);        // ClientId.UniqueProcess
        mem_.write<uint32_t>(teb_base + 0x24, thread_id);   // ClientId.UniqueThread
        mem_.write<uint32_t>(teb_base + 0x30, peb_base);    // ProcessEnvironmentBlock

        // Set up per-thread GDT at teb_base + 0x2000 so FS points to teb_base
        uint32_t gdt_base = teb_base + 0x2000;
        uint64_t gdt[8] = {};
        gdt[0] = 0; // Null
        gdt[1] = make_gdt_entry(0, 0xFFFFF, 0x9A, 0xC); // 0x08: CS 32-bit flat code, DPL=0
        gdt[2] = make_gdt_entry(0, 0xFFFFF, 0x92, 0xC); // 0x10: DS/ES/SS 32-bit flat data, DPL=0
        gdt[3] = make_gdt_entry(teb_base, 0x4000, 0x92, 0x4); // 0x18: FS TEB segment (byte gran, 16KB)
        gdt[4] = make_gdt_entry(0, 0xFFFFF, 0x92, 0xC); // 0x20: GS flat

        void* gdt_host = mem_.to_host(gdt_base, sizeof(gdt));
        if (!gdt_host) return false;
        std::memcpy(gdt_host, gdt, sizeof(gdt));

        uc_x86_mmr gdtr{};
        gdtr.base = gdt_base;
        gdtr.limit = sizeof(gdt) - 1;
        uc_reg_write(uc_, UC_X86_REG_GDTR, &gdtr);

        int cs = 0x08, ds = 0x10, fs = 0x18, gs = 0x20;
        uc_reg_write(uc_, UC_X86_REG_CS, &cs);
        uc_reg_write(uc_, UC_X86_REG_DS, &ds);
        uc_reg_write(uc_, UC_X86_REG_ES, &ds);
        uc_reg_write(uc_, UC_X86_REG_SS, &ds);
        uc_reg_write(uc_, UC_X86_REG_FS, &fs);
        uc_reg_write(uc_, UC_X86_REG_GS, &gs);

        // Initialize ESP, EBP, EFLAGS, and x87 FPU control word (0x027F = standard Win32 53-bit/64-bit)
        set_reg(Reg32::ESP, stack_top);
        set_reg(Reg32::EBP, stack_top);
        set_reg(Reg32::EFLAGS, 0x00000202);
        uint16_t fpcw = 0x027F;
        uc_reg_write(uc_, UC_X86_REG_FPCW, &fpcw);

        // Install ranged code hook ONLY on THUNK_BASE..THUNK_BASE+THUNK_SIZE (zero overhead on LFS .text!)
        err = uc_hook_add(uc_, &thunk_hook_, UC_HOOK_CODE,
                          reinterpret_cast<void*>(&UnicornCpuContext::on_thunk_code),
                          this,
                          GuestMemory::THUNK_BASE + ThunkTable::SLOT_SIZE,
                          GuestMemory::THUNK_BASE + GuestMemory::THUNK_SIZE - 1);
        if (err != UC_ERR_OK) {
            std::fprintf(stderr, "[Unicorn] uc_hook_add(THUNK) failed: %s\n", uc_strerror(err));
            return false;
        }

        // Install invalid memory access hook for clear diagnostics
        err = uc_hook_add(uc_, &mem_hook_, UC_HOOK_MEM_UNMAPPED | UC_HOOK_MEM_PROT,
                          reinterpret_cast<void*>(&UnicornCpuContext::on_mem_invalid),
                          this, 1, 0);
        if (err != UC_ERR_OK) {
            std::fprintf(stderr, "[Unicorn] uc_hook_add(MEM) failed: %s\n", uc_strerror(err));
            return false;
        }

        return true;
    }

    void shutdown() override {
        if (uc_) {
            uc_close(uc_);
            uc_ = nullptr;
        }
    }

    uint32_t get_reg(Reg32 r) const override {
        uint32_t val = 0;
        if (uc_) uc_reg_read(uc_, to_uc_reg(r), &val);
        return val;
    }

    void set_reg(Reg32 r, uint32_t val) override {
        if (uc_) uc_reg_write(uc_, to_uc_reg(r), &val);
    }

    void set_st0(double val) override {
        if (!uc_) return;
        // Write IEEE-754 80-bit extended float into ST0 (Unicorn expects 10 bytes: 64-bit mantissa + 16-bit exp/sign)
        // Simpler: use long double on x86_64 or manual IEEE-754 double -> 80-bit extended conversion (works on ARM64 too!)
        uint64_t bits = 0;
        std::memcpy(&bits, &val, 8);
        uint16_t sign = static_cast<uint16_t>((bits >> 63) & 1);
        int32_t exp64 = static_cast<int32_t>((bits >> 52) & 0x7FF);
        uint64_t frac64 = bits & 0xFFFFFFFFFFFFFull;

        uint8_t fp80[10] = {};
        uint64_t mant80 = 0;
        uint16_t exp80 = 0;
        if (exp64 == 0 && frac64 == 0) {
            exp80 = static_cast<uint16_t>(sign << 15);
            mant80 = 0;
        } else if (exp64 == 0x7FF) {
            exp80 = static_cast<uint16_t>((sign << 15) | 0x7FFF);
            mant80 = (1ull << 63) | (frac64 << 11);
        } else {
            int32_t e = exp64 - 1023 + 16383;
            exp80 = static_cast<uint16_t>((sign << 15) | (e & 0x7FFF));
            mant80 = (1ull << 63) | (frac64 << 11);
        }
        std::memcpy(fp80, &mant80, 8);
        std::memcpy(fp80 + 8, &exp80, 2);
        uc_reg_write(uc_, UC_X86_REG_ST0, fp80);
    }

    uint32_t thread_id() const override { return thread_id_; }
    uint32_t teb_base() const override { return teb_base_; }

    bool run(uint32_t start_eip, uint32_t stop_addr) override {
        ++run_depth_;
        running_.store(true, std::memory_order_release);
        struct DepthGuard {
            UnicornCpuContext* self;
            ~DepthGuard() {
                if (--self->run_depth_ == 0) {
                    std::lock_guard<std::mutex> lk(self->pause_mtx_);
                    self->running_.store(false, std::memory_order_release);
                    self->pause_cv_.notify_all();
                }
            }
        } depth_guard{this};

        uint32_t eip = start_eip;
        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (pause_requested_.load(std::memory_order_acquire)) {
                enter_pause_barrier();
                if (stop_requested_.load(std::memory_order_acquire)) {
                    return true;
                }
            }

            pending_cb_thunk_ = 0;
            paused_at_thunk_ = false;
            post_thunk_paused_ = false;
            uc_err err = uc_emu_start(uc_, eip, stop_addr, 0, 0);

            if (post_thunk_paused_) {
                post_thunk_paused_ = false;
                set_reg(Reg32::ESP, post_thunk_new_esp_);
                eip = post_thunk_ret_eip_;
                set_reg(Reg32::EIP, eip);
                if (stop_addr != 0 && eip == stop_addr) {
                    return true;
                }
                continue;
            }

            if (paused_at_thunk_) {
                paused_at_thunk_ = false;
                eip = get_reg(Reg32::EIP);
                continue;
            }

            if (pending_cb_thunk_ != 0) {
                uint32_t thunk_id = pending_cb_thunk_;
                pending_cb_thunk_ = 0;

                const ThunkEntry* entry = thunks_.get_by_id(thunk_id);
                if (!entry || !entry->handler) return false;

                uint32_t esp = get_reg(Reg32::ESP);
                uint32_t ret_addr = mem_.read<uint32_t>(esp);

                ThunkCall call{*this, mem_, esp, ret_addr};
                last_thunk_id_.store(entry->id, std::memory_order_relaxed);
                auto t0 = std::chrono::steady_clock::now();
                entry->handler(call);
                auto dt = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - t0).count();
                thunk_time_ns_.fetch_add(static_cast<uint64_t>(dt > 0 ? dt : 0), std::memory_order_relaxed);

                if (stop_requested_.load(std::memory_order_acquire)) {
                    return true;
                }

                // Pop return address + stdcall arguments, resume at ret_addr
                set_reg(Reg32::ESP, esp + 4 + entry->stack_cleanup);
                eip = ret_addr;
                if (stop_addr != 0 && eip == stop_addr) {
                    return true;
                }
                continue;
            }

            if (err != UC_ERR_OK) {
                if (stop_requested_.load(std::memory_order_acquire)) return true;
                std::fprintf(stderr, "[Unicorn][tid=%u] Execution stopped with error: %s\n",
                             thread_id_, uc_strerror(err));
                dump_regs();
                return false;
            }

            // Reached stop_addr cleanly or stopped normally (including pause interrupt)
            uint32_t cur_eip = get_reg(Reg32::EIP);
            if (stop_addr != 0 && cur_eip == stop_addr) {
                return true;
            }
            if (stop_requested_.load(std::memory_order_acquire)) {
                return true;
            }
            eip = cur_eip;
        }
        return true;
    }

    uint32_t call_stdcall(uint32_t guest_fn, std::initializer_list<uint32_t> args) override {
        // Save volatile/callee state around nested callback
        uint32_t saved_eip = get_reg(Reg32::EIP);
        uint32_t saved_esp = get_reg(Reg32::ESP);
        uint32_t saved_ebx = get_reg(Reg32::EBX);
        uint32_t saved_esi = get_reg(Reg32::ESI);
        uint32_t saved_edi = get_reg(Reg32::EDI);
        uint32_t saved_ebp = get_reg(Reg32::EBP);

        uint32_t esp = saved_esp;
        // Align stack and push arguments right-to-left
        std::vector<uint32_t> arg_vec(args);
        for (auto it = arg_vec.rbegin(); it != arg_vec.rend(); ++it) {
            esp -= 4;
            mem_.write<uint32_t>(esp, *it);
        }
        // Push RETURN_SENTINEL as return address
        esp -= 4;
        mem_.write<uint32_t>(esp, thunks_.sentinel_addr());
        set_reg(Reg32::ESP, esp);

        run(guest_fn, thunks_.sentinel_addr());

        uint32_t result = get_reg(Reg32::EAX);

        set_reg(Reg32::EBX, saved_ebx);
        set_reg(Reg32::ESI, saved_esi);
        set_reg(Reg32::EDI, saved_edi);
        set_reg(Reg32::EBP, saved_ebp);
        set_reg(Reg32::ESP, saved_esp);
        set_reg(Reg32::EIP, saved_eip);
        return result;
    }

    void request_stop(uint32_t exit_code) override {
        exit_code_.store(exit_code, std::memory_order_relaxed);
        stop_requested_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(pause_mtx_);
            pause_cv_.notify_all();
        }
        if (uc_) uc_emu_stop(uc_);
    }

    bool is_stop_requested() const override {
        return stop_requested_.load(std::memory_order_acquire);
    }

    uint32_t exit_code() const override {
        return exit_code_.load(std::memory_order_relaxed);
    }

    void set_pause_barrier(std::function<void()> on_pause_barrier) override {
        std::lock_guard<std::mutex> lk(pause_mtx_);
        pause_barrier_ = std::move(on_pause_barrier);
    }

    void request_pause(bool paused) override {
        pause_requested_.store(paused, std::memory_order_release);
        if (!paused) {
            std::lock_guard<std::mutex> lk(pause_mtx_);
            pause_cv_.notify_all();
        }
    }

    bool is_paused() const override {
        return paused_.load(std::memory_order_acquire);
    }

    bool wait_until_paused(uint32_t timeout_ms) override {
        auto done = [this]() {
            return paused_.load(std::memory_order_acquire) ||
                   stop_requested_.load(std::memory_order_acquire) ||
                   !running_.load(std::memory_order_acquire);
        };
        std::unique_lock<std::mutex> lk(pause_mtx_);
        if (done()) return true;
        // Wait briefly for a natural thunk-boundary pause (<1ms during gameplay) so we
        // never race with Unicorn executing a thunk stub's RET imm16.
        uint32_t first_wait = std::min<uint32_t>(timeout_ms, 30u);
        if (pause_cv_.wait_for(lk, std::chrono::milliseconds(first_wait), done)) {
            return true;
        }
        // Still running after 30ms => pure-CPU loop with no thunks; safe to interrupt Unicorn.
        if (pause_requested_.load(std::memory_order_acquire) && uc_) {
            uc_emu_stop(uc_);
        }
        uint32_t rem = (timeout_ms > first_wait) ? (timeout_ms - first_wait) : 0u;
        return pause_cv_.wait_for(lk, std::chrono::milliseconds(rem), done);
    }

    uint64_t thunk_call_count() const override {
        return thunk_calls_.load(std::memory_order_relaxed);
    }

    uint64_t thunk_time_ns() const override {
        return thunk_time_ns_.load(std::memory_order_relaxed);
    }

    uint32_t last_thunk_id() const override {
        return last_thunk_id_.load(std::memory_order_relaxed);
    }

    void dump_regs() const override {
        uint32_t eip = get_reg(Reg32::EIP);
        uint32_t esp = get_reg(Reg32::ESP);
        std::fprintf(stderr,
            "  EAX=%08x EBX=%08x ECX=%08x EDX=%08x\n"
            "  ESI=%08x EDI=%08x EBP=%08x ESP=%08x\n"
            "  EIP=%08x EFLAGS=%08x\n",
            get_reg(Reg32::EAX), get_reg(Reg32::EBX), get_reg(Reg32::ECX), get_reg(Reg32::EDX),
            get_reg(Reg32::ESI), get_reg(Reg32::EDI), get_reg(Reg32::EBP), esp,
            eip, get_reg(Reg32::EFLAGS));
        std::fprintf(stderr, "  Stack [ESP..ESP+28]:");
        for (uint32_t i = 0; i < 8; ++i) {
            std::fprintf(stderr, " %08x", mem_.read<uint32_t>(esp + i * 4));
        }
        std::fprintf(stderr, "\n");
    }

private:
    void enter_pause_barrier() {
        std::function<void()> barrier;
        {
            std::lock_guard<std::mutex> lk(pause_mtx_);
            paused_.store(true, std::memory_order_release);
            barrier = pause_barrier_;
            pause_cv_.notify_all();
        }
        if (barrier) {
            barrier();
        } else {
            std::unique_lock<std::mutex> lk(pause_mtx_);
            pause_cv_.wait(lk, [this]() {
                return !pause_requested_.load(std::memory_order_acquire) ||
                       stop_requested_.load(std::memory_order_acquire);
            });
        }
        {
            std::lock_guard<std::mutex> lk(pause_mtx_);
            paused_.store(false, std::memory_order_release);
            pause_cv_.notify_all();
        }
    }

    static void on_thunk_code(uc_engine* uc, uint64_t address, uint32_t /*size*/, void* user_data) {
        auto* self = static_cast<UnicornCpuContext*>(user_data);
        // Safe-point pause BEFORE touching the thunk handler: on resume EIP restarts
        // at `address`, so the thunk runs cleanly once.
        if (self->pause_requested_.load(std::memory_order_acquire)) {
            self->paused_at_thunk_ = true;
            uc_emu_stop(uc);
            return;
        }
        const ThunkEntry* entry = self->thunks_.get_by_addr(static_cast<uint32_t>(address));
        if (!entry || !entry->handler) return;

        self->thunk_calls_.fetch_add(1, std::memory_order_relaxed);
        self->last_thunk_id_.store(entry->id, std::memory_order_relaxed);

        if (entry->may_callback) {
            // Stop Unicorn cleanly so the outer loop can execute nested call_stdcall() safely
            self->pending_cb_thunk_ = entry->id;
            uc_emu_stop(uc);
            return;
        }

        uint32_t esp = self->get_reg(Reg32::ESP);
        uint32_t ret_addr = self->mem_.read<uint32_t>(esp);
        ThunkCall call{*self, self->mem_, esp, ret_addr};
        auto t0 = std::chrono::steady_clock::now();
        entry->handler(call);
        auto dt = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        self->thunk_time_ns_.fetch_add(static_cast<uint64_t>(dt > 0 ? dt : 0), std::memory_order_relaxed);

        // If pause was requested while the handler was running, emulate RET imm16 in run()
        // so we never risk re-entering this thunk on resume.
        if (self->pause_requested_.load(std::memory_order_acquire)) {
            self->post_thunk_ret_eip_ = ret_addr;
            self->post_thunk_new_esp_ = esp + 4 + entry->stack_cleanup;
            self->post_thunk_paused_ = true;
            uc_emu_stop(uc);
            return;
        }
        // Unicorn now immediately executes the `RET imm16` instruction at `address`!
    }

    static bool on_mem_invalid(uc_engine* /*uc*/, uc_mem_type type, uint64_t address,
                               int size, int64_t value, void* user_data) {
        auto* self = static_cast<UnicornCpuContext*>(user_data);
        std::fprintf(stderr,
            "[Unicorn][tid=%u] INVALID MEM ACCESS type=%d addr=0x%08llx size=%d val=0x%llx at EIP=0x%08x\n",
            self->thread_id_, static_cast<int>(type),
            static_cast<unsigned long long>(address), size,
            static_cast<unsigned long long>(value), self->get_reg(Reg32::EIP));
        return false;
    }

    GuestMemory& mem_;
    ThunkTable& thunks_;
    uc_engine* uc_ = nullptr;
    uc_hook thunk_hook_ = 0;
    uc_hook mem_hook_ = 0;

    uint32_t thread_id_ = 1;
    uint32_t teb_base_ = 0;
    uint32_t pending_cb_thunk_ = 0;
    uint32_t run_depth_ = 0;
    bool paused_at_thunk_ = false;
    bool post_thunk_paused_ = false;
    uint32_t post_thunk_ret_eip_ = 0;
    uint32_t post_thunk_new_esp_ = 0;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> pause_requested_{false};
    std::atomic<bool> paused_{false};
    mutable std::mutex pause_mtx_;
    std::condition_variable pause_cv_;
    std::function<void()> pause_barrier_;
    std::atomic<uint32_t> exit_code_{0};
    std::atomic<uint64_t> thunk_calls_{0};
    std::atomic<uint64_t> thunk_time_ns_{0};
    std::atomic<uint32_t> last_thunk_id_{0};
};

} // namespace

std::unique_ptr<CpuContext> create_unicorn_cpu(GuestMemory& mem, ThunkTable& thunks) {
    return std::make_unique<UnicornCpuContext>(mem, thunks);
}

} // namespace lfs
