#pragma once
// What programs may do with the app (docs/local-api.md): the operations of the REST API and the
// MCP tools, on the Session as the window uses it, with JSON in and out. Reading needs the vault
// unlocked (and a mailbox open, for what is in one); a failure is an ApiFailure with the HTTP
// status and a code a program can test.
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <exception>

namespace bm {
class Session;
struct ApiFailure : std::exception {
    int status;
    QString code, message;
    ApiFailure(int status, QString code, QString message);
    const char *what() const noexcept override;
    QJsonObject json() const; // {"error": {"code", "message"}}

  private:
    QByteArray what_;
};
struct ApiFile {
    QString name, type;
    QByteArray bytes;
};
struct MessageQuery {
    QString folder = "inbox", search, source; // source: a chan (channels) or a sender (subscriptions)
    bool unreadOnly = false;
    int limit = 50, offset = 0;
};

class ApiOps : public QObject {
    Q_OBJECT
  public:
    static constexpr int kMaxPage = 500;
    static constexpr int kLookupsKept = 50;
    explicit ApiOps(Session &session, QObject *parent = nullptr);
    Session &session() const {
        return session_;
    }

    // --- reading ---------------------------------------------------------------------------------
    QJsonObject status() const;
    QJsonArray identities() const;
    QJsonArray chans() const;
    QJsonArray contacts() const;
    QJsonObject messages(const MessageQuery &query) const; // {messages, total, offset, limit}
    QJsonObject message(const QString &id) const;          // a row, with text and attachments
    ApiFile attachment(const QString &id, const QString &ref) const;
    QJsonArray delivery(const QString &id) const;
    QJsonArray chats() const;
    QJsonObject chat(const QString &identity, const QString &peer, int limit) const;
    QJsonArray subscriptions() const;
    QJsonObject posts(const QString &from, int limit, int offset) const; // {posts, total, ...}
    QJsonArray nicknames() const;
    QJsonObject nickbots() const; // {enabled, nickbots}
    QJsonArray lookups() const;   // the last answers of the nickbots, newest first
    QJsonObject registration(const QString &identity) const;

    // --- names and checks ------------------------------------------------------------------------
    // A folder as the API names it (inbox, sent, ..., subscriptions for Broadcasts) and back; an
    // unknown name is a 400.
    static QString folderName(const QString &internal);
    static QString folderKey(const QString &api);
    // ISO 8601 in UTC, "2026-12-13T21:04:00Z"; empty for 0.
    static QString isoTime(qint64 seconds);
    void requireVault() const;   // 423 locked
    void requireMailbox() const; // 423 locked or no_mailbox

  signals:
    // A nickbot answered a lookup: {kind, key, nickbot, result, time}.
    void lookupAnswered(QJsonObject answer);

  private:
    Session &session_;
    QList<QJsonObject> lookups_;
    QJsonObject row(const QVariantMap &row) const;
    QJsonObject letter(const QString &id) const;
    QString body(const QString &id) const;
};
} // namespace bm
