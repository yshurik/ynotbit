#include <appbox/appbox.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

namespace appbox {
namespace {
enum class WaitResult { Ready, Timeout, Eof };

WaitResult waitForStdin(int64_t timeoutMs) {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    if (h == INVALID_HANDLE_VALUE || h == nullptr)
        return WaitResult::Eof;
    if (GetFileType(h) != FILE_TYPE_PIPE)
        return WaitResult::Ready;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr))
            return WaitResult::Eof;
        if (avail > 0)
            return WaitResult::Ready;
        if (std::chrono::steady_clock::now() >= deadline)
            return WaitResult::Timeout;
        Sleep(20);
    }
#else
    struct pollfd pfd {};
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return WaitResult::Timeout;
        const int remain =
            int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        const int rc = ::poll(&pfd, 1, remain > 0 ? remain : 1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return WaitResult::Eof;
        }
        if (rc == 0)
            return WaitResult::Timeout;
        if (pfd.revents & (POLLIN | POLLHUP))
            return WaitResult::Ready;
        return WaitResult::Eof;
    }
#endif
}

bool readExact(uint8_t *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
#ifdef _WIN32
        const size_t r = std::fread(buf + got, 1, n - got, stdin);
        if (r == 0)
            return false;
        got += r;
#else
        const ssize_t r = ::read(STDIN_FILENO, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (r == 0)
            return false;
        got += size_t(r);
#endif
    }
    return true;
}

bool writeAll(const void *data, size_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    size_t sent = 0;
    while (sent < n) {
#ifdef _WIN32
        const size_t w = std::fwrite(p + sent, 1, n - sent, stdout);
        if (w == 0)
            return false;
        sent += w;
#else
        const ssize_t w = ::write(STDOUT_FILENO, p + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        sent += size_t(w);
#endif
    }
#ifdef _WIN32
    std::fflush(stdout);
#endif
    return true;
}
} // namespace

std::string encodeFrame(std::string_view payload) {
    std::string out;
    out.resize(4 + payload.size());
    const uint32_t len = uint32_t(payload.size());
    out[0] = char((len >> 24) & 0xFF);
    out[1] = char((len >> 16) & 0xFF);
    out[2] = char((len >> 8) & 0xFF);
    out[3] = char(len & 0xFF);
    if (!payload.empty())
        std::memcpy(out.data() + 4, payload.data(), payload.size());
    return out;
}

int runAppboxPipe(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int64_t idleMs = kIdleTimeoutMs;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--idle-ms") {
            const long long v = std::atoll(argv[i + 1]);
            if (v > 0)
                idleMs = v;
        }
    }

    Engine engine;
    for (;;) {
        const WaitResult w = waitForStdin(idleMs);
        if (w != WaitResult::Ready)
            return 0;

        uint8_t header[4];
        if (!readExact(header, 4))
            return 0;
        const uint32_t len = (uint32_t(header[0]) << 24) | (uint32_t(header[1]) << 16) |
                             (uint32_t(header[2]) << 8) | uint32_t(header[3]);
        if (len == 0 || len > kMaxFrameBytes)
            return 1;

        std::string payload(len, '\0');
        if (!readExact(reinterpret_cast<uint8_t *>(payload.data()), len))
            return 0;

        const std::string reply = engine.handleRequest(payload);
        const std::string framed = encodeFrame(reply);
        if (!writeAll(framed.data(), framed.size()))
            return 0;
    }
}
} // namespace appbox
