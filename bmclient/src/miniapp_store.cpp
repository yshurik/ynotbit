#include <algorithm>
#include <bmc/mailbox.h>
#include <bmc/miniapp_store.h>
#include <bmc/sqlite.h>
#include <map>
#include <set>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
bool hasColumn(sqlite3 *db, const char *table, const char *col) {
    Statement s(db, (std::string("PRAGMA table_info(") + table + ")").c_str());
    while (s.row())
        if (s.text(1) == col)
            return true;
    return false;
}

MiniAppInstance readInstance(const Statement &s) {
    MiniAppInstance inst;
    inst.instanceId = s.text(0);
    inst.localAddress = s.text(1);
    inst.peerAddress = s.text(2);
    inst.messageId = s.text(3);
    inst.appId = s.text(4);
    inst.name = s.text(5);
    inst.version = s.text(6);
    inst.api = int(s.number(7));
    inst.iconPath = s.text(8);
    inst.sender = s.text(9);
    inst.createdAt = s.number(10);
    inst.outgoing = s.number(11) != 0;
    inst.opened = s.number(12) != 0;
    inst.pkgZip = s.blob(13);
    inst.lastCard = s.text(14);
    inst.lastAppliedExpiry = s.number(15);
    inst.lastAppliedHash = s.text(16);
    inst.updateCount = int(s.number(17));
    inst.unread = s.number(18) != 0;
    inst.full = s.number(19) != 0;
    inst.needsReplay = s.number(20) != 0;
    inst.feed = s.number(21) != 0;
    inst.republishEnabled = s.number(22) != 0;
    inst.lastPublishedAt = s.number(23);
    inst.nextSnapshotN = s.number(24);
    return inst;
}

MiniAppUpdate readUpdate(const Statement &s) {
    MiniAppUpdate u;
    u.instanceId = s.text(0);
    u.contentHash = s.text(1);
    u.localAddress = s.text(2);
    u.peerAddress = s.text(3);
    u.sender = s.text(4);
    u.isSelf = s.number(5) != 0;
    u.sentTime = s.number(6);
    u.expiry = s.number(7);
    u.payloadJson = s.text(8);
    u.snapshotNumber = s.number(9);
    u.snapshotPage = int(s.number(10));
    u.snapshotOf = int(s.number(11));
    return u;
}

constexpr const char *kInstanceColumns =
    "instance_id,local_address,peer_address,message_id,app_id,name,version,api,icon_path,sender,"
    "created_at,outgoing,opened,pkg_zip,last_card,last_applied_expiry,last_applied_hash,"
    "update_count,unread,full,needs_replay,feed,republish_enabled,last_published_at,"
    "next_snapshot_n";

constexpr const char *kUpdateColumns =
    "instance_id,content_hash,local_address,peer_address,sender,is_self,sent_time,expiry,payload,"
    "snapshot_n,snapshot_page,snapshot_of";

bool orderLess(int64_t expA, const std::string &hashA, int64_t expB, const std::string &hashB) {
    return expA < expB || (expA == expB && hashA < hashB);
}

bool orderAfter(int64_t expA, const std::string &hashA, int64_t expB, const std::string &hashB) {
    return expA > expB || (expA == expB && hashA > hashB);
}

struct SnapshotResolution {
    int64_t activeSnapshotN = 0;
    int64_t snapMaxExpiry = 0;
    std::string snapMaxHash;
    std::vector<MiniAppUpdate> replay;
    std::vector<std::string> skippedHashes;
    int64_t skippedBytes = 0;
};

SnapshotResolution resolveFeedUpdates(const std::vector<MiniAppUpdate> &all) {
    SnapshotResolution res;
    // Group snapshot pages by snapshot number.
    struct SnapBucket {
        int expectedOf = 0;
        bool consistent = true;
        std::map<int, const MiniAppUpdate *> pages;
    };
    std::map<int64_t, SnapBucket> buckets;
    for (const auto &u : all) {
        if (u.snapshotNumber <= 0)
            continue;
        if (u.snapshotPage < 1 || u.snapshotOf < 1 || u.snapshotPage > u.snapshotOf ||
            u.snapshotOf > kMiniAppMaxSnapshotPages)
            continue;
        auto &b = buckets[u.snapshotNumber];
        if (b.expectedOf == 0)
            b.expectedOf = u.snapshotOf;
        else if (b.expectedOf != u.snapshotOf)
            b.consistent = false;
        b.pages.emplace(u.snapshotPage, &u);
    }

    // Pick the highest snapshot number whose pages 1..of have all arrived.
    for (auto it = buckets.rbegin(); it != buckets.rend(); ++it) {
        const auto &b = it->second;
        if (!b.consistent || b.expectedOf <= 0 || int(b.pages.size()) != b.expectedOf)
            continue;
        bool complete = true;
        for (int p = 1; p <= b.expectedOf; ++p) {
            if (b.pages.find(p) == b.pages.end()) {
                complete = false;
                break;
            }
        }
        if (complete) {
            res.activeSnapshotN = it->first;
            for (int p = 1; p <= b.expectedOf; ++p) {
                const auto *u = b.pages.at(p);
                res.replay.push_back(*u);
                if (res.snapMaxHash.empty() ||
                    orderAfter(u->expiry, u->contentHash, res.snapMaxExpiry, res.snapMaxHash)) {
                    res.snapMaxExpiry = u->expiry;
                    res.snapMaxHash = u->contentHash;
                }
            }
            break;
        }
    }

    if (res.activeSnapshotN > 0) {
        for (const auto &u : all) {
            if (u.snapshotNumber > 0) {
                if (u.snapshotNumber < res.activeSnapshotN) {
                    res.skippedHashes.push_back(u.contentHash);
                    res.skippedBytes += int64_t(u.payloadJson.size());
                }
                continue;
            }
            if (orderAfter(u.expiry, u.contentHash, res.snapMaxExpiry, res.snapMaxHash)) {
                res.replay.push_back(u);
            } else {
                res.skippedHashes.push_back(u.contentHash);
                res.skippedBytes += int64_t(u.payloadJson.size());
            }
        }
    } else {
        for (const auto &u : all) {
            if (u.snapshotNumber == 0)
                res.replay.push_back(u);
        }
    }
    return res;
}
} // namespace

MiniAppStore::MiniAppStore(Mailbox &mailbox) : mailbox_(mailbox) {}

void MiniAppStore::ensureSchema() {
    mailbox_.sql(
        "CREATE TABLE IF NOT EXISTS miniapp_instances("
        "instance_id TEXT PRIMARY KEY,"
        "local_address TEXT NOT NULL,"
        "peer_address TEXT NOT NULL,"
        "message_id TEXT NOT NULL,"
        "app_id TEXT NOT NULL,"
        "name TEXT NOT NULL,"
        "version TEXT NOT NULL,"
        "api INTEGER NOT NULL,"
        "icon_path TEXT NOT NULL,"
        "sender TEXT NOT NULL,"
        "created_at INTEGER NOT NULL,"
        "outgoing INTEGER NOT NULL,"
        "opened INTEGER NOT NULL,"
        "pkg_zip BLOB NOT NULL,"
        "last_card TEXT NOT NULL DEFAULT '',"
        "last_applied_expiry INTEGER NOT NULL DEFAULT 0,"
        "last_applied_hash TEXT NOT NULL DEFAULT '',"
        "update_count INTEGER NOT NULL DEFAULT 0,"
        "unread INTEGER NOT NULL DEFAULT 0,"
        "full INTEGER NOT NULL DEFAULT 0,"
        "needs_replay INTEGER NOT NULL DEFAULT 0,"
        "feed INTEGER NOT NULL DEFAULT 0,"
        "republish_enabled INTEGER NOT NULL DEFAULT 0,"
        "last_published_at INTEGER NOT NULL DEFAULT 0,"
        "next_snapshot_n INTEGER NOT NULL DEFAULT 1);"
        "CREATE INDEX IF NOT EXISTS miniapp_instances_chat ON "
        "miniapp_instances(local_address,peer_address);"
        "CREATE INDEX IF NOT EXISTS miniapp_instances_msg ON miniapp_instances(message_id);"
        "CREATE TABLE IF NOT EXISTS miniapp_updates("
        "instance_id TEXT NOT NULL,"
        "content_hash TEXT NOT NULL,"
        "local_address TEXT NOT NULL,"
        "peer_address TEXT NOT NULL,"
        "sender TEXT NOT NULL,"
        "is_self INTEGER NOT NULL,"
        "sent_time INTEGER NOT NULL,"
        "expiry INTEGER NOT NULL,"
        "payload TEXT NOT NULL,"
        "snapshot_n INTEGER NOT NULL DEFAULT 0,"
        "snapshot_page INTEGER NOT NULL DEFAULT 0,"
        "snapshot_of INTEGER NOT NULL DEFAULT 0,"
        "PRIMARY KEY(instance_id,content_hash));"
        "CREATE INDEX IF NOT EXISTS miniapp_updates_order ON "
        "miniapp_updates(instance_id,expiry,content_hash);"
        "CREATE INDEX IF NOT EXISTS miniapp_updates_conv ON "
        "miniapp_updates(local_address,peer_address);"
        "CREATE TABLE IF NOT EXISTS miniapp_storage("
        "instance_id TEXT NOT NULL,"
        "key TEXT NOT NULL,"
        "value TEXT NOT NULL,"
        "PRIMARY KEY(instance_id,key));"
        "CREATE TABLE IF NOT EXISTS miniapp_removed("
        "author TEXT NOT NULL,"
        "app_id TEXT NOT NULL,"
        "PRIMARY KEY(author,app_id));");

    sqlite3 *db = mailbox_.db_;
    if (!hasColumn(db, "miniapp_instances", "republish_enabled"))
        mailbox_.sql("ALTER TABLE miniapp_instances ADD COLUMN republish_enabled INTEGER NOT NULL "
                     "DEFAULT 0");
    if (!hasColumn(db, "miniapp_instances", "last_published_at"))
        mailbox_.sql("ALTER TABLE miniapp_instances ADD COLUMN last_published_at INTEGER NOT NULL "
                     "DEFAULT 0");
    if (!hasColumn(db, "miniapp_instances", "next_snapshot_n"))
        mailbox_.sql(
            "ALTER TABLE miniapp_instances ADD COLUMN next_snapshot_n INTEGER NOT NULL DEFAULT 1");
}

MiniAppInstance MiniAppStore::registerPackage(const std::string &local, const std::string &peer,
                                              const std::string &messageId,
                                              const std::string &instanceId,
                                              const std::string &sender, int64_t createdAt,
                                              bool outgoing, const AppPackage &pkg, bool feed) {
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);

    // Count any orphan updates that arrived before the package for this conversation.
    int orphanCount = 0;
    {
        Statement cnt(db, "SELECT COUNT(*) FROM miniapp_updates WHERE instance_id=? AND "
                          "local_address=? AND peer_address=?");
        cnt.text(1, instanceId);
        cnt.text(2, local);
        cnt.text(3, peer);
        if (cnt.row())
            orphanCount = int(cnt.number(0));
    }
    const bool isFull = size_t(orphanCount) >= kMiniAppMaxUpdatesPerInstance;
    const bool opened = outgoing && !pkg.needsNewerApp();

    Statement ins(
        db, "INSERT OR IGNORE INTO miniapp_instances("
            "instance_id,local_address,peer_address,message_id,app_id,name,version,api,icon_path,"
            "sender,created_at,outgoing,opened,pkg_zip,update_count,unread,full,needs_replay,feed) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    ins.text(1, instanceId);
    ins.text(2, local);
    ins.text(3, peer);
    ins.text(4, messageId);
    ins.text(5, pkg.manifest.id);
    ins.text(6, pkg.manifest.name);
    ins.text(7, pkg.manifest.versionStr);
    ins.number(8, pkg.manifest.api);
    ins.text(9, pkg.manifest.icon);
    ins.text(10, sender);
    ins.number(11, createdAt);
    ins.number(12, outgoing ? 1 : 0);
    ins.number(13, opened ? 1 : 0);
    ins.blob(14, pkg.zipBytes);
    ins.number(15, orphanCount);
    ins.number(16, 0);
    ins.number(17, isFull ? 1 : 0);
    ins.number(18, orphanCount > 0 ? 1 : 0);
    ins.number(19, feed ? 1 : 0);
    ins.row();

    t.commit();
    return *instanceById(instanceId);
}

FeedPackageRegistration MiniAppStore::registerFeedPackage(const std::string &author,
                                                          const std::string &messageId,
                                                          int64_t createdAt, bool outgoing,
                                                          const AppPackage &pkg,
                                                          bool republishEnabled) {
    const std::string instId = feedInstanceId(author, pkg.manifest.id);
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);

    const auto existing = instanceById(instId);
    if (existing) {
        bool codeUpdated = false;
        if (createdAt > existing->createdAt ||
            (createdAt == existing->createdAt && pkg.zipBytes != existing->pkgZip)) {
            codeUpdated = true;
            const bool nextOutgoing = existing->outgoing || outgoing;
            const bool nextOpened = existing->opened || (outgoing && !pkg.needsNewerApp());
            const bool nextRepub = outgoing ? republishEnabled : existing->republishEnabled;
            const int64_t nextLastPub = outgoing ? std::max(existing->lastPublishedAt, createdAt)
                                                 : existing->lastPublishedAt;
            Statement upd(
                db, "UPDATE miniapp_instances SET name=?,version=?,api=?,icon_path=?,created_at=?,"
                    "outgoing=?,opened=?,pkg_zip=?,needs_replay=1,republish_enabled=?,"
                    "last_published_at=? WHERE instance_id=?");
            upd.text(1, pkg.manifest.name);
            upd.text(2, pkg.manifest.versionStr);
            upd.number(3, pkg.manifest.api);
            upd.text(4, pkg.manifest.icon);
            upd.number(5, createdAt);
            upd.number(6, nextOutgoing ? 1 : 0);
            upd.number(7, nextOpened ? 1 : 0);
            upd.blob(8, pkg.zipBytes);
            upd.number(9, nextRepub ? 1 : 0);
            upd.number(10, nextLastPub);
            upd.text(11, instId);
            upd.row();
        } else if (outgoing && !existing->outgoing) {
            const bool nextOpened = existing->opened || !pkg.needsNewerApp();
            Statement upd(db, "UPDATE miniapp_instances SET outgoing=1,opened=?,"
                              "republish_enabled=?,last_published_at=? WHERE instance_id=?");
            upd.number(1, nextOpened ? 1 : 0);
            upd.number(2, republishEnabled ? 1 : 0);
            upd.number(3, std::max(existing->lastPublishedAt, createdAt));
            upd.text(4, instId);
            upd.row();
        }
        t.commit();
        return {*instanceById(instId), true, codeUpdated};
    }

    const auto existingUpdates = updatesForInstance(instId);
    const auto resolved = resolveFeedUpdates(existingUpdates);
    const int activeCount = int(resolved.replay.size());
    const bool isFull = size_t(activeCount) >= kMiniAppMaxUpdatesPerInstance;
    const bool opened = outgoing && !pkg.needsNewerApp();

    Statement ins(
        db, "INSERT INTO miniapp_instances("
            "instance_id,local_address,peer_address,message_id,app_id,name,version,api,icon_path,"
            "sender,created_at,outgoing,opened,pkg_zip,update_count,unread,full,needs_replay,feed,"
            "republish_enabled,last_published_at,next_snapshot_n) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,1,?,?,1)");
    ins.text(1, instId);
    ins.text(2, author);
    ins.text(3, author);
    ins.text(4, messageId);
    ins.text(5, pkg.manifest.id);
    ins.text(6, pkg.manifest.name);
    ins.text(7, pkg.manifest.versionStr);
    ins.number(8, pkg.manifest.api);
    ins.text(9, pkg.manifest.icon);
    ins.text(10, author);
    ins.number(11, createdAt);
    ins.number(12, outgoing ? 1 : 0);
    ins.number(13, opened ? 1 : 0);
    ins.blob(14, pkg.zipBytes);
    ins.number(15, activeCount);
    ins.number(16, 0);
    ins.number(17, isFull ? 1 : 0);
    ins.number(18, activeCount > 0 ? 1 : 0);
    ins.number(19, (outgoing && republishEnabled) ? 1 : 0);
    ins.number(20, outgoing ? createdAt : 0);
    ins.row();

    t.commit();
    return {*instanceById(instId), false, true};
}

MiniAppUpdateIngest MiniAppStore::ingestUpdate(const std::string &local, const std::string &peer,
                                               const std::string &instanceId,
                                               const std::string &contentHash,
                                               const std::string &sender, bool isSelf,
                                               int64_t sentTime, int64_t expiry,
                                               const std::string &payloadJson,
                                               const std::optional<MiniAppSnapshotMeta> &snapshot) {
    MiniAppUpdateIngest res;
    if (instanceId.empty() || contentHash.empty())
        return res;
    // In a 1-to-1 chat, only the conversation's participants may write updates.
    if (isSelf ? (sender != local) : (sender != peer))
        return res;

    sqlite3 *db = mailbox_.db_;
    Transaction t(db);

    // Duplicate check by signed content hash.
    {
        Statement dup(db, "SELECT 1 FROM miniapp_updates WHERE instance_id=? AND content_hash=?");
        dup.text(1, instanceId);
        dup.text(2, contentHash);
        if (dup.row()) {
            res.duplicate = true;
            res.instancePresent = instanceById(instanceId).has_value();
            return res;
        }
    }

    const auto existing = instanceById(instanceId);
    if (existing) {
        res.instancePresent = true;
        if (existing->localAddress != local || existing->peerAddress != peer)
            return res;
        if (existing->full || size_t(existing->updateCount) >= kMiniAppMaxUpdatesPerInstance) {
            Statement markFull(db, "UPDATE miniapp_instances SET full=1 WHERE instance_id=?");
            markFull.text(1, instanceId);
            markFull.row();
            t.commit();
            res.full = true;
            return res;
        }
    } else {
        // Orphan update: cap at 500 per conversation.
        Statement cnt(db, "SELECT COUNT(*) FROM miniapp_updates u WHERE u.local_address=? AND "
                          "u.peer_address=? AND NOT EXISTS("
                          "SELECT 1 FROM miniapp_instances i WHERE i.instance_id=u.instance_id)");
        cnt.text(1, local);
        cnt.text(2, peer);
        const int orphans = cnt.row() ? int(cnt.number(0)) : 0;
        if (size_t(orphans) >= kMiniAppMaxOrphansPerConv) {
            res.orphanCapped = true;
            return res;
        }
    }

    Statement ins(db, "INSERT INTO miniapp_updates("
                      "instance_id,content_hash,local_address,peer_address,sender,is_self,"
                      "sent_time,expiry,payload,snapshot_n,snapshot_page,snapshot_of) "
                      "VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    ins.text(1, instanceId);
    ins.text(2, contentHash);
    ins.text(3, local);
    ins.text(4, peer);
    ins.text(5, sender);
    ins.number(6, isSelf ? 1 : 0);
    ins.number(7, sentTime);
    ins.number(8, expiry);
    ins.text(9, payloadJson);
    ins.number(10, snapshot ? snapshot->number : 0);
    ins.number(11, snapshot ? snapshot->page : 0);
    ins.number(12, snapshot ? snapshot->of : 0);
    ins.row();

    if (existing) {
        const bool outOfOrder =
            !existing->lastAppliedHash.empty() &&
            orderLess(expiry, contentHash, existing->lastAppliedExpiry, existing->lastAppliedHash);
        res.needsReplay = outOfOrder;
        const int nextCount = existing->updateCount + 1;
        const bool nextFull = size_t(nextCount) >= kMiniAppMaxUpdatesPerInstance;
        Statement upd(db, "UPDATE miniapp_instances SET update_count=?,full=?,needs_replay=? "
                          "WHERE instance_id=?");
        upd.number(1, nextCount);
        upd.number(2, nextFull ? 1 : 0);
        upd.number(3, (existing->needsReplay || outOfOrder) ? 1 : 0);
        upd.text(4, instanceId);
        upd.row();
    }

    t.commit();
    res.accepted = true;
    return res;
}

MiniAppUpdateIngest
MiniAppStore::ingestFeedUpdate(const std::string &author, const std::string &appId,
                               const std::string &contentHash, int64_t sentTime, int64_t expiry,
                               const std::string &payloadJson, bool isSelf,
                               const std::optional<MiniAppSnapshotMeta> &snapshot) {
    MiniAppUpdateIngest res;
    if (author.empty() || !isValidMiniAppId(appId) || contentHash.empty())
        return res;
    if (payloadJson.size() > kMiniAppMaxFeedUpdateBytes)
        return res;
    const std::string instId = feedInstanceId(author, appId);

    sqlite3 *db = mailbox_.db_;
    Transaction t(db);

    {
        Statement dup(db, "SELECT 1 FROM miniapp_updates WHERE instance_id=? AND content_hash=?");
        dup.text(1, instId);
        dup.text(2, contentHash);
        if (dup.row()) {
            res.duplicate = true;
            res.instancePresent = instanceById(instId).has_value();
            return res;
        }
    }

    const auto existing = instanceById(instId);
    const bool isSnapshotPage = snapshot && snapshot->number >= 1 && snapshot->page >= 1 &&
                                snapshot->of >= 1 && snapshot->page <= snapshot->of &&
                                snapshot->of <= kMiniAppMaxSnapshotPages;
    SnapshotResolution beforeSnap;
    if (existing) {
        res.instancePresent = true;
        if (!existing->feed || existing->sender != author)
            return res;
        beforeSnap = resolveFeedUpdates(updatesForInstance(instId));
        // Regular updates respect the 5000 active updates cap (which resets on each complete
        // snapshot). Snapshot pages are always accepted so a new complete snapshot can reset it.
        if (!isSnapshotPage && size_t(beforeSnap.replay.size()) >= kMiniAppMaxUpdatesPerInstance) {
            const bool shadowedBySnap =
                beforeSnap.activeSnapshotN > 0 &&
                !orderAfter(expiry, contentHash, beforeSnap.snapMaxExpiry, beforeSnap.snapMaxHash);
            if (!shadowedBySnap) {
                Statement markFull(db, "UPDATE miniapp_instances SET full=1 WHERE instance_id=?");
                markFull.text(1, instId);
                markFull.row();
                t.commit();
                res.full = true;
                return res;
            }
        }
    } else {
        // Orphan update: cap at 500 per author in the Feed.
        Statement cnt(db, "SELECT COUNT(*) FROM miniapp_updates u WHERE u.local_address=? AND "
                          "u.peer_address=? AND NOT EXISTS("
                          "SELECT 1 FROM miniapp_instances i WHERE i.instance_id=u.instance_id)");
        cnt.text(1, author);
        cnt.text(2, author);
        const int orphans = cnt.row() ? int(cnt.number(0)) : 0;
        if (size_t(orphans) >= kMiniAppMaxOrphansPerConv) {
            res.orphanCapped = true;
            return res;
        }
    }

    Statement ins(db, "INSERT INTO miniapp_updates("
                      "instance_id,content_hash,local_address,peer_address,sender,is_self,"
                      "sent_time,expiry,payload,snapshot_n,snapshot_page,snapshot_of) "
                      "VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    ins.text(1, instId);
    ins.text(2, contentHash);
    ins.text(3, author);
    ins.text(4, author);
    ins.text(5, author);
    ins.number(6, isSelf ? 1 : 0);
    ins.number(7, sentTime);
    ins.number(8, expiry);
    ins.text(9, payloadJson);
    ins.number(10, isSnapshotPage ? snapshot->number : 0);
    ins.number(11, isSnapshotPage ? snapshot->page : 0);
    ins.number(12, isSnapshotPage ? snapshot->of : 0);
    ins.row();

    if (existing) {
        const auto afterSnap = resolveFeedUpdates(updatesForInstance(instId));
        const int nextCount = int(afterSnap.replay.size());
        const bool nextFull = size_t(nextCount) >= kMiniAppMaxUpdatesPerInstance;
        bool triggerReplay = false;
        if (isSnapshotPage) {
            if (afterSnap.activeSnapshotN > beforeSnap.activeSnapshotN)
                triggerReplay = true;
        } else {
            const bool shadowed =
                afterSnap.activeSnapshotN > 0 &&
                !orderAfter(expiry, contentHash, afterSnap.snapMaxExpiry, afterSnap.snapMaxHash);
            if (!shadowed && !existing->lastAppliedHash.empty() &&
                orderLess(expiry, contentHash, existing->lastAppliedExpiry,
                          existing->lastAppliedHash))
                triggerReplay = true;
        }
        res.needsReplay = triggerReplay;
        Statement upd(db, "UPDATE miniapp_instances SET update_count=?,full=?,needs_replay=? "
                          "WHERE instance_id=?");
        upd.number(1, nextCount);
        upd.number(2, nextFull ? 1 : 0);
        upd.number(3, (existing->needsReplay || triggerReplay) ? 1 : 0);
        upd.text(4, instId);
        upd.row();
    }

    t.commit();
    res.accepted = true;
    return res;
}

std::optional<MiniAppInstance> MiniAppStore::instanceById(const std::string &instanceId) const {
    Statement s(mailbox_.db_, (std::string("SELECT ") + kInstanceColumns +
                               " FROM miniapp_instances WHERE instance_id=?")
                                  .c_str());
    s.text(1, instanceId);
    if (!s.row())
        return std::nullopt;
    return readInstance(s);
}

std::optional<MiniAppInstance>
MiniAppStore::instanceByMessageId(const std::string &messageId) const {
    Statement s(mailbox_.db_, (std::string("SELECT ") + kInstanceColumns +
                               " FROM miniapp_instances WHERE message_id=?")
                                  .c_str());
    s.text(1, messageId);
    if (!s.row())
        return std::nullopt;
    return readInstance(s);
}

std::vector<MiniAppInstance> MiniAppStore::instancesForChat(const std::string &local,
                                                            const std::string &peer) const {
    Statement s(mailbox_.db_, (std::string("SELECT ") + kInstanceColumns +
                               " FROM miniapp_instances WHERE feed=0 AND local_address=? AND "
                               "peer_address=? ORDER BY created_at ASC")
                                  .c_str());
    s.text(1, local);
    s.text(2, peer);
    std::vector<MiniAppInstance> out;
    while (s.row())
        out.push_back(readInstance(s));
    return out;
}

std::vector<MiniAppInstance> MiniAppStore::dueRepublishInstances(int64_t now) const {
    Statement s(mailbox_.db_,
                (std::string("SELECT ") + kInstanceColumns +
                 " FROM miniapp_instances WHERE feed=1 AND outgoing=1 AND republish_enabled=1 "
                 "AND last_published_at>0 AND (? - last_published_at) >= ? "
                 "ORDER BY last_published_at ASC")
                    .c_str());
    s.number(1, now);
    s.number(2, kMiniAppFeedRepublishSeconds);
    std::vector<MiniAppInstance> out;
    while (s.row())
        out.push_back(readInstance(s));
    return out;
}

std::vector<MiniAppInstance> MiniAppStore::pendingOpenedInstances() const {
    Statement s(mailbox_.db_,
                (std::string("SELECT ") + kInstanceColumns +
                 " FROM miniapp_instances i WHERE i.opened=1 AND i.api<=? AND ("
                 "i.needs_replay=1 OR i.last_card='' OR EXISTS("
                 "SELECT 1 FROM miniapp_updates u WHERE u.instance_id=i.instance_id AND "
                 "u.snapshot_n=0 AND ("
                 "u.expiry > i.last_applied_expiry OR "
                 "(u.expiry = i.last_applied_expiry AND u.content_hash > i.last_applied_hash))))")
                    .c_str());
    s.number(1, kMiniAppApiVersion);
    std::vector<MiniAppInstance> out;
    while (s.row())
        out.push_back(readInstance(s));
    return out;
}

std::vector<MiniAppUpdate> MiniAppStore::updatesForInstance(const std::string &instanceId) const {
    Statement s(mailbox_.db_,
                (std::string("SELECT ") + kUpdateColumns +
                 " FROM miniapp_updates WHERE instance_id=? ORDER BY expiry ASC, content_hash ASC")
                    .c_str());
    s.text(1, instanceId);
    std::vector<MiniAppUpdate> out;
    while (s.row())
        out.push_back(readUpdate(s));
    return out;
}

std::vector<MiniAppUpdate> MiniAppStore::activeReplayUpdates(const std::string &instanceId) const {
    const auto all = updatesForInstance(instanceId);
    const auto inst = instanceById(instanceId);
    if (!inst || !inst->feed)
        return all;
    return resolveFeedUpdates(all).replay;
}

int64_t MiniAppStore::activeSnapshotNumber(const std::string &instanceId) const {
    return resolveFeedUpdates(updatesForInstance(instanceId)).activeSnapshotN;
}

std::vector<MiniAppUpdate> MiniAppStore::updatesAfter(const std::string &instanceId,
                                                      int64_t afterExpiry,
                                                      const std::string &afterHash) const {
    Statement s(mailbox_.db_, (std::string("SELECT ") + kUpdateColumns +
                               " FROM miniapp_updates WHERE instance_id=? AND snapshot_n=0 AND ("
                               "expiry > ? OR (expiry = ? AND content_hash > ?)) "
                               "ORDER BY expiry ASC, content_hash ASC")
                                  .c_str());
    s.text(1, instanceId);
    s.number(2, afterExpiry);
    s.number(3, afterExpiry);
    s.text(4, afterHash);
    std::vector<MiniAppUpdate> out;
    while (s.row())
        out.push_back(readUpdate(s));
    return out;
}

int64_t MiniAppStore::reclaimableBytes(const std::string &instanceId) const {
    const auto inst = instanceById(instanceId);
    if (!inst || !inst->feed)
        return 0;
    return resolveFeedUpdates(updatesForInstance(instanceId)).skippedBytes;
}

int64_t MiniAppStore::freeOldSnapshots(const std::string &instanceId) {
    const auto inst = instanceById(instanceId);
    if (!inst || !inst->feed)
        return 0;
    const auto resolved = resolveFeedUpdates(updatesForInstance(instanceId));
    if (resolved.skippedHashes.empty())
        return 0;
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);
    Statement del(db, "DELETE FROM miniapp_updates WHERE instance_id=? AND content_hash=?");
    for (const auto &h : resolved.skippedHashes) {
        del.reset();
        del.text(1, instanceId);
        del.text(2, h);
        del.row();
    }
    t.commit();
    return resolved.skippedBytes;
}

void MiniAppStore::markOpened(const std::string &instanceId) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET opened=1 WHERE instance_id=?");
    s.text(1, instanceId);
    s.row();
}

void MiniAppStore::setRepublishEnabled(const std::string &instanceId, bool enabled) {
    Statement s(mailbox_.db_,
                "UPDATE miniapp_instances SET republish_enabled=? WHERE instance_id=?");
    s.number(1, enabled ? 1 : 0);
    s.text(2, instanceId);
    s.row();
}

void MiniAppStore::recordPublished(const std::string &instanceId, int64_t publishedAt,
                                   int64_t nextSnapshotN) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET last_published_at=?,next_snapshot_n=? "
                              "WHERE instance_id=?");
    s.number(1, publishedAt);
    s.number(2, nextSnapshotN);
    s.text(3, instanceId);
    s.row();
}

void MiniAppStore::saveRunResult(
    const std::string &instanceId, const std::optional<std::string> &lastCardJson,
    int64_t lastExpiry, const std::string &lastHash,
    const std::map<std::string, std::optional<std::string>> &storageWrites, bool markUnread) {
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);

    const auto existing = instanceById(instanceId);
    if (!existing)
        return;
    const std::string nextCard = lastCardJson ? *lastCardJson : existing->lastCard;
    const bool cardChanged = lastCardJson && (*lastCardJson != existing->lastCard);
    const bool becomeUnread = markUnread && cardChanged && (!existing->feed || !existing->outgoing);
    const bool nextUnread = existing->unread || becomeUnread;

    Statement upd(db, "UPDATE miniapp_instances SET last_card=?,last_applied_expiry=?,"
                      "last_applied_hash=?,needs_replay=0,unread=? WHERE instance_id=?");
    upd.text(1, nextCard);
    upd.number(2, lastExpiry);
    upd.text(3, lastHash);
    upd.number(4, nextUnread ? 1 : 0);
    upd.text(5, instanceId);
    upd.row();

    // Feed apps count unread on their Broadcasts anchor row so the Subscriptions badge reflects it.
    if (existing->feed && becomeUnread && !existing->messageId.empty()) {
        Statement mu(db, "UPDATE messages SET unread=1 WHERE hash=? AND folder='Broadcasts'");
        mu.text(1, existing->messageId);
        mu.row();
    }

    for (const auto &[key, val] : storageWrites) {
        if (!val) {
            Statement del(db, "DELETE FROM miniapp_storage WHERE instance_id=? AND key=?");
            del.text(1, instanceId);
            del.text(2, key);
            del.row();
        } else {
            Statement put(db, "INSERT INTO miniapp_storage(instance_id,key,value) VALUES(?,?,?) "
                              "ON CONFLICT(instance_id,key) DO UPDATE SET value=excluded.value");
            put.text(1, instanceId);
            put.text(2, key);
            put.text(3, *val);
            put.row();
        }
    }
    t.commit();
}

void MiniAppStore::clearUnread(const std::string &instanceId) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET unread=0 WHERE instance_id=?");
    s.text(1, instanceId);
    s.row();
}

int MiniAppStore::clearChatUnread(const std::string &local, const std::string &peer) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET unread=0 WHERE feed=0 AND "
                              "local_address=? AND peer_address=? AND unread=1");
    s.text(1, local);
    s.text(2, peer);
    s.row();
    return sqlite3_changes(mailbox_.db_);
}

void MiniAppStore::clearFeedUnreadByMessage(const std::string &messageId) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET unread=0 WHERE feed=1 AND "
                              "message_id=? AND unread=1");
    s.text(1, messageId);
    s.row();
}

void MiniAppStore::clearFeedUnreadBySender(const std::string &sender) {
    if (sender.empty()) {
        Statement s(mailbox_.db_,
                    "UPDATE miniapp_instances SET unread=0 WHERE feed=1 AND unread=1");
        s.row();
    } else {
        Statement s(mailbox_.db_, "UPDATE miniapp_instances SET unread=0 WHERE feed=1 AND "
                                  "sender=? AND unread=1");
        s.text(1, sender);
        s.row();
    }
}

int MiniAppStore::unreadCount(const std::string &local, const std::string &peer) const {
    Statement s(mailbox_.db_, "SELECT COUNT(*) FROM miniapp_instances WHERE feed=0 AND "
                              "local_address=? AND peer_address=? AND unread=1");
    s.text(1, local);
    s.text(2, peer);
    return s.row() ? int(s.number(0)) : 0;
}

int MiniAppStore::totalUnreadCount() const {
    Statement s(mailbox_.db_, "SELECT COUNT(*) FROM miniapp_instances WHERE feed=0 AND unread=1");
    return s.row() ? int(s.number(0)) : 0;
}

std::map<std::string, std::string>
MiniAppStore::storageForInstance(const std::string &instanceId) const {
    Statement s(mailbox_.db_,
                "SELECT key,value FROM miniapp_storage WHERE instance_id=? ORDER BY key ASC");
    s.text(1, instanceId);
    std::map<std::string, std::string> out;
    while (s.row())
        out.emplace(s.text(0), s.text(1));
    return out;
}

bool MiniAppStore::isFeedAppRemoved(const std::string &author, const std::string &appId) const {
    Statement s(mailbox_.db_, "SELECT 1 FROM miniapp_removed WHERE author=? AND app_id=?");
    s.text(1, author);
    s.text(2, appId);
    return s.row();
}

void MiniAppStore::markFeedAppRemoved(const std::string &author, const std::string &appId) {
    Statement s(mailbox_.db_, "INSERT OR IGNORE INTO miniapp_removed(author,app_id) VALUES(?,?)");
    s.text(1, author);
    s.text(2, appId);
    s.row();
}

void MiniAppStore::clearFeedAppRemoved(const std::string &author, const std::string &appId) {
    Statement s(mailbox_.db_, "DELETE FROM miniapp_removed WHERE author=? AND app_id=?");
    s.text(1, author);
    s.text(2, appId);
    s.row();
}

void MiniAppStore::removeFeedApp(const std::string &instanceId) {
    const auto inst = instanceById(instanceId);
    if (!inst)
        return;
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);
    if (inst->feed) {
        Statement rem(db, "INSERT OR IGNORE INTO miniapp_removed(author,app_id) VALUES(?,?)");
        rem.text(1, inst->sender);
        rem.text(2, inst->appId);
        rem.row();
    }
    {
        Statement d1(db, "DELETE FROM miniapp_storage WHERE instance_id=?");
        d1.text(1, instanceId);
        d1.row();
    }
    {
        Statement d2(db, "DELETE FROM miniapp_updates WHERE instance_id=?");
        d2.text(1, instanceId);
        d2.row();
    }
    {
        Statement d3(db, "DELETE FROM miniapp_instances WHERE instance_id=?");
        d3.text(1, instanceId);
        d3.row();
    }
    if (inst->feed && !inst->messageId.empty()) {
        Statement jobs(db, "DELETE FROM network_jobs WHERE owner=?");
        jobs.text(1, inst->messageId);
        jobs.row();
        Statement dm(db, "DELETE FROM messages WHERE hash=?");
        dm.text(1, inst->messageId);
        dm.row();
    }
    t.commit();
}

void MiniAppStore::deleteByMessageId(const std::string &messageId) {
    if (const auto inst = instanceByMessageId(messageId))
        deleteInstance(inst->instanceId);
}

void MiniAppStore::deleteInstance(const std::string &instanceId) {
    sqlite3 *db = mailbox_.db_;
    Transaction t(db);
    {
        Statement d1(db, "DELETE FROM miniapp_storage WHERE instance_id=?");
        d1.text(1, instanceId);
        d1.row();
    }
    {
        Statement d2(db, "DELETE FROM miniapp_updates WHERE instance_id=?");
        d2.text(1, instanceId);
        d2.row();
    }
    {
        Statement d3(db, "DELETE FROM miniapp_instances WHERE instance_id=?");
        d3.text(1, instanceId);
        d3.row();
    }
    t.commit();
}
} // namespace bmc
