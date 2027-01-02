#include <appbox/sandbox.h>
#include <cerrno>
#include <cstring>
#include <mutex>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <sandbox.h>

namespace appbox {
namespace {
std::mutex gStatusMu;
SandboxStatus gStatus;

// Denies all network access, system sockets, filesystem writes, and spawning child processes while
// allowing inherited stdin/stdout pipe I/O and memory allocation needed by QuickJS.
constexpr const char *kSeatbeltProfile = "(version 1)\n"
                                         "(allow default)\n"
                                         "(deny network*)\n"
                                         "(deny system-socket)\n"
                                         "(deny file-write*)\n"
                                         "(deny process-exec*)\n"
                                         "(deny process-fork)\n";
} // namespace

bool enterSandbox(std::string &error) {
    std::lock_guard<std::mutex> lock(gStatusMu);
    if (gStatus.active)
        return true;

    char *errBuf = nullptr;
    if (sandbox_init(kSeatbeltProfile, 0, &errBuf) != 0) {
        error = errBuf ? std::string(errBuf) : std::string("sandbox_init failed");
        if (errBuf)
            sandbox_free_error(errBuf);
        gStatus = {false, "macos-seatbelt", error};
        return false;
    }

    gStatus = {true, "macos-seatbelt", {}};
    error.clear();
    return true;
}

SandboxStatus sandboxStatus() {
    std::lock_guard<std::mutex> lock(gStatusMu);
    return gStatus;
}
} // namespace appbox
#pragma clang diagnostic pop
