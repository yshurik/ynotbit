#include "api_ops.h"
#include "letter_document.h"
#include "nick_client.h"
#include "session.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QSet>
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
    for (const auto &v :
         session_.chatMessages(identity, peer, qBound(1, limit, kMaxPage), &more)) {
        const auto m = v.toMap();
        QJsonObject item{{"id", m.value("id").toString()},
                         {"body", m.value("body").toString()},
                         {"outgoing", m.value("outgoing").toBool()},
                         {"state", orNull(m.value("state").toString())},
                         {"time", orNull(isoTime(m.value("received").toLongLong()))},
                         {"expires_at", orNull(isoTime(m.value("expires").toLongLong()))}};
        if (m.contains("json"))
            item["json"] = m.value("json").toString();
        out << item;
    }
    return {{"identity", identity}, {"peer", peer}, {"messages", out}, {"more", more}};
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
} // namespace bm
