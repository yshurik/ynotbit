#include <bmc/mailbox.h>
#include <bmc/miniapp_store.h>
#include <bmc/sqlite.h>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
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
    "update_count,unread,full,needs_replay,feed";

constexpr const char *kUpdateColumns =
    "instance_id,content_hash,local_address,peer_address,sender,is_self,sent_time,expiry,payload,"
    "snapshot_n,snapshot_page,snapshot_of";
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
        "feed INTEGER NOT NULL DEFAULT 0);"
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
        "PRIMARY KEY(instance_id,key));");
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
            (expiry < existing->lastAppliedExpiry ||
             (expiry == existing->lastAppliedExpiry && contentHash < existing->lastAppliedHash));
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
                               " FROM miniapp_instances WHERE local_address=? AND peer_address=? "
                               "ORDER BY created_at ASC")
                                  .c_str());
    s.text(1, local);
    s.text(2, peer);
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
                 "SELECT 1 FROM miniapp_updates u WHERE u.instance_id=i.instance_id AND ("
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

std::vector<MiniAppUpdate> MiniAppStore::updatesAfter(const std::string &instanceId,
                                                      int64_t afterExpiry,
                                                      const std::string &afterHash) const {
    Statement s(mailbox_.db_, (std::string("SELECT ") + kUpdateColumns +
                               " FROM miniapp_updates WHERE instance_id=? AND ("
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

void MiniAppStore::markOpened(const std::string &instanceId) {
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET opened=1 WHERE instance_id=?");
    s.text(1, instanceId);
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
    const bool nextUnread = existing->unread || (markUnread && cardChanged);

    Statement upd(db, "UPDATE miniapp_instances SET last_card=?,last_applied_expiry=?,"
                      "last_applied_hash=?,needs_replay=0,unread=? WHERE instance_id=?");
    upd.text(1, nextCard);
    upd.number(2, lastExpiry);
    upd.text(3, lastHash);
    upd.number(4, nextUnread ? 1 : 0);
    upd.text(5, instanceId);
    upd.row();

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
    Statement s(mailbox_.db_, "UPDATE miniapp_instances SET unread=0 WHERE local_address=? AND "
                              "peer_address=? AND unread=1");
    s.text(1, local);
    s.text(2, peer);
    s.row();
    return sqlite3_changes(mailbox_.db_);
}

int MiniAppStore::unreadCount(const std::string &local, const std::string &peer) const {
    Statement s(mailbox_.db_, "SELECT COUNT(*) FROM miniapp_instances WHERE local_address=? AND "
                              "peer_address=? AND unread=1");
    s.text(1, local);
    s.text(2, peer);
    return s.row() ? int(s.number(0)) : 0;
}

int MiniAppStore::totalUnreadCount() const {
    Statement s(mailbox_.db_, "SELECT COUNT(*) FROM miniapp_instances WHERE unread=1");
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
