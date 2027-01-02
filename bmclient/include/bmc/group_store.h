// What the mailbox keeps of groups: the states and the statements that came, who was ever in them,
// the keys of their chans, the chat and the posts with what was folded and hidden, the lines about
// who came and who went, who asks to get in, whom this program has invited and what invites have
// come to it, what was dropped for who sent it, how far the scan still has to go back, what this
// program has still to send, and which groups the user has removed. Rows only. Which of two states
// is newer is the one rule of a group that is looked at here.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_book.h>
#include <bmc/group_lines.h>
#include <bmc/secret.h>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;
namespace bmc {
class Mailbox;

// What is still to be looked through of the objects that the scan has passed: those after `from`,
// up to `to`.
struct GroupPass {
    int64_t from = 0, to = 0;
    bool isOpen() const { // whether there is anything left
        return from < to;
    }
};

// A chat message or a post of a group.
struct GroupMessage {
    int64_t seq = 0; // its row
    bool post = false;
    std::string author, subject, body;
    int64_t time = 0;    // milliseconds: the moment it counts for, and its place in the chat
    int64_t arrived = 0; // seconds
    bool unread = false;
    std::string hiddenBy; // who has folded it for everybody; empty: it shows
    Bytes id;             // SHA-256 of what its author signed
    std::string object;   // the hash of the network object it came in
};
// Messages that are not kept: one line for each person, day (of the moment) and reason.
struct GroupFold {
    std::string author;
    int64_t day = 0;
    bool post = false;
    bool former = false; // written while they were a member; else over a limit
    int count = 0;
};
// Something that this program has to send to a group: what its user says, or a state that it has
// made as the coordinator.
struct GroupOut {
    enum class State {
        Waits, // for what `why` says, or for its turn
        Works, // its object is made and has a job
        Out,   // its object was handed to the node
        Done,  // a state has it, so nothing is to be sent
        Failed // it is not sent, for what `why` says, unless the user sends it again
    };
    enum class Why {
        None,
        // It waits:
        Network, // the program has not caught up with the network
        Room,    // the writer has reached a limit: until `next`
        Later,   // the node did not take it, or it could not be made: until `next`
        // It has failed:
        Public, // it was written while the group was private
        Gone,   // its writer may not say it any more
        Closed, // the group is closed
        Long,   // longer than the group allows now
        Old,   // a statement that found no way out for 28 days. An order: the other computer of the
               // owner has made a state without it, more than 2 days after it was given
        Lost,  // the node had it, and it never came back. An order: it was carried out, and then
               // such a state of the other computer took the place of ours
        Crowd, // an order: the group has more members than a private one holds
        Exists,   // a new group: there is one with this title
        NoAnswer, // a request: its 7 days are over
        // It waits:
        Members // the group is silent, and its members are asked first
        // Members stays the last one: outFrom() (group_store_out.cpp) checks what it reads
        // against it.
    };
    int64_t row = 0;
    std::string group;
    // nullopt: a state, or the question about a newer one of a silent group, which has a body.
    std::optional<group::Cmd> cmd;
    // Of the group when it was written; nullopt: it had no state yet.
    std::optional<group::Kind> kind;
    // Who has written a chat, a post, a request or a state that is given back; else whom the row
    // is about, as for an add or an `asks`.
    std::string person;
    // What writeMessage() gives, and writeRecover() for a question; empty for a state, whose job
    // has the object.
    std::string body;
    // Milliseconds: when it was written. Of an order the P of the state with it, but never before
    // it was given. Of the question, when it was first handed to the node; 0 until then.
    int64_t time = 0;
    State state = State::Waits;
    Why why = Why::None;
    int64_t next = 0; // seconds: nothing is made of it before
    // The object that is worked on or has gone out:
    // Where it goes; empty: to the coordinator, and a state to everybody. An `owner` message goes
    // to the owner's own address.
    std::string chan;
    Bytes message;       // DecodedEnvelope::id; of a state the SHA-256 of its body
    Bytes base;          // of a state: the SHA-256 of the body of the newest state when it was made
    int64_t expires = 0; // seconds
    std::string job;     // the id of its job; empty: none
    // When an object of it was last handed to the node (0: never), and where that went:
    int64_t out = 0;
    std::string outTo;
    // Whether an object before that one was handed over too: the node then had what the row says,
    // also when it refuses the last one. On a state row, whether it is one that a silent group
    // goes on with.
    bool earlier = false;
};

// What the mailbox keeps of groups: rows, and no rules.
class GroupStore {
    sqlite3 *db_;

    // For Mailbox::bindCache(), after it has written the store and the checkpoint: opens each
    // group's passes over what of that store has not been read with the group in it, and notes
    // that it is read up to there now.
    static void openMissedPasses(sqlite3 *db);
    friend class Mailbox;

  public:
    // For as long as the mailbox stays open. Throws Error(State) when it is closed.
    explicit GroupStore(Mailbox &mailbox);
    // Makes the tables that are missing. For Mailbox::migrate().
    static void migrate(sqlite3 *db);

    struct Row {
        std::string address, me, title;
        int64_t added = 0; // when it was opened here
        GroupPass pass;    // for the broadcasts of the coordinator
        GroupPass letters; // for what was sent to the coordinator, when `me` is the owner
    };
    // false: the group is there already. The store of the node and how far it has been read are
    // the mailbox's. A group that was removed is not any more.
    bool add(const Row &row);
    std::vector<Row> groups() const;
    void setMe(const std::string &group, const std::string &me);
    void setTitle(const std::string &group, const std::string &title);
    void setPass(const std::string &group, GroupPass pass);
    void setLetters(const std::string &group, GroupPass pass);
    // How far the store has been read with the groups in it: up to here, all of them.
    void setReadTo(int64_t checkpoint);
    // The P of the newest `owner` message of the group that has been heard, in seconds; 0: none.
    int64_t ownerHeard(const std::string &group) const;
    void setOwnerHeard(const std::string &group, int64_t published);
    // When this program last wrote a state of the group back for its coordinator, in seconds; 0:
    // never. It stays when the row of that answer is gone.
    int64_t gaveState(const std::string &group) const;
    void setGaveState(const std::string &group, int64_t when);
    // The group goes, with all that hangs on it. Its invitations stay.
    void removeGroup(const std::string &group);
    // The user has removed it (Groups::remove()), until add() has it again.
    void noteRemoved(const std::string &group);
    bool removed(const std::string &group) const;

    struct StateRow {
        int64_t id = 0;
        group::SeenState seen;
        bool requests = false;
        Secret content; // the key of its box; empty when that stayed closed
        // Who has given it back to the coordinator; empty: it came as a broadcast.
        std::string sentBy;
    };
    // A state that came in the broadcast `object`. One that is there already gets the earlier
    // `first` and the later `last` with its object. One whose box opens only now gets what the box
    // tells: all of it when its list was not known, else its key, if it still has its object. Only
    // the newest state and the newest listed one keep their objects. Whether anything has changed.
    // `members` are those of its list, and none while its box stays closed to a private group.
    bool addState(const std::string &group, const StateRow &row,
                  const std::map<std::string, group::Member> &members, ByteView object);
    std::vector<StateRow> states(const std::string &group) const; // by id
    Bytes stateObject(int64_t id) const;                          // empty for an older one
    // Everybody whom a state had as a member, with the id of the newest of these states.
    std::map<std::string, int64_t> once(const std::string &group) const;
    // Everybody with a row, as they stood in the newest state that had them, and with the key that
    // is known of them. Who was in no state yet has only the key.
    std::map<std::string, group::Member> people(const std::string &group) const;

    // Whether a message with this id was taken or folded before.
    bool known(ByteView message) const;
    // A statement that came, with the id of its message. One that is there already gets the earlier
    // arrival. Whether anything has changed.
    bool addStatement(const std::string &group, ByteView message, const group::SeenStatement &said);
    // Of the `leave`s of this person only the `most` latest stay, by group::later().
    void trimLeaves(const std::string &group, const std::string &person, int most);
    std::vector<group::SeenStatement> statements(const std::string &group) const; // as they came
    // Every copy of one statement: those of this author with this tag.
    void removeStatement(const std::string &group, const std::string &author, group::Tag tag);
    // Those whose time and arrival are both before `before`, in milliseconds.
    void forgetStatements(const std::string &group, int64_t before);
    // The public encryption key of somebody, 33 bytes. Written only when it is another one.
    void setKey(const std::string &group, const std::string &person, ByteView encryption);

    // What was dropped because of who sent it: where to find it again, should they turn out to be
    // somebody who may say it.
    struct Dropped {
        std::string object; // the hash of the object; it stands here once
        std::string sender;
        group::Cmd cmd = group::Cmd::Chat;
        std::string chan; // its address; empty: it was sent to the coordinator
        int64_t arrived = 0;
    };
    void drop(const std::string &group, const Dropped &dropped);
    std::vector<Dropped> dropped(const std::string &group) const; // as they came
    // Who has something here, and what: without a row for each message.
    std::set<std::pair<std::string, group::Cmd>> droppedOf(const std::string &group) const;
    // The oldest `most` of one sender and command, which are removed here.
    std::vector<Dropped> takeDropped(const std::string &group, const std::string &sender,
                                     group::Cmd cmd, int most);
    void trimDropped(const std::string &group, int most = 20000); // the oldest go
    // Who has something here that came into this chan and arrived at `latest` or before.
    std::set<std::string> droppedSenders(const std::string &group, const std::string &chan,
                                         int64_t latest) const;

    // A state that the program which runs a group keeps beside those of the group, for the gap
    // that its `next` names (Groups::sentBack()): the one that the group went on from (the base),
    // or the newest one that a member has given back and that the group has gone on without (the
    // sent one). No list, line or chan follows from it. A group has one row of each kind and gap.
    struct Aside {
        enum class Answer { None, Kept, Taken }; // of the owner, about the sent one
        int64_t gap = 0;                         // the `next`
        bool sent = false;
        group::Version version;
        int64_t published = 0; // its P
        std::string sentBy;    // who has given it back
        Answer answer = Answer::None;
        Bytes object; // of its broadcast
        // The state that first set Answer::Taken; 0 and empty otherwise.
        int64_t takenRev = 0;
        Bytes takenSha256;
    };
    void putAside(const std::string &group, const Aside &row); // in place of its gap's and kind's
    std::optional<Aside> aside(const std::string &group, int64_t gap, bool sent) const;
    // The sent one; `takenRev` and `takenSha256` name the state that set Taken.
    void answerAside(const std::string &group, int64_t gap, Aside::Answer answer,
                     int64_t takenRev = 0, ByteView takenSha256 = {});
    void keepSent(const std::string &group); // every sent one that waits is kept
    // All rows of the group go, but for those of the gap `keep`.
    void forgetAside(const std::string &group, std::optional<int64_t> keep = {});

    // Somebody who has asked to get in: one row for each person.
    struct RequestRow {
        std::string person;
        std::string object; // the hash of the object it came in
        int64_t until = 0;  // seconds
        bool refused = false;
        bool setAside = false; // hidden by the door checker; Allow still works
        std::string note;      // note from the door checker or forwarded in `asks`
    };
    // Adds the row, or puts it in place of its person's row with an earlier `until`, and it is then
    // not refused. A row with the same or a later `until` stays as it is. Whether anything changed.
    bool addRequest(const std::string &group, const RequestRow &row);
    std::optional<RequestRow> request(const std::string &group, const std::string &person) const;
    // The ones that run out first in front.
    std::vector<RequestRow> requests(const std::string &group) const;
    void refuseRequest(const std::string &group, const std::string &person);
    void refuseRequests(const std::string &group);              // all of them
    void forgetRequests(const std::string &group, int64_t now); // those that have run out

    // The `asks` about somebody that has come from the chan runs until `until` (seconds: the end of
    // its object, or of the request that it passes on if that is earlier). Of two the later one
    // stays.
    void hearAsks(const std::string &group, const std::string &person, int64_t until);
    std::map<std::string, int64_t> asked(const std::string &group) const; // that, by person
    void forgetAsked(const std::string &group, int64_t now);              // those that have run out
    // How many `asks` were made here on this day (UTC, counted from 1970), and one more of them.
    int asksMade(const std::string &group, int64_t day) const;
    void countAsks(const std::string &group, int64_t day);

    struct Chan {
        std::string address;
        int64_t created = 0, number = 0;
        Secret key;    // the private encryption key
        Bytes signing; // the public signing key
        GroupPass pass;
        // The chan of a public group, which follows from its numbers. A private group can have a
        // chan of the same numbers, with other keys.
        bool open = false;
    };
    void addChan(const std::string &group, const Chan &chan); // nothing when it is there
    // The later `created` first, then the higher number, then the one added later.
    std::vector<Chan> chans(const std::string &group) const;
    void setPass(const std::string &group, const std::string &chan, GroupPass pass);

    // A chat message or a post that was taken.
    void addMessage(const std::string &group, const GroupMessage &message);
    // One that was folded: no text of it is kept. `chan` is the one it came from, `time` the moment
    // it counts for (milliseconds) and `day` that of the moment (UTC, since 1970-01-01).
    void addFold(const std::string &group, ByteView message, const std::string &object,
                 const std::string &chan, const std::string &author, int64_t day, bool post,
                 bool former, int64_t time);
    // Of the messages of one author and kind that were taken: how many have their time in the hour
    // of the clock of a moment (seconds), and how many on its day (UTC).
    group::Taken taken(const std::string &group, const std::string &author, bool post,
                       int64_t moment) const;
    std::vector<GroupMessage> messages(const std::string &group, bool post) const; // by time
    // By day, author, the chat ahead of the posts and over a limit ahead of former.
    std::vector<GroupFold> folds(const std::string &group) const;
    // One message behind such a line: where to read it again.
    struct Folded {
        std::string object, chan; // the hash of its object and the chan that it came from
        int64_t time = 0;         // milliseconds: the moment it was folded for
    };
    // Those behind one of these lines, by time.
    std::vector<Folded> foldedObjects(const std::string &group, const GroupFold &fold) const;
    // Of what was taken and is not hidden.
    int unread(const std::string &group, bool post) const;
    void markRead(const std::string &group, bool post);
    // The author of a message that was taken; empty when there is none with this id.
    std::string authorOf(const std::string &group, ByteView id) const;
    // A `hide` or an `unhide` with the messages that it names. `message` is the id of the message
    // that says it.
    void addHide(const std::string &group, ByteView message, const group::Hiding &said,
                 const std::vector<Bytes> &named);
    // Of the rows that name a message which is not here, only the `most` newest stay, by `time`
    // and then by `id`. Those of messages that are here are neither counted nor touched.
    void trimHides(const std::string &group, int most = 20000);
    std::vector<group::Hiding> hidings(const std::string &group, ByteView id) const; // about one
    void setHiddenBy(const std::string &group, ByteView id, const std::string &who);

    // A line about what happened to the group (group_lines.h).
    void addLine(const std::string &group, const group::Line &line);
    // By time, and those of one time as they were added.
    std::vector<group::Line> lines(const std::string &group) const;
    // The time of the last line about somebody; nullopt while none is about them.
    std::optional<int64_t> lastLineTime(const std::string &group, const std::string &person) const;
    // The lines about somebody from `from` on were told by a wrong clock. They stand at `to`
    // now, in their order, or where the last line before them is later than that, at its time.
    void moveLines(const std::string &group, const std::string &person, int64_t from, int64_t to);

    // A letter about a group from one person to another. The mailbox delivers it as it delivers a
    // letter, and no list of letters has it. Its rows are made and changed by the Mailbox too,
    // which runs their delivery.
    struct Letter {
        // A new kind comes in at the end, and the check of the range in letterFrom()
        // (group_store_people.cpp) goes with it.
        enum class What { Invite, Accept, Key };
        std::string id; // "group-" and a uuid: addLetter() gives it
        std::string group, from, to, subject, body;
        What what = What::Invite;
        Bytes of;          // of a key: the SHA-256 of the state that it opens
        std::string state; // of the delivery, as in OutboxItem
    };
    // One try of such a letter, in seconds: its first four days begin with addLetter().
    static constexpr int64_t kLetterTry = 4 * 86400;
    std::string addLetter(const Letter &letter, int64_t now); // gives its id
    // Those of one group, in their order, without the bodies.
    std::vector<Letter> letters(const std::string &group) const;
    // One by its id, without the body. nullopt: there is no such letter.
    std::optional<Letter> letter(const std::string &id) const;
    // Removes those whose delivery is over and whose last try ended 30 days ago or earlier, but
    // for the `accept` of a card that still says that it is joined: the card tells from it whether
    // the inviter has it.
    void forgetLetters(int64_t now);

    // A `key` that has come ahead of its state: it waits for it here.
    struct WaitingKey {
        std::string sender, recipient;
        Bytes state; // SHA-256 of the body of the state that it is for
        Secret key;  // the content key of that state
    };
    // Of each group only the `most` latest wait. The same once more makes no second row.
    void addKey(const std::string &group, const WaitingKey &key, int most = 20);
    // Those that wait for this state, in the order in which they came; they are removed.
    std::vector<WaitingKey> takeKeys(const std::string &group, ByteView state);

    // The row of an invite goes this long after it was made, and no `accept` of it counts from
    // then on: it is as long as a statement counts, so no removal since the invite can have been
    // forgotten while its answer is looked at.
    static constexpr int64_t kInvitedKept = 28 * 86400;
    // An invite can be answered for this long, from when it came (Invitation::until).
    static constexpr int64_t kAnswerable = 14 * 86400;
    // Somebody whom this program has invited: one row for each invite.
    struct Invited {
        // The numbers are those of the rows. Sent: not answered. Accepted: their program has
        // answered, and what comes of that is not done yet. Used: it is done with, and the token
        // counts no more.
        enum class Stage { Sent, Accepted, Used };
        std::string group, person;
        Bytes token;        // 16 bytes
        int64_t made = 0;   // seconds
        std::string letter; // the id of its letter
        int64_t row = 0;    // of the mailbox
        Stage stage = Stage::Sent;
        // Of one that is accepted: the public keys of who accepted, and when the object of the
        // `accept` ends (seconds).
        group::PublicKeys keys;
        int64_t ends = 0;
    };
    void addInvited(const Invited &invited);
    std::vector<Invited> invited(const std::string &group) const; // the latest first
    void removeInvited(const std::string &group, const std::string &person);
    // The invite that was sent to this person with this token and is not answered is accepted now,
    // with their keys. false: there is none.
    bool acceptInvited(const std::string &group, const std::string &person, ByteView token,
                       const group::PublicKeys &keys, int64_t ends);
    void useInvited(int64_t row); // what was accepted is done with
    // Those made kInvitedKept ago or earlier, but for one that is accepted and not done with.
    void forgetInvited(int64_t now);

    // An invite that has come here: one row for each letter, which the identity, the group, the
    // inviter and the token name. It keeps all that the letter says until it is over. Its group is
    // mostly not open here. The row stays for good (group_store.cpp says why).
    struct Invitation {
        // The numbers are those of the rows. Over: declined, or joined and on the list. NoRight:
        // joined, and a key from the inviter has shown that they may let nobody in.
        enum class State { Waits, Over, Joined, NoRight };
        int64_t row = 0;
        std::string me, group, inviter;
        Bytes token;
        std::string title, name;
        group::Kind kind = group::Kind::Private;
        int64_t until = 0; // seconds
        State state = State::Waits;
        std::string accept; // the id of the letter that says that it is joined
        Bytes sha;          // SHA-256 of the letter: its subject, a line break and its whole body
        std::string subject, words;
    };
    // The sha of the letter of the row that these name. nullopt: there is no such row.
    std::optional<Bytes> invitationSha(const std::string &me, const std::string &group,
                                       const std::string &inviter, ByteView token) const;
    void addInvitation(const Invitation &invitation); // `row` is given to it
    std::optional<Invitation> invitation(int64_t row) const;
    std::vector<Invitation> invitations() const; // those that are not over, the newest first
    // Whether the address is in the address book.
    bool inBook(const std::string &address) const;
    // Whether the mail has a letter under this id, or one with this signed id (messages.signed_id).
    bool hasMail(const std::string &id, const std::string &signedId) const;
    // Of the invitations that wait and have not run out at `now`, those whose inviter is not in the
    // address book: the identity and the group of each.
    std::vector<std::pair<std::string, std::string>> strangers(int64_t now) const;
    // Of the invitations about this group that are joined, also those that say NoRight: the row
    // and the identity.
    std::vector<std::pair<int64_t, std::string>> joined(const std::string &group) const;
    void joinInvitation(int64_t row, const std::string &accept);
    // The joined invitations of this inviter to `me` for this group say NoRight from now.
    void denyInvitations(const std::string &me, const std::string &group,
                         const std::string &inviter);
    // It is over, and keeps no word of its letter. With `keepAnswer` it keeps the id of its
    // `accept` when a try of that one was handed to the node: it may be read and let them in.
    void endInvitation(int64_t row, bool keepAnswer = false);
    // Of the invitations about this group that are over and kept the id of their `accept`: the
    // identities. An `accept` counts for kInvitedKept after its invite was written, and an invite
    // is written no later than kAnswerable before its card runs out.
    std::vector<std::string> answered(const std::string &group, int64_t now) const;

    // The outbox. A row's number is not given to another one, also when the row is gone: its job
    // knows it by that number.
    int64_t addOut(const GroupOut &out); // gives its row
    // Whose public keys the groups ask for: the person and the group.
    std::vector<std::pair<std::string, std::string>> awaited() const;
    // Those of one group, each with when the next request for the key goes out.
    std::map<std::string, int64_t> awaited(const std::string &group) const;
    // Sets that time; 0: the key is asked for no more.
    void await(const std::string &group, const std::string &person, int64_t next);
    // By row. `body` is empty in those of a chat and a post, which can be long; a state has none.
    std::vector<GroupOut> outs(const std::string &group) const;
    std::optional<GroupOut> outAt(int64_t row) const; // with its body
    // Everything but its row, its group and its command. The body stays when `body` is empty.
    void setOut(const GroupOut &out);
    void removeOut(int64_t row);
    bool hasJob(const std::string &id) const; // whether network_jobs has it
    // The state of a job of network_jobs; empty when it is not there.
    std::string jobState(const std::string &id) const;
    // Since when each tag has stood in `applied` or `held` of the group's states. noteTags() adds
    // the ones that are new with `when`, and forgets those that are not among `tags`.
    void noteTags(const std::string &group, const std::vector<group::Tag> &tags, int64_t when);
    std::set<group::Tag> tagsSince(const std::string &group,
                                   int64_t before) const; // noted then or earlier
};
} // namespace bmc
