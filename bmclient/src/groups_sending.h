// What goes out to the groups of a mailbox, for the core only: one tick of it (Groups::tick()),
// which looks at the rows of the outboxes, and what a statement is beside a chat, a post and a
// hide. The tick is in groups_sending.cpp with chats and posts, the statements are in
// groups_saying.cpp with what send() and cancel() do with them, the coordinator's part, with the
// orders, is in groups_running.cpp, and what a silent group does in groups_asking.cpp.
#pragma once
#include <bmc/groups.h>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace bmc {
constexpr int64_t kDay = 86400, kHour = 3600; // in seconds

// Another id for a statement, a hide, an unhide or an order.
void giveId(group::Message &message);
// When the object of a row was made, in seconds: it follows from how long it lives.
inline int64_t madeAt(const GroupOut &row) {
    return row.expires - (row.cmd ? group::lifeOf(*row.cmd) : group::kStateLife);
}

class Groups::Sending {
  public:
    // A clock can be wrong by this much and still be taken.
    static constexpr int64_t kAhead = 3 * kHour;
    // How many objects one tick makes at most, over all groups. A count and no time, so that
    // every computer does the same.
    static constexpr int kMaking = 10;

    Sending(Groups &groups, Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now)
        : groups_(groups), cache_(cache), mailbox_(mailbox), vault_(vault), now_(now) {}
    // Looks at the groups that are due, in one commit. Of one that is not due nothing is read.
    void run();

    static bool isMessage(const GroupOut &row);   // a chat or a post
    static bool isStatement(const GroupOut &row); // add, remove, ban, unban or leave
    static bool isFolding(const GroupOut &row);   // a hide or an unhide
    // A row without a command is a state, which has no body, or the question about a newer one
    // that a silent group asks (groups_asking.cpp).
    static bool isQuestion(const GroupOut &row);
    static bool isState(const GroupOut &row);
    // From when a group that this program runs is silent, in seconds: 0 while no state of it is
    // here. nullopt: never, as for a closed group, one that a server runs, and a new one whose
    // creation waits.
    static std::optional<int64_t> silentFrom(const GroupStore &store, const Entry &entry);
    // Whether a state row is one from before the group fell silent: made before `since`, which is
    // silentFrom() of a group that is silent. It does not go out any more. One that is as old as
    // the silence or younger is the state that the group goes on with.
    static bool isFromBefore(const GroupOut &row, std::optional<int64_t> since) {
        return since && madeAt(row) < *since;
    }
    // The body of the question about a state newer than `newest`; null: about any.
    static std::string questionFor(const GroupStore::StateRow *newest);
    // The row's job goes, if it has one, with what the node would still send of it.
    static void endJob(Mailbox &mailbox, const std::string &root, GroupOut &row);
    // Where what a row says goes, as the group is now: the address of a chan, empty for the
    // coordinator, nullopt for nowhere. A statement that was written while the group was private
    // goes into the chan that it had then, until 7 days after it left that chan. Without `now`,
    // as the book wants it, those days play no part.
    static std::optional<std::string> whereTo(const Entry &entry, const GroupOut &row,
                                              std::optional<int64_t> now);
    // Whether a row is a leave that goes to the coordinator, with `to` of whereTo().
    static bool toCoordinator(const GroupOut &row, const std::optional<std::string> &to);
    // Whether a request may go now: once the passes of the group are through, as a state that the
    // node had already may have its writer in it, and into the chan of a public group only once
    // caught up (groups_requests.cpp).
    static bool mayAsk(const Entry &entry, bool caughtUp);
    // A statement of the outbox as the book has it: it arrived when it was written, its chan is
    // where it goes, and its object ends with the life of its command after that.
    static group::SeenStatement saidAt(const Entry &entry, const GroupOut &row,
                                       group::Statement statement);
    // The statements of the outbox into the book, behind those of the mailbox, for
    // Groups::resettle(): what is said here counts here at once.
    static void addSaid(const GroupStore &store, Entry &entry);
    // Whether others have what a statement's row says: an object of it, the last one or one
    // before, was handed to the node, or it has come back from the chan. `said` is what the row's
    // body says.
    static bool others(const Entry &entry, const GroupOut &row,
                       const std::optional<group::Message> &said);
    // The `time` of a statement, a hide or an unhide that is said at `nowMs`: later than
    // `lastSent` and than all that is known about the same person or message. `number` is the row
    // of the outbox whose word is said anew: it stays before what the rows behind that one say
    // about the same, where their clock was right.
    static int64_t timeOf(const GroupStore &store, const Entry &entry,
                          const group::Message &message, int64_t nowMs, int64_t lastSent,
                          std::optional<int64_t> number = {});

  private:
    // What statement() asks of the book, from one pass over it as a look begins: the statements
    // of `me` by their tags, each with what has become of it, and for each person the earliest
    // statement that counts or waits. They point into the book. One that is said anew changes it,
    // and all this is taken anew.
    struct Standing {
        std::map<group::Tag, std::pair<group::Fate, const group::Statement *>> own;
        std::map<std::string, const group::Statement *> earliest;
    };
    static Standing standingOf(const Entry &entry);

    Groups &groups_;
    Cache &cache_;
    Mailbox &mailbox_;
    const Vault &vault_;
    const int64_t now_;
    int made_ = 0; // the objects that this tick has made, or tried to

    bool caughtUp(const Entry &entry) const;
    bool holdsIdentity(const Entry &entry) const; // whether the vault has its `me`
    bool due(const Entry &entry) const;
    bool pending(int64_t next) const; // whether what a row waits for is still to come
    void look(GroupStore &store, Entry &entry);
    // Whether this program runs the group and whether it is silent, for the look that begins.
    void noteSilence(const GroupStore &store, Entry &entry);
    // Since when the members have been asked, by the row of the question: 0 while the node has
    // not had it.
    int64_t askedSince(const GroupOut &row) const;
    // A row of what goes into the chan of a silent group waits for the members, without an object.
    void waitForMembers(GroupStore &store, GroupOut &row);
    // The question, at the end of the coordinator's part: `rows` are those that the outbox has of
    // it, `keys` the coordinator's and `newest` the newest state here.
    void askMembers(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows,
                    const Identity *keys, const GroupStore::StateRow *newest);
    // Carries out the invites that have been accepted: whoever may be let in is, with an `add` of
    // this identity (groups_people.cpp).
    void admit(GroupStore &store, Entry &entry);
    // At the end of a look: the key of the newest state goes to whoever this identity has let in
    // and that state does not have (groups_people.cpp).
    void giveKeys(GroupStore &store, Entry &entry);
    // The coordinator's part of a look, after the other rows: the state row, the orders, the keys
    // that are lacked, and the next state or the newest one once more (groups_running.cpp).
    void coordinate(GroupStore &store, Entry &entry);
    // The `owner` message of a group that this program runs, with the coordinator's `keys`; `rows`
    // are the outbox rows of it (groups_restoring.cpp).
    void tellOwner(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows,
                   const Identity *keys);
    // What becomes of a state that is given back to the coordinator (groups_restoring.cpp).
    void giveBack(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows);
    // Makes the object of such a row, or the row goes.
    void makeAnswer(GroupStore &store, Entry &entry, GroupOut &row);
    struct Running;  // what its steps share
    struct Material; // what the planner is given beside the book
    // What this program keeps aside for the present gap (groups_later.cpp): the sent state, the
    // base it went on from, and whether the sent one can be taken over.
    struct Aside {
        std::optional<GroupStore::Aside> sent, base;
        std::optional<group::State> sentState, baseState;
        bool canTakeOver = false;
    };
    void loadAside(const GroupStore &store, Entry &entry, Aside &aside) const;
    static bool takesSent(const Aside &aside, const Bytes &sha256);
    static bool namesSent(const Aside &aside, const group::State &state);
    static void keepGoingBase(GroupStore &store, const std::string &group,
                              const GroupStore::StateRow *listed);
    std::optional<group::State> takeOverSent(GroupStore &store, Entry &entry, const Aside &aside,
                                             std::vector<GroupOut *> &live,
                                             std::vector<GroupOut *> &waiting);
    // When a silent group goes on by itself; nullopt while it waits for the owner's word.
    std::optional<int64_t> byItself(const Entry &entry, const Running &run) const;
    // Whether a silent group goes on now (groups_running.cpp).
    bool goesOn(const Entry &entry, const Running &run) const;
    void endStateRow(GroupStore &store, Entry &entry, Running &run);
    void judgeOrders(GroupStore &store, Entry &entry, Running &run);
    // Asks for the public keys that a private group lacks, after the orders.
    void askForKeys(GroupStore &store, Entry &entry, const Running &run);
    // Whether no next state can be made of what is here. No key is asked for then either.
    bool noNextState(const Entry &entry, const Running &run) const;
    // The public keys of somebody, from the vault or the mailbox.
    std::optional<group::PublicKeys> keysOf(const std::string &person) const;
    // The keys of these people that `known` lacks and the vault or the mailbox has.
    void addKnownKeys(group::Known &known, const std::set<std::string> &people) const;
    bool hindered(GroupStore &store, Entry &entry, const Running &run); // nothing can be planned
    Material materialFor(GroupStore &store, Entry &entry, const Running &run,
                         const group::State &current, const group::Book &book);
    void planState(GroupStore &store, Entry &entry, Running &run);
    void makeState(GroupStore &store, Entry &entry, const Running &run, const group::State &current,
                   const group::Planned &planned, GroupOut row, bool due);
    void stateLater(GroupStore &store, Entry &entry, const Running &run, GroupOut &row);
    // What the node's store still has of the newest dropped statements of these people, a leave
    // apart. Those that the scan has passed, read as Groups::unfold() reads them.
    std::vector<group::Statement> droppedBy(const GroupStore &store, const Entry &entry,
                                            const std::set<std::string> &people);
    // The row of a chat, a post or a hide goes when its message has come back.
    void cameBack(GroupStore &store, GroupOut &row);
    // A row whose object was handed over and never written works again.
    void recover(GroupStore &store, GroupOut &row);
    // What becomes of a chat, a post, a hide or an unhide by itself, whatever those before it do.
    void settle(GroupStore &store, Entry &entry, GroupOut &row);
    // What becomes of a request by itself (groups_requests.cpp).
    void settleRequest(GroupStore &store, Entry &entry, GroupOut &row);
    // The program that runs a private group with admins tells them who waits, with an `asks` for
    // each, and takes back what is not to be told (groups_requests.cpp).
    void passOn(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows);
    // The same for a statement. true: it has failed, its row is gone or it has been said anew, so
    // the list is another one now. What is to be sent is left waiting or working.
    bool statement(GroupStore &store, Entry &entry, GroupOut &row, const Standing &standing);
    // A statement, a hide or an unhide whose time lies kAhead ahead or more was said by a wrong
    // clock, and nobody takes it. While caught up, and unless the clock is kAhead or more behind
    // the newest state, it is said anew: with a new id and a time of timeOf(), as a row that
    // waits and has never been handed over. What has come back of a statement goes from the
    // mailbox, and the lines about its person that lie so far ahead stand at now. Whether it was
    // said anew.
    bool sayAnew(GroupStore &store, Entry &entry, GroupOut &row);
    // What waits for the network says so, unless it waits for a time.
    void waitForNetwork(GroupStore &store, Entry &entry, GroupOut &row);
    // Those that are left, in their order: each keeps its object or gets one. A chat or a post
    // only while the writer's limits have room for it, and one that has to wait holds back those
    // behind it.
    void queue(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows);
    // A statement, a hide or an unhide in the queue: it has no limits and no order.
    void queueSaid(GroupStore &store, Entry &entry, GroupOut &row,
                   const std::vector<GroupOut> &rows);
    // Why what a chat, a post, a hide or an unhide says cannot go into the group as it is now.
    std::optional<GroupOut::Why> barred(const Entry &entry, const GroupOut &row) const;
    // Whether the object that a row has still does.
    bool stays(const GroupStore &store, const Entry &entry, const GroupOut &row) const;
    // Whether the row waits for its next try; the next look is due then.
    bool putOff(Entry &entry, const GroupOut &row) const;
    // Makes the object of a row that waits. A chat or a post gets a `sent` after `ahead`
    // (seconds) and an id that neither a known message has nor another of `rows`; what else is
    // said goes as it is written. false: the row waits on.
    bool make(GroupStore &store, Entry &entry, GroupOut &row, const std::string &body,
              int64_t ahead, const std::vector<GroupOut> &rows);
    // The keys by which the coordinator reads what is sent to it: those that signed its newest
    // broadcast that can be read. nullopt: none can.
    static std::optional<PublicIdentity> coordinatorOf(const GroupStore &store, const Entry &entry);
    // The chan that the group had while it was private last; empty when its box stayed closed.
    static std::string formerChan(const Entry &entry);
    void unmake(GroupStore &store, GroupOut &row);  // its object goes, and it waits again
    void stayOut(GroupStore &store, GroupOut &row); // nothing is in work for it: others have it
    void done(GroupStore &store, GroupOut &row);    // a state has it
    void remove(GroupStore &store, GroupOut &row);  // the row goes, and is Done in memory
    void hold(GroupStore &store, GroupOut &row, GroupOut::Why why, int64_t next);
    void fail(GroupStore &store, GroupOut &row, GroupOut::Why why);
    static void wake(Entry &entry, int64_t when); // the next look is due then at the latest
    int64_t stamp(int64_t ahead) const;           // the `sent` of what is made now, in milliseconds
};
} // namespace bmc
