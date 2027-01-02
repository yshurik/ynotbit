// Mailbox storage for mini-app instances, ordered/deduplicated updates, and per-instance local
// storage (docs/mini-apps.md). Plain C++, no Qt; shares Mailbox's SQLCipher connection.
#pragma once
#include <bmc/bytes.h>
#include <bmc/miniapp.h>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bmc {
class Mailbox;

struct MiniAppInstance {
    std::string instanceId;
    std::string localAddress;
    std::string peerAddress;
    std::string messageId;
    std::string appId;
    std::string name;
    std::string version;
    int api = 1;
    std::string iconPath;
    std::string sender;
    int64_t createdAt = 0;
    bool outgoing = false;
    bool opened = false;
    Bytes pkgZip;
    std::string lastCard;
    int64_t lastAppliedExpiry = 0;
    std::string lastAppliedHash;
    int updateCount = 0;
    bool unread = false;
    bool full = false;
    bool needsReplay = false;
    bool feed = false;

    bool needsNewerApp() const {
        return api > kMiniAppApiVersion;
    }
};

struct MiniAppUpdate {
    std::string instanceId;
    std::string contentHash;
    std::string localAddress;
    std::string peerAddress;
    std::string sender;
    bool isSelf = false;
    int64_t sentTime = 0;
    int64_t expiry = 0;
    std::string payloadJson;
    int64_t snapshotNumber = 0;
    int snapshotPage = 0;
    int snapshotOf = 0;
};

struct MiniAppUpdateIngest {
    bool accepted = false;
    bool duplicate = false;
    bool full = false;
    bool orphanCapped = false;
    bool needsReplay = false;
    bool instancePresent = false;
};

class MiniAppStore {
    Mailbox &mailbox_;

  public:
    explicit MiniAppStore(Mailbox &mailbox);

    void ensureSchema();

    // Registers a validated package for a chat/post message and attaches any waiting orphan
    // updates for the same conversation and instanceId.
    MiniAppInstance registerPackage(const std::string &local, const std::string &peer,
                                    const std::string &messageId, const std::string &instanceId,
                                    const std::string &sender, int64_t createdAt, bool outgoing,
                                    const AppPackage &pkg, bool feed = false);

    // Stores a deduplicated update, enforcing sender authorisation, the 500-orphan-per-conversation
    // cap, and the 5000-updates-per-instance cap. Flags needsReplay when an update sorts before
    // the last applied update.
    MiniAppUpdateIngest ingestUpdate(const std::string &local, const std::string &peer,
                                     const std::string &instanceId, const std::string &contentHash,
                                     const std::string &sender, bool isSelf, int64_t sentTime,
                                     int64_t expiry, const std::string &payloadJson,
                                     const std::optional<MiniAppSnapshotMeta> &snapshot = {});

    std::optional<MiniAppInstance> instanceById(const std::string &instanceId) const;
    std::optional<MiniAppInstance> instanceByMessageId(const std::string &messageId) const;
    std::vector<MiniAppInstance> instancesForChat(const std::string &local,
                                                  const std::string &peer) const;

    // Opened instances that either need a full replay or have updates after (lastAppliedExpiry,
    // lastAppliedHash).
    std::vector<MiniAppInstance> pendingOpenedInstances() const;

    // All updates for an instance in canonical order: expiry ASC, content_hash ASC.
    std::vector<MiniAppUpdate> updatesForInstance(const std::string &instanceId) const;
    // Updates strictly after (afterExpiry, afterHash) in canonical order.
    std::vector<MiniAppUpdate> updatesAfter(const std::string &instanceId, int64_t afterExpiry,
                                            const std::string &afterHash) const;

    void markOpened(const std::string &instanceId);
    void saveRunResult(const std::string &instanceId,
                       const std::optional<std::string> &lastCardJson, int64_t lastExpiry,
                       const std::string &lastHash,
                       const std::map<std::string, std::optional<std::string>> &storageWrites,
                       bool markUnread);
    void clearUnread(const std::string &instanceId);
    int clearChatUnread(const std::string &local, const std::string &peer);

    int unreadCount(const std::string &local, const std::string &peer) const;
    int totalUnreadCount() const;

    std::map<std::string, std::string> storageForInstance(const std::string &instanceId) const;

    void deleteByMessageId(const std::string &messageId);
    void deleteInstance(const std::string &instanceId);
};
} // namespace bmc
