// The client loop: a vault, a mailbox, the node's object store and the delivery engine, with the
// rules the desktop Session had, in std. The Qt veneer (src/session.cpp) keeps the QTimer, the
// QProcess and the signals and calls this.
#pragma once
#include <bmc/cache.h>
#include <bmc/delivery.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <bmc/records.h>
#include <bmc/vault.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bmc {
// What one step did, for the caller's status line.
struct StepReport {
    bool open = false;     // the mailbox is open
    bool upToDate = false; // no cached object is after the checkpoint, no group is catching up
    bool working = false;  // proof of work is being prepared
    bool pruned = false;   // retention removed objects this mailbox never read
    int64_t checkpoint = 0;
};

class Client {
    std::shared_ptr<Vault> vault_;
    std::shared_ptr<Mailbox> mailbox_;
    std::shared_ptr<Cache> cache_;
    std::shared_ptr<Delivery> delivery_;
    std::shared_ptr<Groups> groups_;
    std::string boundCacheId_;
    bool prunedUnread_ = false;

  public:
    Client(std::shared_ptr<Vault> vault, std::shared_ptr<Mailbox> mailbox, std::string root);
    Vault &vault() const {
        return *vault_;
    }
    Mailbox &mailbox() const {
        return *mailbox_;
    }
    Cache &cache() const {
        return *cache_;
    }
    Delivery &delivery() const {
        return *delivery_;
    }
    Groups &groups() const {
        return *groups_;
    }
    const std::shared_ptr<Vault> &vaultPtr() const {
        return vault_;
    }
    const std::shared_ptr<Mailbox> &mailboxPtr() const {
        return mailbox_;
    }
    // The mailbox records the cache it is bound to; a new id (the node recreated its store) binds
    // it again, so the scan starts over.
    void bindMailboxToCache();
    // One turn: bind, note pruned objects, scan with a time budget (512 objects, 150 ms), give the
    // groups their turn, tick the delivery engine. online false: nothing is offered to the relay.
    // caughtUp true: the program has caught up with the network. Without it, and while the node's
    // store has something that the scan has not read, nothing of a group goes out.
    StepReport step(int64_t now, bool online, bool caughtUp = false);
    // The chat and letter services, with the rules Session had. Each throws bmc::Error with the
    // English text the catalogue lists; the caller translates. sendChat returns the new id.
    std::string sendChat(const std::string &from, const std::string &peer, const std::string &body,
                         int64_t now);
    // A chat for a service, not for a person: from any address of the vault, a chan too (the
    // nicknames lookups go out from one), living ttlSeconds, at most a chat's day. The rest is
    // sendChat's.
    std::string sendServiceChat(const std::string &from, const std::string &peer,
                                const std::string &body, int64_t ttlSeconds, int64_t now);
    // A chat sent from the coordinator address of a group owned by this vault (for registering or
    // unregistering a group's +name with a nickbot). Never sends from a user identity.
    std::string sendCoordinatorChat(const std::string &group, const std::string &peer,
                                    const std::string &body, int64_t now);
    std::string chatState(const std::string &id) const;
    std::vector<ChatMessage> unreadChats(int limit) const;
    bool markChatMessageRead(const std::string &id);
    // Queues a draft as an outgoing letter; the recipient's key may already be kept, so the kept
    // broadcasts and keys are read again.
    void sendLetter(const std::string &id, int64_t now);
    // Saves and queues a broadcast with an explicit TTL (up to 28 days, used by Feed mini apps).
    std::string sendFeedBroadcast(const std::string &from, const std::string &subject,
                                  const std::string &body, int64_t ttlSeconds, int64_t now);
    // Listens for the broadcasts of a person the user deals with (Delivery::watchPerson). Nothing
    // is thrown: a person not watched is no reason to refuse what the user was doing.
    bool watchPerson(const std::string &address);
    // The same for the people the user dealt with before pending subscriptions: the address book,
    // the senders of the Inbox and the Archive, those written to (Sent) and the peers of chats; not
    // the vault's own addresses, nor one the user unsubscribed from. How many were made pending;
    // again, it makes none that it has made.
    int watchKnownPeople();
};
} // namespace bmc
