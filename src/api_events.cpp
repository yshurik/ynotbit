#include "api_events.h"
#include "api_ops.h"
#include "http_server.h"
#include "session.h"
#include "websocket.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <utility>

namespace bm {
namespace {
constexpr int kPage = 20;       // rows read at a time, newest first
constexpr int kScanned = 1000;  // rows of one folder looked at, at most, in one look
constexpr int kChatWindow = 50; // newest messages of a conversation looked at
constexpr const char *kLetterFolders[] = {"Inbox", "Channels", "Broadcasts"};
// Delivery that is over for good. Failed, expired and cancelled letters can still be tried again.
bool finished(const QString &state) {
    return state == "acknowledged" || state == "published";
}
bool chatFinished(const QString &state) {
    return finished(state) || state == "failed" || state == "expired" || state == "cancelled";
}
qint64 storedAt(const QVariantMap &row) {
    return row.value("storedAt").toLongLong();
}
} // namespace

const QStringList &ApiEvents::types() {
    static const QStringList all{"message.received", "message.state",   "chat.received",
                                 "chat.state",       "vault.locked",    "vault.unlocked",
                                 "mailbox.opened",   "mailbox.closed",  "nickname.lookup"};
    return all;
}
QStringList ApiEvents::parseTypes(const QString &list) {
    QStringList out;
    for (const auto &part : list.split(',', Qt::SkipEmptyParts)) {
        const auto name = part.trimmed();
        if (name.isEmpty())
            continue;
        if (!types().contains(name))
            throw ApiFailure(400, "bad_request", "There is no event type \"" + name + "\"");
        if (!out.contains(name))
            out << name;
    }
    return out;
}

void ApiEvents::Watch::saw(const QString &id, qint64 stored) {
    recent.insert(id, stored);
    mark = qMax(mark, stored);
}
void ApiEvents::Watch::prune() {
    for (auto it = recent.begin(); it != recent.end();)
        it = it.value() < mark - kSlackSeconds ? recent.erase(it) : std::next(it);
}

ApiEvents::ApiEvents(Session &session, ApiOps &ops, QObject *parent)
    : QObject(parent), session_(session), ops_(ops),
      lastId_(QDateTime::currentMSecsSinceEpoch()) {
    // Whatever changes in the app may be news: a look is made once the change is over. (The app
    // says it changed on each of its ticks, so the looks also go on by themselves.)
    for (const auto signal : {&Session::changed, &Session::messagesChanged, &Session::incomingLetter,
                              &Session::incomingChat, &Session::locked,
                              &Session::aboutToCloseMailbox})
        connect(&session, signal, this, &ApiEvents::schedule);
    connect(&ops, &ApiOps::lookupAnswered, this, [this](const QJsonObject &answer) {
        if (active_)
            publish("nickname.lookup", answer);
    });
    poll_.setInterval(kPollMs);
    connect(&poll_, &QTimer::timeout, this, &ApiEvents::check);
    comment_.setInterval(kCommentMs);
    connect(&comment_, &QTimer::timeout, this, [this] {
        for (const auto &l : std::as_const(listeners_))
            if (l.stream)
                l.stream->sendComment({});
    });
}

void ApiEvents::setActive(bool active) {
    if (active == active_)
        return;
    active_ = active;
    if (active) {
        unlocked_ = false;
        mailbox_.clear();
        try {
            sessionState(false); // the starting point
        } catch (const std::exception &) {
        }
    } else {
        // The REST API is off (or the server closed): its streams end, though the server may go
        // on listening for assistants. What was followed is followed again from the next start.
        for (const auto &l : std::as_const(listeners_))
            end(l, 1001, "The REST API is off");
        listeners_.clear();
        forget();
        mailbox_.clear();
    }
    prune();
}

void ApiEvents::schedule() {
    if (!active_ || scheduled_)
        return;
    scheduled_ = true;
    QTimer::singleShot(0, this, &ApiEvents::check);
}

void ApiEvents::check() {
    scheduled_ = false;
    if (!active_)
        return;
    try {
        sessionState(true);
        if (mailbox_.isEmpty())
            return;
        // The app ticks every 750 ms: most looks would find the mailbox as it was.
        const auto stamp = session_.mailboxStamp();
        if (stamped_ && stamp == stamp_)
            return;
        lookLetters(true);
        lookChats(true);
        lookStates();
        stamp_ = stamp;
        stamped_ = true;
    } catch (const std::exception &) {
        // A mailbox that cannot be read now is looked at again on its next change.
    }
}

// The vault and the mailbox as they are now against how they were last told: a mailbox that
// closes is told before the vault that locks, one that opens after the vault that unlocks.
void ApiEvents::sessionState(bool tell) {
    const bool unlocked = session_.unlocked();
    const QString mailbox = unlocked && session_.mailboxOpen() ? session_.mailPath() : QString();
    if (mailbox != mailbox_ && !mailbox_.isEmpty()) {
        forget();
        if (tell)
            publish("mailbox.closed", {{"name", QFileInfo(mailbox_).fileName()}});
    }
    if (unlocked != unlocked_ && tell)
        publish(unlocked ? "vault.unlocked" : "vault.locked", {});
    const bool opened = mailbox != mailbox_ && !mailbox.isEmpty();
    unlocked_ = unlocked;
    mailbox_ = mailbox;
    if (opened) {
        prime();
        if (tell)
            publish("mailbox.opened", {{"name", QFileInfo(mailbox).fileName()}});
    }
}

// What an opened mailbox holds is the starting point: its newest letters and chats are seen, and
// the letters waiting in its Outbox are followed from the state they are in.
void ApiEvents::prime() {
    forget();
    stamp_ = session_.mailboxStamp();
    stamped_ = true;
    for (const auto folder : kLetterFolders)
        for (const auto &v : session_.messagePage(folder, {}, 0, 1))
            letters_.mark = qMax(letters_.mark, storedAt(v.toMap()));
    for (const auto &v : session_.chatConversations())
        chats_.mark = qMax(chats_.mark, v.toMap().value("received").toLongLong());
    lookLetters(false);
    lookChats(false);
    lookStates();
}
void ApiEvents::forget() {
    stamped_ = false;
    letters_ = {};
    chats_ = {};
    letterStates_.clear();
    chatStates_.clear();
    letterOrder_.clear();
    chatOrder_.clear();
}

// Letters stored since the last look, oldest first. The lists are by store time, newest first,
// so a folder is read until a letter older than the last look's newest (less the slack).
void ApiEvents::lookLetters(bool tell) {
    const qint64 floor = letters_.mark - kSlackSeconds;
    QList<QVariantMap> found;
    for (const auto folder : kLetterFolders) {
        QList<QVariantMap> newest;
        for (int offset = 0; offset < kScanned; offset += kPage) {
            const auto rows = session_.messagePage(folder, {}, offset, kPage);
            bool older = false;
            for (const auto &v : rows) {
                const auto m = v.toMap();
                if (storedAt(m) < floor) {
                    older = true;
                    break;
                }
                if (!letters_.recent.contains(m.value("hash").toString()))
                    newest << m;
            }
            if (older || rows.size() < kPage)
                break;
        }
        std::reverse(newest.begin(), newest.end());
        found << newest;
    }
    std::stable_sort(found.begin(), found.end(), [](const QVariantMap &a, const QVariantMap &b) {
        return storedAt(a) < storedAt(b);
    });
    for (const auto &m : std::as_const(found)) {
        letters_.saw(m.value("hash").toString(), storedAt(m));
        if (tell)
            publish("message.received", ops_.row(m));
    }
    letters_.prune();
}

// Chat messages stored since the last look: the peer's are news, ours are followed.
void ApiEvents::lookChats(bool tell) {
    const qint64 floor = chats_.mark - kSlackSeconds;
    struct Found {
        QString identity, peer, peerName;
        QVariantMap message;
    };
    QList<Found> found;
    for (const auto &c : session_.chatConversations()) {
        const auto conversation = c.toMap();
        if (conversation.value("received").toLongLong() < floor)
            continue;
        const auto local = conversation.value("local").toString();
        const auto peer = conversation.value("address").toString();
        for (const auto &v : session_.chatMessages(local, peer, kChatWindow)) {
            const auto m = v.toMap();
            if (m.value("received").toLongLong() >= floor &&
                !chats_.recent.contains(m.value("id").toString()))
                found << Found{local, peer, conversation.value("label").toString(), m};
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Found &a, const Found &b) {
        return a.message.value("received").toLongLong() < b.message.value("received").toLongLong();
    });
    for (const auto &f : std::as_const(found)) {
        const auto id = f.message.value("id").toString();
        chats_.saw(id, f.message.value("received").toLongLong());
        if (f.message.value("outgoing").toBool()) {
            const auto state = f.message.value("state").toString();
            if (!chatFinished(state) && !chatStates_.contains(id))
                follow(true, id, {state, f.identity, f.peer});
        } else if (tell) {
            auto data = ApiOps::chatMessage(f.message);
            data["identity"] = f.identity;
            data["peer"] = f.peer;
            data["peer_name"] = f.peerName;
            publish("chat.received", data);
        }
    }
    chats_.prune();
}

// The delivery states of the letters waiting in the Outbox and of those followed since they left
// it, and of the chats followed: each change is an event.
void ApiEvents::lookStates() {
    QHash<QString, QVariantMap> rows;
    for (const auto &v : session_.messagePage("Outbox", {}, 0, 2 * ApiOps::kMaxOutbox)) {
        const auto m = v.toMap();
        rows.insert(m.value("hash").toString(), m);
    }
    QStringList away;
    for (auto it = letterStates_.cbegin(); it != letterStates_.cend(); ++it)
        if (!rows.contains(it.key()))
            away << it.key();
    if (!away.isEmpty()) {
        const auto more = session_.messageRows(away);
        for (auto it = more.cbegin(); it != more.cend(); ++it)
            rows.insert(it.key(), it.value());
        for (const auto &id : std::as_const(away))
            if (!more.contains(id))
                unfollow(false, id); // deleted
    }
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto state = it.value().value("state").toString();
        const auto followed = letterStates_.find(it.key());
        if (followed == letterStates_.end()) {
            if (!finished(state))
                follow(false, it.key(), {state, {}, {}});
            continue;
        }
        if (followed->state != state) {
            auto data = ops_.row(it.value());
            data["previous_state"] = followed->state;
            followed->state = state;
            publish("message.state", data);
        }
        if (finished(state))
            unfollow(false, it.key());
    }
    for (const auto &id : QStringList(chatOrder_)) {
        const auto state = session_.chatState(id);
        auto followed = chatStates_.value(id);
        if (state.isEmpty()) {
            unfollow(true, id);
            continue;
        }
        if (followed.state != state) {
            publish("chat.state", {{"id", id},
                                   {"identity", followed.identity},
                                   {"peer", followed.peer},
                                   {"state", state},
                                   {"previous_state", followed.state}});
            followed.state = state;
            chatStates_.insert(id, followed);
        }
        if (chatFinished(state))
            unfollow(true, id);
    }
}

void ApiEvents::track(const QString &id, bool chat, const QString &identity, const QString &peer) {
    if (!active_ || id.isEmpty() || (chat ? chatStates_ : letterStates_).contains(id))
        return;
    try {
        const auto state = chat ? session_.chatState(id)
                                : session_.messageRows({id}).value(id).value("state").toString();
        if (!state.isEmpty())
            follow(chat, id, {state, identity, peer});
    } catch (const std::exception &) {
    }
}
void ApiEvents::follow(bool chat, const QString &id, const Followed &state) {
    auto &states = chat ? chatStates_ : letterStates_;
    auto &order = chat ? chatOrder_ : letterOrder_;
    if (!states.contains(id))
        order << id;
    states.insert(id, state);
    while (order.size() > kFollowed)
        states.remove(order.takeFirst());
}
void ApiEvents::unfollow(bool chat, const QString &id) {
    (chat ? chatStates_ : letterStates_).remove(id);
    (chat ? chatOrder_ : letterOrder_).removeOne(id);
}

qint64 ApiEvents::publish(const QString &type, const QJsonObject &data) {
    const QJsonObject envelope{{"id", ++lastId_},
                               {"type", type},
                               {"time", ApiOps::isoTime(QDateTime::currentSecsSinceEpoch())},
                               {"data", data}};
    const Event event{lastId_, type, QJsonDocument(envelope).toJson(QJsonDocument::Compact)};
    kept_ << event;
    while (kept_.size() > kKept)
        kept_.removeFirst();
    for (const auto &l : std::as_const(listeners_))
        send(l, event);
    emit published(envelope);
    return event.id;
}
void ApiEvents::send(const Listener &listener, const Event &event) {
    if (!listener.types.isEmpty() && !listener.types.contains(event.type))
        return;
    if (listener.socket)
        listener.socket->sendText(event.json);
    else if (listener.stream)
        listener.stream->sendEvent(event.json, QByteArray::number(event.id));
}

void ApiEvents::addWebSocket(WebSocket *socket, const QStringList &types, qint64 since,
                             const QString &key) {
    Listener l;
    l.socket = socket;
    l.types = types;
    l.key = key;
    connect(socket, &WebSocket::closed, this, &ApiEvents::prune, Qt::QueuedConnection);
    connect(socket, &QObject::destroyed, this, &ApiEvents::prune, Qt::QueuedConnection);
    listen(l, since);
}
void ApiEvents::addStream(HttpExchange *exchange, const QStringList &types, qint64 since,
                          const QString &key) {
    if (!exchange->startEvents())
        return;
    Listener l;
    l.stream = exchange;
    l.types = types;
    l.key = key;
    connect(exchange, &HttpExchange::closed, this, &ApiEvents::prune, Qt::QueuedConnection);
    connect(exchange, &QObject::destroyed, this, &ApiEvents::prune, Qt::QueuedConnection);
    listen(l, since);
}
// hello, then what the listener missed since `since`, as far as it is kept. A since older than
// the oldest kept event (or one this run of the app never gave) is told as missed: the client
// should read again what it needs.
void ApiEvents::listen(Listener listener, qint64 since) {
    QList<Event> replay;
    bool missed = false;
    if (since >= 0) {
        missed = since > lastId_ ||
                 (since < lastId_ && (kept_.isEmpty() || since < kept_.first().id - 1));
        for (const auto &e : std::as_const(kept_))
            if (e.id > since && (listener.types.isEmpty() || listener.types.contains(e.type)))
                replay << e;
    }
    QJsonObject data{
        {"app", QJsonObject{{"name", "ynotbit"},
                            {"version", QCoreApplication::applicationVersion()}}},
        {"types", QJsonArray::fromStringList(listener.types.isEmpty() ? types() : listener.types)},
        {"replayed", int(replay.size())},
        {"missed", missed},
        {"vault", QJsonObject{{"unlocked", session_.unlocked()}}},
        {"mailbox", QJsonObject{{"open", session_.unlocked() && session_.mailboxOpen()}}}};
    const QJsonObject hello{{"id", lastId_},
                            {"type", "hello"},
                            {"time", ApiOps::isoTime(QDateTime::currentSecsSinceEpoch())},
                            {"data", data}};
    const Event first{lastId_, "hello", QJsonDocument(hello).toJson(QJsonDocument::Compact)};
    const auto all = listener.types;
    listener.types.clear(); // hello goes to everyone
    send(listener, first);
    listener.types = all;
    for (const auto &e : std::as_const(replay))
        send(listener, e);
    listeners_ << listener;
    prune();
    // A listener means looking often; one may have come while the app had not looked yet.
    schedule();
}

void ApiEvents::keepOnly(const QSet<QString> &keys) {
    const auto unwanted = [&](const Listener &l) { return !keys.contains(l.key); };
    if (std::none_of(listeners_.cbegin(), listeners_.cend(), unwanted))
        return;
    for (const auto &l : std::as_const(listeners_))
        if (unwanted(l))
            end(l, 1008, "This key may no longer listen");
    listeners_.removeIf(unwanted);
    prune();
}
// A WebSocket gets a Close frame with the code; an event stream, which has none, ends.
void ApiEvents::end(const Listener &listener, quint16 code, const QByteArray &reason) {
    if (listener.socket)
        listener.socket->close(code, reason);
    else if (listener.stream)
        listener.stream->finishEvents();
}

void ApiEvents::prune() {
    listeners_.erase(std::remove_if(listeners_.begin(), listeners_.end(),
                                    [](const Listener &l) {
                                        return l.socket ? !l.socket->isOpen()
                                                        : !l.stream || !l.stream->connected();
                                    }),
                     listeners_.end());
    const bool streams = std::any_of(listeners_.cbegin(), listeners_.cend(),
                                     [](const Listener &l) { return !l.stream.isNull(); });
    if (active_ && !listeners_.isEmpty())
        poll_.start();
    else
        poll_.stop();
    if (active_ && streams)
        comment_.start();
    else
        comment_.stop();
}
int ApiEvents::subscribers() const {
    return int(std::count_if(listeners_.cbegin(), listeners_.cend(), [](const Listener &l) {
        return l.socket ? l.socket->isOpen() : l.stream && l.stream->connected();
    }));
}
} // namespace bm
