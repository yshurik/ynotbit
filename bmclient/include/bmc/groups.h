// The groups of a mailbox, read and written to (docs/groups.md). What is in memory follows from
// what the mailbox has and is made again from it, so nothing is lost with it.
#pragma once
#include <bmc/bytes.h>
#include <bmc/cache.h>
#include <bmc/group_book.h>
#include <bmc/group_chan.h>
#include <bmc/group_message.h>
#include <bmc/group_next.h>
#include <bmc/group_server.h>
#include <bmc/group_state.h>
#include <bmc/group_store.h>
#include <bmc/identity.h>
#include <bmc/reading_note.h>
#include <bmc/records.h>
#include <bmc/secret.h>
#include <bmc/wire.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace bmc {
class Mailbox;
class Vault;

// Somebody who asks to get in. Their words or door answers stay in the node's store.
struct GroupRequest {
    std::string person;
    int64_t until = 0;  // seconds: then it runs out
    std::string object; // the hash of the object it came in
    bool setAside = false;
    std::string note;
};

// Input and result for running a group's optional JavaScript door checker (docs/mini-apps.md).
struct DoorCheckInput {
    std::string from;
    std::string valuesJson; // compact JSON object ("{}" or {"words":...} when no door form)
    int64_t time = 0;       // seconds when the request was sent
    bool contact = false;   // whether `from` is in this computer's address book
};
struct DoorCheckResult {
    bool ok = false;  // false -> checker failed; request is still shown with "The check failed"
    bool show = true; // false -> set aside by the check
    std::string note;
};
using DoorChecker =
    std::function<DoorCheckResult(const std::string &code, const DoorCheckInput &input)>;

// Somebody who was invited from this program and has not answered yet.
struct GroupInvited {
    std::string person;
    int64_t until = 0;     // seconds: then the invite has run out
    bool received = false; // their program has the letter
};
// An invite that has come here: one for each letter.
struct GroupInvitation {
    enum class State {
        Waits,  // for the user. When it has run out, or the identity is on the list by now, it can
                // only be declined
        Joined, // the user has joined, and the group has not let them in yet
        NoRight // the same, and whoever invited them may not let anybody in
    };
    int64_t row = 0;                // of the mailbox: join() and decline() know it by this
    std::string subject, words;     // of the letter, without the line about the group
    std::string group, title, name; // as that line says it; name: empty for none
    group::Kind kind = group::Kind::Private;
    std::string me, inviter; // which identity is invited, and by whom
    int64_t until = 0;       // seconds
    State state = State::Waits;
    bool received = false; // the inviter's program has the answer
};

// A state that a member has given back after the group had gone on without it.
struct GroupSent {
    std::string sender;
    int64_t published = 0;    // its P
    group::State state;       // its list, for the owner to compare
    bool canTakeOver = false; // this program knows where the two parted
};

class Groups {
  public:
    enum class ServerState { None, Waiting, Running, Stopped };

    struct Group {
        std::string address; // of its coordinator
        std::string me;      // the identity that takes part; empty: only reads
        std::string title;   // the first that was stored here, and the only one shown
        std::shared_ptr<const group::State> state; // the newest listed one; null until one has come
        bool receives = false;                     // the newest state is listed
        bool catchingUp = false; // something that the scan has passed is still looked through
        group::Book book;        // these two are empty while `state` is null
        group::Settled settled;
        // These four are those of the owner's program, as its last look knew them: when the next
        // state that says something new is to go out (a time that has passed while it is worked
        // on; for a silent group when it goes on by itself, nullopt while it waits for the owner's
        // word), whether the list of what states take in is full (Planned::full), since when the
        // members are asked for a newer state, in seconds; 0 until the first question has gone out;
        // nullopt: the group is not silent. And who has given the newest state back.
        std::optional<int64_t> due;
        bool full = false;
        std::optional<int64_t> asked;
        std::string sentBy; // who has given the newest state back; empty: it came as a broadcast
        // Open information from the newest state (also when a private group's box stays closed).
        bool hasNewest = false;
        bool newestClosed = false;
        bool newestRequests = false;
        group::Kind newestKind = group::Kind::Private;
        std::string newestName, newestAbout;
        std::string doorCard;
    };

    explicit Groups(std::string root);
    // Installs the sandboxed JavaScript checker used when join requests arrive for a group with a
    // door checker. Pass an empty callback to clear it.
    void setDoorChecker(DoorChecker checker);
    // Starts to read a group; what the node has kept is looked through too. false: it is open
    // already. Throws Error(Argument) for what is no address.
    bool open(Mailbox &mailbox, const std::string &address, const std::string &me, int64_t now);
    // Opens a new group of this identity and asks for its first state. Gives its address. `wishes`:
    // its kind (private if nothing is said), name, about, requests, history and limits. Throws
    // Error(State) when this mailbox has the group, and Error(Argument) for a title with a fault,
    // for an identity that the vault does not have, for a chan, and for any other wish.
    std::string create(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                       const std::string &title, group::Order wishes, int64_t nowMs);
    // Opens a group of this identity by its title, on a computer that does not have it, and gives
    // its address. What the node has is looked through. In a group that is here already the owner
    // takes part from now on, whoever did before. Throws Error(Argument) for a title with a fault,
    // and for an identity that the vault does not have or that is a chan.
    std::string restore(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                        const std::string &title, int64_t now);
    // Removes a group from this mailbox with all that was written in it, on the user's word.
    // Nothing of it goes out any more. A group of one's own does not come back by itself.
    void remove(Mailbox &mailbox, const std::string &group);
    // Valid until the next call of anything here. nullptr: no such group is open.
    const Group *find(Mailbox &mailbox, const Vault &vault, const std::string &address);
    // Keys of an open group's coordinator when this vault owns it; valid until the next call here.
    const Identity *coordinatorIdentity(Mailbox &mailbox, const Vault &vault,
                                        const std::string &address);
    // Drops all keys and lists from memory: for a mailbox that was closed and a vault that is
    // locked.
    void forget();
    // Whether something that the scan has passed is still looked through for any group.
    bool catchingUp() const;
    // Whether this program shows groups. Only then are invites, and what people tell each other
    // about a group, taken out of the mail, and the owner's other computers told of the groups
    // that it runs. false when it starts.
    void takeLetters(bool takes);
    // What stands behind a line of folded messages, read again from the node's store and stored
    // nowhere. What the node has no more is left out. Nothing for a group that is not open.
    std::vector<GroupMessage> unfold(Cache &cache, Mailbox &mailbox, const Vault &vault,
                                     const std::string &group, const GroupFold &fold);
    // Those who wait to be let in, the ones whose requests run out first in front. Nobody where
    // this program is neither the owner's nor an admin's, in a closed group, and for a group that
    // is not open.
    std::vector<GroupRequest> waiting(Mailbox &mailbox, const Vault &vault,
                                      const std::string &group, int64_t now);
    // What somebody who waits has written. Empty when the node has their object no more, and for
    // what is neither their own request nor what is passed on about them.
    std::string words(Cache &cache, Mailbox &mailbox, const Vault &vault, const std::string &group,
                      const GroupRequest &request);
    // The JSON object of door form answers submitted by somebody who waits; empty if they sent
    // bare words or the object is gone.
    std::string requestValues(Cache &cache, Mailbox &mailbox, const Vault &vault,
                              const std::string &group, const GroupRequest &request);
    // They wait no more, until they ask again.
    void refuse(Mailbox &mailbox, const std::string &group, const std::string &person);
    void refuseAll(Mailbox &mailbox, const std::string &group);
    // Asks to get into a group that is open here, as this identity, which takes part from now on.
    // Gives the row of the outbox. Throws Error(State) while no state is here, when the newest one
    // is closed or takes no requests, when an identity of this vault is on the list, and while a
    // request is on its way; Error(Argument) for an identity that the vault does not have or that
    // is a chan, and for words/values that no program takes.
    int64_t ask(Mailbox &mailbox, const Vault &vault, const std::string &group,
                const std::string &me, const std::string &words, int64_t nowMs,
                const std::string &valuesJson = {});
    // Lets in somebody who waits (waiting()). They wait no more. Throws Error(State) when they do
    // not wait, when the node has their words no more, and when the list does not let it be done.
    void allow(Cache &cache, Mailbox &mailbox, const Vault &vault, const std::string &group,
               const std::string &person, int64_t nowMs);

    // Invites somebody. `subject` and `words` are what a program without groups shows of the
    // letter; the line about the group is put under them. Throws Error(State) while no list of the
    // group is known here, for who is neither the owner nor an admin, for a closed group, and for
    // somebody who is on the list or banned, and Error(Argument) for what is no address, for an
    // address of this vault and for a letter that says nothing or cannot be sent as it is.
    void invite(Mailbox &mailbox, const Vault &vault, const std::string &group,
                const std::string &person, const std::string &subject, const std::string &words,
                int64_t nowMs);
    // Who was invited from this program and is not on the list, as long as an invite to them can be
    // answered: each once, the latest first.
    std::vector<GroupInvited> invited(Mailbox &mailbox, const Vault &vault,
                                      const std::string &group, int64_t now);
    // Ends the letters of the invites to this person, and their tokens are not known any more.
    void uninvite(Mailbox &mailbox, const std::string &group, const std::string &person);
    // The invites that have come and are not over, the newest first. One is over when it was
    // declined, and when it was joined and the identity is on the list. What waits stays until it
    // is declined.
    std::vector<GroupInvitation> invitations(Mailbox &mailbox, const Vault &vault);
    // Takes part in the group from now on as the identity that was invited, and tells the inviter.
    // Throws Error(State) when the invite has run out or does not wait any more, when the identity
    // is not in the vault, and while another identity of the vault is on the list, has joined, or
    // has still to leave.
    void join(Mailbox &mailbox, const Vault &vault, const GroupInvitation &invitation,
              int64_t nowMs);
    // It is over. The answer of one that was joined is taken back, as far as it has not gone out.
    void decline(Mailbox &mailbox, const GroupInvitation &invitation);
    // The number of the current chan of a private group when its key has got out: somebody with no
    // right to it wrote into it a day ago or longer. Who is on the list, was a member under this
    // number, or is named by an `add` that came from this chan has that right. 0: nobody did, and
    // for a public and a closed group.
    int64_t leaked(Mailbox &mailbox, const Vault &vault, const std::string &group, int64_t now);

    // In the program that runs the group: the state that a member has given back after the group
    // had gone on without it, while it waits for the owner's answer. The next state names it in any
    // case. To take it over is an order (`takeOver`) with the SHA-256 of its body
    // (src/groups_later.cpp).
    std::optional<GroupSent> sentBack(Mailbox &mailbox, const Vault &vault,
                                      const std::string &group);
    // The owner's answer: the list stays as it is. A newer one waits again.
    void keepList(Mailbox &mailbox, const std::string &group);

    // Exports an unencrypted coordinator file with a fresh 8-byte server id and schedules a new
    // state naming that server so the coordinator hands off to it. Throws Error(State) if this
    // program is not the owner or the group has no live open state.
    std::string serve(Mailbox &mailbox, const Vault &vault, const std::string &group,
                      int64_t nowMs);
    // Takes the coordinator back into this app by scheduling a state with an empty `server` field.
    void runHere(Mailbox &mailbox, const Vault &vault, const std::string &group, int64_t nowMs);
    // Attaches a coordinator file to run this group as a headless server without the owner's keys.
    void attachServer(Mailbox &mailbox, const group::ServerFile &file, int64_t now);
    // Current lifecycle state of a server-attached group.
    ServerState serverState(Mailbox &mailbox, const Vault &vault, const std::string &group);

    // Takes what the user says to a group and gives its row. It goes out when it can. The message
    // has its command and what belongs to it; the group, the id and the time are filled in here.
    // An order is the owner's to their own program: it goes out in the next state. Throws
    // Error(State) for what cannot be said in the group as it is now, and Error(Argument) for what
    // no program would take.
    int64_t send(Mailbox &mailbox, const Vault &vault, const std::string &group,
                 group::Message message, int64_t nowMs);
    // What is to go out, by row, with the bodies. What has come back is in the chat and not here,
    // but for a statement, which stays until a state has it. The `owner` message is nothing that
    // the user has written, and is not among them.
    std::vector<GroupOut> outgoing(Mailbox &mailbox, const std::string &group) const;
    // Takes back what was not handed to the node yet, or removes what has failed. false: it is too
    // late, or it is a statement or an order and the vault is locked. An order can be taken back as
    // long as no state has gone out with it, and then the state that is worked on goes too, unless
    // the order has failed. The order that asks for a new group takes the group with it while no
    // state of it has come: a creation that is taken back.
    bool cancel(Mailbox &mailbox, const Vault &vault, int64_t row);
    // Sends a chat or a post that has failed as if it were written now: in a new row, behind all
    // others. Gives that row; 0: this one is no such message, its group is not in memory, or the
    // vault is locked. A request that has failed is asked again with the same words, by the rules
    // of ask(), and throws as it does. Throws Error(State), and changes nothing, for what another
    // identity than the one that takes part has written.
    int64_t again(Mailbox &mailbox, const Vault &vault, int64_t row, int64_t nowMs);
    // One turn of what goes out. `caughtUp`: with the network, and the node's store is read to
    // the end.
    void tick(Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now, bool caughtUp);
    // For Delivery, about a job of the kind "group". mayGo() is the last look before the node
    // gets its object, and handedOver() says that it is about to. That is committed at once, so
    // it must not be called inside a batch. Both do nothing, and rejected() too, for a job that
    // is not the one in its row. mayGo() is also the last look for the object of a letter about a
    // group, whose job is of the kind "message" and has the letter as its owner.
    bool mayGo(Mailbox &mailbox, const NetworkJob &job, int64_t now);
    void handedOver(Mailbox &mailbox, const NetworkJob &job, int64_t now);
    // For Delivery: the node has refused the object. It is made anew after an hour.
    void rejected(Mailbox &mailbox, const NetworkJob &job, int64_t now);

  private:
    // The key of a chan of a group, in the form that Wire::decodeMessage() takes: only its second
    // half, the key that decrypts, is known.
    struct ChanKey {
        Secret keys{64};
        GroupPass pass;              // as in its row (group_store.h)
        std::optional<int64_t> left; // group::leftAt() of it
        bool open = false;           // the chan of a public group
    };
    // What a request to get in goes by: the newest state that is here, also one that stays closed
    // to this program. Such a one is of a private group.
    struct Newest {
        bool closed = false, requests = false;
        group::Kind kind = group::Kind::Private;
    };
    // What tick() keeps of a group to know when to look at it again. One that is new in memory
    // has not been looked at, so forget() leaves every group to be looked at.
    struct Turn {
        bool marked = true;          // something has changed since the last look
        bool caughtUp = false;       // at the last look
        bool identity = false;       // at the last look the vault had the group's identity
        bool reading = false;        // at the last look the group's passes were not through
        int64_t looked = 0;          // when that was, in seconds
        std::optional<int64_t> next; // the earliest time that it noted: then it looks again
        bool keys = false;           // at the last look the program had the coordinator's keys
        bool silent = false;         // and the group that it runs with them was silent
    };
    // A group as it is kept in memory.
    struct Entry {
        Group group;
        Bytes tag;               // of its coordinator's broadcasts
        GroupPass pass, letters; // as in its row (group_store.h)
        std::map<std::string, ChanKey> chans; // by address
        std::optional<Newest> newest;         // nullopt while no state is here
        std::set<std::string> added;          // whom an add that is kept here lets in
        std::set<group::Tag> back;            // of the statements of `me` that have come back
        std::optional<Identity> coordinator;  // its keys, in the owner's program or server
        bool sought = false;                  // whether they have been worked out
        bool serverMode = false;              // running from a coordinator file (no owner keys)
        bool ask = false; // whether what was dropped is to be looked through again
        int64_t openedAt = 0; // when the group was opened here: what arrived before is not unread
        Turn turn;
    };
    // What the object of a request says for the person who waits: their words, door form values
    // and public keys, and for their own request its sender, with the work that they ask for.
    struct Asked {
        std::string words;
        std::string values;
        group::PublicKeys keys;
        std::optional<PublicIdentity> sender; // nullopt for an `asks` about them
    };
    // A state that was read and is not stored yet.
    struct Waiting {
        std::string address;   // of the group
        int64_t published = 0; // P of docs/groups.md
        group::State state;
        Bytes object;
        std::string sentBy; // who has given it back; empty: the network has brought it
    };
    // A message of a group that was opened and is not stored yet.
    struct Heard {
        std::string group; // the address of its coordinator
        std::string chan;  // it came from this one; empty: it was sent to the coordinator
        std::string sender;
        group::Message message;
        Bytes id;           // DecodedEnvelope::id
        std::string object; // its hash
        int64_t expires = 0, arrived = 0;
        int64_t sequence = 0; // of the object in the node's store
        size_t bytes = 0;     // of the object
    };

    // A setting "group-skip:<hash>" names a network object that ended the program once.
    static constexpr std::string_view kSkip = "group-skip:";
    static constexpr std::string_view kServerTarget = "group-server-target:";
    static constexpr std::string_view kServerActive = "group-server-active:";

    struct ServerConfig {
        Identity coordinator;
        Bytes server;               // 8 random bytes naming this server instance
        group::Version baseVersion; // version of the state saved in the file
    };

    std::string root_;
    DoorChecker doorChecker_;
    bool takesLetters_ = false;            // takeLetters()
    std::map<std::string, Entry> entries_; // by address
    std::map<std::string, ServerConfig> servers_; // by group address; survives forget()
    std::set<std::string> skipped_;        // objects that ended the program once
    std::unique_ptr<ReadingNote> note_;    // of the mailbox opened as `noted_`
    uint64_t noted_ = 0;
    uint64_t loaded_ = 0; // timesOpened() of the mailbox that memory follows; 0: of none
    // The read_to that the rows of the groups were given last (group_store.h).
    std::optional<int64_t> readTo_;
    bool caughtUp_ = false; // what the last tick() was told
    // The last `sent` given to a chat or a post, and the last `time` given to a statement or a
    // hide, in this run of the program, in milliseconds. It stays when memory is dropped: locking
    // and unlocking the vault is one run.
    int64_t lastSent_ = 0;

    class Sending; // one tick of what goes out (src/groups_sending.h)
    // The part of send() for a statement, a hide or an unhide.
    int64_t say(Mailbox &mailbox, Entry &entry, group::Message message, int64_t nowMs);
    // Says the `add` of this person with these keys. false: the list does not let it be done.
    bool letIn(Mailbox &mailbox, Entry &entry, const std::string &person,
               const group::PublicKeys &keys, int64_t nowMs);
    // Whether the program that runs the group says nothing about it for now: it has no state of
    // it, or the last P of the newest one is so old that others have dropped that state. Not while
    // a new group waits for its first one, not for a closed group and not where this program does
    // not run it (src/groups_running.cpp).
    static bool isSilent(const GroupStore &store, Entry &entry, const Vault &vault, int64_t now);
    // Whether `person` is to have the key of the state with this SHA-256 from this program: they
    // have been let in from here, and that state, the newest one, does not have them.
    static bool keyWanted(const Entry &entry, const std::string &person, ByteView state,
                          int64_t now);
    // The part of cancel() for a statement.
    bool unsay(Mailbox &mailbox, const Vault &vault, GroupOut &row);
    // The part of send() for an order, and of cancel() for one (src/groups_running.cpp).
    int64_t order(Mailbox &mailbox, const Vault &vault, Entry &entry, group::Message message,
                  int64_t nowMs);
    bool unorder(Mailbox &mailbox, const Vault &vault, const GroupOut &row);
    // What the owner's program plans with: these orders, but for those that have failed, in the
    // order of their rows.
    static std::vector<group::Given> givenBy(const std::string &owner,
                                             const std::vector<GroupOut> &rows);
    // Removes the state that is worked on, and lets the orders that work wait again; one that is
    // out stays. With `said` (seconds): false, and nothing is changed, while a state is out that
    // was made then or later, as it may have what was said.
    bool dropState(Mailbox &mailbox, GroupStore &store, const std::string &group,
                   std::optional<int64_t> said);
    // Stores the lines about how the list of a group has changed since it was `was`
    // (group_lines.h).
    static void tellLines(GroupStore &store, const Entry &entry, const group::Settled &was);
    // The identity of the vault with this address, or nullptr.
    static const Identity *identityOf(const Vault &vault, const std::string &address);
    // The next tick looks at this group, if it is in memory.
    void mark(const std::string &group);
    // Whether this program sees `identity`, one of the vault's, on the list of the group. A newest
    // state that stays closed to it has put it out, whatever the older list says.
    bool onList(const std::string &group, const std::string &identity) const;
    // The delivery of these letters about groups ends, with their jobs and what the node would
    // still send of them. Nothing for one that is over. The jobs are read once for all of them.
    void endLetters(Mailbox &mailbox, const std::vector<std::string> &ids);
    // What a look does for the letters about a group. It ends those that nobody waits for any
    // more: the invites to whoever is on the list or banned, all of them in a closed group, the
    // accept of whoever is on the list, and, once caught up, a key that is not wanted
    // (keyWanted()). What was joined by one who is on the list is over.
    void tidyInvites(Mailbox &mailbox, GroupStore &store, const Entry &entry, int64_t now);
    // One identity of a vault takes part in a group, and `me` is to be it. Throws Error(State)
    // while another one is on the list here, while another one has joined and waits to be let in,
    // while another one has answered an invite that may still let it in, while a request of
    // another one has no answer yet, and while a leave of another one has not gone out: what the
    // user has said is not dropped without a word.
    void checkPart(Mailbox &mailbox, const Vault &vault, const std::string &group,
                   const std::string &me, int64_t now);
    // From now on `me` takes part in the group, which is opened if it is not, and what the node
    // has kept of it is read with its key. Rows only, in the commit of the caller, which then
    // drops memory (forget()). It checks nothing (checkPart()).
    void takePart(Mailbox &mailbox, const std::string &group, const std::string &me, int64_t now);
    // The owner takes part in a group of their own, which is opened if it is not, and gets its
    // title if it has none. Rows only, as takePart().
    void takeOwn(Mailbox &mailbox, const std::string &group, const std::string &owner,
                 const std::string &title, int64_t now);
    // All that the mailbox has of a group goes, and with its jobs what the node would still send of
    // it (src/groups_restoring.cpp). In the commit of the caller, which then drops memory.
    void discard(Mailbox &mailbox, const std::string &group);
    // Another identity takes the place of `me`: what `me` has said here and is not out fails, and
    // no statement of it is said again. Whatever is made from a row later is signed by the new
    // one, which must not speak for the old.
    void dropSaid(Mailbox &mailbox, GroupStore &store, const std::string &group);

    // Whether something that the scan has passed is still looked through for a group, or what was
    // dropped is to be read again. All of it from memory: an idle step reads no rows.
    static bool stillReading(const Entry &entry);
    // Makes what is in memory, if it is not that of this mailbox already.
    void load(Mailbox &mailbox);
    // The group anew from its rows.
    void remake(const GroupStore &store, Entry &entry);
    // The newest of these states, and the newest of those whose list is known; null where there is
    // none. Both point into `states`.
    static std::pair<const GroupStore::StateRow *, const GroupStore::StateRow *>
    newestRows(const std::vector<GroupStore::StateRow> &states);
    // Its statements from their rows, and the list that follows with them. Nothing without a state.
    static void resettle(const GroupStore &store, Entry &entry);
    // Whether this sender may say this, by the list as it is (docs/groups.md, "What a program
    // takes from the chan").
    static bool may(const Entry &entry, const std::string &sender, group::Cmd cmd);
    // Whether something was dropped here that its sender may say now.
    static bool mayBeReadAgain(const GroupStore &store, const Entry &entry);
    // Whether this program is the owner's or an admin's, by the list as it is.
    static bool isBoss(const Group &shown);
    // Whether the person of this row waits at `now`: not refused, not run out, not on the list, not
    // known to be banned, and not let in since they asked.
    static bool stillWaits(const Group &shown, const GroupStore::RequestRow &row, int64_t now);
    // nullopt: the node has the object of the request no more, or it is neither their own request
    // nor an `asks` about them.
    static std::optional<Asked> asked(Cache &cache, Entry &entry, const Vault &vault,
                                      const GroupRequest &request);
    // The keys of the group's coordinator, in the owner's program or server; else nullptr.
    static const Identity *coordinatorKeys(Entry &entry, const Vault &vault);
    const ServerConfig *serverFor(const std::string &group) const;
    bool isServer(const std::string &group) const {
        return serverFor(group) != nullptr;
    }
    ServerState evaluateServer(Mailbox &mailbox, const ServerConfig &srv, const Group &shown,
                               const GroupStore::StateRow *newest, bool caughtUp) const;
    static std::optional<Bytes> pendingServerTarget(const Mailbox &mailbox,
                                                    const std::string &group);
    // The note of the mailbox that is open. When a new one is made, what the last run was reading
    // is skipped from then on.
    ReadingNote &note(Mailbox &mailbox, int64_t now);
    // The group whose coordinator sent the broadcast, as far as its tag tells.
    Entry *ofBroadcast(ByteView object);
    // A chat or a post as it is stored, but for its row, `unread` and `hiddenBy`.
    static GroupMessage messageOf(const Heard &heard);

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
        // The same for a message that no identity could open.
        bool message(const CachedObject &object, const ObjectHeader &header);
        // A message that an identity of the vault has opened, and no chan. true: it is about a
        // group, so it is no mail. It also works in a mailbox without groups. `id`: what it is
        // stored under as a letter.
        bool letter(const DecodedEnvelope &read, const CachedObject &object,
                    const ObjectHeader &header, const std::string &id);
        // Works in what was given since the last time, and reads again a slice of what was dropped
        // and may be said now. How many chats and posts were stored since this was asked last.
        int settle();
        // A slice of what the scan had passed before a group or a key came. It settles at the end.
        int catchUp(int budgetMs = 50);
        // Which of the persons who are asked for may own this public key object: its tag, or
        // for an address of an older version the hash of the keys that it shows, says so before
        // it is opened. nullptr: none of them.
        const std::string *wanted(ByteView object);
        // That key is in the mailbox now: the groups that wait for it are looked at. Nothing
        // happens for a person whom none waits for.
        void found(const std::string &address);

      private:
        Groups &groups_;
        Cache &cache_;
        Mailbox &mailbox_;
        const Vault &vault_;
        const int64_t now_;
        const int exceptions_; // std::uncaught_exceptions() when it was made
        std::vector<Waiting> waiting_; // states
        std::vector<Heard> heard_;     // messages
        size_t waitingBytes_ = 0;      // of the objects of both
        int64_t reached_ = 0; // the highest sequence that was given to broadcast() or message()
        // Who has sent something that a group's keys open, with their public encryption key: by
        // the group and the sender.
        std::map<std::pair<std::string, std::string>, Bytes> wrote_;
        std::set<std::string> changed_; // groups whose statements, list or dropped rows changed
        std::set<std::string> dated_;   // groups that got a state
        std::set<std::string> hides_;   // groups that stored a hide or an unhide
        bool working_ = false;          // workIn() runs: what it reads again waits for it
        int stored_ = 0;                // chats and posts that settle() has not told of yet
        // By group, the list as it was before its first change that no line tells of yet. nullopt
        // for a group that had no list then: nothing is said about it.
        std::map<std::string, std::optional<group::Settled>> before_;
        // Whose key is waited for, and by which group; nullopt until it is asked for.
        std::optional<std::vector<std::pair<std::string, std::string>>> awaited_;
        // The persons of `awaited_` by what marks their public key objects (Wire), worked out
        // when a scan meets its first such object. `old_`: one of them has no tag.
        std::optional<std::map<Bytes, std::string>> marks_;
        bool old_ = false;
        // A group of the owner that `owner` messages have named.
        struct Own {
            std::string me, title;
            int64_t published = 0; // the P of the latest of them
        };
        std::map<std::string, Own> owned_; // by group
        bool came_ = false;                // a group has come in that memory does not have
        // What the group-recovers of the coordinators ask for, to be judged when the reading has
        // settled: by group, each with its P, `created` and `rev`, so that the earlier P comes
        // first and a question that is there twice stands here once.
        std::map<std::string, std::set<std::tuple<int64_t, int64_t, int64_t>>> questions_;
        // What a member gives back to the coordinator (src/groups_restoring.cpp). First the part
        // of broadcast() for a group-recover.
        void noteQuestion(const std::string &group, const group::Recover &recover, int64_t expires);
        // Judges the questions and writes the answers.
        void answerQuestions(GroupStore &store);
        // Before a state is stored: what becomes of the answer that waits, when the state is the
        // newest one from now on, and whether the group has gone on without the one that is.
        void overtake(GroupStore &store, Entry &entry, const Waiting &coming);
        // What a program that runs the group keeps aside for a gap (src/groups_later.cpp): the
        // base when a state goes on from the newest one here, and the sent one of this gap.
        void keepBase(GroupStore &store, Entry &entry, const GroupStore::StateRow &newest,
                      const group::State &coming);
        void noteAside(GroupStore &store, const std::set<std::string> &newerStates);
        void keepAside(GroupStore &store, Entry &entry, const Waiting &waiting);
        void markTaken(GroupStore &store, Entry &entry);
        // Whether this program runs the group: nobody else answers its questions.
        bool runs(Entry &entry) const;
        // Whether this program gives `state` back, the newest one here: `newest`.
        bool mayGive(const Entry &entry, const GroupStore::StateRow &newest,
                     const group::State *state) const;
        // Whether an answer was written after `published` or less than a day before it.
        bool gaveSince(GroupStore &store, const std::string &group, int64_t published) const;
        // Writes the answer with the state of `row`, in place of any answer before it. `asked`: the
        // P of the question that it is for, or of the state that made the program write it.
        void writeAnswer(GroupStore &store, Entry &entry, const GroupStore::StateRow &row,
                         const group::State &state, int64_t asked);
        // The answer of a group goes. With `brings`, only one that brings that state and was
        // written for no question later than `published`.
        void dropAnswer(GroupStore &store, const std::string &group, const Bytes *brings = nullptr,
                        int64_t published = 0);
        const std::vector<std::pair<std::string, std::string>> &awaited();
        // The part of letter() for an invite: whether it is taken, and its row is there then.
        bool takeInvite(const group::Invite &invite, const DecodedEnvelope &read,
                        const CachedObject &object, const ObjectHeader &header,
                        const std::string &id);
        // The part of letter() for an `accept`: noted with its invite, for a look to carry out.
        void takeAccept(const group::Message &message, const DecodedEnvelope &read,
                        const ObjectHeader &header);
        // The part of letter() for a `key`: it waits, or nothing comes of it.
        void takeKey(const group::Message &message, const DecodedEnvelope &read);
        // The part of letter() for an `owner`: what it names is kept for comeIn()
        // (src/groups_restoring.cpp).
        void takeOwner(const group::Message &message, const DecodedEnvelope &read,
                       const ObjectHeader &header);
        // Opens or takes over the groups that `owner` messages have named. Rows only: behind all
        // that goes by what is in memory, which is dropped when the reading is over.
        void comeIn();
        // Tries the keys that have waited for this state. The first that counts opens it.
        void tryKeys(GroupStore &store, const Entry &entry, Waiting &waiting);
        // Takes in once more a state that is here with its box closed: a key for it has come.
        void stateAgain(const Entry &entry, const Bytes &object, int64_t published);

        // Notes the list of a group that is about to change, unless it is noted already.
        void remember(const Entry &entry);
        // Stores the lines about how these lists have changed (group_lines.h).
        void tellChanges(GroupStore &store);
        // The whole course of settle(): what waits and what was dropped is stored and judged.
        void workIn();
        // Whether more than the bytes that may wait do.
        bool full() const;
        // Stores what waits of states and statements; chats, posts and hides go on waiting.
        void takeIn();
        // Judges the chats, posts and hides that wait, in the order of their objects.
        void judgeMessages(GroupStore &store);
        void keepMessage(GroupStore &store, const Entry &entry, const Heard &heard,
                         group::Verdict verdict);
        // Keeps somebody who asks to get in, while there is room for one more. `counted` holds how
        // many wait in each group that has been counted this time.
        void keepRequest(GroupStore &store, const Entry &entry, const Heard &heard,
                         std::map<std::string, size_t> &counted);
        // `named` takes the group and the id of each message that it names.
        void keepHide(GroupStore &store, const Heard &heard,
                      std::set<std::pair<std::string, Bytes>> &named);
        // Whether statements of the group wait in dropped() that may be said now.
        static bool statementsWait(const GroupStore &store, const Entry &entry);
        // Stores a state with what it brings. Whether anything of the group has changed.
        bool keep(GroupStore &store, Group &shown, Waiting &waiting, int64_t passed);
        // Whether a state that a member has given back is taken as the network's copy of it.
        bool takesGivenBack(const GroupStore &store, const Waiting &waiting) const;
        // Stores a statement, or where to find it when its author may not say it. Whether the
        // statements of the group have changed.
        bool keepStatement(GroupStore &store, Entry &entry, const Heard &heard);
        // What a key of a group makes of a message: the key does not open it, it is this group's,
        // whatever becomes of it, or it names another group.
        enum class Hearing { Shut, Ours, Elsewhere };
        // Opens a message with a key of the group and queues what it says to this group. `chan` is
        // empty for the coordinator's key.
        Hearing hear(Entry &entry, const std::string &chan, const IdentityRef &key,
                     const CachedObject &object, const ObjectHeader &header);
        // Takes up to `left` of the dropped rows whose sender may say them now, and reads them:
        // those of statements, or those of all else. Whether it took any.
        bool readBack(GroupStore &store, bool statements, int &left);
        // Reads what was dropped as the scan has read it.
        void again(Entry &entry, const GroupStore::Dropped &dropped);
        // Removes the statements that the state has left behind long ago.
        void forgetOld(GroupStore &store, Entry &entry);
    };
};
} // namespace bmc
