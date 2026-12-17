#include "crash_handler.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <unwind.h>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/syscall.h>
#include <unistd.h>

namespace lfs_android {
namespace {

constexpr int kMaxFrames = 48;
constexpr const char* kTag = "LFS-CRASH";

char g_dir[192] = {};
const struct sigaction* g_prev_actions = nullptr;
int g_prev_sigs[8] = {};
struct sigaction g_old[8];
int g_num_old = 0;
std::mutex g_install_mtx;

int write_all(int fd, const char* s, size_t n) {
    while (n > 0) {
        ssize_t w = ::write(fd, s, n);
        if (w <= 0) return -1;
        s += w;
        n -= static_cast<size_t>(w);
    }
    return 0;
}

int write_str(int fd, const char* s) { return write_all(fd, s, std::strlen(s)); }

void write_int(int fd, long v) {
    char buf[32];
    int n = 0;
    if (v == 0) { write_str(fd, "0"); return; }
    bool neg = v < 0;
    unsigned long u = neg ? static_cast<unsigned long>(-v) : static_cast<unsigned long>(v);
    char tmp[24];
    while (u > 0) { tmp[n++] = static_cast<char>('0' + (u % 10)); u /= 10; }
    if (neg) buf[0] = '-';
    int off = neg ? 1 : 0;
    for (int i = n - 1; i >= 0; --i) buf[off++] = tmp[i];
    write_all(fd, buf, static_cast<size_t>(off));
}

void write_hex(int fd, unsigned long v) {
    static const char* hx = "0123456789abcdef";
    char buf[2 + 16];
    write_str(fd, "0x");
    bool started = false;
    int o = 2;
    for (int i = 15; i >= 0; --i) {
        int d = static_cast<int>((v >> (i * 4)) & 0xF);
        if (d != 0 || started || i == 0) { buf[o++] = hx[d]; started = true; }
    }
    write_all(fd, buf, static_cast<size_t>(o));
}

void append_maps(int fd) {
    write_str(fd, "--- /proc/self/maps (first 80 lines) ---\n");
    int mfd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (mfd < 0) return;
    char buf[4096];
    int lines = 0;
    ssize_t r;
    while ((r = ::read(mfd, buf, sizeof(buf))) > 0 && lines < 80) {
        for (ssize_t i = 0; i < r && lines < 80; ++i) {
            if (buf[i] == '\n') ++lines;
        }
        write_all(fd, buf, static_cast<size_t>(r));
    }
    ::close(mfd);
    write_str(fd, "\n");
}

void write_crash_file(const char* kind, int sig, int code, void* fault) {
    if (g_dir[0] == '\0') return;
    char path[256];
    time_t now = ::time(nullptr);
    struct tm tmv {};
    ::gmtime_r(&now, &tmv);
    char stamp[32];
    ::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tmv);
    int n = std::snprintf(path, sizeof(path), "%s/crash_native_%s_%d.txt", g_dir, stamp, static_cast<int>(::getpid()));
    if (n <= 0 || n >= static_cast<int>(sizeof(path))) return;
    int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;

    write_str(fd, "=== NATIVE CRASH ===\n");
    write_str(fd, "build: " LFS_ANDROID_VERSION " (");
    write_int(fd, LFS_ANDROID_VERSION_CODE);
    write_str(fd, ")\n");
    write_str(fd, "kind: ");
    write_str(fd, kind);
    write_str(fd, "\nsignal: ");
    write_int(fd, sig);
    write_str(fd, " code: ");
    write_int(fd, code);
    write_str(fd, " fault_addr: ");
    write_hex(fd, reinterpret_cast<unsigned long>(fault));
    write_str(fd, "\ntid: ");
    write_int(fd, static_cast<long>(::syscall(SYS_gettid)));
    write_str(fd, "\ntime(UTC): ");
    write_str(fd, stamp);
    write_str(fd, "\n\n--- backtrace ---\n");

    // _Unwind_Backtrace is available on every Android API level (bionic's
    // execinfo.h backtrace() is API 33+ while minSdk is 26). Addresses are
    // resolved offline against the unstripped liblfs_runtime.so.
    void* frames[kMaxFrames];
    int nframes = 0;
    struct UnwindState { void** frames; int max; int count; } us{frames, kMaxFrames, 0};
    _Unwind_Backtrace([](struct _Unwind_Context* ctx, void* arg) -> _Unwind_Reason_Code {
        auto* st = static_cast<UnwindState*>(arg);
        if (st->count >= st->max) return _URC_END_OF_STACK;
        uintptr_t pc = static_cast<uintptr_t>(_Unwind_GetIP(ctx));
        if (pc) st->frames[st->count++] = reinterpret_cast<void*>(pc);
        return _URC_NO_REASON;
    }, &us);
    nframes = us.count;
    for (int i = 0; i < nframes; ++i) {
        write_hex(fd, reinterpret_cast<unsigned long>(frames[i]));
        write_str(fd, "\n");
    }

    append_maps(fd);
    ::fsync(fd);
    ::close(fd);
}

void restore_and_reraise(int sig) {
    for (int i = 0; i < g_num_old; ++i) {
        if (g_prev_sigs[i] == sig) {
            ::sigaction(sig, &g_old[i], nullptr);
            break;
        }
    }
    ::raise(sig);
}

void signal_handler(int sig, siginfo_t* info, void* /*ctx*/) {
    int code = info ? info->si_code : 0;
    void* fault = info ? info->si_addr : nullptr;
    // Async-signal-safe subset only: open/write/close/backtrace.
    write_crash_file("signal", sig, code, fault);
    write_str(STDERR_FILENO, "[LFS-CRASH] fatal signal recorded to diagnostics\n");
    // Chain to the previous handler (Android's debuggerd handler produces the tombstone).
    restore_and_reraise(sig);
}

void terminate_handler() {
    write_crash_file("std::terminate", 0, 0, nullptr);
    std::abort();
}

} // namespace

void install_crash_handler(const std::string& dir) {
    std::lock_guard<std::mutex> lock(g_install_mtx);
    std::snprintf(g_dir, sizeof(g_dir), "%s", dir.c_str());

    if (g_num_old == 0) {
        const int sigs[] = {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL};
        g_prev_actions = nullptr;
        for (int s : sigs) {
            if (g_num_old >= 8) break;
            struct sigaction sa {};
            std::memset(&sa, 0, sizeof(sa));
            sa.sa_sigaction = signal_handler;
            sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
            ::sigemptyset(&sa.sa_mask);
            if (::sigaction(s, &sa, &g_old[g_num_old]) == 0) {
                g_prev_sigs[g_num_old] = s;
                ++g_num_old;
            }
        }
    }
    std::set_terminate(terminate_handler);
}

} // namespace lfs_android
