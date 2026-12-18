#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef POLLRDHUP
#define POLLRDHUP 0x2000
#endif

namespace lfs {

namespace {

// Official Windows winsock2.h FD_* bit indices & event masks
constexpr int kFdReadBit     = 0;
constexpr int kFdWriteBit    = 1;
constexpr int kFdOobBit      = 2;
constexpr int kFdAcceptBit   = 3;
constexpr int kFdConnectBit  = 4;
constexpr int kFdCloseBit    = 5;
constexpr int kFdMaxEvents   = 10; // WSANETWORKEVENTS.iErrorCode[FD_MAX_EVENTS]

constexpr uint32_t kFdRead    = 1u << kFdReadBit;    // 0x01
constexpr uint32_t kFdWrite   = 1u << kFdWriteBit;   // 0x02
constexpr uint32_t kFdOob     = 1u << kFdOobBit;     // 0x04
constexpr uint32_t kFdAccept  = 1u << kFdAcceptBit;  // 0x08
constexpr uint32_t kFdConnect = 1u << kFdConnectBit; // 0x10
constexpr uint32_t kFdClose   = 1u << kFdCloseBit;   // 0x20

// Official Windows ioctlsocket commands
constexpr uint32_t kWinFionbio  = 0x8004667Eu;
constexpr uint32_t kWinFionread = 0x4004667Fu;

int map_posix_errno_to_wsa(int e) {
    switch (e) {
        case 0:              return 0;
        case EINTR:          return 10004; // WSAEINTR
        case EACCES:         return 10013; // WSAEACCES
        case EFAULT:         return 10014; // WSAEFAULT
        case EINVAL:         return 10022; // WSAEINVAL
        case EMFILE:
        case ENFILE:         return 10024; // WSAEMFILE
        case EWOULDBLOCK:
#if defined(EAGAIN) && (EAGAIN != EWOULDBLOCK)
        case EAGAIN:
#endif
                             return 10035; // WSAEWOULDBLOCK
        case EINPROGRESS:    return 10036; // WSAEINPROGRESS
        case EALREADY:       return 10037; // WSAEALREADY
        case EBADF:
        case ENOTSOCK:       return 10038; // WSAENOTSOCK
        case EDESTADDRREQ:   return 10039; // WSAEDESTADDRREQ
        case EMSGSIZE:       return 10040; // WSAEMSGSIZE
        case EPROTOTYPE:     return 10041; // WSAEPROTOTYPE
        case ENOPROTOOPT:    return 10042; // WSAENOPROTOOPT
        case EPROTONOSUPPORT:return 10043; // WSAEPROTONOSUPPORT
        case ESOCKTNOSUPPORT:return 10044; // WSAESOCKTNOSUPPORT
        case EOPNOTSUPP:     return 10045; // WSAEOPNOTSUPP
        case EPFNOSUPPORT:   return 10046; // WSAEPFNOSUPPORT
        case EAFNOSUPPORT:   return 10047; // WSAEAFNOSUPPORT
        case EADDRINUSE:     return 10048; // WSAEADDRINUSE
        case EADDRNOTAVAIL:  return 10049; // WSAEADDRNOTAVAIL
        case ENETDOWN:       return 10050; // WSAENETDOWN
        case ENETUNREACH:    return 10051; // WSAENETUNREACH
        case ENETRESET:      return 10052; // WSAENETRESET
        case ECONNABORTED:   return 10053; // WSAECONNABORTED
        case ECONNRESET:     return 10054; // WSAECONNRESET
        case ENOBUFS:
        case ENOMEM:         return 10055; // WSAENOBUFS
        case EISCONN:        return 10056; // WSAEISCONN
        case ENOTCONN:       return 10057; // WSAENOTCONN
        case ESHUTDOWN:
        case EPIPE:          return 10058; // WSAESHUTDOWN
        case ETIMEDOUT:      return 10060; // WSAETIMEDOUT
        case ECONNREFUSED:   return 10061; // WSAECONNREFUSED
        case EHOSTDOWN:      return 10064; // WSAEHOSTDOWN
        case EHOSTUNREACH:   return 10065; // WSAEHOSTUNREACH
        default:             return 10022; // WSAEINVAL
    }
}

std::string ip_be_to_str(uint32_t ip_be) {
    char buf[INET_ADDRSTRLEN] = {};
    struct in_addr a{};
    a.s_addr = ip_be;
    return ::inet_ntop(AF_INET, &a, buf, sizeof(buf)) ? std::string(buf) : std::string("0.0.0.0");
}

bool map_win_sockopt(int win_level, int win_opt, int& out_level, int& out_opt, bool& is_timeo) {
    is_timeo = false;
    if (win_level == 0xFFFF) { // SOL_SOCKET
        out_level = SOL_SOCKET;
        switch (win_opt) {
            case 0x0004: out_opt = SO_REUSEADDR; return true;
            case 0x0008: out_opt = SO_KEEPALIVE; return true;
            case 0x0020: out_opt = SO_BROADCAST; return true;
            case 0x0080: out_opt = SO_LINGER;    return true;
            case 0x1001: out_opt = SO_SNDBUF;    return true;
            case 0x1002: out_opt = SO_RCVBUF;    return true;
            case 0x1005: out_opt = SO_SNDTIMEO;  is_timeo = true; return true;
            case 0x1006: out_opt = SO_RCVTIMEO;  is_timeo = true; return true;
            case 0x1007: out_opt = SO_ERROR;     return true;
            case 0x1008: out_opt = SO_TYPE;      return true;
            default:     return false;
        }
    }
    if (win_level == IPPROTO_TCP) {
        out_level = IPPROTO_TCP;
        if (win_opt == 1) { out_opt = TCP_NODELAY; return true; }
        return false;
    }
    if (win_level == IPPROTO_IP) {
        out_level = IPPROTO_IP;
        out_opt = win_opt;
        return true;
    }
    return false;
}

} // namespace

int Win32State::get_wsa_error(uint32_t tid) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = last_wsa_errors_.find(tid);
    return it != last_wsa_errors_.end() ? it->second : 0;
}

void Win32State::set_wsa_error(uint32_t tid, int err) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        last_wsa_errors_[tid] = err;
    }
    wsa_diag_.last_error.store(err, std::memory_order_relaxed);
}

bool Win32State::has_active_remote_connection() const {
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& kv : sockets_) {
        const auto& ws = kv.second;
        if (ws.fd < 0) continue;
        if (ws.connected || ws.connect_pending) {
            if (ws.peer_ip_be != 0 && ws.peer_ip_be != htonl(INADDR_LOOPBACK)) {
                return true;
            }
        }
    }
    return false;
}

void Win32State::poll_wsa_events(int timeout_ms, uint32_t filter_event) {
    struct SockSnap {
        uint32_t guest_sock = 0;
        int fd = -1;
        int sock_type = SOCK_STREAM;
        bool listening = false;
        bool connect_pending = false;
        bool connected = false;
        bool close_reported = false;
        bool read_armed = false;
        bool write_armed = false;
        bool accept_armed = false;
        uint32_t event_handle = 0;
        uint32_t event_mask = 0;
    };

    std::vector<SockSnap> snaps;
    std::vector<struct pollfd> pfds;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        snaps.reserve(sockets_.size());
        pfds.reserve(sockets_.size());
        for (const auto& kv : sockets_) {
            const auto& ws = kv.second;
            if (ws.fd < 0 || ws.event_handle == 0 || ws.event_mask == 0) continue;
            if (filter_event != 0 && ws.event_handle != filter_event) continue;

            short ev = 0;
            if (ws.connect_pending) {
                ev |= POLLOUT | POLLERR | POLLHUP;
            } else if (ws.listening) {
                if ((ws.event_mask & kFdAccept) && ws.accept_armed) ev |= POLLIN;
            } else if (ws.connected || ws.sock_type == SOCK_DGRAM) {
                if ((ws.event_mask & kFdRead) && ws.read_armed) ev |= POLLIN;
                if ((ws.event_mask & kFdClose) && !ws.close_reported && ws.sock_type == SOCK_STREAM) {
                    ev |= POLLIN | POLLRDHUP | POLLHUP | POLLERR;
                }
                if ((ws.event_mask & kFdWrite) && ws.write_armed) ev |= POLLOUT;
                if (ws.event_mask & kFdOob) ev |= POLLPRI;
            }
            if (ev == 0) continue;

            snaps.push_back(SockSnap{
                kv.first, ws.fd, ws.sock_type, ws.listening, ws.connect_pending,
                ws.connected, ws.close_reported, ws.read_armed, ws.write_armed,
                ws.accept_armed, ws.event_handle, ws.event_mask
            });
            struct pollfd pfd{};
            pfd.fd = ws.fd;
            pfd.events = ev;
            pfds.push_back(pfd);
        }
    }

    if (pfds.empty()) return;

    int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
    if (rc <= 0) return;

    struct EventUpdate {
        uint32_t guest_sock = 0;
        int fd = -1;
        uint32_t new_events = 0;
        int32_t errors[kFdMaxEvents] = {};
        bool connect_finished = false;
        bool connect_ok = false;
        bool disarm_read = false;
        bool disarm_write = false;
        bool disarm_accept = false;
        bool mark_closed = false;
    };

    std::vector<EventUpdate> updates;
    for (size_t i = 0; i < snaps.size(); ++i) {
        short rev = pfds[i].revents;
        if (rev == 0) continue;
        const auto& s = snaps[i];
        EventUpdate u;
        u.guest_sock = s.guest_sock;
        u.fd = s.fd;

        if (s.connect_pending && (rev & (POLLOUT | POLLERR | POLLHUP))) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (::getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0) {
                so_err = errno;
            }
            int wsa_err = map_posix_errno_to_wsa(so_err);
            u.connect_finished = true;
            u.connect_ok = (wsa_err == 0);
            if (s.event_mask & kFdConnect) {
                u.new_events |= kFdConnect;
                u.errors[kFdConnectBit] = wsa_err;
            }
            if (u.connect_ok && (s.event_mask & kFdWrite)) {
                u.new_events |= kFdWrite;
                u.errors[kFdWriteBit] = 0;
                u.disarm_write = true;
            }
            wsa_log_event("FD_CONNECT sock=0x%x err=%d(posix=%d)", s.guest_sock, wsa_err, so_err);
        } else if (s.listening && (rev & POLLIN)) {
            if ((s.event_mask & kFdAccept) && s.accept_armed) {
                u.new_events |= kFdAccept;
                u.errors[kFdAcceptBit] = 0;
                u.disarm_accept = true;
            }
        } else if (s.connected || s.sock_type == SOCK_DGRAM) {
            if (rev & (POLLIN | POLLRDHUP | POLLHUP | POLLERR)) {
                if (s.sock_type == SOCK_STREAM) {
                    // Reliably distinguish unread data vs graceful EOF vs reset using 1-byte MSG_PEEK.
                    uint8_t peek_byte = 0;
                    ssize_t n = ::recv(s.fd, &peek_byte, 1, MSG_PEEK | MSG_DONTWAIT);
                    if (n > 0) {
                        if ((s.event_mask & kFdRead) && s.read_armed) {
                            u.new_events |= kFdRead;
                            u.errors[kFdReadBit] = 0;
                            u.disarm_read = true;
                        }
                    } else if (n == 0) {
                        if ((s.event_mask & kFdClose) && !s.close_reported) {
                            u.new_events |= kFdClose;
                            u.errors[kFdCloseBit] = 0;
                            u.mark_closed = true;
                            wsa_log_event("FD_CLOSE sock=0x%x err=0(EOF)", s.guest_sock);
                        }
                    } else {
                        int e = errno;
                        if (e != EAGAIN && e != EWOULDBLOCK) {
                            int wsa_err = map_posix_errno_to_wsa(e);
                            if ((s.event_mask & kFdClose) && !s.close_reported) {
                                u.new_events |= kFdClose;
                                u.errors[kFdCloseBit] = wsa_err;
                                u.mark_closed = true;
                                wsa_log_event("FD_CLOSE sock=0x%x err=%d(posix=%d)", s.guest_sock, wsa_err, e);
                            }
                        }
                    }
                } else {
                    // SOCK_DGRAM: readable datagram (even 0-byte) is FD_READ, never FD_CLOSE
                    if ((rev & POLLIN) && (s.event_mask & kFdRead) && s.read_armed) {
                        u.new_events |= kFdRead;
                        u.errors[kFdReadBit] = 0;
                        u.disarm_read = true;
                    }
                }
            }
            if ((rev & POLLOUT) && (s.event_mask & kFdWrite) && s.write_armed) {
                u.new_events |= kFdWrite;
                u.errors[kFdWriteBit] = 0;
                u.disarm_write = true;
            }
            if ((rev & POLLPRI) && (s.event_mask & kFdOob)) {
                u.new_events |= kFdOob;
                u.errors[kFdOobBit] = 0;
            }
        }

        if (u.new_events != 0 || u.connect_finished) {
            updates.push_back(u);
        }
    }

    if (updates.empty()) return;

    std::vector<std::shared_ptr<Win32Event>> to_signal;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (const auto& u : updates) {
            auto it = sockets_.find(u.guest_sock);
            if (it == sockets_.end() || it->second.fd != u.fd) continue;
            auto& ws = it->second;
            if (u.connect_finished) {
                ws.connect_pending = false;
                ws.connect_started_ms = -1;
                if (u.connect_ok) {
                    ws.connected = true;
                    if (!u.disarm_write) ws.write_armed = true;
                } else {
                    wsa_diag_.connect_fail.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (u.disarm_read) ws.read_armed = false;
            if (u.disarm_write) ws.write_armed = false;
            if (u.disarm_accept) ws.accept_armed = false;
            if (u.mark_closed) ws.close_reported = true;

            uint32_t masked = u.new_events & ws.event_mask;
            if (masked != 0) {
                ws.latched_events |= masked;
                for (int bit = 0; bit < kFdMaxEvents; ++bit) {
                    if (masked & (1u << bit)) {
                        ws.latched_errors[bit] = u.errors[bit];
                    }
                }
                if (ws.event_handle != 0) {
                    auto* wh = get_handle(ws.event_handle);
                    if (wh && wh->kind == HandleKind::Event && wh->event) {
                        to_signal.push_back(wh->event);
                    }
                }
            }
        }
    }

    for (auto& ev : to_signal) {
        std::lock_guard<std::mutex> lk(ev->mtx);
        ev->signaled = true;
        ev->cv.notify_all();
    }
}

uint32_t Win32State::wait_for_handles(const uint32_t* handles, uint32_t count, bool wait_all, uint32_t timeout_ms) {
    if (!handles || count == 0 || count > 64) return 0xFFFFFFFFu; // WAIT_FAILED

    std::vector<Win32Handle> copies(count);
    std::vector<uint32_t> event_handles;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (uint32_t i = 0; i < count; ++i) {
            auto* wh = get_handle(handles[i]);
            if (!wh) return 0xFFFFFFFFu;
            copies[i] = *wh;
            if (wh->kind == HandleKind::Event) event_handles.push_back(handles[i]);
        }
    }

    auto has_associated_socket = [&]() -> bool {
        if (event_handles.empty()) return false;
        std::lock_guard<std::mutex> lock(mtx_);
        for (const auto& kv : sockets_) {
            if (kv.second.fd < 0 || kv.second.event_handle == 0 || kv.second.event_mask == 0) continue;
            for (uint32_t eh : event_handles) {
                if (kv.second.event_handle == eh) return true;
            }
        }
        return false;
    };

    auto check_ready = [&]() -> int32_t {
        if (wait_all) {
            for (uint32_t i = 0; i < count; ++i) {
                const auto& c = copies[i];
                if (c.kind == HandleKind::Event && c.event) {
                    std::lock_guard<std::mutex> lk(c.event->mtx);
                    if (!c.event->signaled) return -1;
                } else if (c.kind == HandleKind::Thread && c.thread) {
                    if (!c.thread->finished.load(std::memory_order_acquire)) return -1;
                }
            }
            for (uint32_t i = 0; i < count; ++i) {
                const auto& c = copies[i];
                if (c.kind == HandleKind::Event && c.event) {
                    std::lock_guard<std::mutex> lk(c.event->mtx);
                    if (!c.event->manual_reset) c.event->signaled = false;
                }
            }
            return 0;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const auto& c = copies[i];
            if (c.kind == HandleKind::Event && c.event) {
                std::lock_guard<std::mutex> lk(c.event->mtx);
                if (c.event->signaled) {
                    if (!c.event->manual_reset) c.event->signaled = false;
                    return static_cast<int32_t>(i);
                }
            } else if (c.kind == HandleKind::Thread && c.thread) {
                if (c.thread->finished.load(std::memory_order_acquire)) {
                    return static_cast<int32_t>(i);
                }
            } else {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    };

    // Always poll associated sockets once with 0ms so non-blocking WaitFor*(h, 0) sees live I/O!
    bool sock_bound = has_associated_socket();
    if (sock_bound) {
        poll_wsa_events(0, (count == 1 && !event_handles.empty()) ? event_handles[0] : 0);
    }

    int32_t ready = check_ready();
    if (ready >= 0) return static_cast<uint32_t>(ready);
    if (timeout_ms == 0) return 0x102u; // WAIT_TIMEOUT

    // Cap single thunk wait slice at 50ms for responsiveness to pause/stop requests.
    uint32_t max_wait = (timeout_ms == 0xFFFFFFFFu) ? 50u : std::min<uint32_t>(timeout_ms, 50u);
    uint32_t deadline = get_tick_ms() + max_wait;

    if (sock_bound) {
        uint32_t filter = (count == 1 && !event_handles.empty()) ? event_handles[0] : 0;
        for (;;) {
            uint32_t now = get_tick_ms();
            uint32_t rem = (now < deadline) ? (deadline - now) : 0u;
            if (rem == 0) break;
            int slice = static_cast<int>(std::min<uint32_t>(rem, 10u));
            poll_wsa_events(slice, filter);
            ready = check_ready();
            if (ready >= 0) return static_cast<uint32_t>(ready);
        }
        return 0x102u; // WAIT_TIMEOUT
    }

    // Pure non-socket event/thread wait
    if (count == 1 && copies[0].kind == HandleKind::Event && copies[0].event) {
        std::unique_lock<std::mutex> lk(copies[0].event->mtx);
        if (copies[0].event->cv.wait_for(lk, std::chrono::milliseconds(max_wait),
                                         [&]() { return copies[0].event->signaled; })) {
            if (!copies[0].event->manual_reset) copies[0].event->signaled = false;
            return 0u;
        }
        return 0x102u;
    }

    for (;;) {
        ready = check_ready();
        if (ready >= 0) return static_cast<uint32_t>(ready);
        uint32_t now = get_tick_ms();
        if (now >= deadline) return 0x102u;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(deadline - now, 2u)));
    }
}

void Win32State::register_misc() {
    auto R = [&](const char* dll, const char* fn, uint16_t nargs, ThunkHandler h) {
        thunks_.register_thunk(make_import_key(dll, fn), nargs, std::move(h), false);
    };

    // --- WINMM.dll (4) ---
    R("WINMM.DLL", "timeGetTime", 0, [this](ThunkCall& c) { c.set_ret(get_tick_ms()); });
    R("WINMM.DLL", "timeBeginPeriod", 1, [](ThunkCall& c) { c.set_ret(0); });
    R("WINMM.DLL", "timeEndPeriod", 1, [](ThunkCall& c) { c.set_ret(0); });
    R("WINMM.DLL", "timeGetDevCaps", 2, [](ThunkCall& c) {
        if (c.arg(0) && c.arg(1) >= 8) {
            c.mem.write<uint32_t>(c.arg(0) + 0, 1);    // wPeriodMin = 1 ms
            c.mem.write<uint32_t>(c.arg(0) + 4, 1000); // wPeriodMax = 1000 ms
        }
        c.set_ret(0);
    });

    // --- ADVAPI32.dll (3) ---
    R("ADVAPI32.DLL", "RegOpenKeyExA", 5, [](ThunkCall& c) { c.set_ret(2); }); // ERROR_FILE_NOT_FOUND
    R("ADVAPI32.DLL", "RegQueryValueExA", 6, [](ThunkCall& c) { c.set_ret(2); });
    R("ADVAPI32.DLL", "RegCloseKey", 1, [](ThunkCall& c) { c.set_ret(0); });

    // --- SHELL32.dll (1) ---
    R("SHELL32.DLL", "ShellExecuteA", 6, [this](ThunkCall& c) {
        std::string target = c.arg_cstr(2);
        std::fprintf(stderr, "[SHELL32] ShellExecuteA('%s')\n", target.c_str());
        if (platform_.open_url) platform_.open_url(target);
        c.set_ret(42);
    });

    // --- RPCRT4.dll (2) ---
    R("RPCRT4.DLL", "UuidFromStringA", 2, [](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(1), 16)) std::memset(p, 0, 16);
        c.set_ret(0);
    });
    R("RPCRT4.DLL", "UuidToStringA", 2, [](ThunkCall& c) {
        uint32_t buf = c.mem.heap_alloc(40);
        c.mem.write_cstr(buf, "00000000-0000-0000-0000-000000000000", 40);
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), buf);
        c.set_ret(0);
    });

    // --- IMM32.dll (12) ---
    R("IMM32.DLL", "ImmGetContext", 1, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmReleaseContext", 2, [](ThunkCall& c) { c.set_ret(1); });
    R("IMM32.DLL", "ImmCreateContext", 0, [](ThunkCall& c) { c.set_ret(0x30001); });
    R("IMM32.DLL", "ImmDestroyContext", 1, [](ThunkCall& c) { c.set_ret(1); });
    R("IMM32.DLL", "ImmAssociateContext", 2, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmGetOpenStatus", 1, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmSetOpenStatus", 2, [](ThunkCall& c) { c.set_ret(1); });
    R("IMM32.DLL", "ImmGetConversionStatus", 3, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmSetConversionStatus", 3, [](ThunkCall& c) { c.set_ret(1); });
    R("IMM32.DLL", "ImmGetCompositionStringW", 4, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmGetCandidateListW", 4, [](ThunkCall& c) { c.set_ret(0); });
    R("IMM32.DLL", "ImmGetGuideLineA", 4, [](ThunkCall& c) { c.set_ret(0); });

    // --- WS2_32.dll - Real POSIX BSD sockets with Microsoft Winsock 2.2 semantics ---
    auto sock_copy = [this](uint32_t s, WsaSocket& out) -> bool {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = sockets_.find(s);
        if (it == sockets_.end() || it->second.fd < 0) return false;
        out = it->second;
        return true;
    };
    auto signal_event = [this](uint32_t handle) {
        if (!handle) return;
        std::shared_ptr<Win32Event> ev;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(handle);
            if (wh && wh->kind == HandleKind::Event) ev = wh->event;
        }
        if (ev) {
            std::lock_guard<std::mutex> lk(ev->mtx);
            ev->signaled = true;
            ev->cv.notify_all();
        }
    };
    auto latch_event_bit = [this, signal_event](uint32_t s, int fd_bit, int32_t wsa_err) {
        if (fd_bit < 0 || fd_bit >= kFdMaxEvents) return;
        uint32_t bit_mask = 1u << fd_bit;
        uint32_t ev_handle = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it == sockets_.end()) return;
            auto& ws = it->second;
            if ((ws.event_mask & bit_mask) == 0) return;
            ws.latched_events |= bit_mask;
            ws.latched_errors[fd_bit] = wsa_err;
            ev_handle = ws.event_handle;
        }
        if (ev_handle) signal_event(ev_handle);
    };

    R("WS2_32.DLL", "WSAStartup", 2, [this](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(1), 400)) {
            std::memset(p, 0, 400);
            c.mem.write<uint16_t>(c.arg(1) + 0, 0x0202);
            c.mem.write<uint16_t>(c.arg(1) + 2, 0x0202);
            c.mem.write_cstr(c.arg(1) + 20, "Winsock 2.2 (LFS Android BSD sockets)", 257);
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSACleanup", 0, [](ThunkCall& c) { c.set_ret(0); });
    R("WS2_32.DLL", "WSAGetLastError", 0, [this](ThunkCall& c) {
        c.set_ret(static_cast<uint32_t>(get_wsa_error(c.cpu.thread_id())));
    });
    R("WS2_32.DLL", "WSASetLastError", 1, [this](ThunkCall& c) {
        set_wsa_error(c.cpu.thread_id(), static_cast<int>(c.arg(0)));
    });
    R("WS2_32.DLL", "htons", 1, [](ThunkCall& c) { c.set_ret(htons(static_cast<uint16_t>(c.arg(0)))); });
    R("WS2_32.DLL", "ntohs", 1, [](ThunkCall& c) { c.set_ret(ntohs(static_cast<uint16_t>(c.arg(0)))); });
    R("WS2_32.DLL", "htonl", 1, [](ThunkCall& c) { c.set_ret(htonl(c.arg(0))); });
    R("WS2_32.DLL", "ntohl", 1, [](ThunkCall& c) { c.set_ret(ntohl(c.arg(0))); });
    R("WS2_32.DLL", "inet_addr", 1, [](ThunkCall& c) {
        c.set_ret(static_cast<uint32_t>(::inet_addr(c.arg_cstr(0).c_str())));
    });
    R("WS2_32.DLL", "inet_ntoa", 1, [this](ThunkCall& c) {
        std::string s = ip_be_to_str(c.arg(0));
        std::lock_guard<std::mutex> lock(mtx_);
        c.mem.write_cstr(inet_ntoa_buf_addr_, s, 64);
        c.set_ret(inet_ntoa_buf_addr_);
    });
    R("WS2_32.DLL", "gethostbyname", 1, [this](ThunkCall& c) {
        std::string name = c.arg_cstr(0);
        wsa_diag_.dns_calls.fetch_add(1, std::memory_order_relaxed);
        struct addrinfo hints{};
        hints.ai_family = AF_INET;
        struct addrinfo* res = nullptr;
        int gai = ::getaddrinfo(name.c_str(), nullptr, &hints, &res);
        if (gai != 0 || !res) {
            wsa_diag_.dns_fail.fetch_add(1, std::memory_order_relaxed);
            set_wsa_error(c.cpu.thread_id(), 11001); // WSAHOST_NOT_FOUND
            wsa_log_event("DNS FAIL host='%s' gai=%d", name.c_str(), gai);
            std::fprintf(stderr, "[WS2] DNS FAILED for '%s' (gai=%d)\n", name.c_str(), gai);
            c.set_ret(0);
            return;
        }
        std::vector<uint32_t> ips;
        for (struct addrinfo* p = res; p && ips.size() < 8; p = p->ai_next) {
            if (p->ai_family == AF_INET && p->ai_addr) {
                uint32_t ip = reinterpret_cast<struct sockaddr_in*>(p->ai_addr)->sin_addr.s_addr;
                if (std::find(ips.begin(), ips.end(), ip) == ips.end()) ips.push_back(ip);
            }
        }
        ::freeaddrinfo(res);
        if (ips.empty()) {
            wsa_diag_.dns_fail.fetch_add(1, std::memory_order_relaxed);
            set_wsa_error(c.cpu.thread_id(), 11001);
            c.set_ret(0);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mtx_);
            uint32_t base = hostent_buf_addr_;
            uint32_t name_va = base + 32;
            uint32_t aliases_va = base + 160;
            uint32_t addr_list_va = base + 176; // up to 8 ptrs + null = 36 bytes
            uint32_t addrs_va = base + 224;     // up to 8 x 4 bytes
            c.mem.write_cstr(name_va, name, 120);
            c.mem.write<uint32_t>(aliases_va, 0);
            for (size_t i = 0; i < ips.size(); ++i) {
                uint32_t slot_va = addrs_va + static_cast<uint32_t>(i * 4);
                c.mem.write<uint32_t>(slot_va, ips[i]);
                c.mem.write<uint32_t>(addr_list_va + static_cast<uint32_t>(i * 4), slot_va);
            }
            c.mem.write<uint32_t>(addr_list_va + static_cast<uint32_t>(ips.size() * 4), 0);
            // struct hostent (16 bytes on 32-bit)
            c.mem.write<uint32_t>(base + 0, name_va);
            c.mem.write<uint32_t>(base + 4, aliases_va);
            c.mem.write<uint16_t>(base + 8, AF_INET);
            c.mem.write<uint16_t>(base + 10, 4);
            c.mem.write<uint32_t>(base + 12, addr_list_va);
        }
        wsa_log_event("DNS OK '%s' -> %s (n=%zu)", name.c_str(), ip_be_to_str(ips[0]).c_str(), ips.size());
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(hostent_buf_addr_);
    });
    R("WS2_32.DLL", "socket", 3, [this](ThunkCall& c) {
        int af = static_cast<int>(c.arg(0));
        int type = static_cast<int>(c.arg(1));
        int proto = static_cast<int>(c.arg(2));
        int host_af = (af == 2) ? AF_INET : af;
        int host_type = (type == 1) ? SOCK_STREAM : (type == 2 ? SOCK_DGRAM : type);
        int fd = ::socket(host_af, host_type, proto);
        if (fd < 0) {
            set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        uint32_t s = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            s = next_socket_++;
            WsaSocket ws;
            ws.fd = fd;
            ws.sock_type = host_type;
            sockets_[s] = ws;
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(s);
    });
    R("WS2_32.DLL", "closesocket", 1, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it == sockets_.end()) {
                lock.unlock(); // set_wsa_error also takes mtx_
                set_wsa_error(c.cpu.thread_id(), 10038);
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            fd = it->second.fd;
            sockets_.erase(it);
            socket_peers_.erase(c.arg(0));
        }
        if (fd >= 0) ::close(fd);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "bind", 3, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (!sa) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::bind(ws.fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "listen", 2, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::listen(ws.fd, static_cast<int>(c.arg(1)));
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it != sockets_.end()) {
                it->second.listening = true;
                it->second.accept_armed = true;
            }
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "accept", 3, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        struct sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        int nfd = ::accept(ws.fd, reinterpret_cast<struct sockaddr*>(&ss), &slen);
        // Re-arm FD_ACCEPT on the listening socket (Winsock re-enabling function).
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it != sockets_.end()) it->second.accept_armed = true;
        }
        if (nfd < 0) {
            set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        if (c.arg(1) && c.arg(2)) {
            uint32_t cap = c.mem.read<uint32_t>(c.arg(2));
            uint32_t copy_n = std::min<uint32_t>(cap, static_cast<uint32_t>(slen));
            if (void* dst = c.arg_ptr(1, copy_n)) {
                std::memcpy(dst, &ss, copy_n);
                c.mem.write<uint32_t>(c.arg(2), static_cast<uint32_t>(slen));
            }
        }
        // Per Winsock2 spec: accepted socket inherits non-blocking mode and WSAEventSelect state.
        if (ws.non_blocking) {
            int fl = ::fcntl(nfd, F_GETFL, 0);
            if (fl >= 0) ::fcntl(nfd, F_SETFL, fl | O_NONBLOCK);
        }
        uint32_t s = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            s = next_socket_++;
            WsaSocket ns;
            ns.fd = nfd;
            ns.sock_type = ws.sock_type;
            ns.non_blocking = ws.non_blocking;
            ns.connected = true;
            ns.read_armed = true;
            ns.write_armed = true;
            ns.event_handle = ws.event_handle;
            ns.event_mask = ws.event_mask;
            if (ss.ss_family == AF_INET) {
                const auto* sin = reinterpret_cast<const sockaddr_in*>(&ss);
                ns.peer_ip_be = sin->sin_addr.s_addr;
                ns.peer_port = ntohs(sin->sin_port);
                socket_peers_[s] = {ns.peer_ip_be, ns.peer_port};
            }
            sockets_[s] = ns;
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(s);
    });
    R("WS2_32.DLL", "connect", 3, [this, sock_copy, latch_event_bit](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (!sa) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        wsa_diag_.connect_calls.fetch_add(1, std::memory_order_relaxed);
        uint32_t peer_ip = 0;
        uint16_t peer_port = 0;
        if (c.arg(2) >= sizeof(sockaddr_in)) {
            const auto* sin = static_cast<const sockaddr_in*>(sa);
            if (sin->sin_family == AF_INET) {
                peer_ip = sin->sin_addr.s_addr;
                peer_port = ntohs(sin->sin_port);
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    socket_peers_[s] = {peer_ip, peer_port};
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) {
                        it->second.peer_ip_be = peer_ip;
                        it->second.peer_port = peer_port;
                    }
                }
                wsa_log_peer(peer_ip, peer_port);
            }
        }
        int rc = ::connect(ws.fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) {
            int e = errno;
            if (e == EINPROGRESS || e == EWOULDBLOCK) {
                wsa_diag_.connect_pending.fetch_add(1, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) {
                        it->second.connect_pending = true;
                        it->second.connected = false;
                        it->second.close_reported = false;
                        it->second.connect_started_ms = static_cast<int64_t>(get_tick_ms());
                    }
                }
                wsa_log_event("connect sock=0x%x %s:%u -> WSAEWOULDBLOCK(pending)",
                              s, ip_be_to_str(peer_ip).c_str(), (unsigned)peer_port);
                set_wsa_error(c.cpu.thread_id(), 10035); // WSAEWOULDBLOCK
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            int wsa_err = map_posix_errno_to_wsa(e);
            wsa_diag_.connect_fail.fetch_add(1, std::memory_order_relaxed);
            wsa_log_event("connect sock=0x%x %s:%u -> FAIL wsa=%d(posix=%d)",
                          s, ip_be_to_str(peer_ip).c_str(), (unsigned)peer_port, wsa_err, e);
            set_wsa_error(c.cpu.thread_id(), wsa_err);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it != sockets_.end()) {
                it->second.connect_pending = false;
                it->second.connected = true;
                it->second.close_reported = false;
                it->second.read_armed = true;
                it->second.write_armed = false; // latched immediately below
            }
        }
        wsa_log_event("connect sock=0x%x %s:%u -> OK(immediate)",
                      s, ip_be_to_str(peer_ip).c_str(), (unsigned)peer_port);
        latch_event_bit(s, kFdConnectBit, 0);
        latch_event_bit(s, kFdWriteBit, 0);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "send", 4, [this, sock_copy](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* buf = c.arg_ptr(1, c.arg(2));
        if (!buf && c.arg(2) > 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        if (ws.peer_port != 0 && buf && consume_telemetry_udp(ws.peer_ip_be, ws.peer_port, buf, c.arg(2))) {
            set_wsa_error(c.cpu.thread_id(), 0);
            c.set_ret(c.arg(2));
            return;
        }
        wsa_diag_.send_calls.fetch_add(1, std::memory_order_relaxed);
        int flags = MSG_NOSIGNAL;
        if (c.arg(3) & 1) flags |= MSG_OOB;
        if (c.arg(3) & 4) flags |= MSG_DONTROUTE;
        ssize_t rc = ::send(ws.fd, buf ? buf : "", c.arg(2), flags);
        if (rc < 0) {
            int e = errno;
            wsa_diag_.send_fail.fetch_add(1, std::memory_order_relaxed);
            int wsa_err = map_posix_errno_to_wsa(e);
            set_wsa_error(c.cpu.thread_id(), wsa_err);
            // Winsock2 FD_WRITE re-enabling function: send() returning WSAEWOULDBLOCK re-arms FD_WRITE.
            if (wsa_err == 10035) {
                std::lock_guard<std::mutex> lock(mtx_);
                auto it = sockets_.find(s);
                if (it != sockets_.end()) it->second.write_armed = true;
            }
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        wsa_diag_.bytes_sent.fetch_add(static_cast<uint64_t>(rc), std::memory_order_relaxed);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recv", 4, [this, sock_copy, latch_event_bit](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        void* buf = c.arg_ptr(1, c.arg(2));
        if (!buf && c.arg(2) > 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        wsa_diag_.recv_calls.fetch_add(1, std::memory_order_relaxed);
        int flags = 0;
        if (c.arg(3) & 1) flags |= MSG_OOB;
        if (c.arg(3) & 2) flags |= MSG_PEEK;
        uint8_t dummy = 0;
        ssize_t rc = ::recv(ws.fd, buf ? buf : &dummy, c.arg(2), flags);
        // Winsock2 FD_READ re-enabling function: calling recv() re-arms FD_READ.
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it != sockets_.end()) it->second.read_armed = true;
        }
        if (rc < 0) {
            int e = errno;
            wsa_diag_.recv_fail.fetch_add(1, std::memory_order_relaxed);
            set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(e));
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        if (rc == 0 && ws.sock_type == SOCK_STREAM) {
            bool report_close = false;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                auto it = sockets_.find(s);
                if (it != sockets_.end() && !it->second.close_reported) {
                    it->second.close_reported = true;
                    report_close = true;
                }
            }
            if (report_close) latch_event_bit(s, kFdCloseBit, 0);
            set_wsa_error(c.cpu.thread_id(), 0);
            c.set_ret(0);
            return;
        }
        wsa_diag_.bytes_recv.fetch_add(static_cast<uint64_t>(rc), std::memory_order_relaxed);
        // If caller used WSAEventSelect with FD_READ and unread bytes still remain, re-post FD_READ!
        if (!(flags & MSG_PEEK) && ws.event_handle && (ws.event_mask & kFdRead)) {
            uint8_t peek = 0;
            ssize_t more = ::recv(ws.fd, &peek, 1, MSG_PEEK | MSG_DONTWAIT);
            if (more > 0) {
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) it->second.read_armed = false;
                }
                latch_event_bit(s, kFdReadBit, 0);
            } else if (more == 0 && ws.sock_type == SOCK_STREAM) {
                bool report_close = false;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end() && !it->second.close_reported) {
                        it->second.close_reported = true;
                        report_close = true;
                    }
                }
                if (report_close) latch_event_bit(s, kFdCloseBit, 0);
            }
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "sendto", 6, [this, sock_copy](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* buf = c.arg_ptr(1, c.arg(2));
        const void* to = c.arg(4) ? c.arg_ptr(4, c.arg(5)) : nullptr;
        if (!buf && c.arg(2) > 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        if (to && c.arg(5) >= sizeof(sockaddr_in)) {
            const auto* sin = static_cast<const sockaddr_in*>(to);
            if (sin->sin_family == AF_INET) {
                uint16_t port = ntohs(sin->sin_port);
                if (buf && consume_telemetry_udp(sin->sin_addr.s_addr, port, buf, c.arg(2))) {
                    set_wsa_error(c.cpu.thread_id(), 0);
                    c.set_ret(c.arg(2));
                    return;
                }
                if (sin->sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
                    wsa_log_peer(sin->sin_addr.s_addr, port);
                }
            }
        }
        wsa_diag_.send_calls.fetch_add(1, std::memory_order_relaxed);
        ssize_t rc = ::sendto(ws.fd, buf ? buf : "", c.arg(2), MSG_NOSIGNAL,
                              static_cast<const struct sockaddr*>(to), to ? c.arg(5) : 0);
        if (rc < 0) {
            int wsa_err = map_posix_errno_to_wsa(errno);
            wsa_diag_.send_fail.fetch_add(1, std::memory_order_relaxed);
            set_wsa_error(c.cpu.thread_id(), wsa_err);
            if (wsa_err == 10035) {
                std::lock_guard<std::mutex> lock(mtx_);
                auto it = sockets_.find(s);
                if (it != sockets_.end()) it->second.write_armed = true;
            }
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        wsa_diag_.bytes_sent.fetch_add(static_cast<uint64_t>(rc), std::memory_order_relaxed);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recvfrom", 6, [this, sock_copy, latch_event_bit](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        void* buf = c.arg_ptr(1, c.arg(2));
        if (!buf && c.arg(2) > 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        socklen_t flen = c.arg(5) ? c.mem.read<uint32_t>(c.arg(5)) : 0;
        void* from = (c.arg(4) && flen > 0) ? c.arg_ptr(4, flen) : nullptr;
        wsa_diag_.recv_calls.fetch_add(1, std::memory_order_relaxed);
        int flags = (c.arg(3) & 2) ? MSG_PEEK : 0;
        uint8_t dummy = 0;
        ssize_t rc = ::recvfrom(ws.fd, buf ? buf : &dummy, c.arg(2), flags,
                                static_cast<struct sockaddr*>(from), from ? &flen : nullptr);
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it != sockets_.end()) it->second.read_armed = true;
        }
        if (rc < 0) {
            wsa_diag_.recv_fail.fetch_add(1, std::memory_order_relaxed);
            set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        if (from && c.arg(5)) c.mem.write<uint32_t>(c.arg(5), static_cast<uint32_t>(flen));
        wsa_diag_.bytes_recv.fetch_add(static_cast<uint64_t>(rc), std::memory_order_relaxed);
        if (!(flags & MSG_PEEK) && ws.event_handle && (ws.event_mask & kFdRead)) {
            uint8_t peek = 0;
            if (::recv(ws.fd, &peek, 1, MSG_PEEK | MSG_DONTWAIT) > 0) {
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) it->second.read_armed = false;
                }
                latch_event_bit(s, kFdReadBit, 0);
            }
        }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "setsockopt", 5, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        int host_lvl = 0, host_opt = 0;
        bool is_timeo = false;
        if (!map_win_sockopt(static_cast<int>(c.arg(1)), static_cast<int>(c.arg(2)), host_lvl, host_opt, is_timeo)) {
            set_wsa_error(c.cpu.thread_id(), 0);
            c.set_ret(0); // ignore unsupported Windows-only options gracefully
            return;
        }
        const void* val = c.arg_ptr(3, c.arg(4));
        if (!val) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        int rc = 0;
        if (is_timeo && c.arg(4) >= 4) {
            uint32_t ms = 0;
            std::memcpy(&ms, val, 4);
            struct timeval tv{};
            tv.tv_sec = ms / 1000u;
            tv.tv_usec = (ms % 1000u) * 1000u;
            rc = ::setsockopt(ws.fd, host_lvl, host_opt, &tv, sizeof(tv));
        } else {
            rc = ::setsockopt(ws.fd, host_lvl, host_opt, val, c.arg(4));
        }
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "getsockopt", 5, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        uint32_t* len_ptr = c.mem.ptr<uint32_t>(c.arg(4));
        if (!len_ptr || *len_ptr == 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        void* val = c.arg_ptr(3, *len_ptr);
        if (!val) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        int host_lvl = 0, host_opt = 0;
        bool is_timeo = false;
        if (!map_win_sockopt(static_cast<int>(c.arg(1)), static_cast<int>(c.arg(2)), host_lvl, host_opt, is_timeo)) {
            set_wsa_error(c.cpu.thread_id(), 10042); // WSAENOPROTOOPT
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        int rc = 0;
        if (is_timeo && *len_ptr >= 4) {
            struct timeval tv{};
            socklen_t tvl = sizeof(tv);
            rc = ::getsockopt(ws.fd, host_lvl, host_opt, &tv, &tvl);
            if (rc == 0) {
                uint32_t ms = static_cast<uint32_t>(tv.tv_sec * 1000 + tv.tv_usec / 1000);
                std::memcpy(val, &ms, 4);
                *len_ptr = 4;
            }
        } else {
            socklen_t sl = *len_ptr;
            rc = ::getsockopt(ws.fd, host_lvl, host_opt, val, &sl);
            if (rc == 0) {
                if (host_lvl == SOL_SOCKET && host_opt == SO_ERROR && sl >= 4) {
                    int so_err = 0;
                    std::memcpy(&so_err, val, 4);
                    int wsa_err = map_posix_errno_to_wsa(so_err);
                    std::memcpy(val, &wsa_err, 4);
                }
                *len_ptr = static_cast<uint32_t>(sl);
            }
        }
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "ioctlsocket", 3, [this, sock_copy](ThunkCall& c) {
        uint32_t s = c.arg(0);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        uint32_t cmd = c.arg(1);
        uint32_t argp = c.arg(2);
        if (cmd == kWinFionbio || cmd == static_cast<uint32_t>(FIONBIO)) {
            uint32_t v = argp ? c.mem.read<uint32_t>(argp) : 0;
            int fl = ::fcntl(ws.fd, F_GETFL, 0);
            if (fl < 0 || ::fcntl(ws.fd, F_SETFL, v ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) < 0) {
                set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mtx_);
                auto it = sockets_.find(s);
                if (it != sockets_.end()) it->second.non_blocking = (v != 0);
            }
            set_wsa_error(c.cpu.thread_id(), 0);
            c.set_ret(0);
            return;
        }
        if (cmd == kWinFionread || cmd == static_cast<uint32_t>(FIONREAD)) {
            int avail = 0;
            if (::ioctl(ws.fd, FIONREAD, &avail) == 0) {
                if (argp) c.mem.write<uint32_t>(argp, static_cast<uint32_t>(avail));
                set_wsa_error(c.cpu.thread_id(), 0);
                c.set_ret(0);
            } else {
                set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
                c.set_ret(0xFFFFFFFFu);
            }
            return;
        }
        set_wsa_error(c.cpu.thread_id(), 10022);
        c.set_ret(0xFFFFFFFFu);
    });
    R("WS2_32.DLL", "getsockname", 3, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        uint32_t* len = c.mem.ptr<uint32_t>(c.arg(2));
        if (!len || *len == 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        void* sa = c.arg_ptr(1, *len);
        if (!sa) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        socklen_t sl = *len;
        int rc = ::getsockname(ws.fd, static_cast<struct sockaddr*>(sa), &sl);
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        *len = static_cast<uint32_t>(sl);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "getpeername", 3, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        uint32_t* len = c.mem.ptr<uint32_t>(c.arg(2));
        if (!len || *len == 0) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        void* sa = c.arg_ptr(1, *len);
        if (!sa) { set_wsa_error(c.cpu.thread_id(), 10014); c.set_ret(0xFFFFFFFFu); return; }
        socklen_t sl = *len;
        int rc = ::getpeername(ws.fd, static_cast<struct sockaddr*>(sa), &sl);
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        *len = static_cast<uint32_t>(sl);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "shutdown", 2, [this, sock_copy](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(c.cpu.thread_id(), 10038); c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::shutdown(ws.fd, static_cast<int>(c.arg(1)));
        if (rc < 0) { set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno)); c.set_ret(0xFFFFFFFFu); return; }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "select", 5, [this, sock_copy](ThunkCall& c) {
        // Windows Winsock2 select(nfds_ignored, readfds, writefds, exceptfds, timeval*)
        // Windows struct fd_set { u_int fd_count; SOCKET fd_array[64]; } (NOT a POSIX bitmap!).
        uint32_t rd_va = c.arg(1), wr_va = c.arg(2), ex_va = c.arg(3), tv_va = c.arg(4);
        wsa_diag_.select_calls.fetch_add(1, std::memory_order_relaxed);

        struct Entry {
            uint32_t sock = 0;
            int fd = -1;
            bool want_rd = false;
            bool want_wr = false;
            bool want_ex = false;
            bool connect_pending = false;
        };
        std::vector<Entry> entries;
        auto add_set = [&](uint32_t va, int kind) -> bool {
            if (!va) return true;
            uint32_t cnt = c.mem.read<uint32_t>(va);
            if (cnt > 1024) cnt = 1024;
            for (uint32_t i = 0; i < cnt; ++i) {
                uint32_t s = c.mem.read<uint32_t>(va + 4 + i * 4);
                WsaSocket ws;
                if (!sock_copy(s, ws)) {
                    set_wsa_error(c.cpu.thread_id(), 10038);
                    return false;
                }
                auto it = std::find_if(entries.begin(), entries.end(),
                                       [s](const Entry& e) { return e.sock == s; });
                if (it == entries.end()) {
                    entries.push_back(Entry{s, ws.fd, false, false, false, ws.connect_pending});
                    it = entries.end() - 1;
                }
                if (kind == 0) it->want_rd = true;
                else if (kind == 1) it->want_wr = true;
                else it->want_ex = true;
            }
            return true;
        };
        if (!add_set(rd_va, 0) || !add_set(wr_va, 1) || !add_set(ex_va, 2)) {
            c.set_ret(0xFFFFFFFFu);
            return;
        }

        int timeout_ms = -1;
        if (tv_va) {
            int32_t sec = static_cast<int32_t>(c.mem.read<uint32_t>(tv_va));
            int32_t usec = static_cast<int32_t>(c.mem.read<uint32_t>(tv_va + 4));
            if (sec < 0 || usec < 0) {
                set_wsa_error(c.cpu.thread_id(), 10022);
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            int64_t total_ms = static_cast<int64_t>(sec) * 1000 + (usec + 999) / 1000;
            timeout_ms = static_cast<int>(std::min<int64_t>(total_ms, 5000));
        }

        if (entries.empty()) {
            set_wsa_error(c.cpu.thread_id(), 10022);
            c.set_ret(0xFFFFFFFFu);
            return;
        }

        std::vector<struct pollfd> pfds(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            pfds[i].fd = entries[i].fd;
            pfds[i].events = 0;
            if (entries[i].want_rd) pfds[i].events |= POLLIN;
            if (entries[i].want_wr) pfds[i].events |= POLLOUT;
            if (entries[i].want_ex) pfds[i].events |= POLLPRI | POLLERR;
            if (entries[i].connect_pending && (entries[i].want_wr || entries[i].want_ex)) {
                pfds[i].events |= POLLOUT | POLLERR | POLLHUP;
            }
        }

        int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
        if (rc < 0) {
            set_wsa_error(c.cpu.thread_id(), map_posix_errno_to_wsa(errno));
            c.set_ret(0xFFFFFFFFu);
            return;
        }

        std::vector<uint32_t> out_rd, out_wr, out_ex;
        uint32_t ready_total = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            short rev = pfds[i].revents;
            if (rev == 0) continue;
            const auto& e = entries[i];
            if (e.connect_pending && (rev & (POLLOUT | POLLERR | POLLHUP))) {
                int so_err = 0;
                socklen_t sl = sizeof(so_err);
                ::getsockopt(e.fd, SOL_SOCKET, SO_ERROR, &so_err, &sl);
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(e.sock);
                    if (it != sockets_.end() && it->second.fd == e.fd) {
                        it->second.connect_pending = false;
                        it->second.connect_started_ms = -1;
                        if (so_err == 0) it->second.connected = true;
                    }
                }
                if (so_err == 0 && e.want_wr) { out_wr.push_back(e.sock); ++ready_total; }
                else if (so_err != 0 && e.want_ex) { out_ex.push_back(e.sock); ++ready_total; }
                continue;
            }
            if (e.want_rd && (rev & (POLLIN | POLLHUP | POLLERR))) { out_rd.push_back(e.sock); ++ready_total; }
            if (e.want_wr && (rev & POLLOUT)) { out_wr.push_back(e.sock); ++ready_total; }
            if (e.want_ex && (rev & (POLLPRI | POLLERR))) { out_ex.push_back(e.sock); ++ready_total; }
        }

        auto write_set = [&](uint32_t va, const std::vector<uint32_t>& socks) {
            if (!va) return;
            c.mem.write<uint32_t>(va, static_cast<uint32_t>(socks.size()));
            for (size_t i = 0; i < socks.size(); ++i) {
                c.mem.write<uint32_t>(va + 4 + static_cast<uint32_t>(i * 4), socks[i]);
            }
        };
        write_set(rd_va, out_rd);
        write_set(wr_va, out_wr);
        write_set(ex_va, out_ex);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(ready_total);
    });
    R("WS2_32.DLL", "WSAEventSelect", 3, [this, sock_copy](ThunkCall& c) {
        uint32_t s = c.arg(0), ev_handle = c.arg(1), mask = c.arg(2);
        WsaSocket ws;
        if (!sock_copy(s, ws)) {
            set_wsa_error(c.cpu.thread_id(), 10038);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        if (mask != 0 && ev_handle == 0) {
            set_wsa_error(c.cpu.thread_id(), 10022); // WSAEINVAL
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        // Per Winsock2 spec, WSAEventSelect always switches the socket to non-blocking mode.
        int fl = ::fcntl(ws.fd, F_GETFL, 0);
        if (fl >= 0) ::fcntl(ws.fd, F_SETFL, fl | O_NONBLOCK);

        {
            std::unique_lock<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it == sockets_.end()) {
                lock.unlock(); // set_wsa_error also takes mtx_
                set_wsa_error(c.cpu.thread_id(), 10038);
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            auto& entry = it->second;
            entry.non_blocking = true;
            entry.latched_events = 0;
            std::memset(entry.latched_errors, 0, sizeof(entry.latched_errors));
            if (mask == 0) {
                entry.event_handle = 0;
                entry.event_mask = 0;
            } else {
                entry.event_handle = ev_handle;
                entry.event_mask = mask;
                entry.read_armed = true;
                entry.accept_armed = true;
                entry.write_armed = (entry.connected || entry.sock_type == SOCK_DGRAM);
            }
        }
        wsa_diag_.event_select_calls.fetch_add(1, std::memory_order_relaxed);
        wsa_log_event("WSAEventSelect sock=0x%x ev=0x%x mask=0x%x", s, ev_handle, mask);
        // Immediately probe so already-met conditions (e.g. FD_WRITE on UDP/connected) signal right away.
        if (mask != 0) poll_wsa_events(0, ev_handle);
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSAEnumNetworkEvents", 3, [this, sock_copy](ThunkCall& c) {
        uint32_t s = c.arg(0), ev_handle = c.arg(1), nev_va = c.arg(2);
        WsaSocket ws;
        if (!sock_copy(s, ws)) {
            set_wsa_error(c.cpu.thread_id(), 10038);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        wsa_diag_.enum_events_calls.fetch_add(1, std::memory_order_relaxed);

        // Refresh readiness right before reading/clearing the internal event record.
        poll_wsa_events(0, ws.event_handle);

        uint32_t out_events = 0;
        int32_t out_errors[kFdMaxEvents] = {};
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it != sockets_.end()) {
                out_events = it->second.latched_events & it->second.event_mask;
                std::memcpy(out_errors, it->second.latched_errors, sizeof(out_errors));
                it->second.latched_events = 0;
                std::memset(it->second.latched_errors, 0, sizeof(it->second.latched_errors));
            }
        }

        // Write exact 44-byte Win32 WSANETWORKEVENTS:
        //   +0:  long lNetworkEvents
        //   +4:  int  iErrorCode[FD_MAX_EVENTS=10] (indexed by FD_*_BIT = 0..9!)
        if (nev_va) {
            c.mem.write<uint32_t>(nev_va + 0, out_events);
            for (int bit = 0; bit < kFdMaxEvents; ++bit) {
                int32_t err = (out_events & (1u << bit)) ? out_errors[bit] : 0;
                c.mem.write<int32_t>(nev_va + 4 + static_cast<uint32_t>(bit) * 4, err);
            }
        }

        // Per Microsoft Winsock2 docs: if hEventObject is non-NULL, ALWAYS reset it atomically.
        if (ev_handle) {
            std::shared_ptr<Win32Event> ev;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                auto* wh = get_handle(ev_handle);
                if (wh && wh->kind == HandleKind::Event) ev = wh->event;
            }
            if (ev) {
                std::lock_guard<std::mutex> lk(ev->mtx);
                ev->signaled = false;
            }
        }

        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSACreateEvent", 0, [this](ThunkCall& c) {
        auto ev = std::make_shared<Win32Event>();
        ev->manual_reset = true; // Winsock event objects are manual-reset, initially non-signaled
        ev->signaled = false;
        Win32Handle wh;
        wh.kind = HandleKind::Event;
        wh.event = ev;
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(alloc_handle(std::move(wh)));
    });
    R("WS2_32.DLL", "WSACloseEvent", 1, [this](ThunkCall& c) {
        bool ok = close_handle(c.arg(0));
        set_wsa_error(c.cpu.thread_id(), ok ? 0 : 10022);
        c.set_ret(ok ? 1u : 0u);
    });
    R("WS2_32.DLL", "WSAResetEvent", 1, [this](ThunkCall& c) {
        std::shared_ptr<Win32Event> ev;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Event) ev = wh->event;
        }
        if (!ev) { set_wsa_error(c.cpu.thread_id(), 10022); c.set_ret(0); return; }
        { std::lock_guard<std::mutex> lk(ev->mtx); ev->signaled = false; }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(1);
    });
    R("WS2_32.DLL", "WSASetEvent", 1, [this](ThunkCall& c) {
        std::shared_ptr<Win32Event> ev;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Event) ev = wh->event;
        }
        if (!ev) { set_wsa_error(c.cpu.thread_id(), 10022); c.set_ret(0); return; }
        { std::lock_guard<std::mutex> lk(ev->mtx); ev->signaled = true; ev->cv.notify_all(); }
        set_wsa_error(c.cpu.thread_id(), 0);
        c.set_ret(1);
    });
    // WSAWaitForMultipleEvents(cEvents, lphEvents, fWaitAll, dwTimeout, fAlertable) -> 5 stdcall args!
    R("WS2_32.DLL", "WSAWaitForMultipleEvents", 5, [this](ThunkCall& c) {
        uint32_t count = c.arg(0), handles_va = c.arg(1), wait_all = c.arg(2), timeout = c.arg(3);
        if (count == 0 || count > 64 || !handles_va) {
            set_wsa_error(c.cpu.thread_id(), 10022);
            c.set_ret(0xFFFFFFFFu); // WSA_WAIT_FAILED
            return;
        }
        uint32_t hs[64];
        for (uint32_t i = 0; i < count; ++i) hs[i] = c.mem.read<uint32_t>(handles_va + i * 4);
        uint32_t rc = wait_for_handles(hs, count, wait_all != 0, timeout);
        if (rc == 0xFFFFFFFFu) set_wsa_error(c.cpu.thread_id(), 6); // WSA_INVALID_HANDLE
        c.set_ret(rc);
    });

    // Official Microsoft WS2_32.DLL ordinal export table (LFS imports WS2_32 by ordinal!)
    struct OrdAlias { uint16_t ord; const char* name; };
    const OrdAlias ws2_ords[] = {
        {1, "accept"},        {2, "bind"},           {3, "closesocket"},
        {4, "connect"},       {5, "getpeername"},    {6, "getsockname"},
        {7, "getsockopt"},    {8, "htonl"},          {9, "htons"},
        {10, "ioctlsocket"},  {11, "inet_addr"},     {12, "inet_ntoa"},
        {13, "listen"},       {14, "ntohl"},         {15, "ntohs"},
        {16, "recv"},         {17, "recvfrom"},      {18, "select"},
        {19, "send"},         {20, "sendto"},        {21, "setsockopt"},
        {22, "shutdown"},     {23, "socket"},        {52, "gethostbyname"},
        {111, "WSAGetLastError"}, {112, "WSASetLastError"},
        {115, "WSAStartup"},  {116, "WSACleanup"},
    };
    for (const auto& a : ws2_ords) {
        uint32_t orig_va = thunks_.find_by_name(make_import_key("WS2_32.DLL", a.name));
        if (const ThunkEntry* e = thunks_.get_by_addr(orig_va)) {
            thunks_.register_thunk(make_ordinal_key("WS2_32.DLL", a.ord),
                                   static_cast<uint16_t>(e->stack_cleanup / 4), e->handler);
        }
    }
}

bool Win32State::consume_telemetry_udp(uint32_t ip_be, uint16_t port_host, const void* buf, size_t len) {
    if (!buf) return false;
    const auto* b = static_cast<const uint8_t*>(buf);
    uint32_t now_ms = get_tick_ms();
    bool is_loopback = (ip_be == htonl(INADDR_LOOPBACK));

    // Official LFS OutGaugePack (92 or 96 bytes) on port 30000
    if (port_host == 30000 && len >= 92) {
        std::lock_guard<std::mutex> lk(telem_mtx_);
        std::memcpy(&car_telem_.og_time_ms, b + 0, 4);
        std::memcpy(car_telem_.car, b + 4, 4);
        car_telem_.car[4] = '\0';
        std::memcpy(&car_telem_.flags, b + 8, 2);
        car_telem_.gear = b[10];
        car_telem_.plid = b[11];
        std::memcpy(&car_telem_.speed_ms, b + 12, 4);
        std::memcpy(&car_telem_.rpm, b + 16, 4);
        std::memcpy(&car_telem_.throttle, b + 48, 4);
        std::memcpy(&car_telem_.brake, b + 52, 4);
        std::memcpy(&car_telem_.clutch, b + 56, 4);
        car_telem_.og_last_host_ms = now_ms;
        car_telem_.og_packets++;
        og_last_frame_ = cur_frame_.load(std::memory_order_relaxed);
        return is_loopback;
    }

    // Official LFS OutSimPack (64 or 68 bytes) on port 30001
    if (port_host == 30001 && len >= 64) {
        int32_t px = 0, py = 0, pz = 0;
        std::lock_guard<std::mutex> lk(telem_mtx_);
        std::memcpy(&car_telem_.os_time_ms, b + 0, 4);
        std::memcpy(&car_telem_.heading, b + 16, 4);
        std::memcpy(&car_telem_.pitch, b + 20, 4);
        std::memcpy(&car_telem_.roll, b + 24, 4);
        std::memcpy(&car_telem_.vel_x, b + 40, 4);
        std::memcpy(&car_telem_.vel_y, b + 44, 4);
        std::memcpy(&car_telem_.vel_z, b + 48, 4);
        std::memcpy(&px, b + 52, 4);
        std::memcpy(&py, b + 56, 4);
        std::memcpy(&pz, b + 60, 4);
        car_telem_.pos_x = static_cast<float>(px) / 65536.0f;
        car_telem_.pos_y = static_cast<float>(py) / 65536.0f;
        car_telem_.pos_z = static_cast<float>(pz) / 65536.0f;
        car_telem_.os_last_host_ms = now_ms;
        car_telem_.os_packets++;
        return is_loopback;
    }
    return false;
}

bool Win32State::is_driving_active() const {
    if (cursor_visible_.load(std::memory_order_relaxed)) return false;
    uint32_t now_ms = get_tick_ms();
    uint32_t f = cur_frame_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(telem_mtx_);
    if (car_telem_.og_packets == 0) return false;
    bool fresh_time = (now_ms >= car_telem_.og_last_host_ms) && ((now_ms - car_telem_.og_last_host_ms) < 2000u);
    bool fresh_frame = (f <= og_last_frame_ + 3u);
    return fresh_time || fresh_frame;
}

CarTelemetry Win32State::get_car_telemetry() const {
    std::lock_guard<std::mutex> lk(telem_mtx_);
    return car_telem_;
}

void Win32State::dump_wsa_diagnostics() {
    std::vector<WsaPeerLog> peers;
    std::string log;
    size_t open_socks = 0;
    {
        std::lock_guard<std::mutex> lock(wsa_log_mtx_);
        peers = wsa_peers_;
        log = wsa_log_;
    }
    {
        std::lock_guard<std::mutex> lock(mtx_);
        open_socks = sockets_.size();
    }
    std::fprintf(stderr,
        "[NET] dns=%llu(fail=%llu) connect=%llu(fail=%llu,pending=%llu) send=%llu(fail=%llu) recv=%llu(fail=%llu) "
        "select=%llu eventselect=%llu enumevents=%llu tx=%lluB rx=%lluB last_err=%d socks=%zu\n",
        (unsigned long long)wsa_diag_.dns_calls.load(), (unsigned long long)wsa_diag_.dns_fail.load(),
        (unsigned long long)wsa_diag_.connect_calls.load(), (unsigned long long)wsa_diag_.connect_fail.load(),
        (unsigned long long)wsa_diag_.connect_pending.load(),
        (unsigned long long)wsa_diag_.send_calls.load(), (unsigned long long)wsa_diag_.send_fail.load(),
        (unsigned long long)wsa_diag_.recv_calls.load(), (unsigned long long)wsa_diag_.recv_fail.load(),
        (unsigned long long)wsa_diag_.select_calls.load(), (unsigned long long)wsa_diag_.event_select_calls.load(),
        (unsigned long long)wsa_diag_.enum_events_calls.load(),
        (unsigned long long)wsa_diag_.bytes_sent.load(), (unsigned long long)wsa_diag_.bytes_recv.load(),
        wsa_diag_.last_error.load(), open_socks);
    for (const auto& p : peers) {
        std::fprintf(stderr, "[NET] peer %s:%u\n", ip_be_to_str(p.ip_be).c_str(), (unsigned)p.port);
    }
    if (!log.empty()) std::fprintf(stderr, "[NET] events:\n%s", log.c_str());
    std::fflush(stderr);
}

void Win32State::wsa_log_peer(uint32_t ip_be, uint16_t port) {
    std::lock_guard<std::mutex> lock(wsa_log_mtx_);
    for (const auto& p : wsa_peers_) {
        if (p.ip_be == ip_be && p.port == port) return;
    }
    if (wsa_peers_.size() < 32) wsa_peers_.push_back({ip_be, port});
}

void Win32State::wsa_log_event(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lock(wsa_log_mtx_);
    wsa_log_ += buf;
    wsa_log_ += '\n';
    if (wsa_log_.size() > 16 * 1024) wsa_log_.erase(0, wsa_log_.size() - 12 * 1024);
}

} // namespace lfs
