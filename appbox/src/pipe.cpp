#include <appbox/appbox.h>
#include <appbox/sandbox.h>
#include <bmc/json.h>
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

std::string formatSandboxStatusJson(bool sandboxed, const std::string &backend,
                                    const std::string &err) {
    std::string out = "{\"ok\":true,\"sandboxed\":";
    out += sandboxed ? "true" : "false";
    out += ",\"backend\":";
    out += bmc::json::quote(backend);
    if (!err.empty()) {
        out += ",\"error\":";
        out += bmc::json::quote(err);
    }
    out += '}';
    return out;
}

std::string formatErrorJson(const std::string &msg) {
    return "{\"ok\":false,\"error\":" + bmc::json::quote(msg) + '}';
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
    bool allowUnsandboxed = false;
    bool forceSandboxFail = false;
    bool sandboxSelfTest = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--idle-ms" && i + 1 < argc) {
            const long long v = std::atoll(argv[++i]);
            if (v > 0)
                idleMs = v;
        } else if (arg == "--allow-unsandboxed") {
            allowUnsandboxed = true;
        } else if (arg == "--force-sandbox-fail") {
            forceSandboxFail = true;
        } else if (arg == "--sandbox-test") {
            sandboxSelfTest = true;
        }
    }

    std::string sandboxError;
    bool sandboxed = false;
    if (forceSandboxFail) {
        sandboxError = "Simulated sandbox failure";
    } else {
        sandboxed = enterSandbox(sandboxError);
    }
    const auto status = sandboxStatus();
    const std::string backend = status.backend;

    if (sandboxSelfTest) {
        const auto probe = probeNetworkBlocked();
        bool jsOk = false;
        if (sandboxed) {
            Engine engine;
            const std::string r = engine.handleRequest(
                R"({"cmd":"load","id":"sb","from":"BM-a","time":1,"me":"BM-a","lang":"en","code":"ynotbit.render({v:1,id:'sb',blocks:[{type:'text',text:'ok'}]});"})");
            const auto parsed = bmc::json::parse(r);
            jsOk = parsed && parsed->at("ok").toBool(false);
        }
        std::printf("{\"sandboxed\":%s,\"backend\":%s,\"networkBlocked\":%s,\"jsOk\":%s,"
                    "\"details\":%s,\"error\":%s}\n",
                    sandboxed ? "true" : "false", bmc::json::quote(backend).c_str(),
                    probe.blocked ? "true" : "false", jsOk ? "true" : "false",
                    bmc::json::quote(probe.details).c_str(),
                    bmc::json::quote(sandboxError).c_str());
        std::fflush(stdout);
        return (sandboxed && probe.blocked && jsOk) ? 0 : 1;
    }

    // Fail closed when the OS sandbox could not be set up unless developer mode explicitly
    // permits running unsandboxed. Never instantiate QuickJS in fail-closed mode.
    const bool canRunEngine = sandboxed || allowUnsandboxed;
    std::unique_ptr<Engine> engine;
    if (canRunEngine)
        engine = std::make_unique<Engine>();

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

        std::string reply;
        const auto doc = bmc::json::parse(payload);
        const std::string cmd = (doc && doc->isObject()) ? doc->at("cmd").toString() : "";
        if (cmd == "sandbox_status") {
            reply = formatSandboxStatusJson(sandboxed, backend, sandboxError);
        } else if (!canRunEngine) {
            reply = formatErrorJson("App sandbox could not be set up: " + sandboxError);
        } else {
            reply = engine->handleRequest(payload);
        }

        const std::string framed = encodeFrame(reply);
        if (!writeAll(framed.data(), framed.size()))
            return 0;
    }
}
} // namespace appbox
