// Isolated JavaScript runtime and length-prefixed JSON pipe for mini apps (docs/mini-apps.md).
// Plain C++, no Qt, and no OS/filesystem modules.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace appbox {
inline constexpr size_t kMemoryLimitBytes = 32 * 1024 * 1024;
inline constexpr size_t kStackLimitBytes = 1024 * 1024;
inline constexpr int64_t kCallTimeoutMs = 200;
inline constexpr size_t kMaxInstances = 20;
inline constexpr int64_t kIdleTimeoutMs = 60 * 1000;
inline constexpr int64_t kProcessTimeoutMs = 2000;
inline constexpr size_t kMaxStorageBytes = 256 * 1024;
inline constexpr size_t kDefaultMaxSendBytes = 16 * 1024;
inline constexpr size_t kMaxFeedSendBytes = 250000;
inline constexpr size_t kDefaultMaxSendsPerEvent = 1;
inline constexpr size_t kMaxFeedSendsPerEvent = 10;
inline constexpr size_t kDefaultMaxSendsPerHour = 30;
inline constexpr size_t kMaxWordsChars = 200;
inline constexpr size_t kMaxSnapshotPages = 10;
inline constexpr size_t kMaxFrameBytes = 4 * 1024 * 1024;

// Serves multiple mini-app instances, each inside its own QuickJS JSRuntime with strict memory,
// stack, execution time, storage, and send limits.
class Engine {
  public:
    // Optional monotonic/wall clock in milliseconds (used by tests for send rate-limit checks).
    using Clock = std::function<int64_t()>;

    explicit Engine(Clock clock = {});
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    // Handles a single JSON request and returns a compact JSON response.
    std::string handleRequest(std::string_view requestJson);

    size_t loadedInstanceCount() const;
    bool hasInstance(std::string_view instanceId) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Length-prefixed (4-byte big-endian uint32 + UTF-8 JSON) framing helpers.
std::string encodeFrame(std::string_view payload);

// Runs the `--appbox` stdin/stdout pipe loop until EOF or idle timeout (default 60 seconds).
// Accepts `--idle-ms <ms>` for testing. Returns 0 on clean exit.
int runAppboxPipe(int argc, char **argv);
} // namespace appbox
