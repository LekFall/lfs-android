#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <arpa/inet.h>
#include <sys/ioctl.h>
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
#include <unistd.h>

namespace lfs {

// Winsock event masks for WSAEventSelect / WSAEnumNetworkEvents (values from winsock2.h).
#ifndef FD_READ
#define FD_READ   0x01
#define FD_WRITE  0x02
#define FD_OOB    0x04
#define FD_ACCEPT 0x08
#define FD_CONNECT 0x10
#define FD_CLOSE  0x20
#endif

void Win32State::register_misc() {
    auto R = [&](const char* dll, const char* fn, uint16_t nargs, ThunkHandler h) {
        thunks_.register_thunk(make_import_key(dll, fn), nargs, std::move(h), false);
    };

    // --- WINMM.dll (3) ---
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

    // --- WS2_32.dll - Real POSIX BSD sockets with Winsock semantics ---
    // LFS.exe uses non-blocking sockets + WSAEventSelect/WSAEnumNetworkEvents
    // (and select), so the event object must be signalled exactly like Winsock.
    auto map_errno = [](int e) -> int {
        switch (e) {
            case 0:           return 0;
            case EWOULDBLOCK: return 10035; // WSAEWOULDBLOCK
            case EINPROGRESS: return 10036; // WSAEINPROGRESS
            case EALREADY:    return 10037; // WSAEALREADY
            case EISCONN:     return 10056; // WSAEISCONN
            case ECONNREFUSED:return 10061; // WSAECONNREFUSED
            case ECONNRESET:  return 10054; // WSAECONNRESET
            case ECONNABORTED:return 10053; // WSAECONNABORTED
            case EHOSTUNREACH:return 10065; // WSAEHOSTUNREACH
            case ENETUNREACH: return 10051; // WSAENETUNREACH
            case ENETDOWN:    return 10050; // WSAENETDOWN
            case ETIMEDOUT:   return 10060; // WSAETIMEDOUT
            case EADDRINUSE:  return 10048; // WSAEADDRINUSE
            case EADDRNOTAVAIL:return 10049;
            case EINVAL:      return 10022; // WSAEINVAL
            case ENOTCONN:    return 10057; // WSAENOTCONN
            case EPIPE:       return 10058; // WSAESHUTDOWN
            case EBADF:       return 10038; // WSAENOTSOCK
            default:          return 10022;
        }
    };
    auto sock_ptr = [this](uint32_t s) -> WsaSocket* {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = sockets_.find(s);
        return it != sockets_.end() ? &it->second : nullptr;
    };
    // Copy of the socket entry (safe against map mutation by other threads).
    auto sock_copy = [this](uint32_t s, WsaSocket& out) -> bool {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = sockets_.find(s);
        if (it == sockets_.end()) return false;
        out = it->second;
        return true;
    };
    auto set_wsa_error = [this](int e) { last_wsa_error_ = e; wsa_diag_.last_error.store(e); };
    auto signal_event = [this](uint32_t handle) {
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
    // Latch FD_* events for a socket and signal its WSA event object (Winsock semantics).
    auto latch_events = [this, signal_event](uint32_t s, long events) {
        if (!events) return;
        uint32_t ev_handle = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it == sockets_.end()) return;
            it->second.network_events |= events;
            ev_handle = it->second.event_handle;
        }
        if (ev_handle) signal_event(ev_handle);
    };

    R("WS2_32.DLL", "WSAStartup", 2, [](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(1), 400)) {
            std::memset(p, 0, 400);
            c.mem.write<uint16_t>(c.arg(1) + 0, 0x0202);
            c.mem.write<uint16_t>(c.arg(1) + 2, 0x0202);
            c.mem.write_cstr(c.arg(1) + 20, "Winsock 2.2 (LFS Android BSD sockets)", 257);
        }
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSACleanup", 0, [](ThunkCall& c) { c.set_ret(0); });
    R("WS2_32.DLL", "WSAGetLastError", 0, [this](ThunkCall& c) { c.set_ret(static_cast<uint32_t>(last_wsa_error_)); });
    R("WS2_32.DLL", "htons", 1, [](ThunkCall& c) {
        uint16_t v = static_cast<uint16_t>(c.arg(0));
        c.set_ret(htons(v));
    });
    R("WS2_32.DLL", "inet_addr", 1, [](ThunkCall& c) {
        c.set_ret(static_cast<uint32_t>(::inet_addr(c.arg_cstr(0).c_str())));
    });
    R("WS2_32.DLL", "inet_ntoa", 1, [this](ThunkCall& c) {
        struct in_addr addr{};
        addr.s_addr = c.arg(0);
        const char* s = ::inet_ntoa(addr);
        c.mem.write_cstr(inet_ntoa_buf_addr_, s ? s : "0.0.0.0", 64);
        c.set_ret(inet_ntoa_buf_addr_);
    });
    R("WS2_32.DLL", "gethostbyname", 1, [this, set_wsa_error](ThunkCall& c) {
        std::string name = c.arg_cstr(0);
        wsa_diag_.dns_calls.fetch_add(1);
        struct hostent* he = ::gethostbyname(name.c_str());
        if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
            wsa_diag_.dns_fail.fetch_add(1);
            set_wsa_error(11001); // WSAHOST_NOT_FOUND
            std::fprintf(stderr, "[WS2] DNS FAILED for '%s'\n", name.c_str());
            c.set_ret(0);
            return;
        }
        uint32_t base = hostent_buf_addr_;
        uint32_t name_va = base + 32;
        uint32_t aliases_va = base + 160;
        uint32_t addr_list_va = base + 176;
        uint32_t addr_va = base + 192;
        c.mem.write_cstr(name_va, he->h_name ? he->h_name : name, 120);
        c.mem.write<uint32_t>(aliases_va, 0);
        c.mem.write<uint32_t>(addr_list_va, addr_va);
        c.mem.write<uint32_t>(addr_list_va + 4, 0);
        std::memcpy(c.mem.to_host(addr_va, 4), he->h_addr_list[0], 4);
        // struct hostent (16 bytes on 32-bit)
        c.mem.write<uint32_t>(base + 0, name_va);
        c.mem.write<uint32_t>(base + 4, aliases_va);
        c.mem.write<uint16_t>(base + 8, AF_INET);
        c.mem.write<uint16_t>(base + 10, 4);
        c.mem.write<uint32_t>(base + 12, addr_list_va);
        set_wsa_error(0);
        c.set_ret(base);
    });
    R("WS2_32.DLL", "socket", 3, [this, map_errno, set_wsa_error](ThunkCall& c) {
        int af = static_cast<int>(c.arg(0));
        int type = static_cast<int>(c.arg(1));
        int proto = static_cast<int>(c.arg(2));
        int fd = ::socket(af == 2 ? AF_INET : af, type, proto);
        if (fd < 0) { set_wsa_error(map_errno(errno)); c.set_ret(0xFFFFFFFFu); return; }
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t s = next_socket_++;
        WsaSocket ws;
        ws.fd = fd;
        sockets_[s] = ws;
        set_wsa_error(0);
        c.set_ret(s);
    });
    R("WS2_32.DLL", "closesocket", 1, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it != sockets_.end()) { fd = it->second.fd; sockets_.erase(it); }
            socket_peers_.erase(c.arg(0));
        }
        if (fd >= 0) ::close(fd);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "bind", 3, [this, sock_ptr, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (!ws || !sa) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::bind(ws->fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) set_wsa_error(map_errno(errno));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "listen", 2, [sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        c.set_ret(ws ? static_cast<uint32_t>(::listen(ws->fd, static_cast<int>(c.arg(1)))) : 0xFFFFFFFFu);
    });
    R("WS2_32.DLL", "accept", 3, [this, sock_ptr, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        if (!ws) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        struct sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        int nfd = ::accept(ws->fd, reinterpret_cast<struct sockaddr*>(&ss), &slen);
        if (nfd < 0) { set_wsa_error(map_errno(errno)); c.set_ret(0xFFFFFFFFu); return; }
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t s = next_socket_++;
        WsaSocket ns;
        ns.fd = nfd;
        ns.connected = true;
        sockets_[s] = ns;
        c.set_ret(s);
    });
    R("WS2_32.DLL", "connect", 3, [this, sock_copy, map_errno, set_wsa_error, latch_events](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (!sa) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        wsa_diag_.connect_calls.fetch_add(1);
        if (c.arg(2) >= sizeof(sockaddr_in)) {
            const auto* sin = static_cast<const sockaddr_in*>(sa);
            if (sin->sin_family == AF_INET) {
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    socket_peers_[c.arg(0)] = {sin->sin_addr.s_addr, ntohs(sin->sin_port)};
                }
                wsa_log_peer(sin->sin_addr.s_addr, ntohs(sin->sin_port));
            }
        }
        int rc = ::connect(ws.fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) {
            int e = errno;
            if (e == EINPROGRESS || e == EALREADY || e == EWOULDBLOCK) {
                wsa_diag_.connect_pending.fetch_add(1);
                std::lock_guard<std::mutex> lock(mtx_);
                auto it = sockets_.find(c.arg(0));
                if (it != sockets_.end()) it->second.connect_started_ms = static_cast<int64_t>(get_tick_ms());
                set_wsa_error(10035); // WSAEWOULDBLOCK: completion reported via FD_CONNECT
                c.set_ret(0xFFFFFFFFu);
                return;
            }
            wsa_diag_.connect_fail.fetch_add(1);
            set_wsa_error(map_errno(e));
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it != sockets_.end()) it->second.connected = true;
        }
        latch_events(c.arg(0), FD_CONNECT | FD_WRITE);
        set_wsa_error(0);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "send", 4, [this, sock_copy, map_errno, set_wsa_error, latch_events](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* buf = c.arg_ptr(1, c.arg(2));
        if (!buf) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        uint32_t peer_ip = 0;
        uint16_t peer_port = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto pit = socket_peers_.find(c.arg(0));
            if (pit != socket_peers_.end()) {
                peer_ip = pit->second.first;
                peer_port = pit->second.second;
            }
        }
        if (peer_port != 0 && consume_telemetry_udp(peer_ip, peer_port, buf, c.arg(2))) {
            c.set_ret(c.arg(2));
            return;
        }
        wsa_diag_.send_calls.fetch_add(1);
        ssize_t rc = ::send(ws.fd, buf, c.arg(2), MSG_NOSIGNAL);
        if (rc < 0) {
            int e = errno;
            wsa_diag_.send_fail.fetch_add(1);
            set_wsa_error(map_errno(e));
            if (e == EWOULDBLOCK) latch_events(c.arg(0), FD_WRITE);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        wsa_diag_.bytes_sent.fetch_add(static_cast<uint64_t>(rc));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recv", 4, [this, sock_copy, map_errno, set_wsa_error, latch_events](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        void* buf = c.arg_ptr(1, c.arg(2));
        if (!buf) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        wsa_diag_.recv_calls.fetch_add(1);
        ssize_t rc = ::recv(ws.fd, buf, c.arg(2), 0);
        if (rc < 0) {
            int e = errno;
            wsa_diag_.recv_fail.fetch_add(1);
            set_wsa_error(map_errno(e));
            if (e == EWOULDBLOCK) latch_events(c.arg(0), 0); // stay quiet: FD_READ latched by select/event poll
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        if (rc == 0) {
            latch_events(c.arg(0), FD_CLOSE);
            set_wsa_error(0);
            c.set_ret(0);
            return;
        }
        wsa_diag_.bytes_recv.fetch_add(static_cast<uint64_t>(rc));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "sendto", 6, [this, sock_copy, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        const void* buf = c.arg_ptr(1, c.arg(2));
        const void* to = c.arg_ptr(4, c.arg(5));
        if (!buf || !to) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        if (c.arg(5) >= sizeof(sockaddr_in)) {
            const auto* sin = static_cast<const sockaddr_in*>(to);
            if (sin->sin_family == AF_INET &&
                consume_telemetry_udp(sin->sin_addr.s_addr, ntohs(sin->sin_port), buf, c.arg(2))) {
                c.set_ret(c.arg(2));
                return;
            }
        }
        ssize_t rc = ::sendto(ws.fd, buf, c.arg(2), MSG_NOSIGNAL, static_cast<const struct sockaddr*>(to), c.arg(5));
        if (rc < 0) set_wsa_error(map_errno(errno));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recvfrom", 6, [this, sock_copy, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket ws;
        if (!sock_copy(c.arg(0), ws)) { set_wsa_error(10038); c.set_ret(0xFFFFFFFFu); return; }
        void* buf = c.arg_ptr(1, c.arg(2));
        void* from = c.arg(4) ? c.arg_ptr(4, 16) : nullptr;
        socklen_t flen = c.arg(5) ? c.mem.read<uint32_t>(c.arg(5)) : 0;
        if (!buf) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        ssize_t rc = ::recvfrom(ws.fd, buf, c.arg(2), 0, static_cast<struct sockaddr*>(from), from ? &flen : nullptr);
        if (rc < 0) set_wsa_error(map_errno(errno));
        else if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), static_cast<uint32_t>(flen));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "setsockopt", 5, [sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        if (!ws) { c.set_ret(0xFFFFFFFFu); return; }
        int level = static_cast<int>(c.arg(1));
        int opt = static_cast<int>(c.arg(2));
        if (level == 0xFFFF) level = SOL_SOCKET;
        if (opt == 0x0004) opt = SO_REUSEADDR;
        if (opt == 0x0020) opt = SO_BROADCAST;
        const void* val = c.arg_ptr(3, c.arg(4));
        int rc = val ? ::setsockopt(ws->fd, level, opt, val, c.arg(4)) : 0;
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "getsockopt", 5, [sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        if (!ws) { c.set_ret(0xFFFFFFFFu); return; }
        int level = static_cast<int>(c.arg(1));
        int opt = static_cast<int>(c.arg(2));
        if (level == 0xFFFF) level = SOL_SOCKET;
        void* val = c.arg_ptr(3, c.arg(4));
        uint32_t* len = c.mem.ptr<uint32_t>(c.arg(4));
        int rc = (val && len) ? ::getsockopt(ws->fd, level, opt, val, reinterpret_cast<socklen_t*>(len)) : -1;
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "ioctlsocket", 3, [sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        if (!ws) { c.set_ret(0xFFFFFFFFu); return; }
        long cmd = static_cast<long>(c.arg(1));
        uint32_t argp = c.arg(2);
        if (cmd == FIONBIO) {
            uint32_t v = argp ? c.mem.read<uint32_t>(argp) : 0;
            int fl = fcntl(ws->fd, F_GETFL, 0);
            fcntl(ws->fd, F_SETFL, v ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
            c.set_ret(0);
            return;
        }
        if (cmd == FIONREAD) {
            int avail = 0;
            if (::ioctl(ws->fd, FIONREAD, &avail) == 0) {
                if (argp) c.mem.write<uint32_t>(argp, static_cast<uint32_t>(avail));
                c.set_ret(0);
            } else {
                c.set_ret(0xFFFFFFFFu);
            }
            return;
        }
        c.set_ret(0);
    });
    R("WS2_32.DLL", "getsockname", 3, [sock_ptr, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        void* sa = c.arg_ptr(1, c.arg(2) ? 16 : 0);
        uint32_t* len = c.mem.ptr<uint32_t>(c.arg(2));
        if (!ws || !sa || !len) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        socklen_t sl = *len;
        int rc = ::getsockname(ws->fd, static_cast<struct sockaddr*>(sa), &sl);
        if (rc < 0) set_wsa_error(map_errno(errno));
        else *len = static_cast<uint32_t>(sl);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "getpeername", 3, [sock_ptr, map_errno, set_wsa_error](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        void* sa = c.arg_ptr(1, c.arg(2) ? 16 : 0);
        uint32_t* len = c.mem.ptr<uint32_t>(c.arg(2));
        if (!ws || !sa || !len) { set_wsa_error(10014); c.set_ret(0xFFFFFFFFu); return; }
        socklen_t sl = *len;
        int rc = ::getpeername(ws->fd, static_cast<struct sockaddr*>(sa), &sl);
        if (rc < 0) set_wsa_error(map_errno(errno));
        else *len = static_cast<uint32_t>(sl);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "shutdown", 2, [sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        c.set_ret(ws ? static_cast<uint32_t>(::shutdown(ws->fd, static_cast<int>(c.arg(1)))) : 0xFFFFFFFFu);
    });
    R("WS2_32.DLL", "select", 5, [this, sock_copy, set_wsa_error, latch_events](ThunkCall& c) {
        // select(nfds, readfds, writefds, exceptfds, timeval*)
        uint32_t rd_va = c.arg(1), wr_va = c.arg(2), ex_va = c.arg(3), tv_va = c.arg(4);
        wsa_diag_.select_calls.fetch_add(1);
        auto read_set = [&](uint32_t va, int word) -> uint32_t {
            return va ? c.mem.read<uint32_t>(va + static_cast<uint32_t>(word) * 4) : 0;
        };
        fd_set rd, wr, ex;
        FD_ZERO(&rd); FD_ZERO(&wr); FD_ZERO(&ex);
        int maxfd = -1;
        // Guest SOCKETs are dense values (0x400+); scan the fd_set 32 bits at a time.
        for (int word = 0; word < 64; ++word) {
            uint32_t r = read_set(rd_va, word), w = read_set(wr_va, word), e = read_set(ex_va, word);
            if (!r && !w && !e) continue;
            for (int bit = 0; bit < 32; ++bit) {
                uint32_t mask = 1u << bit;
                if (!((r | w | e) & mask)) continue;
                uint32_t s = static_cast<uint32_t>(word * 32 + bit);
                WsaSocket ws;
                if (!sock_copy(s, ws)) continue;
                if (ws.fd < 0 || ws.fd >= FD_SETSIZE) continue;
                if (r & mask) FD_SET(ws.fd, &rd);
                if (w & mask) FD_SET(ws.fd, &wr);
                if (e & mask) FD_SET(ws.fd, &ex);
                if (ws.fd > maxfd) maxfd = ws.fd;
            }
        }
        struct timeval tv{}, *ptv = nullptr;
        if (tv_va) {
            tv.tv_sec = c.mem.read<uint32_t>(tv_va);
            tv.tv_usec = c.mem.read<uint32_t>(tv_va + 4);
            ptv = &tv;
        }
        int rc = ::select(maxfd + 1, &rd, &wr, &ex, ptv);
        if (rc < 0) {
            set_wsa_error(errno == EINTR ? 10004 : 10022);
            c.set_ret(0xFFFFFFFFu);
            return;
        }
        // Translate back host fds -> guest SOCKETs and rewrite the guest sets.
        std::unordered_map<int, uint32_t> fd_to_sock;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (auto& kv : sockets_) fd_to_sock[kv.second.fd] = kv.first;
        }
        auto clear_set = [&](uint32_t va) {
            if (!va) return;
            for (int word = 0; word < 64; ++word) c.mem.write<uint32_t>(va + static_cast<uint32_t>(word) * 4, 0);
        };
        clear_set(rd_va); clear_set(wr_va); clear_set(ex_va);
        auto write_bit = [&](uint32_t va, uint32_t s) {
            if (!va) return;
            uint32_t word = s / 32, bit = s % 32;
            uint32_t cur = c.mem.read<uint32_t>(va + word * 4);
            c.mem.write<uint32_t>(va + word * 4, cur | (1u << bit));
        };
        for (auto& [fd, s] : fd_to_sock) {
            if (FD_ISSET(fd, &rd)) write_bit(rd_va, s);
            if (FD_ISSET(fd, &wr)) write_bit(wr_va, s);
            if (FD_ISSET(fd, &ex)) write_bit(ex_va, s);
        }
        (void)latch_events;
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "WSAEventSelect", 3, [this, sock_ptr](ThunkCall& c) {
        WsaSocket* ws = sock_ptr(c.arg(0));
        if (!ws) { last_wsa_error_ = 10038; c.set_ret(0xFFFFFFFFu); return; }
        int fl = fcntl(ws->fd, F_GETFL, 0);
        fcntl(ws->fd, F_SETFL, fl | O_NONBLOCK);
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = sockets_.find(c.arg(0));
        if (it != sockets_.end()) {
            it->second.event_handle = c.arg(1);
            it->second.network_events = 0;
        }
        wsa_diag_.event_select_calls.fetch_add(1);
        last_wsa_error_ = 0;
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSAEnumNetworkEvents", 3, [this, sock_copy, latch_events, signal_event](ThunkCall& c) {
        uint32_t s = c.arg(0), ev_handle = c.arg(1), nev_va = c.arg(2);
        WsaSocket ws;
        if (!sock_copy(s, ws)) { last_wsa_error_ = 10038; c.set_ret(0xFFFFFFFFu); return; }
        wsa_diag_.enum_events_calls.fetch_add(1);

        long events = 0;
        int connect_error = 0;
        // Probe the socket for readiness (event-select sockets are non-blocking).
        fd_set rd, wr, ex;
        FD_ZERO(&rd); FD_ZERO(&wr); FD_ZERO(&ex);
        FD_SET(ws.fd, &rd); FD_SET(ws.fd, &wr); FD_SET(ws.fd, &ex);
        struct timeval tv{0, 0};
        int rc = ::select(ws.fd + 1, &rd, &wr, &ex, &tv);
        bool writable = rc > 0 && FD_ISSET(ws.fd, &wr);
        bool readable = rc > 0 && FD_ISSET(ws.fd, &rd);
        bool except = rc > 0 && FD_ISSET(ws.fd, &ex);

        if (writable && !ws.connected) {
            int err = 0;
            socklen_t len = sizeof(err);
            ::getsockopt(ws.fd, SOL_SOCKET, SO_ERROR, &err, &len);
            if (err == 0) {
                events |= FD_CONNECT | FD_WRITE;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) { it->second.connected = true; it->second.connect_started_ms = -1; }
                }
            } else {
                events |= FD_CONNECT;
                connect_error = err;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    auto it = sockets_.find(s);
                    if (it != sockets_.end()) it->second.connect_started_ms = -1;
                }
            }
        } else if (ws.connected) {
            if (readable) {
                char probe = 0;
                ssize_t n = ::recv(ws.fd, &probe, 0, MSG_PEEK | MSG_DONTWAIT);
                if (n == 0 && errno == 0) events |= FD_CLOSE;
                else events |= FD_READ;
            }
            if (writable) events |= FD_WRITE;
        }
        if (except) events |= FD_OOB;

        // Merge latched events and clear them (Winsock atomically resets the event object).
        long all = events;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(s);
            if (it != sockets_.end()) {
                all |= it->second.network_events;
                it->second.network_events = 0;
            }
        }
        if (nev_va) {
            for (int i = 0; i < 9; ++i) c.mem.write<int32_t>(nev_va + 4 + static_cast<uint32_t>(i) * 4, 0);
            c.mem.write<uint32_t>(nev_va + 0, ev_handle);
            auto set_err = [&](int fd_bit, int err) {
                if (all & fd_bit) c.mem.write<int32_t>(nev_va + 4 + static_cast<uint32_t>(fd_bit) * 4, err);
            };
            set_err(FD_READ, 0);
            set_err(FD_WRITE, 0);
            set_err(FD_OOB, 0);
            set_err(FD_ACCEPT, 0);
            set_err(FD_CONNECT, connect_error ? connect_error : 0);
            set_err(FD_CLOSE, 0);
        }
        // Reset semantics: the event object is auto-reset and only stays set if new events arrive.
        if (ev_handle) {
            std::shared_ptr<Win32Event> ev;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                auto* wh = get_handle(ev_handle);
                if (wh && wh->kind == HandleKind::Event) ev = wh->event;
            }
            if (ev) {
                std::lock_guard<std::mutex> lk(ev->mtx);
                ev->signaled = (all != 0);
            }
        }
        last_wsa_error_ = 0;
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSACreateEvent", 0, [this](ThunkCall& c) {
        auto ev = std::make_shared<Win32Event>();
        ev->manual_reset = true;   // Winsock event objects are manual-reset, initially non-signaled
        ev->signaled = false;
        Win32Handle wh;
        wh.kind = HandleKind::Event;
        wh.event = ev;
        c.set_ret(alloc_handle(std::move(wh)));
    });
    R("WS2_32.DLL", "WSACloseEvent", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        handles_.erase(c.arg(0));
        c.set_ret(1);
    });
    R("WS2_32.DLL", "WSAResetEvent", 1, [this](ThunkCall& c) {
        std::shared_ptr<Win32Event> ev;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(c.arg(0));
            if (wh && wh->kind == HandleKind::Event) ev = wh->event;
        }
        if (ev) { std::lock_guard<std::mutex> lk(ev->mtx); ev->signaled = false; }
        c.set_ret(1);
    });
    R("WS2_32.DLL", "WSAWaitForMultipleEvents", 4, [this](ThunkCall& c) {
        uint32_t count = c.arg(0), handles_va = c.arg(1), wait_all = c.arg(2), timeout = c.arg(3);
        if (count == 0 || count > 64 || !handles_va) { c.set_ret(0xFFFFFFFFu); return; }
        std::vector<std::shared_ptr<Win32Event>> evs;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t h = c.mem.read<uint32_t>(handles_va + i * 4);
            std::lock_guard<std::mutex> lock(mtx_);
            auto* wh = get_handle(h);
            if (wh && wh->kind == HandleKind::Event) evs.push_back(wh->event);
            else evs.push_back(nullptr);
        }
        uint32_t wait_ms = (timeout == 0xFFFFFFFFu) ? 50 : std::min<uint32_t>(timeout, 50);
        uint32_t deadline_ms = get_tick_ms() + wait_ms;
        while (true) {
            for (uint32_t i = 0; i < count; ++i) {
                if (!evs[i]) continue;
                std::lock_guard<std::mutex> lk(evs[i]->mtx);
                if (evs[i]->signaled) {
                    if (!wait_all) { c.set_ret(i); return; }
                } else if (wait_all) {
                    break;
                }
            }
            if (wait_all) {
                bool all = true;
                for (auto& e : evs) { if (!e) continue; std::lock_guard<std::mutex> lk(e->mtx); if (!e->signaled) { all = false; break; } }
                if (all) { c.set_ret(0); return; }
            }
            uint32_t now = get_tick_ms();
            if (now >= deadline_ms || timeout == 0) { c.set_ret(0x102); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    // Standard WS2_32 ordinal aliases (LFS imports WS2_32 by ordinal!)
    struct OrdAlias { uint16_t ord; const char* name; };
    const OrdAlias ws2_ords[] = {
        {1, "accept"}, {2, "bind"}, {3, "closesocket"}, {4, "connect"},
        {9, "htons"}, {11, "inet_addr"}, {12, "inet_ntoa"}, {13, "listen"},
        {16, "recv"}, {17, "recvfrom"}, {19, "send"}, {20, "sendto"},
        {21, "setsockopt"}, {23, "socket"}, {52, "gethostbyname"},
        {111, "WSAGetLastError"}, {115, "WSAStartup"}, {116, "WSACleanup"},
        {18, "select"}, {22, "WSAEventSelect"}, {24, "WSAEnumNetworkEvents"},
        {25, "WSACreateEvent"}, {26, "WSACloseEvent"}, {27, "WSAResetEvent"},
        {28, "WSAWaitForMultipleEvents"}, {10, "ioctlsocket"}, {15, "getsockopt"},
        {5, "getsockname"}, {6, "getpeername"}, {7, "getservbyname"}, {8, "getservbyport"},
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

    // Official LFS OutGaugePack (92 or 96 bytes) on port 30000:
    //   0: u32 time, 4: char car[4], 8: u16 flags, 10: u8 gear, 11: u8 plid,
    //   12: f32 speed(m/s), 16: f32 rpm, 20: f32 turbo, 24: f32 engTemp,
    //   28: f32 fuel, 32: f32 oilPress, 36: f32 oilTemp, 40: u32 dashLights,
    //   44: u32 showLights, 48: f32 throttle, 52: f32 brake, 56: f32 clutch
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

    // Official LFS OutSimPack (64 or 68 bytes) on port 30001:
    //   0: u32 time, 4..15: f32 angVel[3], 16..27: f32 heading, pitch, roll,
    //   28..39: f32 accel[3], 40..51: f32 vel[3], 52..63: i32 pos[3] (1/65536 m)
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
        struct in_addr a{};
        a.s_addr = p.ip_be;
        std::fprintf(stderr, "[NET] peer %s:%u\n", ::inet_ntoa(a), (unsigned)p.port);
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
