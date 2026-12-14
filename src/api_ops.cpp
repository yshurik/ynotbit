#include "api_ops.h"
#include "key_search.h"
#include "letter_document.h"
#include "nick_client.h"
#include "protocol.h"
#include "protocol_wire.h"
#include "session.h"
#include "storage.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QSet>
#include <QTemporaryDir>
#include <QTimeZone>
#include <climits>

namespace bm {
ApiFailure::ApiFailure(int status, QString code, QString message)
    : status(status), code(std::move(code)), message(std::move(message)),
      what_(this->message.toUtf8()) {}
const char *ApiFailure::what() const noexcept {
    return what_.constData();
}
QJsonObject ApiFailure::json() const {
    return {{"error", QJsonObject{{"code", code}, {"message", message}}}};
}

namespace {
QJsonValue orNull(const QString &text) {
    return text.isEmpty() ? QJsonValue() : QJsonValue(text);
}
const QList<QPair<QString, QString>> kFolders = {
    {"inbox", "Inbox"},       {"sent", "Sent"},
    {"outbox", "Outbox"},     {"drafts", "Drafts"},
    {"channels", "Channels"}, {"subscriptions", "Broadcasts"},
    {"archive", "Archive"},   {"trash", "Trash"}};
// A reference's label as Markdown matches it: case and runs of spaces do not count.
bool sameLabel(const QString &a, const QString &b) {
    return a.simplified().toCaseFolded() == b.simplified().toCaseFolded();
}
// The name to save an attachment as: its own, else its label with the type's suffix ("img1.png").
QString fileName(const LetterData &data, const LetterFile &file) {
    if (!file.name.isEmpty())
        return file.name;
    const auto suffix = QMimeDatabase().mimeTypeForName(file.type).preferredSuffix();
    return suffix.isEmpty() ? data.label : data.label + '.' + suffix;
}
QJsonArray attachmentsOf(const QList<LetterData> &data) {
    QJsonArray out;
    for (const auto &d : data) {
        LetterFile file;
        if (!parseFileDataUrl(d.url, &file, false))
            continue;
        out << QJsonObject{{"id", d.label},
                           {"name", fileName(d, file)},
                           {"type", file.type},
                           {"size", file.size},
                           {"image", d.picture}};
    }
    return out;
}
} // namespace

ApiOps::ApiOps(Session &session, QObject *parent) : QObject(parent), session_(session) {
    connect(&session_.nicks(), &NickClient::lookupFinished, this,
            [this](const QString &kind, const QString &key, const QString &bot,
                   const QVariantMap &result) {
                const QJsonObject answer{{"kind", kind},
                                         {"key", key},
                                         {"nickbot", bot},
                                         {"result", QJsonObject::fromVariantMap(result)},
                                         {"time", isoTime(QDateTime::currentSecsSinceEpoch())}};
                lookups_.prepend(answer);
                while (lookups_.size() > kLookupsKept)
                    lookups_.removeLast();
                emit lookupAnswered(answer);
            });
}

QString ApiOps::folderName(const QString &internal) {
    for (const auto &[api, key] : kFolders)
        if (key == internal)
            return api;
    return internal.toLower();
}
QString ApiOps::folderKey(const QString &api) {
    for (const auto &[name, key] : kFolders)
        if (name == api)
            return key;
    throw ApiFailure(400, "bad_request",
                     "Unknown folder \"" + api +
                         "\": inbox, sent, outbox, drafts, channels, subscriptions, archive, "
                         "trash or starred");
}
QString ApiOps::isoTime(qint64 seconds) {
    if (seconds <= 0)
        return {};
    return QDateTime::fromSecsSinceEpoch(seconds, QTimeZone::UTC).toString(Qt::ISODate);
}
void ApiOps::requireVault() const {
    if (!session_.unlocked())
        throw ApiFailure(423, "locked", "The vault is locked: unlock it in the app");
}
void ApiOps::requireMailbox() const {
    requireVault();
    if (!session_.mailboxOpen())
        throw ApiFailure(423, "no_mailbox", "No mailbox is open: open one in the app");
}

QJsonObject ApiOps::status() const {
    const auto counts = session_.unreadCounts();
    const auto vault = session_.vaultPath(), mailbox = session_.mailPath();
    return {{"app", QJsonObject{{"name", "ynotbit"},
                                {"version", QCoreApplication::applicationVersion()}}},
            {"vault", QJsonObject{{"unlocked", session_.unlocked()},
                                  {"name", orNull(QFileInfo(vault).fileName())}}},
            {"mailbox", QJsonObject{{"open", session_.mailboxOpen()},
                                    {"name", session_.mailboxOpen()
                                                 ? orNull(QFileInfo(mailbox).fileName())
                                                 : QJsonValue()}}},
            {"network", QJsonObject{{"online", session_.networkEnabled()},
                                    {"status", session_.status()},
                                    {"objects", session_.objectCount()}}},
            {"unread", QJsonObject{{"inbox", counts.inbox},
                                   {"channels", counts.channels},
                                   {"subscriptions", counts.broadcasts},
                                   {"chats", counts.chats},
                                   {"total", counts.total()}}},
            {"nickbots", QJsonObject{{"enabled", session_.nicks().enabled()}}}};
}
QJsonArray ApiOps::identities() const {
    requireVault();
    QJsonArray out;
    const auto nicks = session_.nicks().nicknames();
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        if (m.value("chan").toBool())
            continue;
        const auto address = m.value("address").toString();
        out << QJsonObject{{"address", address},
                           {"label", m.value("label").toString()},
                           {"default", m.value("default").toBool()},
                           {"nickname", orNull(nicks.value(address).text)}};
    }
    return out;
}
QJsonArray ApiOps::chans() const {
    requireVault();
    QSet<QString> joined;
    for (const auto &v : session_.identities())
        if (v.toMap().value("chan").toBool())
            joined.insert(v.toMap().value("address").toString());
    const auto lane = session_.nicks().laneAddress(); // the app's own, for nickbot lookups
    QJsonArray out;
    for (const auto &v : session_.channels()) {
        const auto m = v.toMap();
        const auto address = m.value("address").toString();
        if (!lane.isEmpty() && address == lane)
            continue;
        out << QJsonObject{{"address", address},
                           {"name", m.value("label").toString()},
                           {"joined", joined.contains(address)},
                           {"unread", session_.messageCount("Channels", {}, address, true)}};
    }
    return out;
}
QJsonArray ApiOps::contacts() const {
    requireMailbox();
    QJsonArray out;
    for (const auto &v : session_.contacts()) {
        const auto m = v.toMap();
        out << QJsonObject{{"address", m.value("address").toString()},
                           {"label", m.value("label").toString()},
                           {"nickname", orNull(m.value("nickname").toString())}};
    }
    return out;
}
QJsonObject ApiOps::row(const QVariantMap &m) const {
    QJsonObject out{
        {"id", m.value("hash").toString()},
        {"folder", folderName(m.value("folder").toString())},
        {"from", m.value("from").toString()},
        {"from_name", orNull(m.value("fromName").toString())},
        {"from_nickname", orNull(m.value("fromNick").toString())},
        {"to", m.value("to").toString()},
        {"to_name", orNull(m.value("toName").toString())},
        {"to_nickname", orNull(m.value("toNick").toString())},
        {"subject", m.value("subject").toString()},
        // The list's start of the letter: files named, data left out.
        {"preview", filesAsNames(withoutData(m.value("preview").toString(), nullptr)).trimmed()},
        {"unread", m.value("unread").toBool()},
        {"starred", m.value("starred").toBool()},
        {"kind", m.value("kind").toString()},
        {"state", orNull(m.value("state").toString())},
        {"delivery_error", orNull(m.value("deliveryError").toString())},
        {"received_at", orNull(isoTime(m.value("storedAt").toLongLong()))}};
    return out;
}
QString ApiOps::body(const QString &id) const {
    requireMailbox();
    QVariantMap m;
    try {
        m = session_.message(id);
    } catch (const std::exception &) {
    }
    if (m.isEmpty())
        throw ApiFailure(404, "not_found", "No letter has the id " + id);
    return m.value("body").toString();
}
QJsonObject ApiOps::letter(const QString &id) const {
    const auto text = body(id);
    auto out = row(session_.messageRows({id}).value(id));
    QList<LetterData> data;
    out["text"] = withoutData(text, &data);
    out["attachments"] = attachmentsOf(data);
    return out;
}
QJsonObject ApiOps::messages(const MessageQuery &query) const {
    requireMailbox();
    const int limit = qBound(1, query.limit, kMaxPage);
    const int offset = qMax(0, query.offset);
    QVariantList rows;
    int total = 0;
    if (query.folder == "starred") {
        // No search or filter: the Starred page has none either.
        rows = session_.starredPage(offset, limit);
        total = int(session_.starredPage(0, INT_MAX).size());
    } else {
        const auto folder = folderKey(query.folder);
        rows = session_.messagePage(folder, query.search, offset, limit, query.source,
                                    query.unreadOnly);
        total = session_.messageCount(folder, query.search, query.source, query.unreadOnly);
    }
    QJsonArray list;
    for (const auto &v : rows)
        list << row(v.toMap());
    return {{"messages", list}, {"total", total}, {"offset", offset}, {"limit", limit}};
}
QJsonObject ApiOps::message(const QString &id) const {
    return letter(id);
}
ApiFile ApiOps::attachment(const QString &id, const QString &ref) const {
    QList<LetterData> data;
    withoutData(body(id), &data);
    for (const auto &d : data) {
        LetterFile file;
        if (sameLabel(d.label, ref) && parseFileDataUrl(d.url, &file, true))
            return {fileName(d, file), file.type, file.bytes};
    }
    throw ApiFailure(404, "not_found", "The letter has no attachment " + ref);
}
QJsonArray ApiOps::delivery(const QString &id) const {
    body(id); // 404 for a letter that is not there
    QVariantList events;
    const auto failure = session_.forProgram([&] { events = session_.deliveryHistory(id); });
    if (!failure.isEmpty())
        throw ApiFailure(400, "refused", failure);
    QJsonArray out;
    for (const auto &v : events) {
        const auto m = v.toMap();
        out << QJsonObject{{"time", orNull(isoTime(m.value("timestamp").toLongLong()))},
                           {"state", m.value("state").toString()},
                           {"detail", orNull(m.value("detail").toString())}};
    }
    return out;
}
QJsonArray ApiOps::chats() const {
    requireMailbox();
    QJsonArray out;
    for (const auto &v : session_.chatConversations()) {
        const auto m = v.toMap();
        out << QJsonObject{
            {"identity", m.value("local").toString()},
            {"identity_name", m.value("localLabel").toString()},
            {"peer", m.value("address").toString()},
            {"peer_name", m.value("label").toString()},
            {"unread", m.value("unread").toInt()},
            {"last", QJsonObject{{"body", m.value("body").toString()},
                                 {"outgoing", m.value("outgoing").toBool()},
                                 {"state", orNull(m.value("state").toString())},
                                 {"time", orNull(isoTime(m.value("received").toLongLong()))}}}};
    }
    return out;
}
QJsonObject ApiOps::chat(const QString &identity, const QString &peer, int limit) const {
    requireMailbox();
    bool more = false;
    QJsonArray out;
    for (const auto &v : session_.chatMessages(identity, peer, qBound(1, limit, kMaxPage), &more))
        out << chatMessage(v.toMap());
    return {{"identity", identity}, {"peer", peer}, {"messages", out}, {"more", more}};
}
QJsonObject ApiOps::chatMessage(const QVariantMap &m) {
    QJsonObject item{{"id", m.value("id").toString()},
                     {"body", m.value("body").toString()},
                     {"outgoing", m.value("outgoing").toBool()},
                     {"state", orNull(m.value("state").toString())},
                     {"time", orNull(isoTime(m.value("received").toLongLong()))},
                     {"expires_at", orNull(isoTime(m.value("expires").toLongLong()))}};
    // A bot's line for programs, which the pane does not show.
    if (m.contains("json"))
        item["json"] = m.value("json").toString();
    return item;
}
QJsonArray ApiOps::subscriptions() const {
    requireMailbox();
    const auto nicks = session_.nicks().nicknames();
    QJsonArray out;
    for (const auto &v : session_.broadcastSources()) {
        const auto m = v.toMap();
        if (!m.value("subscribed").toBool())
            continue;
        const auto address = m.value("address").toString();
        out << QJsonObject{{"address", address},
                           {"label", m.value("label").toString()},
                           {"nickname", orNull(nicks.value(address).text)},
                           {"updates", m.value("updates").toBool()},
                           {"last_post", orNull(isoTime(m.value("lastPost").toLongLong()))}};
    }
    return out;
}
QJsonObject ApiOps::posts(const QString &from, int limit, int offset) const {
    requireMailbox();
    limit = qBound(1, limit, kMaxPage);
    offset = qMax(0, offset);
    QJsonArray list;
    for (const auto &v : session_.messagePage("Broadcasts", {}, offset, limit, from))
        list << letter(v.toMap().value("hash").toString());
    return {{"posts", list},
            {"total", session_.messageCount("Broadcasts", {}, from)},
            {"offset", offset},
            {"limit", limit}};
}
QJsonArray ApiOps::nicknames() const {
    requireMailbox();
    QJsonArray out;
    const auto nicks = session_.nicks().nicknames();
    for (auto it = nicks.cbegin(); it != nicks.cend(); ++it)
        out << QJsonObject{{"address", it.key()},
                           {"nickname", it.value().text},
                           {"nickbot", orNull(it.value().bot)}};
    return out;
}
QJsonObject ApiOps::nickbots() const {
    requireMailbox();
    QJsonArray list;
    const auto bots = session_.nicks().bots();
    for (int i = 0; i < bots.size(); ++i)
        list << QJsonObject{{"address", bots[i].address},
                            {"label", bots[i].label},
                            {"default", i == 0}};
    return {{"enabled", session_.nicks().enabled()}, {"nickbots", list}};
}
QJsonArray ApiOps::lookups() const {
    QJsonArray out;
    for (const auto &answer : lookups_)
        out << answer;
    return out;
}
QJsonObject ApiOps::registration(const QString &identity) const {
    requireMailbox();
    return QJsonObject::fromVariantMap(session_.nicks().registration(identity));
}

// --- writing --------------------------------------------------------------------------------------
namespace {
QString text(const QJsonObject &json, const char *name, bool required) {
    const auto value = json.value(name);
    if (value.isUndefined() || value.isNull()) {
        if (required)
            throw ApiFailure(400, "bad_request", QString("\"%1\" is missing").arg(name));
        return {};
    }
    if (!value.isString())
        throw ApiFailure(400, "bad_request", QString("\"%1\" must be a string").arg(name));
    return value.toString();
}
std::optional<QByteArray> base64(const QString &data) {
    const auto latin = data.toLatin1();
    for (const auto options : {QByteArray::Base64Encoding, QByteArray::Base64UrlEncoding})
        if (auto bytes = QByteArray::fromBase64Encoding(
                latin, options | QByteArray::AbortOnBase64DecodingErrors))
            return std::move(*bytes);
    return std::nullopt;
}
} // namespace
LetterInput ApiOps::parseLetter(const QJsonObject &json, bool post) {
    LetterInput in;
    in.from = text(json, "from", false).trimmed();
    in.to = text(json, "to", !post).trimmed();
    in.subject = text(json, "subject", false);
    in.body = text(json, "body", false);
    const auto files = json.value("attachments");
    if (!files.isUndefined() && !files.isNull() && !files.isArray())
        throw ApiFailure(400, "bad_request", "\"attachments\" must be an array");
    for (const auto &v : files.toArray()) {
        if (!v.isObject())
            throw ApiFailure(400, "bad_request", "Each attachment must be an object");
        const auto file = v.toObject();
        LetterFile made;
        made.name = text(file, "name", true).trimmed();
        made.type = text(file, "type", false).trimmed();
        if (made.name.isEmpty())
            throw ApiFailure(400, "bad_request", "An attachment needs a name");
        const auto bytes = base64(text(file, "data", true));
        if (!bytes)
            throw ApiFailure(400, "bad_request",
                             "The data of " + made.name + " is not base64");
        if (made.type.isEmpty())
            made.type = QMimeDatabase().mimeTypeForFileNameAndData(made.name, *bytes).name();
        made.bytes = *bytes;
        made.size = made.bytes.size();
        in.files << made;
    }
    if (in.body.trimmed().isEmpty() && in.files.isEmpty())
        throw ApiFailure(400, "bad_request", "\"body\" is missing");
    return in;
}
void ApiOps::run(const std::function<void()> &action) {
    const auto failure = session_.forProgram(action);
    if (!failure.isEmpty())
        throw ApiFailure(400, "refused", failure);
}
bool ApiOps::own(const QString &address, bool chans) const {
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        if (m.value("address").toString() == address && (chans || !m.value("chan").toBool()))
            return true;
    }
    return false;
}
QString ApiOps::defaultIdentity() const {
    QString first;
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        if (m.value("chan").toBool())
            continue;
        if (m.value("default").toBool())
            return m.value("address").toString();
        if (first.isEmpty())
            first = m.value("address").toString();
    }
    if (first.isEmpty())
        throw ApiFailure(400, "refused", "The vault has no identity to send from");
    return first;
}
QString ApiOps::sender(const QString &from, bool chans) const {
    if (from.trimmed().isEmpty())
        return defaultIdentity();
    if (!own(from.trimmed(), chans))
        throw ApiFailure(400, "refused", from.trimmed() + " is not one of your identities");
    return from.trimmed();
}
QJsonObject ApiOps::identity(const QString &address) const {
    for (const auto &v : identities())
        if (v.toObject().value("address").toString() == address)
            return v.toObject();
    return {{"address", address}};
}
QJsonObject ApiOps::rowOf(const QString &id) const {
    body(id); // 404 for a letter that is not there
    return row(session_.messageRows({id}).value(id));
}
QJsonObject ApiOps::queue(const QString &from, const QString &to, const QString &subject,
                          const QString &body, const QString &kind) {
    const int size = letterTextBytes(subject, body);
    if (size > kMaxLetterText)
        throw ApiFailure(413, "too_large",
                         QString("The letter is %1 bytes; Bitmessage carries at most %2")
                             .arg(size)
                             .arg(kMaxLetterText));
    if (session_.messageCount("Outbox", {}) >= kMaxOutbox)
        throw ApiFailure(429, "too_many",
                         QString("%1 letters are waiting in the Outbox; send again when fewer are")
                             .arg(kMaxOutbox));
    QString id;
    const auto failure = session_.forProgram([&] {
        id = session_.saveLetter({}, from, to, subject, body, kind);
        if (!id.isEmpty())
            session_.sendLetter(id);
    });
    if (!failure.isEmpty()) {
        // The letter was kept as a draft before it was refused: it goes to the Trash, from where the
        // user can still take it back, so that a program trying again leaves no pile of drafts.
        if (!id.isEmpty())
            session_.forProgram([&] { session_.moveLetter(id, "Trash"); });
        throw ApiFailure(400, "refused", failure);
    }
    return {{"id", id},
            {"state", session_.messageRows({id}).value(id).value("state").toString()}};
}
QJsonObject ApiOps::sendLetter(const LetterInput &in) {
    requireMailbox();
    const auto from = sender(in.from, true);
    const auto to = in.to.trimmed();
    if (!Wire::validAddress(to))
        throw ApiFailure(400, "bad_address", "\"to\" is not a Bitmessage address");
    return queue(from, to, in.subject, withFiles(in.body, in.files), "direct");
}
// The first post from an identity follows it, as the Feed's post box does (PostBox::follow): the
// post comes back from the network into the Feed as anyone's does, for a subscription only.
void ApiOps::follow(const QString &address) {
    const QString noted = "post:followed:" + address;
    if (!session_.mailboxSetting(noted).isEmpty())
        return;
    const auto subscribed = [&] {
        for (const auto &v : session_.subscriptions())
            if (v.toMap().value("address").toString() == address)
                return true;
        return false;
    };
    session_.forProgram([&] {
        if (!subscribed())
            session_.subscribe(address, {});
        if (subscribed())
            session_.setMailboxSetting(noted, "1");
    });
}
QJsonObject ApiOps::publishPost(const LetterInput &in) {
    requireMailbox();
    const auto from = sender(in.from, true);
    // No PyBitmessage reads a broadcast signed by a chan (the core refuses one too): said before
    // anything is kept, with the way that works.
    if (!own(from, false))
        throw ApiFailure(400, "refused",
                         from + " is a chan: a chan cannot publish posts. To post in it, send a "
                                "letter to it");
    const auto body = withFiles(in.body, in.files);
    const auto subject = in.subject.trimmed().isEmpty() ? postSubject(body) : in.subject.trimmed();
    auto result = queue(from, {}, subject, body, "broadcast");
    follow(from);
    return result;
}
QJsonObject ApiOps::sendChat(const QString &from, const QString &peer, const QString &body) {
    requireMailbox();
    const auto local = sender(from, false);
    if (!Wire::validAddress(peer.trimmed()))
        throw ApiFailure(400, "bad_address", "\"peer\" is not a Bitmessage address");
    if (body.trimmed().isEmpty())
        throw ApiFailure(400, "bad_request", "\"body\" is missing");
    QString id;
    run([&] { session_.sendChat(local, peer.trimmed(), body, &id); });
    return {{"id", id}, {"state", session_.chatState(id)}};
}
QJsonObject ApiOps::updateMessage(const QString &id, std::optional<bool> read,
                                  std::optional<bool> starred, const QString &folder) {
    body(id);
    if (read && !*read)
        throw ApiFailure(400, "bad_request", "A letter can be marked read, not unread");
    if (!folder.isEmpty() && folder != "inbox" && folder != "archive" && folder != "trash")
        throw ApiFailure(400, "bad_request", "A letter can be moved to inbox, archive or trash");
    if (read)
        run([&] { session_.markLettersRead({id}); });
    if (starred)
        run([&] { session_.setStarred(id, *starred); });
    if (!folder.isEmpty())
        run([&] { session_.moveLetter(id, folderKey(folder)); });
    return rowOf(id);
}
QJsonObject ApiOps::restoreMessage(const QString &id) {
    body(id);
    run([&] { session_.restoreLetter(id); });
    return rowOf(id);
}
QJsonObject ApiOps::cancelMessage(const QString &id) {
    body(id);
    run([&] { session_.cancelLetter(id); });
    return rowOf(id);
}
QJsonObject ApiOps::retryMessage(const QString &id) {
    body(id);
    run([&] { session_.retryLetter(id); });
    return rowOf(id);
}
QJsonObject ApiOps::markChatRead(const QString &identity, const QString &peer) {
    requireMailbox();
    return {{"marked", session_.markChatRead(identity, peer)}};
}
QJsonObject ApiOps::createIdentity(const QString &label, const QString &passphrase) {
    requireVault();
    if (passphrase.isEmpty()) {
        QString address;
        run([&] { address = session_.createRandomIdentity(label); });
        return identity(address);
    }
    const auto pair = firstPair(passphrase, 1);
    if (!pair)
        throw ApiFailure(400, "refused", "This passphrase gives no address");
    auto made = phraseIdentity(passphrase, label.trimmed(), *pair);
    const auto address = made.address;
    const bool exists = own(address, true);
    if (!exists)
        run([&] { session_.addIdentity(made); });
    sodium_memzero(made.keys.data(), made.keys.size());
    if (exists)
        throw ApiFailure(409, "exists", address + " is in the vault already");
    return identity(address);
}
QJsonObject ApiOps::importIdentities(const QString &keysDat) {
    requireVault();
    // The vault imports from a file: one only this user can read, overwritten and removed at once.
    QTemporaryDir dir;
    if (!dir.isValid())
        throw ApiFailure(500, "failed", "No room for the keys to import");
    QFile file(dir.filePath("keys.dat"));
    const auto bytes = keysDat.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        throw ApiFailure(500, "failed", "No room for the keys to import");
    file.close();
    QStringList added;
    const auto failure =
        session_.forProgram([&] { added = session_.importIdentitiesFrom(file.fileName()); });
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QByteArray(bytes.size(), '\0'));
        file.close();
    }
    file.remove();
    if (!failure.isEmpty())
        throw ApiFailure(400, "refused", failure);
    return {{"added", QJsonArray::fromStringList(added)}};
}
QJsonObject ApiOps::updateIdentity(const QString &address, std::optional<QString> label,
                                   bool makeDefault) {
    requireVault();
    if (!own(address, false))
        throw ApiFailure(404, "not_found", address + " is not one of your identities");
    if (label)
        run([&] { session_.relabelIdentity(address, *label); });
    if (makeDefault)
        run([&] { session_.setDefaultIdentity(address); });
    return identity(address);
}
QJsonObject ApiOps::joinChan(const QString &passphrase, const QString &name,
                             const QString &address) {
    requireVault();
    if (passphrase.isEmpty())
        throw ApiFailure(400, "bad_request", "\"passphrase\" is missing");
    if (own(Protocol::channel(passphrase, name).address, true))
        throw ApiFailure(409, "exists", "This chan is joined already");
    QSet<QString> before;
    for (const auto &v : session_.identities())
        before.insert(v.toMap().value("address").toString());
    run([&] { session_.joinChannel(passphrase, name, address.trimmed()); });
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        if (!before.contains(m.value("address").toString()))
            return {{"address", m.value("address").toString()},
                    {"name", m.value("label").toString()}};
    }
    throw ApiFailure(409, "exists", "This chan is joined already");
}
QJsonObject ApiOps::subscribe(const QString &address, const QString &label) {
    requireMailbox();
    if (!Wire::validAddress(address.trimmed()))
        throw ApiFailure(400, "bad_address", "\"address\" is not a Bitmessage address");
    run([&] { session_.subscribe(address.trimmed(), label); });
    return {{"address", address.trimmed()}, {"label", label.trimmed()}};
}
void ApiOps::unsubscribe(const QString &address) {
    requireMailbox();
    bool found = false;
    for (const auto &v : session_.subscriptions())
        found = found || v.toMap().value("address").toString() == address.trimmed();
    if (!found)
        throw ApiFailure(404, "not_found", "No subscription to " + address.trimmed());
    run([&] { session_.unsubscribe(address.trimmed()); });
}
QJsonObject ApiOps::saveContact(const QString &address, const QString &label) {
    requireMailbox();
    const auto a = address.trimmed();
    if (!Wire::validAddress(a))
        throw ApiFailure(400, "bad_address", "\"address\" is not a Bitmessage address");
    if (const auto problem = session_.contactProblem(a); !problem.isEmpty())
        throw ApiFailure(400, "refused", problem);
    run([&] { session_.addContact(a, label); });
    return {{"address", a}, {"label", label.trimmed().isEmpty() ? a : label.trimmed()}};
}
void ApiOps::removeContact(const QString &address) {
    requireMailbox();
    if (!session_.isContact(address.trimmed()))
        throw ApiFailure(404, "not_found", address.trimmed() + " is not in the address book");
    run([&] { session_.removeContact(address.trimmed()); });
}
QJsonObject ApiOps::lookup(const QString &kind, const QString &value) {
    requireMailbox();
    if (kind != "nickname" && kind != "address" && kind != "search")
        throw ApiFailure(400, "bad_request", "A lookup is of a nickname, an address or a search");
    auto &nicks = session_.nicks();
    if (const auto problem = nicks.registrationProblem(); !problem.isEmpty())
        throw ApiFailure(409, "unavailable", problem);
    QString problem;
    run([&] {
        if (kind == "nickname")
            problem = nicks.lookupAddress(value.trimmed());
        else if (kind == "address")
            problem = nicks.lookupNicknames({value.trimmed()});
        else
            problem = nicks.search(value.trimmed());
    });
    if (!problem.isEmpty())
        throw ApiFailure(400, "refused", problem);
    return {{"queued", true}, {"kind", kind}, {"key", value.trimmed()}};
}
QJsonObject ApiOps::registerNickname(const QString &address, const QString &nickname) {
    requireMailbox();
    if (!own(address, false))
        throw ApiFailure(404, "not_found", address + " is not one of your identities");
    auto &nicks = session_.nicks();
    if (const auto problem = nicks.registrationProblem(); !problem.isEmpty())
        throw ApiFailure(409, "unavailable", problem);
    QString problem;
    run([&] { problem = nicks.registerNickname(address, nickname.trimmed()); });
    if (!problem.isEmpty())
        throw ApiFailure(400, "refused", problem);
    return registration(address);
}
} // namespace bm
