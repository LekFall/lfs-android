#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lfs {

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

    // --- WS2_32.dll (20) - Real POSIX BSD sockets ---
    auto map_errno = [](int e) -> int {
        switch (e) {
            case EWOULDBLOCK: return 10035; // WSAEWOULDBLOCK
            case EINPROGRESS: return 10036;
            case ECONNREFUSED: return 10061;
            case ETIMEDOUT: return 10060;
            case EADDRINUSE: return 10048;
            default: return 10022;
        }
    };
    auto get_fd = [this](uint32_t s) -> int {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = sockets_.find(s);
        return it != sockets_.end() ? it->second : -1;
    };

    R("WS2_32.DLL", "WSAStartup", 2, [](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(1), 400)) {
            std::memset(p, 0, 400);
            c.mem.write<uint16_t>(c.arg(1) + 0, 0x0202);
            c.mem.write<uint16_t>(c.arg(1) + 2, 0x0202);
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
    R("WS2_32.DLL", "gethostbyname", 1, [this](ThunkCall& c) {
        std::string name = c.arg_cstr(0);
        struct hostent* he = ::gethostbyname(name.c_str());
        if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
            last_wsa_error_ = 11001;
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
        c.set_ret(base);
    });
    R("WS2_32.DLL", "socket", 3, [this, map_errno](ThunkCall& c) {
        int af = static_cast<int>(c.arg(0));
        int type = static_cast<int>(c.arg(1));
        int proto = static_cast<int>(c.arg(2));
        int fd = ::socket(af == 2 ? AF_INET : af, type, proto);
        if (fd < 0) { last_wsa_error_ = map_errno(errno); c.set_ret(0xFFFFFFFFu); return; }
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t s = next_socket_++;
        sockets_[s] = fd;
        c.set_ret(s);
    });
    R("WS2_32.DLL", "closesocket", 1, [this](ThunkCall& c) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = sockets_.find(c.arg(0));
            if (it != sockets_.end()) { fd = it->second; sockets_.erase(it); }
        }
        if (fd >= 0) ::close(fd);
        c.set_ret(0);
    });
    R("WS2_32.DLL", "bind", 3, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (fd < 0 || !sa) { c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::bind(fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "listen", 2, [get_fd](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        c.set_ret(fd >= 0 ? static_cast<uint32_t>(::listen(fd, static_cast<int>(c.arg(1)))) : 0xFFFFFFFFu);
    });
    R("WS2_32.DLL", "accept", 3, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        if (fd < 0) { c.set_ret(0xFFFFFFFFu); return; }
        struct sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        int nfd = ::accept(fd, reinterpret_cast<struct sockaddr*>(&ss), &slen);
        if (nfd < 0) { last_wsa_error_ = map_errno(errno); c.set_ret(0xFFFFFFFFu); return; }
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t s = next_socket_++;
        sockets_[s] = nfd;
        c.set_ret(s);
    });
    R("WS2_32.DLL", "connect", 3, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        const void* sa = c.arg_ptr(1, c.arg(2));
        if (fd < 0 || !sa) { c.set_ret(0xFFFFFFFFu); return; }
        int rc = ::connect(fd, static_cast<const struct sockaddr*>(sa), c.arg(2));
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "send", 4, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        const void* buf = c.arg_ptr(1, c.arg(2));
        if (fd < 0 || !buf) { c.set_ret(0xFFFFFFFFu); return; }
        ssize_t rc = ::send(fd, buf, c.arg(2), MSG_NOSIGNAL);
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recv", 4, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        void* buf = c.arg_ptr(1, c.arg(2));
        if (fd < 0 || !buf) { c.set_ret(0xFFFFFFFFu); return; }
        ssize_t rc = ::recv(fd, buf, c.arg(2), 0);
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "sendto", 6, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        const void* buf = c.arg_ptr(1, c.arg(2));
        const void* to = c.arg_ptr(4, c.arg(5));
        if (fd < 0 || !buf || !to) { c.set_ret(0xFFFFFFFFu); return; }
        ssize_t rc = ::sendto(fd, buf, c.arg(2), MSG_NOSIGNAL, static_cast<const struct sockaddr*>(to), c.arg(5));
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "recvfrom", 6, [this, get_fd, map_errno](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        void* buf = c.arg_ptr(1, c.arg(2));
        void* from = c.arg(4) ? c.arg_ptr(4, 16) : nullptr;
        socklen_t flen = c.arg(5) ? c.mem.read<uint32_t>(c.arg(5)) : 0;
        if (fd < 0 || !buf) { c.set_ret(0xFFFFFFFFu); return; }
        ssize_t rc = ::recvfrom(fd, buf, c.arg(2), 0, static_cast<struct sockaddr*>(from), from ? &flen : nullptr);
        if (rc < 0) last_wsa_error_ = map_errno(errno);
        else if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), static_cast<uint32_t>(flen));
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "setsockopt", 5, [get_fd](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        if (fd < 0) { c.set_ret(0xFFFFFFFFu); return; }
        int level = static_cast<int>(c.arg(1));
        int opt = static_cast<int>(c.arg(2));
        if (level == 0xFFFF) level = SOL_SOCKET;
        if (opt == 0x0004) opt = SO_REUSEADDR;
        if (opt == 0x0020) opt = SO_BROADCAST;
        const void* val = c.arg_ptr(3, c.arg(4));
        int rc = val ? ::setsockopt(fd, level, opt, val, c.arg(4)) : 0;
        c.set_ret(static_cast<uint32_t>(rc));
    });
    R("WS2_32.DLL", "WSAEventSelect", 3, [get_fd](ThunkCall& c) {
        int fd = get_fd(c.arg(0));
        if (fd >= 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        }
        c.set_ret(0);
    });
    R("WS2_32.DLL", "WSAEnumNetworkEvents", 3, [](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(2), 44)) std::memset(p, 0, 44);
        c.set_ret(0);
    });

    // Standard WS2_32 ordinal aliases (LFS imports WS2_32 by ordinal!)
    struct OrdAlias { uint16_t ord; const char* name; };
    const OrdAlias ws2_ords[] = {
        {1, "accept"}, {2, "bind"}, {3, "closesocket"}, {4, "connect"},
        {9, "htons"}, {11, "inet_addr"}, {12, "inet_ntoa"}, {13, "listen"},
        {16, "recv"}, {17, "recvfrom"}, {19, "send"}, {20, "sendto"},
        {21, "setsockopt"}, {23, "socket"}, {52, "gethostbyname"},
        {111, "WSAGetLastError"}, {115, "WSAStartup"}, {116, "WSACleanup"},
    };
    for (const auto& a : ws2_ords) {
        uint32_t orig_va = thunks_.find_by_name(make_import_key("WS2_32.DLL", a.name));
        if (const ThunkEntry* e = thunks_.get_by_addr(orig_va)) {
            thunks_.register_thunk(make_ordinal_key("WS2_32.DLL", a.ord),
                                   static_cast<uint16_t>(e->stack_cleanup / 4), e->handler);
        }
    }
}

} // namespace lfs
