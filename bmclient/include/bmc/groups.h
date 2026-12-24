// The groups of a mailbox, read (docs/groups.md). What is in memory follows from what the mailbox
// has and is made again from it, so nothing is lost with it.
#pragma once
#include <bmc/bytes.h>
#include <bmc/cache.h>
#include <bmc/group_book.h>
#include <bmc/group_state.h>
#include <bmc/group_store.h>
#include <bmc/reading_note.h>
#include <bmc/wire.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace bmc {
class Mailbox;
class Vault;

class Groups {
  public:
    struct Group {
        std::string address; // of its coordinator
        std::string me;      // the identity that takes part; empty: only reads
        std::string title;   // the first that was stored here, and the only one shown
        std::shared_ptr<const group::State> state; // the newest listed one; null until one has come
        bool receives = false;                     // the newest state is listed
        bool catchingUp = false; // something that the scan has passed is still looked through
        group::Book book;        // these two are empty while `state` is null
        group::Settled settled;
    };

    explicit Groups(std::string root);
    // Starts to read a group; what the node has kept is looked through too. false: it is open
    // already. Throws Error(Argument) for what is no address.
    bool open(Mailbox &mailbox, const std::string &address, const std::string &me, int64_t now);
    // Valid until the next call of anything here. nullptr: no such group is open.
    const Group *find(Mailbox &mailbox, const Vault &vault, const std::string &address);
    // Drops all keys and lists from memory: for a mailbox that was closed and a vault that is
    // locked.
    void forget();
    // Whether something that the scan has passed is still looked through for any group.
    bool catchingUp() const;

  private:
    // A group as it is kept in memory.
    struct Entry {
        Group group;
        Bytes tag;               // of its coordinator's broadcasts
        GroupPass pass, letters; // as in its row (group_store.h)
    };
    // A state that was read and is not stored yet.
    struct Waiting {
        std::string address;   // of the group
        int64_t published = 0; // P of docs/groups.md
        group::State state;
        Bytes object;
    };

    std::string root_;
    std::map<std::string, Entry> entries_; // by address
    std::set<std::string> skipped_;        // objects that ended the program once
    std::unique_ptr<ReadingNote> note_;    // of the mailbox opened as `noted_`
    uint64_t noted_ = 0;
    uint64_t loaded_ = 0; // timesOpened() of the mailbox that memory follows; 0: of none

    // Whether something that the scan has passed is still looked through for a group.
    static bool stillReading(const GroupStore &store, const std::string &address,
                             const GroupPass &pass, const GroupPass &letters);
    // Makes what is in memory, if it is not that of this mailbox already.
    void load(Mailbox &mailbox);
    // The group anew from its rows.
    void remake(const GroupStore &store, Entry &entry);
    // The note of the mailbox that is open. When a new one is made, what the last run was reading
    // is skipped from then on.
    ReadingNote &note(Mailbox &mailbox, int64_t now);
    // The group whose coordinator sent the broadcast, as far as its tag tells.
    Entry *ofBroadcast(ByteView object);

  public:
    // One call of Delivery::scan(). Made ahead of its batch, because what is written here on the
    // way in has to stay when the batch does not.
    class Reading {
      public:
        Reading(Groups &groups, Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now);
        ~Reading(); // after an exception the batch rolls back, so forget()
        Reading(const Reading &) = delete;
        Reading &operator=(const Reading &) = delete;
        // Whether the object was one of a group, and so nobody else's.
        bool broadcast(const CachedObject &object, const ObjectHeader &header);
        // Works in what was given since the last time. How many messages were stored.
        int settle();
        // A slice of what the scan had passed before a group or a key came.
        int catchUp(int budgetMs = 50);

      private:
        Groups &groups_;
        Cache &cache_;
        Mailbox &mailbox_;
        const Vault &vault_;
        const int64_t now_;
        const int exceptions_; // std::uncaught_exceptions() when it was made
        std::vector<Waiting> waiting_;
        size_t waitingBytes_ = 0;
        int64_t reached_ = 0; // the highest sequence that was given to broadcast()

        // Stores what waits, and what follows from it.
        void takeIn();
        // Stores a state with what it brings. Whether anything of the group has changed.
        bool keep(GroupStore &store, Group &shown, Waiting &waiting, int64_t passed);
    };
};
} // namespace bmc
