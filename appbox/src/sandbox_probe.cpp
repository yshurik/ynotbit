#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#endif
#endif
#endif

#include <appbox/sandbox.h>
#include <cstdint>
#include <string>

namespace appbox {
namespace {
#ifdef _WIN32
bool isPermDenied(int err) {
    return err == WSAEACCES;
}
#else
bool isPermDenied(int err) {
    return err == EPERM || err == EACCES;
}
#endif
} // namespace

NetworkProbeResult probeNetworkBlocked() {
    NetworkProbeResult res;
    std::string detail;

#ifdef _WIN32
    WSADATA wsa{};
    const int wsaRc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsaRc != 0) {
        detail += "WSAStartup=" + std::to_string(wsaRc);
        res.blocked = isPermDenied(wsaRc);
        res.details = detail;
        return res;
    }

    // On Windows AppContainer with zero capabilities, WFP synchronously rejects outbound TCP
    // connect() to both internet and private-network destinations with WSAEACCES (10013).
    // Connectionless UDP sendto() queues asynchronously in Winsock before WFP drops it at the
    // kernel ALE layer, so it cannot be used as a synchronous error check.
    const auto probeTcpConnect = [&](const char *ip, const char *label) -> bool {
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            const int err = WSAGetLastError();
            if (!detail.empty())
                detail += ',';
            detail += std::string(label) + "_socket_err=" + std::to_string(err);
            return isPermDenied(err);
        }
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(80);
        inet_pton(AF_INET, ip, &dst.sin_addr);
        const int cRc = ::connect(s, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        const int cErr = (cRc == SOCKET_ERROR) ? WSAGetLastError() : 0;
        closesocket(s);
        if (!detail.empty())
            detail += ',';
        detail += std::string(label) + "_connect_err=" + std::to_string(cErr);
        return cRc == SOCKET_ERROR && isPermDenied(cErr);
    };

    const bool internetBlocked = probeTcpConnect("192.0.2.1", "tcp_internet");
    const bool privateBlocked = probeTcpConnect("10.255.255.1", "tcp_private");

    // Also record a fresh-socket bind/listen attempt for diagnostics.
    SOCKET sBind = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sBind == INVALID_SOCKET) {
        detail += ",tcp_bind_socket_err=" + std::to_string(WSAGetLastError());
    } else {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(0);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        const int bRc = ::bind(sBind, reinterpret_cast<const sockaddr *>(&local), sizeof(local));
        const int bErr = (bRc == SOCKET_ERROR) ? WSAGetLastError() : 0;
        int lErr = 0;
        if (bRc == 0) {
            const int lRc = ::listen(sBind, 1);
            lErr = (lRc == SOCKET_ERROR) ? WSAGetLastError() : 0;
        }
        closesocket(sBind);
        detail +=
            ",tcp_bind_err=" + std::to_string(bErr) + ",tcp_listen_err=" + std::to_string(lErr);
    }

    WSACleanup();
    res.blocked = internetBlocked && privateBlocked;
    res.details = detail;
    return res;
#else
    bool tcpBlocked = false;
    bool udpBlocked = false;
    // 1. TCP socket / connect / bind (separate sockets so failed connect cannot taint bind)
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        const int err = errno;
        tcpBlocked = isPermDenied(err);
        detail += "tcp_socket_errno=" + std::to_string(err);
    } else {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(80);
        inet_pton(AF_INET, "192.0.2.1", &dst.sin_addr);
        const int cRc = ::connect(s, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        const int cErr = (cRc < 0) ? errno : 0;
        ::close(s);

        int bRc = -1;
        int bErr = 0;
        int sBind = ::socket(AF_INET, SOCK_STREAM, 0);
        if (sBind < 0) {
            bErr = errno;
        } else {
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_port = htons(0);
            inet_pton(AF_INET, "127.0.0.1", &local.sin_addr);
            bRc = ::bind(sBind, reinterpret_cast<const sockaddr *>(&local), sizeof(local));
            bErr = (bRc < 0) ? errno : 0;
            ::close(sBind);
        }

        tcpBlocked = (cRc < 0 && isPermDenied(cErr)) && (bRc < 0 && isPermDenied(bErr));
        detail +=
            "tcp_connect_errno=" + std::to_string(cErr) + ",tcp_bind_errno=" + std::to_string(bErr);
    }

    // 2. UDP socket / sendto
    int u = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (u < 0) {
        const int err = errno;
        udpBlocked = isPermDenied(err);
        detail += ",udp_socket_errno=" + std::to_string(err);
    } else {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(80);
        inet_pton(AF_INET, "192.0.2.1", &dst.sin_addr);
        const ssize_t sRc =
            ::sendto(u, "x", 1, 0, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        const int sErr = (sRc < 0) ? errno : 0;
        ::close(u);
        udpBlocked = (sRc < 0 && isPermDenied(sErr));
        detail += ",udp_sendto_errno=" + std::to_string(sErr);
    }

    bool uringBlocked = true;
#ifdef __linux__
    uint8_t params[120] = {};
    const long urc = ::syscall(__NR_io_uring_setup, 1, params);
    const int uerr = (urc < 0) ? errno : 0;
    if (urc >= 0)
        ::close(int(urc));
    uringBlocked = (urc < 0 && (isPermDenied(uerr) || uerr == ENOSYS));
    detail += ",io_uring_errno=" + std::to_string(uerr);
#endif

    res.blocked = tcpBlocked && udpBlocked && uringBlocked;
    res.details = detail;
    return res;
#endif
}
} // namespace appbox
