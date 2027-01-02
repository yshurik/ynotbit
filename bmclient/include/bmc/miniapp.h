// Mini-app packages (.ynapp ZIP archives), wire trailers, and deterministic ids
// (docs/mini-apps.md). Plain C++, no Qt.
#pragma once
#include <bmc/bytes.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace bmc {
inline constexpr int kMiniAppApiVersion = 1;
inline constexpr size_t kMiniAppMaxZipBytes = 190000;
inline constexpr size_t kMiniAppMaxUnpackedBytes = 1024 * 1024;
inline constexpr size_t kMiniAppMaxFiles = 200;
inline constexpr size_t kMiniAppMaxOrphansPerConv = 500;
inline constexpr size_t kMiniAppMaxUpdatesPerInstance = 5000;
inline constexpr size_t kMiniAppMaxChatUpdateBytes = 16 * 1024;
inline constexpr size_t kMiniAppMaxFeedUpdateBytes = 250000;

struct AppManifest {
    int version = 1;
    std::string id;         // [a-z][a-z0-9_-]{1,31}
    std::string name;       // human-readable app name
    std::string versionStr; // e.g. "1.0"
    int api = 1;            // required JS interface version
    std::string icon;       // optional relative path in the archive (.png or .jpg)
};

struct AppPackage {
    AppManifest manifest;
    Bytes zipBytes;
    std::string appJs;
    std::map<std::string, Bytes> files;

    bool needsNewerApp() const {
        return manifest.api > kMiniAppApiVersion;
    }
    std::optional<Bytes> file(std::string_view path) const {
        const auto it = files.find(std::string(path));
        if (it == files.end())
            return std::nullopt;
        return it->second;
    }
};

struct AppPackageResult {
    std::optional<AppPackage> package;
    std::string error;
    explicit operator bool() const {
        return package.has_value();
    }
};

bool isValidMiniAppId(std::string_view id);
bool isAllowedMiniAppFilePath(std::string_view path);

// Parses and validates a .ynapp ZIP archive from memory, blocking ZIP bombs and disallowed files.
AppPackageResult parseAppPackage(ByteView zipBytes);

// Packs a local directory into an in-memory validated .ynapp ZIP archive (for developer mode and
// tests).
AppPackageResult packAppFolder(const std::string &dirPath);

// Builds an in-memory ZIP archive from a map of relative path -> bytes and validates it.
AppPackageResult packAppFiles(const std::map<std::string, Bytes> &files);

enum class MiniAppTrailerKind { Package, Update };

struct MiniAppSnapshotMeta {
    int64_t number = 0;
    int page = 0;
    int of = 0;
};

struct MiniAppTrailer {
    MiniAppTrailerKind kind = MiniAppTrailerKind::Package;
    std::string name;        // Package: manifest name
    Bytes pkgZip;            // Package: raw ZIP bytes
    std::string instanceId;  // Update: target instance id
    std::string payloadJson; // Update: compact JSON of "u"
    std::optional<MiniAppSnapshotMeta> snapshot;
};

// Parses the JSON portion of a `miniapp: {...}` trailer line.
std::optional<MiniAppTrailer> parseMiniAppTrailer(std::string_view trailerJson);

// Formats a chat/post body carrying a mini-app package or update.
std::string formatMiniAppPackageMessage(std::string_view name, ByteView zipBytes,
                                        std::string_view words = {});
std::string formatMiniAppUpdateMessage(std::string_view instanceId, std::string_view payloadJson,
                                       std::string_view appName, std::string_view words = {});

// Deterministic 32-hex-char content hash over the signed fields of a message (independent of PoW).
std::string miniAppContentHash(std::string_view sender, std::string_view recipient,
                               std::string_view body, int64_t expires);
} // namespace bmc
