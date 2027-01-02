// Operating-system network sandbox for `--appbox` (docs/mini-apps.md, section 8).
// Plain C++, no Qt.
//   - macOS: Seatbelt sandbox_init denying network, system sockets, file writes, and exec/fork.
//   - Linux: seccomp-bpf filter denying socket/network syscalls, io_uring_setup, and execve.
//   - Windows: capability-free AppContainer (launched by parent, verified inside child).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace appbox {
struct SandboxStatus {
    bool active = false;
    std::string backend;
    std::string error;
};

// Enters (macOS/Linux) or verifies (Windows AppContainer) the OS network sandbox for the current
// process. Must be called before running any untrusted JavaScript.
bool enterSandbox(std::string &error);

// Returns the sandbox state recorded by enterSandbox() (or inactive if not entered).
SandboxStatus sandboxStatus();

struct NetworkProbeResult {
    bool blocked = false;
    std::string details;
};

// Attempts TCP socket/connect/bind, UDP sendto (and io_uring_setup on Linux) to verify that the
// active OS sandbox denies network access. Used only by test builds/self-tests.
NetworkProbeResult probeNetworkBlocked();

// Cross-platform child process launcher with binary stdin/stdout pipes.
// On Windows, when `sandboxed` is true, spawns the child inside a capability-free AppContainer
// using PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES + PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
class SandboxedChild {
  public:
    SandboxedChild();
    ~SandboxedChild();
    SandboxedChild(const SandboxedChild &) = delete;
    SandboxedChild &operator=(const SandboxedChild &) = delete;

    bool start(const std::string &exePath, const std::vector<std::string> &args, bool sandboxed,
               std::string &error);
    bool isRunning() const;
    int64_t processId() const;
    bool writeAll(const void *data, size_t len, int timeoutMs);
    bool readExact(void *buf, size_t len, int timeoutMs);
    bool waitForExit(int timeoutMs, int *exitCodeOut = nullptr);
    void closeStdin();
    void kill();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace appbox
