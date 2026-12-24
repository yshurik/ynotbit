// What the mailbox keeps of groups: the states that came, who was ever in them, the keys of their
// chans and how far the scan still has to go back. Rows only. Which of two states is newer is the
// one rule of a group that is looked at here.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_book.h>
#include <bmc/secret.h>
#include <cstdint>
#include <map>
#include <string>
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

// What the mailbox keeps of groups: rows, and no rules.
class GroupStore {
    sqlite3 *db_;

    // For Mailbox::bindCache(): no pass is left.
    static void endPasses(sqlite3 *db);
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
    bool add(const Row &row); // false: the group is there already
    std::vector<Row> groups() const;
    void setTitle(const std::string &group, const std::string &title);
    void setPass(const std::string &group, GroupPass pass);
    void setLetters(const std::string &group, GroupPass pass);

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

    struct Chan {
        std::string address;
        int64_t created = 0, number = 0;
        Secret key;    // the private encryption key
        Bytes signing; // the public signing key
        GroupPass pass;
    };
    void addChan(const std::string &group, const Chan &chan); // nothing when it is there
    // The later `created` first, then the higher number, then the one added later.
    std::vector<Chan> chans(const std::string &group) const;
    void setPass(const std::string &group, const std::string &chan, GroupPass pass);
};
} // namespace bmc
