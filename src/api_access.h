#pragma once
// Who may use the local API and the MCP server, and for what (docs/local-api.md): the scopes, the
// REST keys, the assistant's token, the switches and the port, kept in the node folder's
// desktop.ini under [api]; and the recent requests, kept in memory only. A token is shown once,
// when it is made: only its SHA-256 is written.
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

namespace bm {
namespace api {
// The eight scopes, in the order they are shown and stored.
extern const QStringList kScopes;
QStringList readOnly();
QStringList fullAccess();
// The known scopes of a list, each once, in kScopes order.
QStringList normalized(const QStringList &scopes);
constexpr quint16 kDefaultPort = 8446;
} // namespace api

struct ApiKey {
    QString id, name;
    QByteArray hash; // SHA-256 of the token
    QStringList scopes;
    qint64 created = 0, lastUsed = 0; // seconds since 1970, UTC; 0 = never
};
struct ApiActivity {
    qint64 time = 0;
    QString client, action; // "METHOD /path" or "tool name"
    int status = 0;
};

class ApiAccess : public QObject {
    Q_OBJECT
  public:
    static constexpr int kActivityKept = 200;
    // Last-used times are written to the file at most this often per key.
    static constexpr qint64 kLastUsedWriteSeconds = 60;
    explicit ApiAccess(QString iniPath, QObject *parent = nullptr);

    bool restEnabled() const;
    void setRestEnabled(bool on);
    quint16 port() const;
    void setPort(int port); // clamped to 1024..65535

    QList<ApiKey> keys() const;
    // A new key with its token, which is returned here and nowhere else.
    QString createKey(const QString &name, const QStringList &scopes, ApiKey *made = nullptr);
    bool setKeyAccess(const QString &id, const QString &name, const QStringList &scopes);
    bool revokeKey(const QString &id);
    std::optional<ApiKey> keyFor(const QByteArray &token) const;
    void markUsed(const QString &id);

    bool mcpEnabled() const;
    void setMcpEnabled(bool on);
    QStringList mcpScopes() const;
    void setMcpScopes(const QStringList &scopes);
    bool mcpConfirm() const; // ask the user before an assistant sends or registers
    void setMcpConfirm(bool on);
    // A new token for assistants; the one before stops working.
    QString newMcpToken();
    bool hasMcpToken() const;
    bool isMcpToken(const QByteArray &token) const;

    void record(const QString &client, const QString &action, int status);
    QList<ApiActivity> activity() const; // newest first

    static QString makeToken();
    static QByteArray hashToken(const QByteArray &token);
    // The clock for last-used times (seconds since 1970); the system clock unless set.
    void setClockForTesting(std::function<qint64()> clock);

  signals:
    void changed();
    void activityAdded();

  private:
    QString iniPath_;
    bool rest_ = false, mcp_ = false, mcpConfirm_ = true;
    quint16 port_ = api::kDefaultPort;
    QList<ApiKey> keys_;
    QByteArray mcpTokenHash_;
    QStringList mcpScopes_;
    QList<ApiActivity> activity_;
    QHash<QString, qint64> written_; // key id: the last-used time in the file
    std::function<qint64()> clock_;
    void load();
    void save();
    qint64 now() const;
};
} // namespace bm
