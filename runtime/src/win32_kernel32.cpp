#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace lfs {

namespace {

uint64_t now_ns() {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t).count());
}

// Convert Unix epoch seconds to Windows FILETIME (100ns ticks since 1601-01-01)
uint64_t unix_to_filetime(time_t sec, long nsec = 0) {
    constexpr uint64_t EPOCH_DIFF = 11644473600ULL;
    return (static_cast<uint64_t>(sec) + EPOCH_DIFF) * 10000000ULL + static_cast<uint64_t>(nsec / 100);
}

time_t filetime_to_unix(uint64_t ft) {
    constexpr uint64_t EPOCH_DIFF = 11644473600ULL;
    uint64_t sec = ft / 10000000ULL;
    return sec > EPOCH_DIFF ? static_cast<time_t>(sec - EPOCH_DIFF) : 0;
}

std::string utf16_to_utf8(const std::u16string& w) {
    std::string out;
    out.reserve(w.size());
    for (char16_t c : w) {
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

std::u16string utf8_to_utf16(const std::string& s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            out.push_back(c);
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            uint16_t cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3F);
            out.push_back(cp);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            uint16_t cp = ((c & 0x0F) << 12) |
                          ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6) |
                          (static_cast<uint8_t>(s[i + 2]) & 0x3F);
            out.push_back(cp);
            i += 3;
        } else {
            out.push_back(c);
            i += 1;
        }
    }
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Match Windows wildcard pattern (*, ?) case-insensitively
bool match_win_pattern(const std::string& pattern, const std::string& name) {
    std::string p = to_lower_ascii(pattern);
    std::string n = to_lower_ascii(name);
    if (p == "*.*" || p == "*") return true;
    return fnmatch(p.c_str(), n.c_str(), 0) == 0;
}

void write_find_data_a(GuestMemory& mem, uint32_t ptr, const fs::directory_entry& e) {
    void* raw = mem.to_host(ptr, 320);
    if (!raw) return;
    std::memset(raw, 0, 320);
    std::error_code ec;
    uint32_t attrs = e.is_directory(ec) ? 0x10u : 0x80u; // FILE_ATTRIBUTE_DIRECTORY / NORMAL
    mem.write<uint32_t>(ptr + 0, attrs);
    uint64_t fsize = e.is_regular_file(ec) ? e.file_size(ec) : 0;
    mem.write<uint32_t>(ptr + 28, static_cast<uint32_t>(fsize >> 32));
    mem.write<uint32_t>(ptr + 32, static_cast<uint32_t>(fsize & 0xFFFFFFFFu));

    struct stat st{};
    if (stat(e.path().c_str(), &st) == 0) {
        uint64_t ft = unix_to_filetime(st.st_mtime);
        mem.write<uint32_t>(ptr + 4,  static_cast<uint32_t>(ft & 0xFFFFFFFFu));
        mem.write<uint32_t>(ptr + 8,  static_cast<uint32_t>(ft >> 32));
        mem.write<uint32_t>(ptr + 12, static_cast<uint32_t>(ft & 0xFFFFFFFFu));
        mem.write<uint32_t>(ptr + 16, static_cast<uint32_t>(ft >> 32));
        mem.write<uint32_t>(ptr + 20, static_cast<uint32_t>(ft & 0xFFFFFFFFu));
        mem.write<uint32_t>(ptr + 24, static_cast<uint32_t>(ft >> 32));
    }

    std::string fname = e.path().filename().string();
    mem.write_cstr(ptr + 44, fname, 260);
    mem.write_cstr(ptr + 304, fname.substr(0, 13), 14);
}

void write_systemtime(GuestMemory& mem, uint32_t ptr, const struct tm& t, uint16_t ms = 0) {
    if (!mem.to_host(ptr, 16)) return;
    mem.write<uint16_t>(ptr + 0, static_cast<uint16_t>(t.tm_year + 1900));
    mem.write<uint16_t>(ptr + 2, static_cast<uint16_t>(t.tm_mon + 1));
    mem.write<uint16_t>(ptr + 4, static_cast<uint16_t>(t.tm_wday));
    mem.write<uint16_t>(ptr + 6, static_cast<uint16_t>(t.tm_mday));
    mem.write<uint16_t>(ptr + 8, static_cast<uint16_t>(t.tm_hour));
    mem.write<uint16_t>(ptr + 10, static_cast<uint16_t>(t.tm_min));
    mem.write<uint16_t>(ptr + 12, static_cast<uint16_t>(t.tm_sec));
    mem.write<uint16_t>(ptr + 14, ms);
}

} // namespace

Win32State::Win32State(GuestMemory& mem, ThunkTable& thunks, const HostPlatform& platform)
    : mem_(mem), thunks_(thunks), platform_(platform) {
    start_time_ns_ = now_ns();
    cwd_host_ = platform.game_dir.empty() ? "." : platform.game_dir;
    std::error_code ec;
    auto abs_p = fs::weakly_canonical(cwd_host_, ec);
    if (!ec) cwd_host_ = abs_p.string();
}

Win32State::~Win32State() {
    shutdown();
}

bool Win32State::init(uint32_t peb_base, uint32_t image_base, const std::string& cmdline) {
    peb_base_ = peb_base;
    image_base_ = image_base;

    // Allocate command line string in SYS memory
    std::string full_cmd = cmdline.empty() ? "C:\\LFS\\LFS.exe" : cmdline;
    cmdline_a_addr_ = mem_.alloc_sys(static_cast<uint32_t>(full_cmd.size() + 4));
    mem_.write_cstr(cmdline_a_addr_, full_cmd, full_cmd.size() + 1);

    // Environment strings (double-null terminated)
    std::string env = "PATH=C:\\WINDOWS;C:\\LFS\0TEMP=C:\\LFS\0TMP=C:\\LFS\0\0";
    env_a_addr_ = mem_.alloc_sys(static_cast<uint32_t>(env.size() + 4));
    std::memcpy(mem_.to_host(env_a_addr_, env.size()), env.data(), env.size());

    std::u16string env_w;
    for (char c : env) env_w.push_back(static_cast<uint8_t>(c));
    env_w_addr_ = mem_.alloc_sys(static_cast<uint32_t>(env_w.size() * 2 + 4));
    std::memcpy(mem_.to_host(env_w_addr_, env_w.size() * 2), env_w.data(), env_w.size() * 2);

    // Pre-allocate small winsock buffers
    hostent_buf_addr_ = mem_.alloc_sys(512);
    inet_ntoa_buf_addr_ = mem_.alloc_sys(64);

    // Standard handles (stdin=0x10, stdout=0x11, stderr=0x12)
    auto add_std = [&](uint32_t h, int fd) {
        Win32Handle wh;
        wh.kind = HandleKind::File;
        wh.file = std::make_shared<Win32File>();
        wh.file->fd = fd;
        wh.file->is_std = true;
        handles_[h] = std::move(wh);
    };
    add_std(0x10, STDIN_FILENO);
    add_std(0x11, STDOUT_FILENO);
    add_std(0x12, STDERR_FILENO);

    // Load GDI TrueType font if available
    if (!platform_.font_path.empty()) {
        init_gdi_font(platform_.font_path);
    } else {
        const char* fallbacks[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/system/fonts/Roboto-Regular.ttf",
            "/system/fonts/DroidSans.ttf"
        };
        for (const char* f : fallbacks) {
            if (access(f, R_OK) == 0 && init_gdi_font(f)) break;
        }
    }

    return true;
}

void Win32State::shutdown() {
    std::vector<std::shared_ptr<Win32Thread>> ths;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ths = threads_;
        threads_.clear();
    }
    for (auto& t : ths) {
        if (t->cpu) t->cpu->request_stop(0);
        {
            std::lock_guard<std::mutex> g(t->start_mtx);
            t->started = true;
            t->suspended = false;
        }
        t->start_cv.notify_all();
        if (t->host_thread.joinable()) t->host_thread.join();
    }

    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& kv : handles_) {
        if (kv.second.kind == HandleKind::File && kv.second.file && !kv.second.file->is_std && kv.second.file->fd >= 0) {
            ::close(kv.second.file->fd);
            kv.second.file->fd = -1;
        }
    }
    handles_.clear();
    for (auto& kv : sockets_) {
        if (kv.second.fd >= 0) ::close(kv.second.fd);
    }
    sockets_.clear();
}

void Win32State::register_all_thunks() {
    register_kernel32();
    register_user32();
    register_gdi32();
    register_misc();
}

std::string Win32State::resolve_path(const std::string& win_path, bool for_write) const {
    if (win_path.empty()) return cwd_host_;
    std::string p = win_path;
    std::replace(p.begin(), p.end(), '\\', '/');

    // Map "C:/LFS/..." or "C:/..." relative to game_dir
    if (p.size() >= 2 && p[1] == ':') {
        std::string rest = p.substr(2);
        while (!rest.empty() && rest[0] == '/') rest.erase(rest.begin());
        if (to_lower_ascii(rest.substr(0, 4)) == "lfs/") rest = rest.substr(4);
        else if (to_lower_ascii(rest) == "lfs") rest.clear();
        p = rest;
    }

    fs::path base = (!p.empty() && p[0] == '/') ? fs::path(platform_.game_dir) : fs::path(cwd_host_);
    if (!p.empty() && p[0] == '/') p.erase(p.begin());

    // Walk components case-insensitively so Linux/Android case-sensitive FS finds Windows filenames
    fs::path cur = base;
    size_t pos = 0;
    while (pos < p.size()) {
        size_t slash = p.find('/', pos);
        std::string comp = (slash == std::string::npos) ? p.substr(pos) : p.substr(pos, slash - pos);
        pos = (slash == std::string::npos) ? p.size() : slash + 1;
        if (comp.empty() || comp == ".") continue;
        if (comp == "..") {
            cur = cur.parent_path();
            continue;
        }

        fs::path direct = cur / comp;
        std::error_code ec;
        if (fs::exists(direct, ec)) {
            cur = direct;
            continue;
        }

        // Case-insensitive search in `cur`
        bool found = false;
        if (fs::is_directory(cur, ec)) {
            std::string comp_low = to_lower_ascii(comp);
            for (const auto& ent : fs::directory_iterator(cur, ec)) {
                if (to_lower_ascii(ent.path().filename().string()) == comp_low) {
                    cur = ent.path();
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            cur = direct;
            if (!for_write) {
                // Keep appending remaining components so caller gets clean ENOENT path
            }
        }
    }
    return cur.string();
}

std::string Win32State::current_dir_win() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::error_code ec;
    fs::path rel = fs::relative(cwd_host_, platform_.game_dir, ec);
    std::string out = "C:\\LFS";
    if (!ec && !rel.empty() && rel != ".") {
        std::string s = rel.string();
        std::replace(s.begin(), s.end(), '/', '\\');
        out += "\\" + s;
    }
    return out;
}

bool Win32State::set_current_dir(const std::string& win_path) {
    std::string resolved = resolve_path(win_path);
    std::error_code ec;
    if (!fs::is_directory(resolved, ec)) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    cwd_host_ = resolved;
    return true;
}

uint32_t Win32State::alloc_handle(Win32Handle h) {
    std::lock_guard<std::mutex> lock(mtx_);
    uint32_t id = next_handle_;
    next_handle_ += 4;
    handles_[id] = std::move(h);
    return id;
}

Win32Handle* Win32State::get_handle(uint32_t handle) {
    auto it = handles_.find(handle);
    return it != handles_.end() ? &it->second : nullptr;
}

bool Win32State::close_handle(uint32_t handle) {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = handles_.find(handle);
    if (it == handles_.end()) return false;
    if (it->second.kind == HandleKind::File && it->second.file && !it->second.file->is_std && it->second.file->fd >= 0) {
        ::close(it->second.file->fd);
        it->second.file->fd = -1;
    }
    handles_.erase(it);
    return true;
}

uint64_t Win32State::guest_now_ns() const {
    uint64_t frozen = clock_frozen_at_ns_.load(std::memory_order_acquire);
    uint64_t base = frozen ? frozen : now_ns();
    uint64_t paused = clock_paused_total_ns_.load(std::memory_order_acquire);
    return base > paused ? (base - paused) : 0;
}

void Win32State::set_clock_paused(bool paused) {
    if (paused) {
        uint64_t expected = 0;
        clock_frozen_at_ns_.compare_exchange_strong(expected, now_ns(), std::memory_order_acq_rel);
    } else {
        uint64_t frozen = clock_frozen_at_ns_.exchange(0, std::memory_order_acq_rel);
        if (frozen != 0) {
            uint64_t cur = now_ns();
            if (cur > frozen) {
                clock_paused_total_ns_.fetch_add(cur - frozen, std::memory_order_acq_rel);
            }
        }
    }
}

void Win32State::set_worker_threads_paused(bool paused) {
    workers_paused_.store(paused, std::memory_order_release);
    std::vector<std::shared_ptr<Win32Thread>> ths;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ths = threads_;
    }
    for (auto& t : ths) {
        if (t && !t->finished.load(std::memory_order_acquire) && t->cpu) {
            t->cpu->request_pause(paused);
        }
    }
}

uint32_t Win32State::get_tick_ms() const {
    uint64_t cur = guest_now_ns();
    uint64_t elapsed = cur > start_time_ns_ ? (cur - start_time_ns_) : 0;
    return static_cast<uint32_t>(elapsed / 1000000ULL) + 1000u;
}

uint32_t Win32State::get_last_error(uint32_t tid) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = last_errors_.find(tid);
    return it != last_errors_.end() ? it->second : 0;
}

void Win32State::set_last_error(uint32_t tid, uint32_t err) {
    std::lock_guard<std::mutex> lock(mtx_);
    last_errors_[tid] = err;
}

uint32_t Win32State::tls_alloc() {
    std::lock_guard<std::mutex> lock(mtx_);
    return next_tls_++;
}

bool Win32State::tls_set(uint32_t tid, uint32_t idx, uint32_t val) {
    std::lock_guard<std::mutex> lock(mtx_);
    tls_values_[tid][idx] = val;
    return true;
}

uint32_t Win32State::tls_get(uint32_t tid, uint32_t idx) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = tls_values_.find(tid);
    if (it == tls_values_.end()) return 0;
    auto it2 = it->second.find(idx);
    return it2 != it->second.end() ? it2->second : 0;
}

void Win32State::register_kernel32() {
    auto K = [&](const char* fn, uint16_t nargs, ThunkHandler h, bool cb = false) {
        thunks_.register_thunk(make_import_key("KERNEL32.DLL", fn), nargs, std::move(h), cb);
    };

    // --- Heap & Memory ---
    K("HeapCreate", 3, [](ThunkCall& c) { c.set_ret(0x00500001); });
    K("HeapDestroy", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("GetProcessHeap", 0, [](ThunkCall& c) { c.set_ret(0x00500001); });
    K("HeapAlloc", 3, [](ThunkCall& c) {
        uint32_t flags = c.arg(1), size = c.arg(2);
        c.set_ret(c.mem.heap_alloc(size, (flags & 0x8) != 0));
    });
    K("HeapReAlloc", 4, [](ThunkCall& c) {
        uint32_t flags = c.arg(1), ptr = c.arg(2), size = c.arg(3);
        c.set_ret(c.mem.heap_realloc(ptr, size, (flags & 0x8) != 0));
    });
    K("HeapFree", 3, [](ThunkCall& c) {
        c.set_ret(c.mem.heap_free(c.arg(2)) ? 1 : 0);
    });
    K("HeapSize", 3, [](ThunkCall& c) {
        c.set_ret(c.mem.heap_size(c.arg(2)));
    });
    K("VirtualAlloc", 4, [](ThunkCall& c) {
        uint32_t addr = c.arg(0), size = c.arg(1), alloc_type = c.arg(2);
        constexpr uint32_t MEM_COMMIT  = 0x1000;
        constexpr uint32_t MEM_RESERVE = 0x2000;
        if (addr != 0 && (alloc_type & MEM_COMMIT) && !(alloc_type & MEM_RESERVE)) {
            uint32_t page = addr & ~0xFFFu;
            uint32_t check_sz = size ? size : 4096;
            if (c.mem.to_host(page, check_sz)) {
                c.set_ret(page);
                return;
            }
        }
        c.set_ret(c.mem.virtual_alloc(addr, size));
    });
    K("VirtualFree", 3, [](ThunkCall& c) {
        uint32_t free_type = c.arg(2);
        if (free_type & 0x8000) c.mem.virtual_free(c.arg(0));
        c.set_ret(1);
    });
    K("GlobalAlloc", 2, [](ThunkCall& c) {
        uint32_t flags = c.arg(0), size = c.arg(1);
        c.set_ret(c.mem.heap_alloc(size, (flags & 0x40) != 0));
    });
    K("GlobalLock", 1, [](ThunkCall& c) { c.set_ret(c.arg(0)); });
    K("GlobalUnlock", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("GlobalFree", 1, [](ThunkCall& c) { c.mem.heap_free(c.arg(0)); c.set_ret(0); });
    K("IsBadReadPtr", 2, [](ThunkCall& c) {
        c.set_ret(c.mem.to_host(c.arg(0), c.arg(1) ? c.arg(1) : 1) ? 0 : 1);
    });
    K("IsBadWritePtr", 2, [](ThunkCall& c) {
        c.set_ret(c.mem.to_host(c.arg(0), c.arg(1) ? c.arg(1) : 1) ? 0 : 1);
    });
    K("IsBadCodePtr", 1, [](ThunkCall& c) {
        c.set_ret(c.mem.to_host(c.arg(0), 1) ? 0 : 1);
    });

    // --- File I/O ---
    auto do_create_file = [this](ThunkCall& c, const std::string& win_path) {
        uint32_t access = c.arg(1);
        uint32_t disp = c.arg(4);
        bool write = (access & 0x40000000u) != 0 || (access & 0x10000000u) != 0;
        bool read  = (access & 0x80000000u) != 0 || (access & 0x10000000u) != 0 || !write;
        std::string host_path = resolve_path(win_path, write);

        int flags = 0;
        if (read && write) flags = O_RDWR;
        else if (write) flags = O_WRONLY;
        else flags = O_RDONLY;

        switch (disp) {
            case 1: flags |= O_CREAT | O_EXCL; break;  // CREATE_NEW
            case 2: flags |= O_CREAT | O_TRUNC; break; // CREATE_ALWAYS
            case 3: break;                             // OPEN_EXISTING
            case 4: flags |= O_CREAT; break;           // OPEN_ALWAYS
            case 5: flags |= O_TRUNC; break;           // TRUNCATE_EXISTING
            default: break;
        }

        if (write) {
            std::error_code ec;
            fs::create_directories(fs::path(host_path).parent_path(), ec);
        }

        int fd = ::open(host_path.c_str(), flags, 0666);
        if (fd < 0) {
            set_last_error(c.cpu.thread_id(), errno == ENOENT ? 2 : (errno == EEXIST ? 80 : 5));
            c.set_ret(0xFFFFFFFFu); // INVALID_HANDLE_VALUE
            return;
        }
        Win32Handle wh;
        wh.kind = HandleKind::File;
        wh.file = std::make_shared<Win32File>();
        wh.file->fd = fd;
        wh.file->host_path = host_path;
        set_last_error(c.cpu.thread_id(), 0);
        c.set_ret(alloc_handle(std::move(wh)));
    };

    K("CreateFileA", 7, [do_create_file](ThunkCall& c) {
        do_create_file(c, c.arg_cstr(0));
    });
    K("CreateFileW", 7, [do_create_file](ThunkCall& c) {
        do_create_file(c, utf16_to_utf8(c.arg_wstr(0)));
    });
    K("ReadFile", 5, [this](ThunkCall& c) {
        uint32_t h = c.arg(0), buf_va = c.arg(1), to_read = c.arg(2), read_va = c.arg(3);
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(h);
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        if (fd < 0) { set_last_error(c.cpu.thread_id(), 6); c.set_ret(0); return; }
        void* dst = c.mem.to_host(buf_va, to_read);
        if (!dst && to_read > 0) { c.set_ret(0); return; }
        ssize_t n = to_read ? ::read(fd, dst, to_read) : 0;
        if (n < 0) { set_last_error(c.cpu.thread_id(), 5); c.set_ret(0); return; }
        if (read_va) c.mem.write<uint32_t>(read_va, static_cast<uint32_t>(n));
        c.set_ret(1);
    });
    K("WriteFile", 5, [this](ThunkCall& c) {
        uint32_t h = c.arg(0), buf_va = c.arg(1), to_write = c.arg(2), written_va = c.arg(3);
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(h);
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        if (fd < 0) { set_last_error(c.cpu.thread_id(), 6); c.set_ret(0); return; }
        void* src = c.mem.to_host(buf_va, to_write);
        if (!src && to_write > 0) { c.set_ret(0); return; }
        ssize_t n = to_write ? ::write(fd, src, to_write) : 0;
        if (n < 0) { set_last_error(c.cpu.thread_id(), 5); c.set_ret(0); return; }
        if (written_va) c.mem.write<uint32_t>(written_va, static_cast<uint32_t>(n));
        c.set_ret(1);
    });
    K("SetFilePointer", 4, [this](ThunkCall& c) {
        uint32_t h = c.arg(0);
        int32_t dist_lo = static_cast<int32_t>(c.arg(1));
        uint32_t dist_hi_va = c.arg(2);
        uint32_t method = c.arg(3);
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(h);
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        if (fd < 0) { c.set_ret(0xFFFFFFFFu); return; }
        int64_t off = dist_lo;
        if (dist_hi_va) {
            int32_t hi = c.mem.read<int32_t>(dist_hi_va);
            off = (static_cast<int64_t>(hi) << 32) | static_cast<uint32_t>(dist_lo);
        }
        int whence = (method == 1) ? SEEK_CUR : (method == 2 ? SEEK_END : SEEK_SET);
        off_t res = ::lseek(fd, off, whence);
        if (res < 0) { set_last_error(c.cpu.thread_id(), 131); c.set_ret(0xFFFFFFFFu); return; }
        if (dist_hi_va) c.mem.write<int32_t>(dist_hi_va, static_cast<int32_t>(res >> 32));
        c.set_ret(static_cast<uint32_t>(res & 0xFFFFFFFFu));
    });
    K("SetEndOfFile", 1, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        if (fd < 0) { c.set_ret(0); return; }
        off_t pos = ::lseek(fd, 0, SEEK_CUR);
        c.set_ret((pos >= 0 && ::ftruncate(fd, pos) == 0) ? 1 : 0);
    });
    K("FlushFileBuffers", 1, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        if (fd >= 0) ::fsync(fd);
        c.set_ret(1);
    });
    K("CloseHandle", 1, [this](ThunkCall& c) {
        c.set_ret(close_handle(c.arg(0)) ? 1 : 0);
    });
    K("GetFileType", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto* wh = get_handle(c.arg(0));
        if (!wh || wh->kind != HandleKind::File) { c.set_ret(0); return; }
        c.set_ret(wh->file->is_std ? 2u : 1u); // FILE_TYPE_CHAR / FILE_TYPE_DISK
    });
    K("GetStdHandle", 1, [](ThunkCall& c) {
        int32_t n = static_cast<int32_t>(c.arg(0));
        if (n == -10) c.set_ret(0x10);
        else if (n == -11) c.set_ret(0x11);
        else if (n == -12) c.set_ret(0x12);
        else c.set_ret(0xFFFFFFFFu);
    });
    K("SetStdHandle", 2, [](ThunkCall& c) { c.set_ret(1); });
    K("SetHandleCount", 1, [](ThunkCall& c) { c.set_ret(c.arg(0)); });
    K("SetFileApisToANSI", 0, [](ThunkCall&) {});
    K("GetFileAttributesA", 1, [this](ThunkCall& c) {
        std::string p = resolve_path(c.arg_cstr(0));
        struct stat st{};
        if (::stat(p.c_str(), &st) != 0) {
            set_last_error(c.cpu.thread_id(), 2);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        c.set_ret(S_ISDIR(st.st_mode) ? 0x10u : 0x80u);
    });
    K("SetFileAttributesW", 2, [](ThunkCall& c) { c.set_ret(1); });
    K("GetFileTime", 4, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::File && wh->file) fd = wh->file->fd;
        }
        struct stat st{};
        if (fd < 0 || ::fstat(fd, &st) != 0) { c.set_ret(0); return; }
        auto write_ft = [&](uint32_t va, time_t t) {
            if (!va) return;
            uint64_t ft = unix_to_filetime(t);
            c.mem.write<uint32_t>(va, static_cast<uint32_t>(ft & 0xFFFFFFFFu));
            c.mem.write<uint32_t>(va + 4, static_cast<uint32_t>(ft >> 32));
        };
        write_ft(c.arg(1), st.st_ctime);
        write_ft(c.arg(2), st.st_atime);
        write_ft(c.arg(3), st.st_mtime);
        c.set_ret(1);
    });
    K("SetFileTime", 4, [](ThunkCall& c) { c.set_ret(1); });
    K("DeleteFileA", 1, [this](ThunkCall& c) {
        std::string p = resolve_path(c.arg_cstr(0));
        c.set_ret(::unlink(p.c_str()) == 0 ? 1 : 0);
    });
    K("MoveFileA", 2, [this](ThunkCall& c) {
        std::string src = resolve_path(c.arg_cstr(0));
        std::string dst = resolve_path(c.arg_cstr(1), true);
        c.set_ret(::rename(src.c_str(), dst.c_str()) == 0 ? 1 : 0);
    });
    K("CopyFileA", 3, [this](ThunkCall& c) {
        std::string src = resolve_path(c.arg_cstr(0));
        std::string dst = resolve_path(c.arg_cstr(1), true);
        std::error_code ec;
        bool ok = fs::copy_file(src, dst, c.arg(2) ? fs::copy_options::none : fs::copy_options::overwrite_existing, ec);
        c.set_ret(ok ? 1 : 0);
    });
    K("CreateDirectoryA", 2, [this](ThunkCall& c) {
        std::string p = resolve_path(c.arg_cstr(0), true);
        std::error_code ec;
        fs::create_directories(p, ec);
        c.set_ret(!ec ? 1 : 0);
    });
    K("CreateDirectoryW", 2, [this](ThunkCall& c) {
        std::string p = resolve_path(utf16_to_utf8(c.arg_wstr(0)), true);
        std::error_code ec;
        fs::create_directories(p, ec);
        c.set_ret(!ec ? 1 : 0);
    });
    K("FindFirstFileA", 2, [this](ThunkCall& c) {
        std::string raw = c.arg_cstr(0);
        uint32_t data_va = c.arg(1);
        std::replace(raw.begin(), raw.end(), '\\', '/');
        std::string dir_part = ".";
        std::string pat = raw;
        auto slash = raw.find_last_of('/');
        if (slash != std::string::npos) {
            dir_part = raw.substr(0, slash);
            pat = raw.substr(slash + 1);
        }
        std::string host_dir = resolve_path(dir_part);
        auto f = std::make_shared<Win32Find>();
        std::error_code ec;
        if (fs::is_directory(host_dir, ec)) {
            for (const auto& ent : fs::directory_iterator(host_dir, ec)) {
                if (match_win_pattern(pat, ent.path().filename().string())) {
                    f->entries.push_back(ent);
                }
            }
            std::sort(f->entries.begin(), f->entries.end(),
                      [](const fs::directory_entry& a, const fs::directory_entry& b) {
                          return a.path().filename().string() < b.path().filename().string();
                      });
        }
        if (f->entries.empty()) {
            set_last_error(c.cpu.thread_id(), 2);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        write_find_data_a(c.mem, data_va, f->entries[0]);
        f->index = 1;
        Win32Handle wh;
        wh.kind = HandleKind::Find;
        wh.find = f;
        c.set_ret(alloc_handle(std::move(wh)));
    });
    K("FindNextFileA", 2, [this](ThunkCall& c) {
        std::shared_ptr<Win32Find> f;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Find) f = wh->find;
        }
        if (!f || f->index >= f->entries.size()) {
            set_last_error(c.cpu.thread_id(), 18); // ERROR_NO_MORE_FILES
            c.set_ret(0);
            return;
        }
        write_find_data_a(c.mem, c.arg(1), f->entries[f->index++]);
        c.set_ret(1);
    });
    K("FindClose", 1, [this](ThunkCall& c) {
        c.set_ret(close_handle(c.arg(0)) ? 1 : 0);
    });
    K("GetCurrentDirectoryA", 2, [this](ThunkCall& c) {
        std::string dir = current_dir_win();
        uint32_t buflen = c.arg(0), buf_va = c.arg(1);
        if (buflen == 0 || !buf_va) { c.set_ret(static_cast<uint32_t>(dir.size() + 1)); return; }
        c.set_ret(c.mem.write_cstr(buf_va, dir, buflen));
    });
    K("SetCurrentDirectoryA", 1, [this](ThunkCall& c) {
        c.set_ret(set_current_dir(c.arg_cstr(0)) ? 1 : 0);
    });
    K("GetModuleFileNameA", 3, [](ThunkCall& c) {
        std::string path = "C:\\LFS\\LFS.exe";
        c.set_ret(c.mem.write_cstr(c.arg(1), path, c.arg(2)));
    });

    // --- Process, Environment, Dynamic Libraries ---
    K("GetCommandLineA", 0, [this](ThunkCall& c) { c.set_ret(cmdline_a_addr_); });
    K("GetStartupInfoA", 1, [](ThunkCall& c) {
        uint32_t va = c.arg(0);
        if (void* p = c.mem.to_host(va, 68)) {
            std::memset(p, 0, 68);
            c.mem.write<uint32_t>(va, 68);
        }
    });
    K("GetEnvironmentStrings", 0, [this](ThunkCall& c) { c.set_ret(env_a_addr_); });
    K("GetEnvironmentStringsW", 0, [this](ThunkCall& c) { c.set_ret(env_w_addr_); });
    K("FreeEnvironmentStringsA", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("FreeEnvironmentStringsW", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("GetEnvironmentVariableA", 3, [](ThunkCall& c) { c.set_ret(0); });
    K("SetEnvironmentVariableA", 2, [](ThunkCall& c) { c.set_ret(1); });
    K("GetVersion", 0, [](ThunkCall& c) { c.set_ret(0x1DB10106u); }); // Win7 6.1 build 7601
    K("GetVersionExA", 1, [](ThunkCall& c) {
        uint32_t va = c.arg(0);
        uint32_t sz = c.mem.read<uint32_t>(va);
        if (sz >= 148) {
            c.mem.write<uint32_t>(va + 4, 6);    // dwMajorVersion (Win7)
            c.mem.write<uint32_t>(va + 8, 1);    // dwMinorVersion
            c.mem.write<uint32_t>(va + 12, 7601);// dwBuildNumber
            c.mem.write<uint32_t>(va + 16, 2);   // VER_PLATFORM_WIN32_NT
            c.mem.write_cstr(va + 20, "", 128);
        }
        c.set_ret(1);
    });
    K("GetCurrentProcess", 0, [](ThunkCall& c) { c.set_ret(0xFFFFFFFFu); });
    K("GetProcessAffinityMask", 3, [](ThunkCall& c) {
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), 0xFF);
        if (c.arg(2)) c.mem.write<uint32_t>(c.arg(2), 0xFF);
        c.set_ret(1);
    });
    K("SetProcessAffinityMask", 2, [](ThunkCall& c) { c.set_ret(1); });
    K("ExitProcess", 1, [this](ThunkCall& c) {
        uint32_t code = c.arg(0);
        std::fprintf(stderr, "[KERNEL32] ExitProcess(%u)\n", code);
        if (platform_.on_process_exit) platform_.on_process_exit(code);
        c.cpu.request_stop(code);
    });
    K("TerminateProcess", 2, [this](ThunkCall& c) {
        uint32_t code = c.arg(1);
        std::fprintf(stderr, "[KERNEL32] TerminateProcess(%u)\n", code);
        if (platform_.on_process_exit) platform_.on_process_exit(code);
        c.cpu.request_stop(code);
        c.set_ret(1);
    });
    K("CreateProcessA", 10, [](ThunkCall& c) {
        std::fprintf(stderr, "[KERNEL32] CreateProcessA(%s) ignored\n", c.arg_cstr(1).c_str());
        c.set_ret(0);
    });
    K("GetExitCodeProcess", 2, [](ThunkCall& c) {
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), 0);
        c.set_ret(1);
    });

    auto load_dll = [this](const std::string& raw_name) -> uint32_t {
        std::string norm = normalize_dll_name(raw_name);
        // Reject optional VR/TrackIR DLLs so LFS cleanly disables VR/TrackIR
        if (norm == "LFSOPENVR.DLL" || norm == "LFSRIFTVR.DLL" || norm == "OPENVR_API.DLL" ||
            norm == "NPCLIENT.DLL" || norm == "D3D11.DLL") {
            return 0;
        }
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = modules_by_name_.find(norm);
        if (it != modules_by_name_.end()) return it->second;
        uint32_t hmod = next_hmodule_;
        next_hmodule_ += 0x10000;
        modules_by_name_[norm] = hmod;
        loaded_modules_[hmod] = norm;
        std::fprintf(stderr, "[KERNEL32] LoadLibrary(%s) -> 0x%08x\n", norm.c_str(), hmod);
        return hmod;
    };

    K("GetModuleHandleA", 1, [this, load_dll](ThunkCall& c) {
        uint32_t name_va = c.arg(0);
        if (name_va == 0) { c.set_ret(image_base_); return; }
        std::string nm = normalize_dll_name(c.arg_cstr(0));
        if (nm == "LFS.EXE.DLL") { c.set_ret(image_base_); return; }
        c.set_ret(load_dll(nm));
    });
    K("LoadLibraryA", 1, [load_dll](ThunkCall& c) { c.set_ret(load_dll(c.arg_cstr(0))); });
    K("LoadLibraryExA", 3, [load_dll](ThunkCall& c) { c.set_ret(load_dll(c.arg_cstr(0))); });
    K("FreeLibrary", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("GetProcAddress", 2, [this](ThunkCall& c) {
        uint32_t hmod = c.arg(0);
        uint32_t proc_arg = c.arg(1);
        std::string dll;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = loaded_modules_.find(hmod);
            if (it != loaded_modules_.end()) dll = it->second;
        }
        if (dll.empty()) { c.set_ret(0); return; }
        std::string proc = (proc_arg < 0x10000) ? ("#" + std::to_string(proc_arg)) : c.arg_cstr(1);
        uint32_t va = thunks_.find_by_name(dll + "!" + proc);
        if (!va && dyn_resolver_) {
            va = dyn_resolver_(dll, proc);
        }
        std::fprintf(stderr, "[KERNEL32] GetProcAddress(%s, %s) -> 0x%08x\n", dll.c_str(), proc.c_str(), va);
        c.set_ret(va);
    });

    // --- Threads, Sync, TLS ---
    K("CreateThread", 6, [this](ThunkCall& c) {
        uint32_t start_fn = c.arg(2);
        uint32_t param = c.arg(3);
        uint32_t flags = c.arg(4);
        uint32_t tid_out_va = c.arg(5);

        uint32_t stack_top = 0, teb_base = 0;
        int slot = mem_.alloc_thread_slot(stack_top, teb_base);
        if (slot < 0) { c.set_ret(0); return; }

        auto th = std::make_shared<Win32Thread>();
        {
            std::lock_guard<std::mutex> lock(mtx_);
            th->tid = next_tid_++;
        }
        th->entry_fn = start_fn;
        th->param = param;
        th->stack_slot = slot;
        th->stack_top = stack_top;
        th->teb_base = teb_base;
        th->suspended = (flags & 0x4) != 0; // CREATE_SUSPENDED
        th->started = !th->suspended;

        if (tid_out_va) c.mem.write<uint32_t>(tid_out_va, th->tid);

        std::fprintf(stderr, "[KERNEL32] CreateThread(fn=0x%08x, param=0x%08x, flags=0x%x) -> tid=%u\n",
                     start_fn, param, flags, th->tid);

        th->host_thread = std::thread([this, th]() {
            if (th->suspended) {
                std::unique_lock<std::mutex> lk(th->start_mtx);
                th->start_cv.wait(lk, [&]() { return !th->suspended || th->started.load(); });
            }
            auto cpu = create_unicorn_cpu(mem_, thunks_);
            if (cpu && cpu->init(th->tid, th->stack_top, th->teb_base, peb_base_)) {
                if (workers_paused_.load(std::memory_order_acquire)) {
                    cpu->request_pause(true);
                }
                th->cpu = std::move(cpu);
                uint32_t rc = th->cpu->call_stdcall(th->entry_fn, {th->param});
                th->exit_code.store(rc);
            }
            th->finished.store(true);
            mem_.free_thread_slot(th->stack_slot);
        });

        {
            std::lock_guard<std::mutex> lock(mtx_);
            threads_.push_back(th);
            has_worker_threads_.store(true, std::memory_order_release);
        }
        Win32Handle wh;
        wh.kind = HandleKind::Thread;
        wh.thread = th;
        c.set_ret(alloc_handle(std::move(wh)));
    });
    K("ResumeThread", 1, [this](ThunkCall& c) {
        std::shared_ptr<Win32Thread> th;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Thread) th = wh->thread;
        }
        if (th) {
            {
                std::lock_guard<std::mutex> lk(th->start_mtx);
                th->suspended = false;
                th->started = true;
            }
            th->start_cv.notify_all();
            c.set_ret(1);
        } else {
            c.set_ret(0);
        }
    });
    K("ExitThread", 1, [](ThunkCall& c) { c.cpu.request_stop(c.arg(0)); });
    K("GetCurrentThreadId", 0, [](ThunkCall& c) { c.set_ret(c.cpu.thread_id()); });
    K("Sleep", 1, [](ThunkCall& c) {
        uint32_t ms = c.arg(0);
        if (ms == 0) std::this_thread::yield();
        else std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(ms, 50)));
    });
    K("TlsAlloc", 0, [this](ThunkCall& c) { c.set_ret(tls_alloc()); });
    K("TlsSetValue", 2, [this](ThunkCall& c) { c.set_ret(tls_set(c.cpu.thread_id(), c.arg(0), c.arg(1)) ? 1 : 0); });
    K("TlsGetValue", 1, [this](ThunkCall& c) { c.set_ret(tls_get(c.cpu.thread_id(), c.arg(0))); });

    auto get_cs = [this](uint32_t cs_va) -> std::recursive_mutex& {
        std::lock_guard<std::mutex> lock(mtx_);
        auto& ptr = crit_secs_[cs_va];
        if (!ptr) ptr = std::make_unique<std::recursive_mutex>();
        return *ptr;
    };
    K("InitializeCriticalSection", 1, [this, get_cs](ThunkCall& c) {
        if (has_worker_threads_.load(std::memory_order_acquire)) (void)get_cs(c.arg(0));
    });
    K("DeleteCriticalSection", 1, [this](ThunkCall& c) {
        if (!has_worker_threads_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(mtx_);
        crit_secs_.erase(c.arg(0));
    });
    K("EnterCriticalSection", 1, [this, get_cs](ThunkCall& c) {
        if (!has_worker_threads_.load(std::memory_order_acquire)) return;
        get_cs(c.arg(0)).lock();
    });
    K("LeaveCriticalSection", 1, [this, get_cs](ThunkCall& c) {
        if (!has_worker_threads_.load(std::memory_order_acquire)) return;
        get_cs(c.arg(0)).unlock();
    });

    K("CreateEventA", 4, [this](ThunkCall& c) {
        auto ev = std::make_shared<Win32Event>();
        ev->manual_reset = (c.arg(1) != 0);
        ev->signaled = (c.arg(2) != 0);
        Win32Handle wh;
        wh.kind = HandleKind::Event;
        wh.event = ev;
        c.set_ret(alloc_handle(std::move(wh)));
    });
    K("SetEvent", 1, [this](ThunkCall& c) {
        std::shared_ptr<Win32Event> ev;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Event) ev = wh->event;
        }
        if (ev) {
            std::lock_guard<std::mutex> lk(ev->mtx);
            ev->signaled = true;
            ev->cv.notify_all();
        }
        c.set_ret(1);
    });
    K("WaitForSingleObject", 2, [this](ThunkCall& c) {
        uint32_t h = c.arg(0), timeout = c.arg(1);
        Win32Handle copy;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(h);
            if (!wh) { c.set_ret(0xFFFFFFFFu); return; }
            copy = *wh;
        }
        if (copy.kind == HandleKind::Event && copy.event) {
            std::unique_lock<std::mutex> lk(copy.event->mtx);
            if (!copy.event->signaled) {
                if (timeout == 0) { c.set_ret(0x102); return; } // WAIT_TIMEOUT
                uint32_t wait_ms = (timeout == 0xFFFFFFFFu) ? 50 : std::min<uint32_t>(timeout, 50);
                if (!copy.event->cv.wait_for(lk, std::chrono::milliseconds(wait_ms),
                                             [&]() { return copy.event->signaled; })) {
                    c.set_ret(0x102);
                    return;
                }
            }
            if (!copy.event->manual_reset) copy.event->signaled = false;
            c.set_ret(0);
            return;
        }
        if (copy.kind == HandleKind::Thread && copy.thread) {
            if (copy.thread->finished.load()) { c.set_ret(0); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(timeout, 20)));
            c.set_ret(copy.thread->finished.load() ? 0u : 0x102u);
            return;
        }
        c.set_ret(0);
    });
    K("InterlockedIncrement", 1, [](ThunkCall& c) {
        auto* p = c.mem.ptr<int32_t>(c.arg(0));
        c.set_ret(p ? static_cast<uint32_t>(__atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST)) : 0);
    });
    K("InterlockedDecrement", 1, [](ThunkCall& c) {
        auto* p = c.mem.ptr<int32_t>(c.arg(0));
        c.set_ret(p ? static_cast<uint32_t>(__atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST)) : 0);
    });
    K("InterlockedExchange", 2, [](ThunkCall& c) {
        auto* p = c.mem.ptr<int32_t>(c.arg(0));
        int32_t val = static_cast<int32_t>(c.arg(1));
        c.set_ret(p ? static_cast<uint32_t>(__atomic_exchange_n(p, val, __ATOMIC_SEQ_CST)) : 0);
    });

    // --- Time ---
    K("GetSystemTimeAsFileTime", 1, [](ThunkCall& c) {
        uint64_t ft = unix_to_filetime(std::time(nullptr));
        c.mem.write<uint32_t>(c.arg(0), static_cast<uint32_t>(ft & 0xFFFFFFFFu));
        c.mem.write<uint32_t>(c.arg(0) + 4, static_cast<uint32_t>(ft >> 32));
    });
    K("GetLocalTime", 1, [](ThunkCall& c) {
        time_t now = std::time(nullptr);
        struct tm t{};
        localtime_r(&now, &t);
        write_systemtime(c.mem, c.arg(0), t);
    });
    K("FileTimeToLocalFileTime", 2, [](ThunkCall& c) {
        uint64_t ft = c.mem.read<uint32_t>(c.arg(0)) | (static_cast<uint64_t>(c.mem.read<uint32_t>(c.arg(0) + 4)) << 32);
        c.mem.write<uint32_t>(c.arg(1), static_cast<uint32_t>(ft & 0xFFFFFFFFu));
        c.mem.write<uint32_t>(c.arg(1) + 4, static_cast<uint32_t>(ft >> 32));
        c.set_ret(1);
    });
    K("FileTimeToSystemTime", 2, [](ThunkCall& c) {
        uint64_t ft = c.mem.read<uint32_t>(c.arg(0)) | (static_cast<uint64_t>(c.mem.read<uint32_t>(c.arg(0) + 4)) << 32);
        time_t sec = filetime_to_unix(ft);
        struct tm t{};
        gmtime_r(&sec, &t);
        write_systemtime(c.mem, c.arg(1), t);
        c.set_ret(1);
    });
    K("SystemTimeToTzSpecificLocalTime", 3, [](ThunkCall& c) {
        if (void* src = c.mem.to_host(c.arg(1), 16)) {
            if (void* dst = c.mem.to_host(c.arg(2), 16)) std::memcpy(dst, src, 16);
        }
        c.set_ret(1);
    });
    K("CompareFileTime", 2, [](ThunkCall& c) {
        uint64_t a = c.mem.read<uint32_t>(c.arg(0)) | (static_cast<uint64_t>(c.mem.read<uint32_t>(c.arg(0) + 4)) << 32);
        uint64_t b = c.mem.read<uint32_t>(c.arg(1)) | (static_cast<uint64_t>(c.mem.read<uint32_t>(c.arg(1) + 4)) << 32);
        c.set_ret(a < b ? 0xFFFFFFFFu : (a > b ? 1u : 0u));
    });

    // --- Strings, Codepages, Locale ---
    K("MultiByteToWideChar", 6, [](ThunkCall& c) {
        uint32_t src_va = c.arg(2);
        int32_t src_len = static_cast<int32_t>(c.arg(3));
        uint32_t dst_va = c.arg(4);
        int32_t dst_len = static_cast<int32_t>(c.arg(5));
        std::string s;
        if (src_len < 0) {
            s = c.mem.read_cstr(src_va);
            s.push_back('\0');
        } else {
            const char* p = static_cast<const char*>(c.mem.to_host(src_va, static_cast<size_t>(src_len)));
            if (p) s.assign(p, static_cast<size_t>(src_len));
        }
        std::u16string w = utf8_to_utf16(s);
        if (dst_len == 0 || !dst_va) { c.set_ret(static_cast<uint32_t>(w.size())); return; }
        size_t n = std::min<size_t>(w.size(), static_cast<size_t>(dst_len));
        if (void* dst = c.mem.to_host(dst_va, n * 2)) std::memcpy(dst, w.data(), n * 2);
        c.set_ret(static_cast<uint32_t>(n));
    });
    K("WideCharToMultiByte", 8, [](ThunkCall& c) {
        uint32_t src_va = c.arg(2);
        int32_t src_len = static_cast<int32_t>(c.arg(3));
        uint32_t dst_va = c.arg(4);
        int32_t dst_len = static_cast<int32_t>(c.arg(5));
        std::u16string w;
        if (src_len < 0) {
            w = c.mem.read_wstr(src_va);
            w.push_back(0);
        } else {
            const uint16_t* p = static_cast<const uint16_t*>(c.mem.to_host(src_va, static_cast<size_t>(src_len) * 2));
            if (p) w.assign(reinterpret_cast<const char16_t*>(p), static_cast<size_t>(src_len));
        }
        std::string s = utf16_to_utf8(w);
        if (dst_len == 0 || !dst_va) { c.set_ret(static_cast<uint32_t>(s.size())); return; }
        size_t n = std::min<size_t>(s.size(), static_cast<size_t>(dst_len));
        if (void* dst = c.mem.to_host(dst_va, n)) std::memcpy(dst, s.data(), n);
        c.set_ret(static_cast<uint32_t>(n));
    });
    K("LCMapStringA", 6, [](ThunkCall& c) {
        uint32_t flags = c.arg(1), src_va = c.arg(2);
        int32_t src_len = static_cast<int32_t>(c.arg(3));
        uint32_t dst_va = c.arg(4);
        int32_t dst_len = static_cast<int32_t>(c.arg(5));
        std::string s = (src_len < 0) ? (c.mem.read_cstr(src_va) + '\0')
                                      : std::string(static_cast<const char*>(c.mem.to_host(src_va, src_len)), src_len);
        if (flags & 0x100) for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (flags & 0x200) for (char& ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (dst_len == 0 || !dst_va) { c.set_ret(static_cast<uint32_t>(s.size())); return; }
        size_t n = std::min<size_t>(s.size(), static_cast<size_t>(dst_len));
        if (void* dst = c.mem.to_host(dst_va, n)) std::memcpy(dst, s.data(), n);
        c.set_ret(static_cast<uint32_t>(n));
    });
    K("LCMapStringW", 6, [](ThunkCall& c) {
        uint32_t flags = c.arg(1), src_va = c.arg(2);
        int32_t src_len = static_cast<int32_t>(c.arg(3));
        uint32_t dst_va = c.arg(4);
        int32_t dst_len = static_cast<int32_t>(c.arg(5));
        std::u16string w = (src_len < 0) ? (c.mem.read_wstr(src_va) + u'\0')
                                         : std::u16string(static_cast<const char16_t*>(c.mem.to_host(src_va, src_len * 2)), src_len);
        if (flags & 0x100) for (char16_t& ch : w) if (ch < 128) ch = static_cast<char16_t>(std::tolower(ch));
        if (flags & 0x200) for (char16_t& ch : w) if (ch < 128) ch = static_cast<char16_t>(std::toupper(ch));
        if (dst_len == 0 || !dst_va) { c.set_ret(static_cast<uint32_t>(w.size())); return; }
        size_t n = std::min<size_t>(w.size(), static_cast<size_t>(dst_len));
        if (void* dst = c.mem.to_host(dst_va, n * 2)) std::memcpy(dst, w.data(), n * 2);
        c.set_ret(static_cast<uint32_t>(n));
    });
    auto char_type1 = [](uint16_t ch) -> uint16_t {
        uint16_t t = 0;
        if (ch < 128) {
            if (std::isupper(ch)) t |= 0x0001 | 0x0100;
            if (std::islower(ch)) t |= 0x0002 | 0x0100;
            if (std::isdigit(ch)) t |= 0x0004;
            if (std::isspace(ch)) t |= 0x0008;
            if (std::ispunct(ch)) t |= 0x0010;
            if (std::iscntrl(ch)) t |= 0x0020;
            if (ch == ' ' || ch == '\t') t |= 0x0040;
            if (std::isxdigit(ch)) t |= 0x0080;
        }
        return t;
    };
    K("GetStringTypeA", 5, [char_type1](ThunkCall& c) {
        uint32_t src_va = c.arg(2);
        int32_t len = static_cast<int32_t>(c.arg(3));
        uint32_t out_va = c.arg(4);
        std::string s = (len < 0) ? (c.mem.read_cstr(src_va) + '\0')
                                  : std::string(static_cast<const char*>(c.mem.to_host(src_va, len)), len);
        for (size_t i = 0; i < s.size(); ++i) {
            c.mem.write<uint16_t>(out_va + static_cast<uint32_t>(i * 2), char_type1(static_cast<uint8_t>(s[i])));
        }
        c.set_ret(1);
    });
    K("GetStringTypeW", 4, [char_type1](ThunkCall& c) {
        uint32_t src_va = c.arg(1);
        int32_t len = static_cast<int32_t>(c.arg(2));
        uint32_t out_va = c.arg(3);
        std::u16string w = (len < 0) ? (c.mem.read_wstr(src_va) + u'\0')
                                     : std::u16string(static_cast<const char16_t*>(c.mem.to_host(src_va, len * 2)), len);
        for (size_t i = 0; i < w.size(); ++i) {
            c.mem.write<uint16_t>(out_va + static_cast<uint32_t>(i * 2), char_type1(static_cast<uint16_t>(w[i])));
        }
        c.set_ret(1);
    });
    K("GetCPInfo", 2, [](ThunkCall& c) {
        uint32_t va = c.arg(1);
        if (void* p = c.mem.to_host(va, 20)) {
            std::memset(p, 0, 20);
            c.mem.write<uint32_t>(va, 1); // MaxCharSize = 1
            c.mem.write<uint8_t>(va + 4, '?');
        }
        c.set_ret(1);
    });
    K("GetACP", 0, [](ThunkCall& c) { c.set_ret(1252); });
    K("GetOEMCP", 0, [](ThunkCall& c) { c.set_ret(437); });
    K("GetLocaleInfoA", 4, [](ThunkCall& c) {
        uint32_t va = c.arg(2), len = c.arg(3);
        if (!len || !va) { c.set_ret(4); return; }
        c.set_ret(c.mem.write_cstr(va, "ENU", len) + 1);
    });
    K("GetUserDefaultLangID", 0, [](ThunkCall& c) { c.set_ret(0x0409); }); // en-US
    K("lstrcpyA", 2, [](ThunkCall& c) {
        std::string s = c.arg_cstr(1);
        c.mem.write_cstr(c.arg(0), s, s.size() + 1);
        c.set_ret(c.arg(0));
    });
    K("GetLastError", 0, [this](ThunkCall& c) { c.set_ret(get_last_error(c.cpu.thread_id())); });
    K("SetLastError", 1, [this](ThunkCall& c) { set_last_error(c.cpu.thread_id(), c.arg(0)); });
    K("FormatMessageA", 7, [](ThunkCall& c) {
        if (c.arg(4) && c.arg(5)) c.set_ret(c.mem.write_cstr(c.arg(4), "Win32 error", c.arg(5)));
        else c.set_ret(0);
    });
    K("SetUnhandledExceptionFilter", 1, [](ThunkCall& c) { c.set_ret(0); });
    K("UnhandledExceptionFilter", 1, [](ThunkCall& c) { c.set_ret(1); });
    K("RaiseException", 4, [](ThunkCall& c) {
        std::fprintf(stderr, "[KERNEL32] RaiseException(code=0x%08x)\n", c.arg(0));
    });
    K("RtlUnwind", 4, [](ThunkCall&) {});
    K("GlobalAddAtomA", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        uint16_t a = next_atom_++;
        atoms_[a] = c.arg_cstr(0);
        c.set_ret(a);
    });
    K("GlobalDeleteAtom", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        atoms_.erase(static_cast<uint16_t>(c.arg(0)));
        c.set_ret(0);
    });
    K("GlobalGetAtomNameA", 3, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = atoms_.find(static_cast<uint16_t>(c.arg(0)));
        if (it == atoms_.end()) { c.set_ret(0); return; }
        c.set_ret(c.mem.write_cstr(c.arg(1), it->second, c.arg(2)));
    });
    // Bonus common Kernel32 functions resolved via GetProcAddress
    K("QueryPerformanceCounter", 1, [this](ThunkCall& c) {
        uint64_t ns = guest_now_ns();
        c.mem.write<uint64_t>(c.arg(0), ns / 100); // 10 MHz counter
        c.set_ret(1);
    });
    K("QueryPerformanceFrequency", 1, [](ThunkCall& c) {
        c.mem.write<uint64_t>(c.arg(0), 10000000ULL); // 10 MHz
        c.set_ret(1);
    });
    K("GetTickCount", 0, [this](ThunkCall& c) { c.set_ret(get_tick_ms()); });
    K("IsDebuggerPresent", 0, [](ThunkCall& c) { c.set_ret(0); });
    K("OutputDebugStringA", 1, [](ThunkCall& c) {
        std::fprintf(stderr, "[ODS] %s\n", c.arg_cstr(0).c_str());
    });
    K("IsProcessorFeaturePresent", 1, [](ThunkCall& c) {
        uint32_t feat = c.arg(0);
        // PF_FLOATING_POINT_PRECISION_ERRATA(0)=0, PF_RDTSC_INSTRUCTION_AVAILABLE(8)=1, PF_XMMI_INSTRUCTIONS_AVAILABLE(6)=1
        c.set_ret((feat == 8 || feat == 6 || feat == 10) ? 1u : 0u);
    });
}

} // namespace lfs
