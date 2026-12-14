#pragma once
// The event stream of the local API (docs/local-api.md): what happens in the app, as it happens,
// to programs that listen at /v1/events over a WebSocket or as Server-Sent Events. New letters and
// chats are found by the time the mailbox stored them, outgoing letters and chats are followed
// through their delivery states, and the last events are kept for a client that reconnects.
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <utility>

namespace bm {
class ApiOps;
class HttpExchange;
class Session;
class WebSocket;
class ApiEvents : public QObject {
    Q_OBJECT
  public:
    static constexpr int kKept = 500;          // events kept for a client that reconnects
    static constexpr int kPollMs = 1500;       // a look at the mailbox while anyone listens
    static constexpr int kCommentMs = 25000;   // a comment line on event streams, a sign of life
    static constexpr qint64 kSlackSeconds = 5; // a letter stored this much out of order is found
    static constexpr int kFollowed = 1000;     // outgoing letters and chats followed at most
    // Every type a client may ask for in ?types=.
    static const QStringList &types();
    // ?types=a,b: empty for every type; an unknown name is a 400 (ApiFailure).
    static QStringList parseTypes(const QString &list);

    ApiEvents(Session &session, ApiOps &ops, QObject *parent = nullptr);
    // Looks and tells only while active (the REST API on). Made active, it takes what the mailbox
    // holds as the starting point, not as news.
    void setActive(bool active);
    bool active() const {
        return active_;
    }
    // Keeps the event and sends it to everyone listening for its type; its id.
    qint64 publish(const QString &type, const QJsonObject &data);
    // A listener gets hello first, then the kept events after `since` (none when since < 0), then
    // every new event of its types (of every type when the list is empty). `key` is the id of the
    // key it listens with.
    void addWebSocket(WebSocket *socket, const QStringList &types, qint64 since,
                      const QString &key);
    void addStream(HttpExchange *exchange, const QStringList &types, qint64 since,
                   const QString &key);
    // Ends the streams of every key that is not in `keys` (one revoked, or no longer allowed to
    // read): a key that stops working stops a program listening with it, too.
    void keepOnly(const QSet<QString> &keys);
    // Follows a letter (or chat) a program sent: each change of its delivery state is an event.
    void track(const QString &id, bool chat, const QString &identity = {},
               const QString &peer = {});
    // Looks for what is new. It also looks by itself: on every change of the mailbox, and every
    // kPollMs while anyone listens.
    void check();
    int subscribers() const;
    // The newest event's id. Ids go on from the time the app started, in milliseconds, so that a
    // client's id from an earlier run of the app is older than every id of this one.
    qint64 lastId() const {
        return lastId_;
    }

  signals:
    void published(QJsonObject event);

  private:
    struct Event {
        qint64 id = 0;
        QString type;
        QByteArray json;
    };
    struct Listener {
        QPointer<WebSocket> socket;
        QPointer<HttpExchange> stream;
        QStringList types;
        QString key;
    };
    struct Followed {
        QString state, identity, peer;
    };
    // What a look has seen: the newest store time, and the ids stored within kSlackSeconds of it.
    struct Watch {
        qint64 mark = 0;
        QHash<QString, qint64> recent;
        void saw(const QString &id, qint64 stored);
        void prune();
    };
    Session &session_;
    ApiOps &ops_;
    bool active_ = false, scheduled_ = false, stamped_ = false;
    std::pair<quint64, qint64> stamp_; // the mailbox as the last look saw it
    bool unlocked_ = false;
    QString mailbox_; // the open mailbox last told, or empty
    qint64 lastId_;
    QList<Event> kept_;
    QList<Listener> listeners_;
    Watch letters_, chats_;
    QHash<QString, Followed> letterStates_, chatStates_;
    QStringList letterOrder_, chatOrder_;
    QTimer poll_, comment_;
    static void end(const Listener &listener, quint16 code, const QByteArray &reason);
    void schedule();
    void sessionState(bool tell);
    void prime();
    void forget();
    void lookLetters(bool tell);
    void lookChats(bool tell);
    void lookStates();
    void follow(bool chat, const QString &id, const Followed &state);
    void unfollow(bool chat, const QString &id);
    void listen(Listener listener, qint64 since);
    void send(const Listener &listener, const Event &event);
    void prune();
};
} // namespace bm
