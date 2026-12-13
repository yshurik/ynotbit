#include "api_access.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSettings>
#include <QUuid>
#include <sodium.h>

namespace bm {
namespace api {
const QStringList kScopes = {"read",          "messages",      "posts",    "identities",
                             "chans",         "subscriptions", "contacts", "nickbots"};
QStringList readOnly() {
    return {"read"};
}
QStringList fullAccess() {
    return kScopes;
}
QStringList normalized(const QStringList &scopes) {
    QStringList out;
    for (const auto &scope : kScopes)
        if (scopes.contains(scope))
            out << scope;
    return out;
}
} // namespace api

namespace {
// Equal hashes, compared in constant time: how long a wrong guess takes says nothing about it.
bool sameHash(const QByteArray &a, const QByteArray &b) {
    return a.size() == 32 && b.size() == 32 && sodium_memcmp(a.constData(), b.constData(), 32) == 0;
}
} // namespace

ApiAccess::ApiAccess(QString iniPath, QObject *parent)
    : QObject(parent), iniPath_(std::move(iniPath)), mcpScopes_(api::readOnly()) {
    load();
}
QString ApiAccess::makeToken() {
    if (sodium_init() < 0)
        return {};
    unsigned char bytes[32];
    randombytes_buf(bytes, sizeof bytes);
    const auto token =
        QByteArray(reinterpret_cast<const char *>(bytes), sizeof bytes)
            .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    sodium_memzero(bytes, sizeof bytes);
    return "ynb_" + QString::fromLatin1(token);
}
QByteArray ApiAccess::hashToken(const QByteArray &token) {
    return QCryptographicHash::hash(token, QCryptographicHash::Sha256);
}
void ApiAccess::setClockForTesting(std::function<qint64()> clock) {
    clock_ = std::move(clock);
}
qint64 ApiAccess::now() const {
    return clock_ ? clock_() : QDateTime::currentSecsSinceEpoch();
}

void ApiAccess::load() {
    QSettings ini(iniPath_, QSettings::IniFormat);
    ini.beginGroup("api");
    rest_ = ini.value("rest", false).toBool();
    port_ = quint16(qBound(1024, ini.value("port", int(api::kDefaultPort)).toInt(), 65535));
    mcp_ = ini.value("mcp", false).toBool();
    mcpConfirm_ = ini.value("mcpConfirm", true).toBool();
    mcpTokenHash_ = QByteArray::fromHex(ini.value("mcpTokenHash").toByteArray());
    mcpScopes_ = ini.contains("mcpScopes")
                     ? api::normalized(ini.value("mcpScopes").toString().split(',', Qt::SkipEmptyParts))
                     : api::readOnly();
    keys_.clear();
    const int count = ini.beginReadArray("keys");
    for (int i = 0; i < count; ++i) {
        ini.setArrayIndex(i);
        ApiKey key;
        key.id = ini.value("id").toString();
        key.name = ini.value("name").toString();
        key.hash = QByteArray::fromHex(ini.value("hash").toByteArray());
        key.scopes = api::normalized(ini.value("scopes").toString().split(',', Qt::SkipEmptyParts));
        key.created = ini.value("created").toLongLong();
        key.lastUsed = ini.value("lastUsed").toLongLong();
        if (key.id.isEmpty() || key.hash.size() != 32)
            continue; // a damaged entry opens nothing
        written_.insert(key.id, key.lastUsed);
        keys_ << key;
    }
    ini.endArray();
}
void ApiAccess::save() {
    QSettings ini(iniPath_, QSettings::IniFormat);
    ini.beginGroup("api");
    ini.setValue("rest", rest_);
    ini.setValue("port", int(port_));
    ini.setValue("mcp", mcp_);
    ini.setValue("mcpConfirm", mcpConfirm_);
    if (mcpTokenHash_.isEmpty())
        ini.remove("mcpTokenHash");
    else
        ini.setValue("mcpTokenHash", QString::fromLatin1(mcpTokenHash_.toHex()));
    ini.setValue("mcpScopes", mcpScopes_.join(','));
    ini.remove("keys");
    ini.beginWriteArray("keys", int(keys_.size()));
    for (int i = 0; i < keys_.size(); ++i) {
        const auto &key = keys_[i];
        ini.setArrayIndex(i);
        ini.setValue("id", key.id);
        ini.setValue("name", key.name);
        ini.setValue("hash", QString::fromLatin1(key.hash.toHex()));
        ini.setValue("scopes", key.scopes.join(','));
        ini.setValue("created", key.created);
        ini.setValue("lastUsed", key.lastUsed);
        written_.insert(key.id, key.lastUsed);
    }
    ini.endArray();
    ini.sync();
}

bool ApiAccess::restEnabled() const {
    return rest_;
}
void ApiAccess::setRestEnabled(bool on) {
    if (rest_ == on)
        return;
    rest_ = on;
    save();
    emit changed();
}
quint16 ApiAccess::port() const {
    return port_;
}
void ApiAccess::setPort(int port) {
    const auto clamped = quint16(qBound(1024, port, 65535));
    if (clamped == port_)
        return;
    port_ = clamped;
    save();
    emit changed();
}

QList<ApiKey> ApiAccess::keys() const {
    return keys_;
}
QString ApiAccess::createKey(const QString &name, const QStringList &scopes, ApiKey *made) {
    const auto token = makeToken();
    if (token.isEmpty())
        return {};
    ApiKey key;
    key.id = QUuid::createUuid().toString(QUuid::Id128).left(12);
    key.name = name.trimmed();
    key.hash = hashToken(token.toUtf8());
    key.scopes = api::normalized(scopes);
    key.created = QDateTime::currentSecsSinceEpoch();
    keys_ << key;
    save();
    if (made)
        *made = key;
    emit changed();
    return token;
}
bool ApiAccess::setKeyAccess(const QString &id, const QString &name, const QStringList &scopes) {
    for (auto &key : keys_) {
        if (key.id != id)
            continue;
        key.name = name.trimmed();
        key.scopes = api::normalized(scopes);
        save();
        emit changed();
        return true;
    }
    return false;
}
bool ApiAccess::revokeKey(const QString &id) {
    const auto before = keys_.size();
    keys_.removeIf([&](const ApiKey &key) { return key.id == id; });
    if (keys_.size() == before)
        return false;
    written_.remove(id);
    save();
    emit changed();
    return true;
}
std::optional<ApiKey> ApiAccess::keyFor(const QByteArray &token) const {
    if (!token.startsWith("ynb_"))
        return std::nullopt;
    const auto hash = hashToken(token);
    // Every key is compared, found or not, so the time taken does not say which one matched.
    std::optional<ApiKey> found;
    for (const auto &key : keys_)
        if (sameHash(key.hash, hash) && !found)
            found = key;
    return found;
}
void ApiAccess::markUsed(const QString &id) {
    for (auto &key : keys_) {
        if (key.id != id)
            continue;
        key.lastUsed = now();
        // Every request would otherwise rewrite desktop.ini: once a minute is enough to tell
        // a key in use from one forgotten.
        if (key.lastUsed - written_.value(id) >= kLastUsedWriteSeconds)
            save();
        return;
    }
}

bool ApiAccess::mcpEnabled() const {
    return mcp_;
}
void ApiAccess::setMcpEnabled(bool on) {
    if (mcp_ == on)
        return;
    mcp_ = on;
    save();
    emit changed();
}
QStringList ApiAccess::mcpScopes() const {
    return mcpScopes_;
}
void ApiAccess::setMcpScopes(const QStringList &scopes) {
    const auto clean = api::normalized(scopes);
    if (clean == mcpScopes_)
        return;
    mcpScopes_ = clean;
    save();
    emit changed();
}
bool ApiAccess::mcpConfirm() const {
    return mcpConfirm_;
}
void ApiAccess::setMcpConfirm(bool on) {
    if (mcpConfirm_ == on)
        return;
    mcpConfirm_ = on;
    save();
    emit changed();
}
QString ApiAccess::newMcpToken() {
    const auto token = makeToken();
    if (token.isEmpty())
        return {};
    mcpTokenHash_ = hashToken(token.toUtf8());
    save();
    emit changed();
    return token;
}
bool ApiAccess::hasMcpToken() const {
    return mcpTokenHash_.size() == 32;
}
bool ApiAccess::isMcpToken(const QByteArray &token) const {
    return token.startsWith("ynb_") && sameHash(mcpTokenHash_, hashToken(token));
}

void ApiAccess::record(const QString &client, const QString &action, int status) {
    activity_.prepend({QDateTime::currentSecsSinceEpoch(), client, action, status});
    while (activity_.size() > kActivityKept)
        activity_.removeLast();
    emit activityAdded();
}
QList<ApiActivity> ApiAccess::activity() const {
    return activity_;
}
} // namespace bm
