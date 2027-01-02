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
// living for kChatTtlSeconds (4 days).
int estimateChatPowSeconds(size_t messageBytes) {
    // At 190 KB ZIP (~255 KB base64) a 4-day chat takes roughly ~60 s on a typical laptop CPU.
    const double scaled = (double(messageBytes) / 260000.0) * 60.0;
    return std::max(1, int(std::ceil(scaled)));
}

bmc::AppPackageResult buildBuiltinMiniAppPackage(const QString &builtinId) {
    if (builtinId != QStringLiteral("poll") && builtinId != QStringLiteral("chess"))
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
    if (!appbox_)
        appbox_ = std::make_unique<AppboxClient>(this);
    return *appbox_;
}

void Session::setAppboxProgram(const QString &program, const QStringList &args) {
    appbox().setProgram(program, args);
}

bool Session::developerMode() const {
    return QSettings().value("miniapps/developerMode", false).toBool();
}

void Session::setDeveloperMode(bool on) {
    if (developerMode() == on)
        return;
    QSettings().setValue("miniapps/developerMode", on);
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

bool Session::runMiniAppFullReplay(const std::string &instanceId, bool markUnread) {
    if (!mailboxOpen())
        return false;
    bmc::MiniAppStore store(*mailboxCore_);
    const auto inst = store.instanceById(instanceId);
    if (!inst || inst->needsNewerApp())
        return false;
    const auto parsed = bmc::parseAppPackage(inst->pkgZip);
    if (!parsed)
        return false;

    const auto updates = store.updatesForInstance(instanceId);
    QJsonArray updArr;
    for (const auto &u : updates)
        updArr.append(updateToJson(u));

    const auto reply = appbox().request(QJsonObject{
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
    });

    const QString idKey = bridge::fromStd(instanceId);
    if (!reply.ok) {
        miniAppErrors_[idKey] = reply.error;
        return false;
    }
    miniAppErrors_.remove(idKey);
    const int64_t lastExp = updates.empty() ? 0 : updates.back().expiry;
    const std::string lastHash = updates.empty() ? std::string() : updates.back().contentHash;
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

        const auto writes = extractStorageWrites(reply.body);
        const auto card = extractCardJson(reply.body);
        store.saveRunResult(idStd, card, inst->lastAppliedExpiry, inst->lastAppliedHash, writes,
                            false);
        store.clearUnread(idStd);

        const auto sends = reply.body.value("sends").toArray();
        bool sentAny = false;
        for (const auto &sv : sends) {
            const auto sObj = sv.toObject();
            const auto wrapped =
                QJsonDocument(QJsonArray{sObj.value("payload")}).toJson(QJsonDocument::Compact);
            if (wrapped.size() < 2)
                continue;
            const std::string payloadJson(wrapped.constData() + 1, size_t(wrapped.size() - 2));
            const std::string words = bridge::toStd(sObj.value("words").toString());
            const std::string msgBody =
                bmc::formatMiniAppUpdateMessage(idStd, payloadJson, inst->name, words);
            const int64_t tNow = bmc::now();
            const int64_t expires = tNow + bmc::kChatTtlSeconds;
            client_->sendChat(inst->localAddress, inst->peerAddress, msgBody, tNow);
            const std::string cHash =
                bmc::miniAppContentHash(inst->localAddress, inst->peerAddress, msgBody, expires);
            store.ingestUpdate(inst->localAddress, inst->peerAddress, idStd, cHash,
                               inst->localAddress, true, tNow, expires, payloadJson);
            sentAny = true;
        }
        if (sentAny)
            processPendingMiniAppUpdates(false);

        if (reply.body.value("openChat").toBool(false))
            emit miniAppOpenChatRequested(bridge::fromStd(inst->localAddress),
                                          bridge::fromStd(inst->sender));

        unreadAt_.reset();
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
