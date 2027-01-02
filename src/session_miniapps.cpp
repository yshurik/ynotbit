#include "appbox_client.h"
#include "i18n.h"
#include "qt_bridge.h"
#include "session.h"
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <algorithm>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/miniapp.h>
#include <bmc/miniapp_store.h>
#include <cmath>
#include <stdexcept>

namespace bm {
namespace {
void check(bool b, const QString &m) {
    if (!b)
        throw std::runtime_error(m.toStdString());
}
QJsonObject storageToJson(const std::map<std::string, std::string> &storage) {
    QJsonObject obj;
    for (const auto &[k, v] : storage) {
        const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(v));
        if (doc.isObject())
            obj.insert(QString::fromStdString(k), doc.object());
        else if (doc.isArray())
            obj.insert(QString::fromStdString(k), doc.array());
        else {
            // Wrap scalar JSON value inside an array to parse any primitive cleanly.
            const auto wrapped =
                QJsonDocument::fromJson(QByteArray("[" + QByteArray::fromStdString(v) + "]"));
            if (wrapped.isArray() && !wrapped.array().isEmpty())
                obj.insert(QString::fromStdString(k), wrapped.array().at(0));
        }
    }
    return obj;
}

QJsonObject updateToJson(const bmc::MiniAppUpdate &u) {
    QJsonValue payload;
    const auto wrapped =
        QJsonDocument::fromJson(QByteArray("[" + QByteArray::fromStdString(u.payloadJson) + "]"));
    if (wrapped.isArray() && !wrapped.array().isEmpty())
        payload = wrapped.array().at(0);
    return QJsonObject{
        {"from", QString::fromStdString(u.sender)},
        {"self", u.isSelf},
        {"time", qint64(u.sentTime)},
        {"payload", payload},
        {"snapshot", u.snapshotNumber > 0},
    };
}

std::map<std::string, std::optional<std::string>>
extractStorageWrites(const QJsonObject &replyBody) {
    std::map<std::string, std::optional<std::string>> writes;
    const auto sw = replyBody.value("storageWrites").toObject();
    for (auto it = sw.begin(); it != sw.end(); ++it) {
        const std::string key = it.key().toStdString();
        if (it.value().isNull() || it.value().isUndefined()) {
            writes.emplace(key, std::nullopt);
        } else {
            const auto arr = QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact);
            if (arr.size() >= 2)
                writes.emplace(key, std::string(arr.constData() + 1, size_t(arr.size() - 2)));
        }
    }
    return writes;
}

std::optional<std::string> extractCardJson(const QJsonObject &replyBody) {
    if (!replyBody.contains("card") || !replyBody.value("card").isObject())
        return std::nullopt;
    const auto bytes =
        QJsonDocument(replyBody.value("card").toObject()).toJson(QJsonDocument::Compact);
    return std::string(bytes.constData(), size_t(bytes.size()));
}

QString currentUiLang() {
    const QString lang = resolveLanguage(savedLanguage());
    return lang.isEmpty() ? QStringLiteral("en") : lang;
}

// Conservative rough PoW time estimate in seconds for a chat message of `messageBytes` bytes
// living for 4 days (~1 min at 260 KB on a laptop).
int estimateChatPowSeconds(size_t messageBytes) {
    const double scaled = (double(messageBytes + 1000) / 260000.0) * 60.0;
    return std::max(1, int(std::ceil(scaled)));
}

// Conservative rough PoW time estimate in seconds for a 28-day Feed broadcast (~6 min at 260 KB
// on a laptop, per docs/mini-apps.md).
int estimateFeedPowSeconds(size_t messageBytes) {
    const double scaled = (double(messageBytes + 1000) / 260000.0) * 360.0;
    return std::max(1, int(std::ceil(scaled)));
}

std::pair<int64_t, std::string> replayWatermark(const std::vector<bmc::MiniAppUpdate> &updates) {
    int64_t maxExp = 0;
    std::string maxHash;
    for (const auto &u : updates) {
        if (maxHash.empty() || u.expiry > maxExp ||
            (u.expiry == maxExp && u.contentHash > maxHash)) {
            maxExp = u.expiry;
            maxHash = u.contentHash;
        }
    }
    return {maxExp, maxHash};
}

bmc::AppPackageResult buildBuiltinMiniAppPackage(const QString &builtinId) {
    if (builtinId != QStringLiteral("poll") && builtinId != QStringLiteral("chess") &&
        builtinId != QStringLiteral("catalog"))
        return {std::nullopt, "Unknown built-in mini app"};

    const QString prefix = QStringLiteral(":/miniapps/") + builtinId + '/';
    std::map<std::string, bmc::Bytes> files;
    QDirIterator it(prefix, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString resPath = it.next();
        const QString rel = resPath.mid(prefix.size());
        if (rel == QStringLiteral("chess.js"))
            continue; // bundled directly ahead of chess's app.js below
        QFile f(resPath);
        if (!f.open(QIODevice::ReadOnly))
            return {std::nullopt, "Could not read built-in resource: " + rel.toStdString()};
        const QByteArray data = f.readAll();
        files.emplace(
            rel.toStdString(),
            bmc::Bytes(reinterpret_cast<const uint8_t *>(data.constData()),
                       reinterpret_cast<const uint8_t *>(data.constData()) + data.size()));
    }

    if (builtinId == QStringLiteral("chess")) {
        QFile libFile(QStringLiteral(":/miniapps/chess/chess.js"));
        if (!libFile.open(QIODevice::ReadOnly))
            return {std::nullopt, "Missing bundled chess.js"};
        const QByteArray libBytes = libFile.readAll();
        const auto appIt = files.find("app.js");
        if (appIt == files.end())
            return {std::nullopt, "Missing chess app.js"};
        std::string combined = "var chessExports = {};\n(function(exports){\n";
        combined.append(libBytes.constData(), size_t(libBytes.size()));
        combined += "\n})(chessExports);\n";
        combined.append(reinterpret_cast<const char *>(appIt->second.data()), appIt->second.size());
        appIt->second = bmc::bytesOf(combined);
    }

    return bmc::packAppFiles(files);
}
} // namespace

AppboxClient &Session::appbox() {
    if (!appbox_) {
        appbox_ = std::make_unique<AppboxClient>(this);
        appbox_->setAllowUnsandboxed(developerMode());
    }
    return *appbox_;
}

void Session::setAppboxProgram(const QString &program, const QStringList &args) {
    appbox().setProgram(program, args);
}

void Session::setFeedPowConfirmer(FeedPowConfirmer confirmer) {
    feedPowConfirmer_ = std::move(confirmer);
}

bool Session::developerMode() const {
    return QSettings().value("miniapps/developerMode", false).toBool();
}

void Session::setDeveloperMode(bool on) {
    if (developerMode() == on)
        return;
    QSettings().setValue("miniapps/developerMode", on);
    if (appbox_)
        appbox_->setAllowUnsandboxed(on);
    emit changed();
}

int Session::miniAppUnreadTotal() const {
    if (!mailboxOpen())
        return 0;
    try {
        return bmc::MiniAppStore(*mailboxCore_).totalUnreadCount();
    } catch (const std::exception &) {
        return 0;
    }
}

QVariantMap Session::miniAppBubbleData(const QString &messageId) const {
    if (!mailboxOpen() || messageId.isEmpty())
        return {};
    try {
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceByMessageId(bridge::toStd(messageId));
        if (!inst)
            return {};
        const auto idStr = bridge::fromStd(inst->instanceId);
        const auto senderStr = bridge::fromStd(inst->sender);
        const auto contacts = mailbox_.contacts();
        const bool isContact =
            inst->outgoing || std::any_of(contacts.begin(), contacts.end(),
                                          [&](const Contact &c) { return c.address == senderStr; });
        QByteArray iconBytes;
        if (!inst->iconPath.empty()) {
            if (const auto pkg = bmc::parseAppPackage(inst->pkgZip)) {
                if (const auto f = pkg.package->file(inst->iconPath))
                    iconBytes =
                        QByteArray(reinterpret_cast<const char *>(f->data()), qsizetype(f->size()));
            }
        }
        return QVariantMap{
            {"instanceId", idStr},
            {"appId", bridge::fromStd(inst->appId)},
            {"name", bridge::fromStd(inst->name)},
            {"version", bridge::fromStd(inst->version)},
            {"api", inst->api},
            {"needsNewer", inst->needsNewerApp()},
            {"sizeBytes", qint64(inst->pkgZip.size())},
            {"sender", senderStr},
            {"senderIsContact", isContact},
            {"opened", inst->opened},
            {"unread", inst->unread},
            {"full", inst->full},
            {"feed", inst->feed},
            {"outgoing", inst->outgoing},
            {"republishEnabled", inst->republishEnabled},
            {"reclaimableBytes", qint64(inst->feed ? store.reclaimableBytes(inst->instanceId) : 0)},
            {"lastCard", bridge::fromStd(inst->lastCard)},
            {"error", miniAppErrors_.value(idStr)},
            {"iconBytes", iconBytes},
        };
    } catch (const std::exception &) {
        return {};
    }
}

QByteArray Session::miniAppAsset(const QString &instanceId, const QString &assetPath) const {
    if (!mailboxOpen() || instanceId.isEmpty() || assetPath.isEmpty())
        return {};
    try {
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceById(bridge::toStd(instanceId));
        if (!inst)
            return {};
        const auto parsed = bmc::parseAppPackage(inst->pkgZip);
        if (!parsed)
            return {};
        const auto data = parsed.package->file(bridge::toStd(assetPath));
        if (!data)
            return {};
        return QByteArray(reinterpret_cast<const char *>(data->data()), qsizetype(data->size()));
    } catch (const std::exception &) {
        return {};
    }
}

QVariantMap Session::inspectMiniAppFile(const QString &filePath) {
    QVariantMap out{{"ok", false}};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        out["error"] = tr("Could not open package file.");
        return out;
    }
    const QByteArray raw = f.read(qint64(bmc::kMiniAppMaxZipBytes) + 1);
    if (size_t(raw.size()) > bmc::kMiniAppMaxZipBytes) {
        out["error"] = tr("Mini-app package exceeds 190 000 bytes.");
        return out;
    }
    const bmc::ByteView view(reinterpret_cast<const uint8_t *>(raw.constData()),
                             size_t(raw.size()));
    const auto parsed = bmc::parseAppPackage(view);
    if (!parsed) {
        out["error"] = bridge::fromStd(parsed.error);
        return out;
    }
    if (parsed.package->needsNewerApp()) {
        out["error"] = tr("Needs a newer ynotbit");
        return out;
    }
    const std::string wireMsg =
        bmc::formatMiniAppPackageMessage(parsed.package->manifest.name, parsed.package->zipBytes);
    if (!bmc::chatFits(wireMsg)) {
        out["error"] = tr("Mini-app package does not fit in a chat message.");
        return out;
    }

    // Verify app.js compiles and initializes cleanly inside --appbox before sending.
    const QString probeId = QStringLiteral("__probe__");
    const auto probe = appbox().request(QJsonObject{
        {"cmd", "load"},
        {"id", probeId},
        {"from", "BM-probe"},
        {"time", qint64(bmc::now())},
        {"me", "BM-probe"},
        {"lang", currentUiLang()},
        {"readOnly", true},
        {"code", bridge::fromStd(parsed.package->appJs)},
    });
    appbox().request(QJsonObject{{"cmd", "unload"}, {"id", probeId}});
    if (!probe.ok) {
        out["error"] = probe.error;
        return out;
    }

    out["ok"] = true;
    out["id"] = bridge::fromStd(parsed.package->manifest.id);
    out["name"] = bridge::fromStd(parsed.package->manifest.name);
    out["version"] = bridge::fromStd(parsed.package->manifest.versionStr);
    out["sizeBytes"] = qint64(parsed.package->zipBytes.size());
    out["estimatedSeconds"] = estimateChatPowSeconds(wireMsg.size());
    out["estimatedFeedSeconds"] = estimateFeedPowSeconds(wireMsg.size());
    return out;
}

QVariantMap Session::inspectFeedMiniAppFile(const QString &filePath) {
    QVariantMap out = inspectMiniAppFile(filePath);
    if (out.value("ok").toBool())
        out["estimatedSeconds"] = out.value("estimatedFeedSeconds");
    return out;
}

QVariantMap Session::inspectBuiltinMiniApp(const QString &builtinId) {
    QVariantMap out{{"ok", false}};
    const auto parsed = buildBuiltinMiniAppPackage(builtinId);
    if (!parsed) {
        out["error"] = bridge::fromStd(parsed.error);
        return out;
    }
    const std::string wireMsg =
        bmc::formatMiniAppPackageMessage(parsed.package->manifest.name, parsed.package->zipBytes);
    if (!bmc::chatFits(wireMsg)) {
        out["error"] = tr("Mini-app package does not fit in a chat message.");
        return out;
    }
    const QString probeId = QStringLiteral("__probe__");
    const auto probe = appbox().request(QJsonObject{
        {"cmd", "load"},
        {"id", probeId},
        {"from", "BM-probe"},
        {"time", qint64(bmc::now())},
        {"me", "BM-probe"},
        {"lang", currentUiLang()},
        {"readOnly", true},
        {"code", bridge::fromStd(parsed.package->appJs)},
    });
    appbox().request(QJsonObject{{"cmd", "unload"}, {"id", probeId}});
    if (!probe.ok) {
        out["error"] = probe.error;
        return out;
    }
    out["ok"] = true;
    out["id"] = bridge::fromStd(parsed.package->manifest.id);
    out["name"] = bridge::fromStd(parsed.package->manifest.name);
    out["version"] = bridge::fromStd(parsed.package->manifest.versionStr);
    out["sizeBytes"] = qint64(parsed.package->zipBytes.size());
    out["estimatedSeconds"] = estimateChatPowSeconds(wireMsg.size());
    out["estimatedFeedSeconds"] = estimateFeedPowSeconds(wireMsg.size());
    return out;
}

QVariantMap Session::inspectFeedBuiltinMiniApp(const QString &builtinId) {
    QVariantMap out = inspectBuiltinMiniApp(builtinId);
    if (out.value("ok").toBool())
        out["estimatedSeconds"] = out.value("estimatedFeedSeconds");
    return out;
}

bool Session::sendBuiltinMiniApp(const QString &from, const QString &peer, const QString &builtinId,
                                 QString *instanceIdOut) {
    bool sent = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto info = inspectBuiltinMiniApp(builtinId);
        check(info.value("ok").toBool(), info.value("error").toString());
        const auto parsed = buildBuiltinMiniAppPackage(builtinId);
        check(parsed.package.has_value(), bridge::fromStd(parsed.error));

        const std::string fromStd = bridge::toStd(from);
        const std::string peerStd = bridge::toStd(peer);
        const std::string body = bmc::formatMiniAppPackageMessage(parsed.package->manifest.name,
                                                                  parsed.package->zipBytes);
        const int64_t tNow = bmc::now();
        const int64_t expires = tNow + bmc::kChatTtlSeconds;
        const std::string msgId = client_->sendChat(fromStd, peerStd, body, tNow);
        const std::string instId = bmc::miniAppContentHash(fromStd, peerStd, body, expires);

        bmc::MiniAppStore store(*mailboxCore_);
        store.registerPackage(fromStd, peerStd, msgId, instId, fromStd, tNow, true,
                              *parsed.package);
        runMiniAppFullReplay(instId, false);
        if (instanceIdOut)
            *instanceIdOut = bridge::fromStd(instId);
        refresh();
        sent = true;
    });
    return sent;
}

bool Session::publishFeedBuiltinMiniApp(const QString &from, const QString &builtinId,
                                        bool republishEvery21Days, QString *instanceIdOut) {
    bool sent = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto info = inspectFeedBuiltinMiniApp(builtinId);
        check(info.value("ok").toBool(), info.value("error").toString());
        const auto parsed = buildBuiltinMiniAppPackage(builtinId);
        check(parsed.package.has_value(), bridge::fromStd(parsed.error));

        const std::string fromStd = bridge::toStd(from);
        const std::string subject = parsed.package->manifest.name;
        const std::string body =
            bmc::formatMiniAppPackageMessage(subject, parsed.package->zipBytes);
        const int64_t tNow = bmc::now();
        client_->sendFeedBroadcast(fromStd, subject, body, bmc::kMiniAppFeedTtlSeconds, tNow);

        // Follow own address so the Feed shows our published app, matching PostBox::follow().
        bool alreadySub = false;
        for (const auto &s : mailboxCore_->subscriptions())
            if (s.address == fromStd)
                alreadySub = true;
        if (!alreadySub)
            mailboxCore_->subscribe(fromStd, {});

        bmc::MiniAppStore store(*mailboxCore_);
        store.clearFeedAppRemoved(fromStd, parsed.package->manifest.id);
        const std::string instId = bmc::feedInstanceId(fromStd, parsed.package->manifest.id);
        const auto existing = store.instanceById(instId);
        std::string anchorId;
        if (!existing) {
            anchorId = "feedapp-" +
                       bmc::miniAppContentHash(fromStd, parsed.package->manifest.id, "anchor", 0);
            mailboxCore_->store(anchorId, fromStd, fromStd, subject, body, -1, "Broadcasts");
            mailboxCore_->markRead(anchorId);
        } else {
            anchorId = existing->messageId;
        }
        store.registerFeedPackage(fromStd, anchorId, tNow, true, *parsed.package,
                                  republishEvery21Days);
        runMiniAppFullReplay(instId, false);
        if (instanceIdOut)
            *instanceIdOut = bridge::fromStd(instId);
        unreadAt_.reset();
        refresh();
        sent = true;
    });
    return sent;
}

bool Session::publishFeedMiniAppFile(const QString &from, const QString &filePath,
                                     bool republishEvery21Days, QString *instanceIdOut) {
    bool sent = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto info = inspectFeedMiniAppFile(filePath);
        check(info.value("ok").toBool(), info.value("error").toString());

        QFile f(filePath);
        check(f.open(QIODevice::ReadOnly), tr("Could not open package file."));
        const QByteArray raw = f.readAll();
        const bmc::ByteView view(reinterpret_cast<const uint8_t *>(raw.constData()),
                                 size_t(raw.size()));
        const auto parsed = bmc::parseAppPackage(view);
        check(parsed.package.has_value(), bridge::fromStd(parsed.error));

        const std::string fromStd = bridge::toStd(from);
        const std::string subject = parsed.package->manifest.name;
        const std::string body =
            bmc::formatMiniAppPackageMessage(subject, parsed.package->zipBytes);
        const int64_t tNow = bmc::now();
        client_->sendFeedBroadcast(fromStd, subject, body, bmc::kMiniAppFeedTtlSeconds, tNow);

        bool alreadySub = false;
        for (const auto &s : mailboxCore_->subscriptions())
            if (s.address == fromStd)
                alreadySub = true;
        if (!alreadySub)
            mailboxCore_->subscribe(fromStd, {});

        bmc::MiniAppStore store(*mailboxCore_);
        store.clearFeedAppRemoved(fromStd, parsed.package->manifest.id);
        const std::string instId = bmc::feedInstanceId(fromStd, parsed.package->manifest.id);
        const auto existing = store.instanceById(instId);
        std::string anchorId;
        if (!existing) {
            anchorId = "feedapp-" +
                       bmc::miniAppContentHash(fromStd, parsed.package->manifest.id, "anchor", 0);
            mailboxCore_->store(anchorId, fromStd, fromStd, subject, body, -1, "Broadcasts");
            mailboxCore_->markRead(anchorId);
        } else {
            anchorId = existing->messageId;
        }
        store.registerFeedPackage(fromStd, anchorId, tNow, true, *parsed.package,
                                  republishEvery21Days);
        runMiniAppFullReplay(instId, false);
        if (instanceIdOut)
            *instanceIdOut = bridge::fromStd(instId);
        unreadAt_.reset();
        refresh();
        sent = true;
    });
    return sent;
}

bool Session::runMiniAppFullReplay(const std::string &instanceId, bool markUnread,
                                   int rollbackSends) {
    if (!mailboxOpen())
        return false;
    bmc::MiniAppStore store(*mailboxCore_);
    const auto inst = store.instanceById(instanceId);
    if (!inst || inst->needsNewerApp())
        return false;
    const auto parsed = bmc::parseAppPackage(inst->pkgZip);
    if (!parsed)
        return false;

    const auto updates = store.activeReplayUpdates(instanceId);
    QJsonArray updArr;
    for (const auto &u : updates)
        updArr.append(updateToJson(u));

    QJsonObject loadReq{
        {"cmd", "load"},
        {"id", bridge::fromStd(inst->instanceId)},
        {"from", bridge::fromStd(inst->sender)},
        {"time", qint64(inst->createdAt)},
        {"me", inst->feed && !inst->outgoing ? QJsonValue(QJsonValue::Null)
                                             : QJsonValue(bridge::fromStd(inst->localAddress))},
        {"lang", currentUiLang()},
        {"readOnly", inst->feed && !inst->outgoing},
        {"code", bridge::fromStd(parsed.package->appJs)},
        {"storage", storageToJson(store.storageForInstance(instanceId))},
        {"updates", updArr},
    };
    if (rollbackSends > 0)
        loadReq.insert("rollbackSends", rollbackSends);
    if (inst->feed) {
        loadReq.insert("maxSendBytes", qint64(bmc::kMiniAppMaxFeedUpdateBytes));
        loadReq.insert("maxSendsPerEvent", qint64(bmc::kMiniAppFeedMaxSendsPerEvent));
        loadReq.insert("maxSendsPerHour", qint64(bmc::kMiniAppFeedMaxSendsPerHour));
    }

    const auto reply = appbox().request(loadReq);
    const QString idKey = bridge::fromStd(instanceId);
    if (!reply.ok) {
        miniAppErrors_[idKey] = reply.error;
        return false;
    }
    miniAppErrors_.remove(idKey);
    const auto [lastExp, lastHash] = replayWatermark(updates);
    store.saveRunResult(instanceId, extractCardJson(reply.body), lastExp, lastHash,
                        extractStorageWrites(reply.body), markUnread);
    return true;
}

bool Session::sendMiniAppFile(const QString &from, const QString &peer, const QString &filePath,
                              QString *instanceIdOut) {
    bool sent = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto info = inspectMiniAppFile(filePath);
        check(info.value("ok").toBool(), info.value("error").toString());

        QFile f(filePath);
        check(f.open(QIODevice::ReadOnly), tr("Could not open package file."));
        const QByteArray raw = f.readAll();
        const bmc::ByteView view(reinterpret_cast<const uint8_t *>(raw.constData()),
                                 size_t(raw.size()));
        const auto parsed = bmc::parseAppPackage(view);
        check(parsed.package.has_value(), bridge::fromStd(parsed.error));

        const std::string fromStd = bridge::toStd(from);
        const std::string peerStd = bridge::toStd(peer);
        const std::string body = bmc::formatMiniAppPackageMessage(parsed.package->manifest.name,
                                                                  parsed.package->zipBytes);
        const int64_t tNow = bmc::now();
        const int64_t expires = tNow + bmc::kChatTtlSeconds;
        const std::string msgId = client_->sendChat(fromStd, peerStd, body, tNow);
        const std::string instId = bmc::miniAppContentHash(fromStd, peerStd, body, expires);

        bmc::MiniAppStore store(*mailboxCore_);
        store.registerPackage(fromStd, peerStd, msgId, instId, fromStd, tNow, true,
                              *parsed.package);
        // An app the user sent opens at once.
        runMiniAppFullReplay(instId, false);
        if (instanceIdOut)
            *instanceIdOut = bridge::fromStd(instId);
        refresh();
        sent = true;
    });
    return sent;
}

bool Session::openMiniApp(const QString &instanceId) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const std::string idStd = bridge::toStd(instanceId);
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceById(idStd);
        check(inst.has_value(), tr("Mini app not found"));
        check(!inst->needsNewerApp(), tr("Needs a newer ynotbit"));
        store.markOpened(idStd);
        ok = runMiniAppFullReplay(idStd, false);
        store.clearUnread(idStd);
        if (inst->feed && !inst->messageId.empty())
            mailboxCore_->markRead(inst->messageId);
        unreadAt_.reset();
        refresh();
    });
    return ok;
}

bool Session::triggerMiniAppEvent(const QString &instanceId, const QVariantMap &event) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const std::string idStd = bridge::toStd(instanceId);
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceById(idStd);
        check(inst.has_value() && inst->opened && !inst->needsNewerApp(),
              tr("Mini app is not open"));

        const QJsonObject evObj = QJsonObject::fromVariantMap(event);
        auto reply = appbox().request(QJsonObject{
            {"cmd", "event"},
            {"id", instanceId},
            {"event", evObj},
        });
        // If evicted from LRU or appbox restarted, reload first and retry the event once.
        if (!reply.ok && reply.error == QStringLiteral("Instance not loaded")) {
            if (runMiniAppFullReplay(idStd, false)) {
                reply = appbox().request(QJsonObject{
                    {"cmd", "event"},
                    {"id", instanceId},
                    {"event", evObj},
                });
            }
        }
        if (!reply.ok) {
            miniAppErrors_[instanceId] = reply.error;
            refresh();
            return;
        }
        miniAppErrors_.remove(instanceId);

        const auto sends = reply.body.value("sends").toArray();
        // Pre-format Feed broadcasts and ask confirmation when total PoW exceeds 1 minute.
        struct PreparedSend {
            std::string payloadJson;
            std::string words;
            std::string msgBody;
        };
        std::vector<PreparedSend> prepared;
        int totalEstSeconds = 0;
        for (const auto &sv : sends) {
            const auto sObj = sv.toObject();
            const auto wrapped =
                QJsonDocument(QJsonArray{sObj.value("payload")}).toJson(QJsonDocument::Compact);
            if (wrapped.size() < 2)
                continue;
            std::string payloadJson(wrapped.constData() + 1, size_t(wrapped.size() - 2));
            std::string words = bridge::toStd(sObj.value("words").toString());
            const std::string wireId = inst->feed ? inst->appId : idStd;
            std::string msgBody =
                bmc::formatMiniAppUpdateMessage(wireId, payloadJson, inst->name, words);
            if (inst->feed)
                totalEstSeconds += estimateFeedPowSeconds(msgBody.size());
            prepared.push_back({std::move(payloadJson), std::move(words), std::move(msgBody)});
        }

        if (inst->feed && !prepared.empty() && totalEstSeconds > 60 && feedPowConfirmer_) {
            if (!feedPowConfirmer_(totalEstSeconds, int(prepared.size()))) {
                // Reload instance to discard any unconfirmed in-memory state mutations and undo
                // the un-sent rate-limit slots.
                runMiniAppFullReplay(idStd, false, int(prepared.size()));
                refresh();
                return;
            }
        }

        const auto writes = extractStorageWrites(reply.body);
        const auto card = extractCardJson(reply.body);
        store.saveRunResult(idStd, card, inst->lastAppliedExpiry, inst->lastAppliedHash, writes,
                            false);
        store.clearUnread(idStd);

        bool sentAny = false;
        const int64_t tNow = bmc::now();
        for (const auto &ps : prepared) {
            if (inst->feed) {
                if (!inst->outgoing)
                    continue; // Readers can never send updates in a Feed app.
                const int64_t expires = tNow + bmc::kMiniAppFeedTtlSeconds;
                const std::string subject = ps.words.empty() ? inst->name : ps.words;
                client_->sendFeedBroadcast(inst->localAddress, subject, ps.msgBody,
                                           bmc::kMiniAppFeedTtlSeconds, tNow);
                const std::string cHash =
                    bmc::miniAppContentHash(inst->localAddress, "", ps.msgBody, expires);
                store.ingestFeedUpdate(inst->localAddress, inst->appId, cHash, tNow, expires,
                                       ps.payloadJson, true);
                sentAny = true;
            } else {
                const int64_t expires = tNow + bmc::kChatTtlSeconds;
                client_->sendChat(inst->localAddress, inst->peerAddress, ps.msgBody, tNow);
                const std::string cHash = bmc::miniAppContentHash(
                    inst->localAddress, inst->peerAddress, ps.msgBody, expires);
                store.ingestUpdate(inst->localAddress, inst->peerAddress, idStd, cHash,
                                   inst->localAddress, true, tNow, expires, ps.payloadJson);
                sentAny = true;
            }
        }
        if (sentAny)
            processPendingMiniAppUpdates(false);

        if (reply.body.value("openChat").toBool(false)) {
            std::string localAddr = inst->localAddress;
            if (inst->feed && !inst->outgoing && vaultCore_->unlocked()) {
                localAddr.clear();
                for (const auto &id : vaultCore_->identities()) {
                    if (!id.chan) {
                        localAddr = id.address;
                        break;
                    }
                }
            }
            if (!localAddr.empty())
                emit miniAppOpenChatRequested(bridge::fromStd(localAddr),
                                              bridge::fromStd(inst->sender));
        }

        unreadAt_.reset();
        refresh();
        ok = true;
    });
    return ok;
}

bool Session::republishFeedMiniApp(const QString &instanceId) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const std::string idStd = bridge::toStd(instanceId);
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceById(idStd);
        check(inst.has_value() && inst->feed && inst->outgoing, tr("Mini app not found"));
        const auto parsed = bmc::parseAppPackage(inst->pkgZip);
        check(parsed.package.has_value(), bridge::fromStd(parsed.error));

        // Ensure the instance is loaded with its latest state before requesting a snapshot.
        auto snapReply = appbox().request(QJsonObject{{"cmd", "snapshot"}, {"id", instanceId}});
        if (!snapReply.ok && snapReply.error == QStringLiteral("Instance not loaded")) {
            if (runMiniAppFullReplay(idStd, false))
                snapReply = appbox().request(QJsonObject{{"cmd", "snapshot"}, {"id", instanceId}});
        }

        const int64_t tNow = bmc::now();
        const int64_t expires = tNow + bmc::kMiniAppFeedTtlSeconds;

        // 1. Republish the newest package (28-day TTL).
        const std::string pkgBody = bmc::formatMiniAppPackageMessage(inst->name, inst->pkgZip);
        client_->sendFeedBroadcast(inst->localAddress, inst->name, pkgBody,
                                   bmc::kMiniAppFeedTtlSeconds, tNow);

        // 2. Publish snapshot pages if the app implements onSnapshot() and returned pages.
        int64_t nextN = std::max<int64_t>(1, inst->nextSnapshotN);
        if (snapReply.ok && snapReply.body.value("pages").isArray()) {
            const auto pages = snapReply.body.value("pages").toArray();
            if (!pages.isEmpty() && pages.size() <= bmc::kMiniAppMaxSnapshotPages) {
                const int totalPages = int(pages.size());
                for (int i = 0; i < totalPages; ++i) {
                    const auto wrapped =
                        QJsonDocument(QJsonArray{pages.at(i)}).toJson(QJsonDocument::Compact);
                    if (wrapped.size() < 2)
                        continue;
                    const std::string payloadJson(wrapped.constData() + 1,
                                                  size_t(wrapped.size() - 2));
                    const bmc::MiniAppSnapshotMeta meta{nextN, i + 1, totalPages};
                    const std::string words =
                        "Snapshot " + std::to_string(nextN) + " (" + std::to_string(i + 1) + "/" +
                        std::to_string(totalPages) + ") of «" + inst->name + "»";
                    const std::string msgBody = bmc::formatMiniAppUpdateMessage(
                        inst->appId, payloadJson, inst->name, words, meta);
                    client_->sendFeedBroadcast(inst->localAddress, inst->name, msgBody,
                                               bmc::kMiniAppFeedTtlSeconds, tNow);
                    const std::string cHash =
                        bmc::miniAppContentHash(inst->localAddress, "", msgBody, expires);
                    store.ingestFeedUpdate(inst->localAddress, inst->appId, cHash, tNow, expires,
                                           payloadJson, true, meta);
                }
                ++nextN;
            }
        }

        store.recordPublished(idStd, tNow, nextN);
        runMiniAppFullReplay(idStd, false);
        unreadAt_.reset();
        refresh();
        ok = true;
    });
    return ok;
}

int Session::processDueFeedRepublishes() {
    if (!mailboxOpen() || !vaultCore_->unlocked())
        return 0;
    int published = 0;
    try {
        bmc::MiniAppStore store(*mailboxCore_);
        const auto due = store.dueRepublishInstances(bmc::now());
        for (const auto &inst : due) {
            if (republishFeedMiniApp(bridge::fromStd(inst.instanceId)))
                ++published;
        }
    } catch (const std::exception &) {
        // Keep trying on subsequent ticks.
    }
    return published;
}

qint64 Session::freeFeedMiniAppSpace(const QString &instanceId) {
    qint64 freed = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        bmc::MiniAppStore store(*mailboxCore_);
        freed = qint64(store.freeOldSnapshots(bridge::toStd(instanceId)));
        refresh();
    });
    return freed;
}

bool Session::removeFeedMiniApp(const QString &instanceId) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const std::string idStd = bridge::toStd(instanceId);
        bmc::MiniAppStore store(*mailboxCore_);
        store.removeFeedApp(idStd);
        if (appbox_ && appbox_->isRunning())
            appbox_->request(QJsonObject{{"cmd", "unload"}, {"id", instanceId}});
        miniAppErrors_.remove(instanceId);
        unreadAt_.reset();
        refresh();
        ok = true;
    });
    return ok;
}

bool Session::setFeedMiniAppRepublish(const QString &instanceId, bool enabled) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        bmc::MiniAppStore store(*mailboxCore_);
        store.setRepublishEnabled(bridge::toStd(instanceId), enabled);
        refresh();
        ok = true;
    });
    return ok;
}

void Session::processPendingMiniAppUpdates(bool markUnread) {
    if (!mailboxOpen())
        return;
    try {
        bmc::MiniAppStore store(*mailboxCore_);
        const auto pending = store.pendingOpenedInstances();
        bool anyChanged = false;
        for (const auto &inst : pending) {
            if (inst.needsReplay || inst.lastCard.empty()) {
                if (runMiniAppFullReplay(inst.instanceId, markUnread))
                    anyChanged = true;
                continue;
            }
            const auto newer =
                store.updatesAfter(inst.instanceId, inst.lastAppliedExpiry, inst.lastAppliedHash);
            if (newer.empty())
                continue;
            QJsonArray updArr;
            for (const auto &u : newer)
                updArr.append(updateToJson(u));

            auto reply = appbox().request(QJsonObject{
                {"cmd", "updates"},
                {"id", bridge::fromStd(inst.instanceId)},
                {"updates", updArr},
            });
            if (!reply.ok && reply.error == QStringLiteral("Instance not loaded")) {
                if (runMiniAppFullReplay(inst.instanceId, markUnread))
                    anyChanged = true;
                continue;
            }
            const QString idKey = bridge::fromStd(inst.instanceId);
            if (!reply.ok) {
                miniAppErrors_[idKey] = reply.error;
                anyChanged = true;
                continue;
            }
            miniAppErrors_.remove(idKey);
            store.saveRunResult(inst.instanceId, extractCardJson(reply.body), newer.back().expiry,
                                newer.back().contentHash, extractStorageWrites(reply.body),
                                markUnread);
            anyChanged = true;
        }
        if (anyChanged) {
            unreadAt_.reset();
            emit messagesChanged();
            emit changed();
        }
    } catch (const std::exception &) {
        // Keep the last cached card visible on transient errors.
    }
}

bool Session::deleteMiniAppMessage(const QString &messageId) {
    bool deleted = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const std::string msgStd = bridge::toStd(messageId);
        bmc::MiniAppStore store(*mailboxCore_);
        const auto inst = store.instanceByMessageId(msgStd);
        deleted = mailboxCore_->deleteChatMessage(msgStd);
        if (inst && appbox_ && appbox_->isRunning()) {
            appbox_->request(
                QJsonObject{{"cmd", "unload"}, {"id", bridge::fromStd(inst->instanceId)}});
        }
        if (inst)
            miniAppErrors_.remove(bridge::fromStd(inst->instanceId));
        unreadAt_.reset();
        refresh();
    });
    return deleted;
}
} // namespace bm
