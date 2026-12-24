// What the mailbox keeps of groups: the states and the statements that came, who was ever in them,
// the keys of their chans, the chat and the posts with what was folded and hidden, the lines about
// who came and who went, who asks to get in, what was dropped for who sent it, and how far the scan
// still has to go back. Rows only. Which of two states is newer is the one rule of a group that is
// looked at here.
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
    // the mailbox's.
    bool add(const Row &row);
    std::vector<Row> groups() const;
    void setTitle(const std::string &group, const std::string &title);
    void setPass(const std::string &group, GroupPass pass);
    void setLetters(const std::string &group, GroupPass pass);
    // How far the store has been read with the groups in it: up to here, all of them.
    void setReadTo(int64_t checkpoint);

    struct StateRow {
        int64_t id = 0;
        group::SeenState seen;
        bool requests = false;
        Secret content; // the key of its box; empty when that stayed closed
    };
    // A state that came in the broadcast `object`. One that is there already gets the earlier
    // `first` and the later `last` with its object. One whose box opens only now gets what the box
    // tells: all of it when its list was not known, else its key, if it still has its object. Only
    // the newest state and the newest listed one keep their objects. Whether anything has changed.
    bool addState(const std::string &group, const StateRow &row,
                  const std::vector<std::string> &members, ByteView object);
    std::vector<StateRow> states(const std::string &group) const; // by id
    Bytes stateObject(int64_t id) const;                          // empty for an older one
    // Everybody whom a state had as a member, with the id of the newest of these states.
    std::map<std::string, int64_t> once(const std::string &group) const;

    // Whether a message with this id was taken or folded before.
    bool known(ByteView message) const;
    // A statement that came, with the id of its message. One that is there already gets the earlier
    // arrival. Whether anything has changed.
    bool addStatement(const std::string &group, ByteView message, const group::SeenStatement &said);
    // Of the `leave`s of this person only the `most` latest stay, by group::later().
    void trimLeaves(const std::string &group, const std::string &person, int most);
    std::vector<group::SeenStatement> statements(const std::string &group) const; // as they came
    void forgetStatements(const std::string &group, int64_t before); // by their time, milliseconds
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

    // Somebody who has asked to get in: one row for each person.
    struct RequestRow {
        std::string person;
        std::string object; // the hash of the object it came in
        int64_t until = 0;  // seconds
        bool refused = false;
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
};
} // namespace bmc
