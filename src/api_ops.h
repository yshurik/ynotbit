#pragma once
// What programs may do with the app (docs/local-api.md): the operations of the REST API and the
// MCP tools, on the Session as the window uses it, with JSON in and out. Reading needs the vault
// unlocked (and a mailbox open, for what is in one); a failure is an ApiFailure with the HTTP
// status and a code a program can test.
#include "letter_document.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <exception>
#include <functional>
#include <optional>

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

// A letter or a post as a program gives it: files are added to the body as the composer adds them.
struct LetterInput {
    QString from, to, subject, body;
    QList<LetterFile> files;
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

    // --- writing: each action of the Session through forProgram, its refusal a 400 ------------
    static constexpr int kMaxOutbox = 100; // letters waiting in the Outbox: more is a 429
    // A letter's JSON (from, to, subject, body, attachments [{name, type, data}]); a 400 for a
    // wrong type, a missing field (to, unless a post; body or an attachment) or broken base64.
    static LetterInput parseLetter(const QJsonObject &json, bool post);
    QJsonObject sendLetter(const LetterInput &letter); // {id, state}
    QJsonObject publishPost(const LetterInput &post);  // {id, state}
    QJsonObject sendChat(const QString &from, const QString &peer, const QString &body);
    // read: only true; folder: inbox, archive or trash. The letter's row.
    QJsonObject updateMessage(const QString &id, std::optional<bool> read,
                              std::optional<bool> starred, const QString &folder);
    QJsonObject restoreMessage(const QString &id);
    QJsonObject cancelMessage(const QString &id);
    QJsonObject retryMessage(const QString &id);
    QJsonObject markChatRead(const QString &identity, const QString &peer); // {marked}
    // Random keys, or a passphrase's (PyBitmessage's deterministic address).
    QJsonObject createIdentity(const QString &label, const QString &passphrase);
    QJsonObject importIdentities(const QString &keysDat); // {added}
    QJsonObject updateIdentity(const QString &address, std::optional<QString> label,
                               bool makeDefault);
    QJsonObject joinChan(const QString &passphrase, const QString &name, const QString &address);
    QJsonObject subscribe(const QString &address, const QString &label);
    void unsubscribe(const QString &address);
    QJsonObject saveContact(const QString &address, const QString &label);
    void removeContact(const QString &address);
    // kind: nickname (its address), address (its nicknames) or search. The answer comes later,
    // as lookupAnswered and in lookups(). {queued, kind, key}
    QJsonObject lookup(const QString &kind, const QString &value);
    QJsonObject registerNickname(const QString &identity, const QString &nickname);

    // --- shapes the event stream shares -----------------------------------------------------------
    // A letter as lists give it (Session::messagePage's row), and a chat message
    // (Session::chatMessages' item).
    QJsonObject row(const QVariantMap &row) const;
    static QJsonObject chatMessage(const QVariantMap &message);
    // The identity to send from: the default one when `from` is empty, else `from` if it is the
    // user's own (a chan's too, with chans); a 400 when it is not.
    QString sender(const QString &from, bool chans) const;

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
    QJsonObject letter(const QString &id) const;
    QJsonObject rowOf(const QString &id) const;
    QString body(const QString &id) const;
    void run(const std::function<void()> &action);
    QString defaultIdentity() const;
    bool own(const QString &address, bool chans) const;
    QJsonObject identity(const QString &address) const;
    QJsonObject queue(const QString &from, const QString &to, const QString &subject,
                      const QString &body, const QString &kind);
    void follow(const QString &address);
};
} // namespace bm
