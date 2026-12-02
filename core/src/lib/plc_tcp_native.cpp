// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file plc_tcp_native.cpp
 * @brief Native non-blocking TCP socket backend for OpenPLC Runtime v4
 *        (TCP_SERVER_FB, TCP_CLIENT_FB, TCP_SEND_FB, TCP_RECV_FB).
 *
 * Supports Windows (Winsock2) and POSIX (Linux, MSYS2/Cygwin).
 */

#if !defined(_WIN32) || defined(__CYGWIN__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "plc_tcp.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#if defined(_WIN32) && !defined(__CYGWIN__)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using plc_sock_t = SOCKET;
static constexpr plc_sock_t PLC_INVALID_SOCK = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
using plc_sock_t = int;
static constexpr plc_sock_t PLC_INVALID_SOCK = -1;
#endif

namespace {

constexpr int MAX_TCP_CONNS = 32;
constexpr int MAX_TCP_SERVERS = 8;
constexpr int64_t CONNECT_TIMEOUT_MS = 3000;
constexpr int64_t RETRY_COOLDOWN_MS = 1000;

enum class ConnState {
    DISCONNECTED = 0,
    CONNECTING = 1,
    CONNECTED = 2,
};

struct TcpConnEntry {
    bool in_use = false;
    bool is_server_client = false;
    int16_t server_port = 0;
    std::string host;
    int16_t port = 0;
    plc_sock_t sock = PLC_INVALID_SOCK;
    ConnState state = ConnState::DISCONNECTED;
    bool error = false;
    int64_t connect_start_ms = 0;
    int64_t last_fail_ms = 0;
};

struct TcpServerEntry {
    bool in_use = false;
    int16_t port = 0;
    plc_sock_t listen_sock = PLC_INVALID_SOCK;
    bool active = false;
    bool error = false;
};

std::mutex g_tcp_mutex;
TcpConnEntry g_conns[MAX_TCP_CONNS];
TcpServerEntry g_servers[MAX_TCP_SERVERS];

int64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void ensure_wsa_init()
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    static bool initialized = false;
    if (!initialized) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            initialized = true;
        }
    }
#endif
}

int last_sock_err()
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    return WSAGetLastError();
#else
    return errno;
#endif
}

bool is_would_block(int err)
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
#else
    return err == EAGAIN || err == EWOULDBLOCK || err == EINPROGRESS || err == EALREADY;
#endif
}

void close_sock(plc_sock_t &sock)
{
    if (sock == PLC_INVALID_SOCK) return;
#if defined(_WIN32) && !defined(__CYGWIN__)
    closesocket(sock);
#else
    close(sock);
#endif
    sock = PLC_INVALID_SOCK;
}

bool set_nonblocking(plc_sock_t sock)
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

void set_nodelay(plc_sock_t sock)
{
    int flag = 1;
#if defined(_WIN32) && !defined(__CYGWIN__)
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&flag), sizeof(flag));
#else
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
#endif
}

void set_reuseaddr(plc_sock_t sock)
{
    int flag = 1;
#if defined(_WIN32) && !defined(__CYGWIN__)
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&flag), sizeof(flag));
#else
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &flag, sizeof(flag));
#endif
}

bool is_peer_alive(plc_sock_t sock)
{
    char tmp = 0;
#if defined(_WIN32) && !defined(__CYGWIN__)
    int n = recv(sock, &tmp, 1, MSG_PEEK);
#else
    ssize_t n = recv(sock, &tmp, 1, MSG_PEEK | MSG_DONTWAIT);
#endif
    if (n > 0) return true;
    if (n == 0) return false;
    return is_would_block(last_sock_err());
}

void reset_conn_entry(TcpConnEntry &entry)
{
    close_sock(entry.sock);
    entry.in_use = false;
    entry.is_server_client = false;
    entry.server_port = 0;
    entry.host.clear();
    entry.port = 0;
    entry.state = ConnState::DISCONNECTED;
    entry.error = false;
    entry.connect_start_ms = 0;
    entry.last_fail_ms = 0;
}

std::string trim_host(const uint8_t *host, uint8_t host_len)
{
    if (!host || host_len == 0) return {};
    std::string s(reinterpret_cast<const char *>(host), host_len);
    const size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    const size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string build_send_payload(const uint8_t *data, uint8_t data_len, const uint8_t *end_char, uint8_t end_len)
{
    std::string payload;
    if (data && data_len > 0) {
        payload.assign(reinterpret_cast<const char *>(data), data_len);
    }
    if (end_char && end_len > 0) {
        if (end_len == 4 && std::memcmp(end_char, "CRLF", 4) == 0) {
            payload.append("\r\n");
        } else if (end_len == 2 && std::memcmp(end_char, "CR", 2) == 0) {
            payload.push_back('\r');
        } else if (end_len == 2 && std::memcmp(end_char, "LF", 2) == 0) {
            payload.push_back('\n');
        } else if (end_len == 4 && std::memcmp(end_char, "NONE", 4) == 0) {
            /* no suffix */
        } else {
            payload.append(reinterpret_cast<const char *>(end_char), end_len);
        }
    }
    return payload;
}

bool send_all_nonblocking(plc_sock_t sock, const char *buf, size_t len)
{
    size_t sent_total = 0;
    while (sent_total < len) {
#if defined(_WIN32) && !defined(__CYGWIN__)
        int n = send(sock, buf + sent_total, static_cast<int>(len - sent_total), 0);
#elif defined(__linux__)
        ssize_t n = send(sock, buf + sent_total, len - sent_total, MSG_DONTWAIT | MSG_NOSIGNAL);
#else
        ssize_t n = send(sock, buf + sent_total, len - sent_total, MSG_DONTWAIT);
#endif
        if (n > 0) {
            sent_total += static_cast<size_t>(n);
        } else if (n < 0 && is_would_block(last_sock_err())) {
            /* Brief wait for socket buffer space */
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(sock, &wfds);
            timeval tv{0, 5000};
            if (select(static_cast<int>(sock) + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

extern "C" {

void plc_tcp_native_server_step(bool en, int16_t port, bool *active, int16_t *client_count, bool *error)
{
    std::lock_guard<std::mutex> lock(g_tcp_mutex);
    ensure_wsa_init();

    *active = false;
    *client_count = 0;
    *error = false;

    TcpServerEntry *srv = nullptr;
    for (int i = 0; i < MAX_TCP_SERVERS; ++i) {
        if (g_servers[i].in_use && g_servers[i].port == port) {
            srv = &g_servers[i];
            break;
        }
    }

    if (!en) {
        if (srv) {
            for (int i = 0; i < MAX_TCP_CONNS; ++i) {
                if (g_conns[i].in_use && g_conns[i].is_server_client && g_conns[i].server_port == port) {
                    reset_conn_entry(g_conns[i]);
                }
            }
            close_sock(srv->listen_sock);
            srv->in_use = false;
            srv->port = 0;
            srv->active = false;
            srv->error = false;
        }
        return;
    }

    if (port <= 0) {
        *error = true;
        return;
    }

    if (!srv) {
        for (int i = 0; i < MAX_TCP_SERVERS; ++i) {
            if (!g_servers[i].in_use) {
                srv = &g_servers[i];
                break;
            }
        }
        if (!srv) {
            *error = true;
            return;
        }
        srv->in_use = true;
        srv->port = port;
        srv->listen_sock = PLC_INVALID_SOCK;
        srv->active = false;
        srv->error = false;
    }

    if (srv->listen_sock == PLC_INVALID_SOCK) {
        plc_sock_t ls = socket(AF_INET, SOCK_STREAM, 0);
        if (ls == PLC_INVALID_SOCK) {
            srv->error = true;
            *error = true;
            return;
        }
        set_reuseaddr(ls);
        if (!set_nonblocking(ls)) {
            close_sock(ls);
            srv->error = true;
            *error = true;
            return;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<uint16_t>(port));

        if (bind(ls, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 ||
            listen(ls, 8) != 0) {
            close_sock(ls);
            srv->error = true;
            *error = true;
            return;
        }

        srv->listen_sock = ls;
        srv->active = true;
        srv->error = false;
    }

    /* Prune disconnected server-accepted clients */
    for (int i = 0; i < MAX_TCP_CONNS; ++i) {
        if (g_conns[i].in_use && g_conns[i].is_server_client && g_conns[i].server_port == port) {
            if (!is_peer_alive(g_conns[i].sock)) {
                reset_conn_entry(g_conns[i]);
            }
        }
    }

    /* Accept any pending clients */
    while (true) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        plc_sock_t cs = accept(srv->listen_sock, reinterpret_cast<sockaddr *>(&client_addr), &addr_len);
        if (cs == PLC_INVALID_SOCK) {
            break;
        }
        int free_idx = -1;
        for (int i = 0; i < MAX_TCP_CONNS; ++i) {
            if (!g_conns[i].in_use) {
                free_idx = i;
                break;
            }
        }
        if (free_idx < 0 || !set_nonblocking(cs)) {
            close_sock(cs);
            break;
        }
        set_nodelay(cs);
        TcpConnEntry &c = g_conns[free_idx];
        c.in_use = true;
        c.is_server_client = true;
        c.server_port = port;
        c.port = ntohs(client_addr.sin_port);
        c.sock = cs;
        c.state = ConnState::CONNECTED;
        c.error = false;
    }

    int16_t count = 0;
    for (int i = 0; i < MAX_TCP_CONNS; ++i) {
        if (g_conns[i].in_use && g_conns[i].is_server_client && g_conns[i].server_port == port &&
            g_conns[i].state == ConnState::CONNECTED) {
            ++count;
        }
    }

    *active = srv->active;
    *client_count = count;
    *error = srv->error;
}

void plc_tcp_native_client_step(bool en, const uint8_t *host, uint8_t host_len, int16_t port, bool *connected, int16_t *conn_id, bool *error)
{
    std::lock_guard<std::mutex> lock(g_tcp_mutex);
    ensure_wsa_init();

    *connected = false;
    *conn_id = 0;
    *error = false;

    const std::string host_str = trim_host(host, host_len);

    int idx = -1;
    for (int i = 0; i < MAX_TCP_CONNS; ++i) {
        if (g_conns[i].in_use && !g_conns[i].is_server_client &&
            g_conns[i].port == port && g_conns[i].host == host_str) {
            idx = i;
            break;
        }
    }

    if (!en) {
        if (idx >= 0) {
            reset_conn_entry(g_conns[idx]);
        }
        return;
    }

    if (host_str.empty() || port <= 0) {
        *error = true;
        return;
    }

    if (idx < 0) {
        for (int i = 0; i < MAX_TCP_CONNS; ++i) {
            if (!g_conns[i].in_use) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            *error = true;
            return;
        }
        g_conns[idx].in_use = true;
        g_conns[idx].is_server_client = false;
        g_conns[idx].host = host_str;
        g_conns[idx].port = port;
        g_conns[idx].state = ConnState::DISCONNECTED;
        g_conns[idx].error = false;
        g_conns[idx].last_fail_ms = 0;
    }

    TcpConnEntry &c = g_conns[idx];
    const int64_t now = now_ms();

    if (c.state == ConnState::DISCONNECTED) {
        if (c.last_fail_ms > 0 && (now - c.last_fail_ms) < RETRY_COOLDOWN_MS) {
            *error = c.error;
            return;
        }

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *res = nullptr;
        char port_str[16];
        std::snprintf(port_str, sizeof(port_str), "%d", static_cast<int>(port));

        if (getaddrinfo(host_str.c_str(), port_str, &hints, &res) != 0 || !res) {
            c.error = true;
            c.last_fail_ms = now;
            *error = true;
            return;
        }

        plc_sock_t s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s == PLC_INVALID_SOCK || !set_nonblocking(s)) {
            if (s != PLC_INVALID_SOCK) close_sock(s);
            freeaddrinfo(res);
            c.error = true;
            c.last_fail_ms = now;
            *error = true;
            return;
        }
        set_nodelay(s);

        int rc = connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
        freeaddrinfo(res);

        if (rc == 0) {
            c.sock = s;
            c.state = ConnState::CONNECTED;
            c.error = false;
        } else if (is_would_block(last_sock_err())) {
            c.sock = s;
            c.state = ConnState::CONNECTING;
            c.connect_start_ms = now;
            c.error = false;
        } else {
            close_sock(s);
            c.error = true;
            c.last_fail_ms = now;
            *error = true;
            return;
        }
    }

    if (c.state == ConnState::CONNECTING) {
        fd_set wfds;
        fd_set efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(c.sock, &wfds);
        FD_SET(c.sock, &efds);
        timeval tv{0, 0};

        int sel = select(static_cast<int>(c.sock) + 1, nullptr, &wfds, &efds, &tv);
        if (sel > 0) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
#if defined(_WIN32) && !defined(__CYGWIN__)
            getsockopt(c.sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&so_err), &len);
#else
            getsockopt(c.sock, SOL_SOCKET, SO_ERROR, &so_err, &len);
#endif
            if (so_err == 0 && !FD_ISSET(c.sock, &efds)) {
                c.state = ConnState::CONNECTED;
                c.error = false;
            } else {
                close_sock(c.sock);
                c.state = ConnState::DISCONNECTED;
                c.error = true;
                c.last_fail_ms = now;
            }
        } else if ((now - c.connect_start_ms) >= CONNECT_TIMEOUT_MS) {
            close_sock(c.sock);
            c.state = ConnState::DISCONNECTED;
            c.error = true;
            c.last_fail_ms = now;
        }
    }

    if (c.state == ConnState::CONNECTED) {
        if (!is_peer_alive(c.sock)) {
            close_sock(c.sock);
            c.state = ConnState::DISCONNECTED;
            c.error = true;
            c.last_fail_ms = now;
        }
    }

    *connected = (c.state == ConnState::CONNECTED);
    *conn_id = (c.state == ConnState::CONNECTED) ? static_cast<int16_t>(idx + 1) : 0;
    *error = c.error;
}

void plc_tcp_native_send_step(bool en, int16_t conn_id, const uint8_t *data, uint8_t data_len, const uint8_t *end_char, uint8_t end_len, bool *done, bool *error)
{
    std::lock_guard<std::mutex> lock(g_tcp_mutex);
    ensure_wsa_init();

    *done = false;
    *error = false;

    if (!en) {
        return;
    }

    const std::string payload = build_send_payload(data, data_len, end_char, end_len);

    if (conn_id == 0) {
        bool sent_any = false;
        bool any_err = false;
        for (int i = 0; i < MAX_TCP_CONNS; ++i) {
            if (g_conns[i].in_use && g_conns[i].state == ConnState::CONNECTED && g_conns[i].sock != PLC_INVALID_SOCK) {
                if (send_all_nonblocking(g_conns[i].sock, payload.data(), payload.size())) {
                    sent_any = true;
                } else {
                    close_sock(g_conns[i].sock);
                    g_conns[i].state = ConnState::DISCONNECTED;
                    g_conns[i].error = true;
                    any_err = true;
                }
            }
        }
        *done = sent_any;
        *error = !sent_any || any_err;
        return;
    }

    const int idx = static_cast<int>(conn_id) - 1;
    if (idx < 0 || idx >= MAX_TCP_CONNS || !g_conns[idx].in_use ||
        g_conns[idx].state != ConnState::CONNECTED || g_conns[idx].sock == PLC_INVALID_SOCK) {
        *error = true;
        return;
    }

    if (send_all_nonblocking(g_conns[idx].sock, payload.data(), payload.size())) {
        *done = true;
        *error = false;
    } else {
        close_sock(g_conns[idx].sock);
        g_conns[idx].state = ConnState::DISCONNECTED;
        g_conns[idx].error = true;
        *done = false;
        *error = true;
    }
}

void plc_tcp_native_recv_step(bool en, int16_t conn_id, bool *new_data, char *out_buf, int32_t out_cap, int32_t *out_len, bool *error)
{
    std::lock_guard<std::mutex> lock(g_tcp_mutex);
    ensure_wsa_init();

    *new_data = false;
    *out_len = 0;
    *error = false;

    if (!en || !out_buf || out_cap <= 0) {
        return;
    }

    int idx = static_cast<int>(conn_id) - 1;
    if (conn_id == 0) {
        idx = -1;
        for (int i = 0; i < MAX_TCP_CONNS; ++i) {
            if (g_conns[i].in_use && g_conns[i].state == ConnState::CONNECTED) {
                idx = i;
                break;
            }
        }
    }

    if (idx < 0 || idx >= MAX_TCP_CONNS || !g_conns[idx].in_use ||
        g_conns[idx].state != ConnState::CONNECTED || g_conns[idx].sock == PLC_INVALID_SOCK) {
        *error = true;
        return;
    }

#if defined(_WIN32) && !defined(__CYGWIN__)
    int n = recv(g_conns[idx].sock, out_buf, static_cast<int>(out_cap), 0);
#else
    ssize_t n = recv(g_conns[idx].sock, out_buf, static_cast<size_t>(out_cap), MSG_DONTWAIT);
#endif

    if (n > 0) {
        *new_data = true;
        *out_len = static_cast<int32_t>(n);
        *error = false;
    } else if (n == 0) {
        close_sock(g_conns[idx].sock);
        g_conns[idx].state = ConnState::DISCONNECTED;
        g_conns[idx].error = true;
        *error = true;
    } else {
        if (is_would_block(last_sock_err())) {
            *new_data = false;
            *out_len = 0;
            *error = false;
        } else {
            close_sock(g_conns[idx].sock);
            g_conns[idx].state = ConnState::DISCONNECTED;
            g_conns[idx].error = true;
            *error = true;
        }
    }
}

} // extern "C"
