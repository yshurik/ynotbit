// The chats: one row per message, a sequence number per conversation, and the delivery records the
// network works through. This is src/chat_store.cpp of the previous release, character for
// character, plus the chat halves of outbox(), outgoing() and acknowledge() (mailbox.cpp).
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/error.h>
#include <bmc/mailbox.h>
#include <bmc/miniapp.h>
#include <bmc/miniapp_store.h>
#include <bmc/random.h>
#include <bmc/sqlite.h>
#include <bmc/text.h>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
// A chat outbox row: the delivery columns first, then the conversation it belongs to.
OutboxItem readChatOutgoing(Statement &s) {
    OutboxItem o;
    o.id = s.text(0);
    o.kind = "direct";
    o.state = s.text(2);
    o.error = s.text(3);
    o.objectHash = s.text(4);
    o.ackToken = s.blob(5);
    o.ackObject = s.blob(6);
    o.expires = s.number(7);
    o.nextAttempt = s.number(8);
    o.attempts = int(s.number(9));
    o.chat = true;
    const auto local = s.text(10), peer = s.text(11);
    o.message = {o.id,    local,       peer, {}, chatMessageBody(s.number(12), s.text(13)),
                 "Chats", s.number(14)};
    return o;
}
const char *kChatOutboxColumns =
    "o.id,'direct',o.state,o.error,o.object_hash,o.ack_token,o.ack_object,"
    "o.expires,o.next_attempt,o.attempts,m.local_address,m.peer_address,m.seqno,"
    "m.body,m.received FROM chat_outbox o JOIN chat_messages m ON m.id=o.id";

std::optional<MiniAppTrailer> miniAppTrailerOf(std::string_view body) {
    const auto trailer = splitBotTrailer(body);
    if (!trailer || trailer->id != kMiniAppTrailerId)
        return std::nullopt;
    return parseMiniAppTrailer(trailer->json);
}
} // namespace

std::vector<OutboxItem> Mailbox::outboxChats() const {
    // Chats stay in the mailbox for good, so those whose delivery is over (the terminal states
    // of delivery.cpp) are left out: every tick and every scanned pubkey walks this list.
    Statement chats(db_, (std::string("SELECT ") + kChatOutboxColumns +
                          " WHERE o.state NOT IN "
                          "('acknowledged','published','cancelled','failed','expired') "
                          "ORDER BY m.rowid")
                             .c_str());
    std::vector<OutboxItem> result;
    while (chats.row())
        result.push_back(readChatOutgoing(chats));
    return result;
}

std::optional<OutboxItem> Mailbox::outgoingChat(const std::string &id) const {
    Statement s(db_, (std::string("SELECT ") + kChatOutboxColumns + " WHERE o.id=?").c_str());
    s.text(1, id);
    if (!s.row())
        return {};
    return readChatOutgoing(s);
}

std::vector<std::string> Mailbox::chatAckIds(ByteView token) const {
    Statement s(db_, "SELECT id FROM chat_outbox WHERE ack_token=? AND state NOT IN "
                     "('cancelled','acknowledged')");
    s.blob(1, token);
    std::vector<std::string> ids;
    while (s.row())
        ids.push_back(s.text(0));
    return ids;
}

void Mailbox::storeRouted(const std::string &id, const std::string &sender,
                          const std::string &recipient, const std::string &subject,
                          const std::string &body, int64_t c, const std::string &folder,
                          int64_t expires, const std::string &objectHash,
                          const std::string &signedId) {
    ChatPayload payload;
    const auto parsed =
        folder == "Inbox" ? parseChatMessage(subject, body, &payload) : ChatParseResult::Letter;
    if (parsed == ChatParseResult::Chat) {
        storeChat(id, sender, recipient, payload.seqno, payload.body, expires);
        if (c >= 0)
            advance(c);
    } else if (parsed == ChatParseResult::InvalidChat) {
        refuseChat(id, sender, recipient, "invalid",
                   "it is marked as a chat but is not a well-formed one");
        if (c >= 0)
            advance(c);
    } else if (folder == "Broadcasts") {
        const auto ma = miniAppTrailerOf(body);
        if (ma && ma->kind == MiniAppTrailerKind::Package) {
            if (const auto pkg = parseAppPackage(ma->pkgZip)) {
                MiniAppStore miniApps(*this);
                if (!miniApps.isFeedAppRemoved(sender, pkg.package->manifest.id)) {
                    const int64_t expiry = expires > 0 ? expires : (now() + kMiniAppFeedTtlSeconds);
                    const int64_t sentTime = expiry - kMiniAppFeedTtlSeconds;
                    const std::string instId = feedInstanceId(sender, pkg.package->manifest.id);
                    const auto existing = miniApps.instanceById(instId);
                    if (!existing) {
                        store(id, sender, recipient, subject, body, c, folder, objectHash,
                              signedId);
                        miniApps.registerFeedPackage(sender, id, sentTime, false, *pkg.package,
                                                     false);
                    } else {
                        const auto reg = miniApps.registerFeedPackage(
                            sender, existing->messageId, sentTime, existing->outgoing, *pkg.package,
                            existing->republishEnabled);
                        if (reg.codeUpdated && !existing->messageId.empty()) {
                            Statement touch(
                                db_,
                                "UPDATE messages SET received=MAX(received,?),subject=?,body=?,"
                                "unread=CASE WHEN ?<>0 THEN 1 ELSE unread END "
                                "WHERE hash=? AND folder='Broadcasts'");
                            touch.number(1, now());
                            touch.text(2, subject);
                            touch.text(3, body);
                            touch.number(4, existing->outgoing ? 0 : 1);
                            touch.text(5, existing->messageId);
                            touch.row();
                        }
                        if (c >= 0)
                            advance(c);
                    }
                    return;
                }
            }
        } else if (ma && ma->kind == MiniAppTrailerKind::Update &&
                   isValidMiniAppId(ma->instanceId)) {
            MiniAppStore miniApps(*this);
            if (!miniApps.isFeedAppRemoved(sender, ma->instanceId)) {
                const int64_t expiry = expires > 0 ? expires : (now() + kMiniAppFeedTtlSeconds);
                const int64_t sentTime = expiry - kMiniAppFeedTtlSeconds;
                const std::string contentHash = miniAppContentHash(sender, "", body, expiry);
                const auto ingested =
                    miniApps.ingestFeedUpdate(sender, ma->instanceId, contentHash, sentTime, expiry,
                                              ma->payloadJson, false, ma->snapshot);
                if (ingested.accepted && ingested.instancePresent) {
                    if (const auto inst =
                            miniApps.instanceById(feedInstanceId(sender, ma->instanceId))) {
                        if (!inst->messageId.empty()) {
                            Statement touch(db_, "UPDATE messages SET received=MAX(received,?),"
                                                 "unread=CASE WHEN ?<>0 THEN 1 ELSE unread END "
                                                 "WHERE hash=? AND folder='Broadcasts'");
                            touch.number(1, now());
                            touch.number(2, (!inst->opened && !inst->outgoing) ? 1 : 0);
                            touch.text(3, inst->messageId);
                            touch.row();
                        }
                    }
                }
                if (c >= 0)
                    advance(c);
                return;
            }
        }
        store(id, sender, recipient, subject, body, c, folder, objectHash, signedId);
    } else {
        store(id, sender, recipient, subject, body, c, folder, objectHash, signedId);
    }
}

std::string Mailbox::queueChat(const std::string &local, const std::string &peer,
                               const std::string &body, int64_t expires) {
    const auto time = now();
    require(!(local.empty() || peer.empty() || text::trim(body).empty() || !chatFits(body) ||
              expires <= time || expires > time + kChatTtlSeconds),
            "Invalid chat message or expiry");
    Transaction t(db_);
    // The sender's clock in milliseconds, kept increasing within a conversation. Not a
    // count from 1: a restored mailbox has lost its counters, and the peer still holds
    // the numbers sent before, so a count would send ones it drops as repeats.
    int64_t seq = nowMillis();
    {
        Statement previous(
            db_, "SELECT last_seq FROM chat_sequences WHERE local_address=? AND peer_address=?");
        previous.text(1, local);
        previous.text(2, peer);
        if (previous.row())
            seq = std::max(seq, previous.number(0) + 1);
    }
    const auto id = "chat-" + uuid();
    Statement counter(
        db_, "INSERT INTO chat_sequences(local_address,peer_address,last_seq) VALUES(?,?,?) "
             "ON CONFLICT(local_address,peer_address) DO UPDATE SET last_seq=excluded.last_seq");
    counter.text(1, local);
    counter.text(2, peer);
    counter.number(3, seq);
    counter.row();
    Statement message(
        db_,
        "INSERT INTO "
        "chat_messages(id,local_address,peer_address,direction,seqno,body,received,expires,state) "
        "VALUES(?,?,?,'out',?,?,?,?,'queued')");
    message.text(1, id);
    message.text(2, local);
    message.text(3, peer);
    message.number(4, seq);
    message.text(5, body);
    message.number(6, time);
    message.number(7, expires);
    message.row();
    Statement delivery(db_, "INSERT INTO chat_outbox(id,state,expires) VALUES(?,'queued',?)");
    delivery.text(1, id);
    delivery.number(2, expires);
    delivery.row();
    t.commit();
    return id;
}

void Mailbox::refuseChat(const std::string &id, const std::string &sender,
                         const std::string &recipient, const char *reason, std::string detail) {
    if (chatRefusals_.size() >= kMaxChatRefusals) {
        ++chatRefusalsOmitted_;
        return;
    }
    chatRefusals_.push_back({id, sender, recipient, reason, std::move(detail)});
}

ChatRefusals Mailbox::takeChatRefusals() {
    ChatRefusals taken{std::move(chatRefusals_), chatRefusalsOmitted_};
    chatRefusals_.clear();
    chatRefusalsOmitted_ = 0;
    return taken;
}

// A chat the mailbox is given is kept, or it is refused and the refusal is kept for
// takeChatRefusals(): nothing goes without a trace. There is no bound on how far ahead an expiry
// may be. The expiry is the sender's clock plus a day, and a clock that runs a few minutes fast is
// no fault of the message (it once cost a person their nickname: the mailbox of the nickbot dropped
// their request for being five minutes too far ahead, and said nothing). The network has its own
// bound for the objects it carries, and the mailbox keeps the chat as the one who wrote it.
void Mailbox::storeChat(const std::string &id, const std::string &sender,
                        const std::string &recipient, int64_t seqno, const std::string &body,
                        int64_t expires, bool outgoing) {
    const auto time = now();
    if (id.empty() || sender.empty() || recipient.empty())
        return refuseChat(id, sender, recipient, "invalid", "the chat has no id or no address");
    if (seqno <= 0)
        return refuseChat(id, sender, recipient, "invalid", "the chat has no sequence number");
    if (text::trim(body).empty())
        return refuseChat(id, sender, recipient, "invalid", "the chat has no text");
    if (expires <= time)
        return refuseChat(id, sender, recipient, "expired",
                          "its network object had expired " + std::to_string(time - expires) +
                              " s before it was read");
    const auto local = outgoing ? sender : recipient, peer = outgoing ? recipient : sender;
    const char *direction = outgoing ? "out" : "in";
    // Incoming mini-app updates live with their instance (miniapp_updates), never as chat bubbles.
    const auto miniApp = miniAppTrailerOf(body);
    if (miniApp && miniApp->kind == MiniAppTrailerKind::Update) {
        if (miniApp->payloadJson.size() <= kMiniAppMaxChatUpdateBytes) {
            const auto contentHash = miniAppContentHash(sender, recipient, body, expires);
            MiniAppStore(*this).ingestUpdate(local, peer, miniApp->instanceId, contentHash, sender,
                                             outgoing, expires - kChatTtlSeconds, expires,
                                             miniApp->payloadJson, miniApp->snapshot);
        }
        return;
    }
    Statement s(db_, "INSERT OR IGNORE INTO "
                     "chat_messages(id,local_address,peer_address,direction,seqno,body,received,"
                     "expires,state,unread) "
                     "VALUES(?,?,?, ?,?,?,?,?,'received',?)");
    s.text(1, id);
    s.text(2, local);
    s.text(3, peer);
    s.text(4, direction);
    s.number(5, seqno);
    s.text(6, body);
    s.number(7, time);
    s.number(8, expires);
    s.number(9, outgoing ? 0 : 1);
    s.row();
    if (sqlite3_changes(db_) > 0) {
        if (miniApp && miniApp->kind == MiniAppTrailerKind::Package) {
            if (const auto parsed = parseAppPackage(miniApp->pkgZip)) {
                const auto instId = miniAppContentHash(sender, recipient, body, expires);
                MiniAppStore(*this).registerPackage(local, peer, id, instId, sender,
                                                    expires - kChatTtlSeconds, outgoing,
                                                    *parsed.package);
            }
        }
        if (!outgoing) {
            ++incomingChats_;
            noteArrival(sender);
        }
        return;
    }
    // Not inserted: this very chat is here (an object read again), or the same text came under
    // another id (sent again), or its number in the conversation holds a different text. Only the
    // last is a refusal.
    Statement held(db_, "SELECT id,body FROM chat_messages WHERE id=? OR (local_address=? AND "
                        "peer_address=? AND direction=? AND seqno=?)");
    held.text(1, id);
    held.text(2, local);
    held.text(3, peer);
    held.text(4, direction);
    held.number(5, seqno);
    while (held.row())
        if (held.text(0) == id || held.text(1) == body)
            return;
    refuseChat(id, sender, recipient, "conflict",
               "number " + std::to_string(seqno) + " of this conversation holds another text");
}

ImportCounts Mailbox::importChats(const std::vector<ImportedChat> &chats) {
    ImportCounts counts;
    for (const auto &c : chats)
        if (c.id.empty() || c.local.empty() || c.peer.empty() || c.seqno <= 0 ||
            text::isBlank(c.body))
            throw Error(Code::Argument,
                        "A chat message to import needs an id, both addresses, a number and text");
    if (chats.empty())
        return counts;
    Transaction t(db_);
    {
        // The conversation holds one message per number (a unique key), so a message that the
        // scan stored under another id is passed over as well.
        Statement insert(db_, "INSERT OR IGNORE INTO "
                              "chat_messages(id,local_address,peer_address,direction,seqno,body,"
                              "received,expires,state,unread) "
                              "VALUES(?,?,?,'in',?,?,?,?,'received',?)");
        for (const auto &c : chats) {
            insert.reset();
            insert.text(1, c.id);
            insert.text(2, c.local);
            insert.text(3, c.peer);
            insert.number(4, c.seqno);
            insert.text(5, c.body);
            insert.number(6, c.received);
            // The network's copy lived for a day; this one is kept for good, so what its sender
            // would have set is only a record.
            insert.number(7, c.received + kChatTtlSeconds);
            insert.number(8, c.unread ? 1 : 0);
            insert.row();
            ++(sqlite3_changes(db_) == 0 ? counts.present : counts.added);
        }
    }
    t.commit();
    return counts;
}

std::vector<ChatMessage> Mailbox::chatMessages(const std::string &local, const std::string &peer,
                                               int limit, bool *more) const {
    std::vector<ChatMessage> result;
    // A window is the newest visible messages (outgoing mini-app updates travel through
    // chat_outbox, so they are skipped here), read newest first off the conversation's index.
    Statement s(db_, "SELECT id,local_address,peer_address,direction,seqno,body,received,expires,"
                     "state FROM chat_messages WHERE local_address=? AND peer_address=? "
                     "ORDER BY received DESC,rowid DESC");
    s.text(1, local);
    s.text(2, peer);
    bool hasMore = false;
    while (s.row()) {
        const auto body = s.text(5);
        if (const auto ma = miniAppTrailerOf(body); ma && ma->kind == MiniAppTrailerKind::Update)
            continue;
        if (limit > 0 && int(result.size()) >= limit) {
            hasMore = true;
            break;
        }
        result.push_back(ChatMessage{s.text(0), s.text(1), s.text(2), body, s.text(8), s.number(4),
                                     s.number(6), s.number(7), s.text(3) == "out"});
    }
    if (more)
        *more = hasMore;
    std::reverse(result.begin(), result.end());
    return result;
}

std::vector<ChatSummary> Mailbox::chatSummaries() const {
    std::vector<ChatSummary> result;
    Statement s(db_, "SELECT m.local_address,m.peer_address,m.body,m.state,m.received,m.direction,"
                     "(SELECT COUNT(*) FROM chat_messages u WHERE u.local_address=m.local_address "
                     "AND u.peer_address=m.peer_address AND u.direction='in' AND u.unread=1) "
                     "FROM chat_messages m WHERE m.rowid=(SELECT l.rowid FROM "
                     "chat_messages l WHERE l.local_address=m.local_address AND "
                     "l.peer_address=m.peer_address "
                     "ORDER BY l.received DESC,l.rowid DESC LIMIT 1) "
                     "ORDER BY m.received DESC,m.rowid DESC");
    while (s.row())
        result.push_back(ChatSummary{s.text(0), s.text(1), s.text(2), s.text(3), s.number(4),
                                     s.text(5) == "out", int(s.number(6))});
    return result;
}

int Mailbox::chatUnread() const {
    Statement s(db_, "SELECT COUNT(*) FROM chat_messages WHERE direction='in' AND unread=1");
    return s.row() ? int(s.number(0)) : 0;
}

int Mailbox::markChatRead(const std::string &local, const std::string &peer) {
    Statement s(db_, "UPDATE chat_messages SET unread=0 WHERE local_address=? AND peer_address=? "
                     "AND direction='in' AND unread=1");
    s.text(1, local);
    s.text(2, peer);
    s.row();
    return sqlite3_changes(db_);
}

std::vector<ChatMessage> Mailbox::unreadChats(int limit) const {
    std::vector<ChatMessage> result;
    // The partial index chat_unread holds exactly these rows, in this order.
    Statement s(db_,
                "SELECT id,local_address,peer_address,direction,seqno,body,received,expires,state "
                "FROM chat_messages WHERE direction='in' AND unread=1 "
                "ORDER BY received,rowid LIMIT ?");
    s.number(1, std::max(1, limit));
    while (s.row())
        result.push_back(ChatMessage{s.text(0), s.text(1), s.text(2), s.text(5), s.text(8),
                                     s.number(4), s.number(6), s.number(7), s.text(3) == "out"});
    return result;
}

std::string Mailbox::chatState(const std::string &id) const {
    Statement s(db_, "SELECT state FROM chat_messages WHERE id=?");
    s.text(1, id);
    return s.row() ? s.text(0) : std::string();
}

bool Mailbox::markChatMessageRead(const std::string &id) {
    Statement s(db_,
                "UPDATE chat_messages SET unread=0 WHERE id=? AND direction='in' AND unread=1");
    s.text(1, id);
    s.row();
    return sqlite3_changes(db_) > 0;
}

bool Mailbox::deleteChatMessage(const std::string &id) {
    Transaction t(db_);
    MiniAppStore(*this).deleteByMessageId(id);
    Statement s(db_, "DELETE FROM chat_messages WHERE id=?");
    s.text(1, id);
    s.row();
    const bool deleted = sqlite3_changes(db_) > 0;
    t.commit();
    return deleted;
}

void Mailbox::endChatDeliveries(int64_t time) {
    Statement jobs(
        db_,
        "DELETE FROM network_jobs WHERE owner IN (SELECT id FROM chat_messages WHERE expires<=?)");
    jobs.number(1, time);
    jobs.row();
}
} // namespace bmc
