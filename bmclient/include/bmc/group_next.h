// What the coordinator's program makes of all that it knows (docs/groups.md, "The next state"):
// what the next state says, and when it is to go out. Nothing here is stored, sent or asks for the
// clock.
#pragma once
#include <bmc/group_book.h>
#include <bmc/group_message.h>
#include <bmc/group_rules.h>
#include <bmc/group_state.h>
#include <bmc/identity.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bmc::group {
constexpr int64_t kStateAgain = 14 * 86400; // a state is said again this long after its last P

// An order of the owner, as their program keeps it.
struct Given {
    OrderMade made; // once it is done, its time is the P of the state that carried it out
    Order order;
    bool done = false; // the newest state has carried it out
};
// The owner's answers in these orders, done or not. Of two about one statement the later order
// counts.
Answers answersOf(const std::vector<Given> &orders);

// What the program knows beside the book.
struct Known {
    std::map<std::string, Member> people; // GroupStore::people()
    // What judge() has dropped of those whom an order makes admins: their statements but a leave.
    std::vector<Statement> dropped;
    std::set<Tag> old; // tags that have stood in the states for 28 days
};

// Whether `undo` takes a statement back: its admin has said it since then, by its `time`, and it is
// about nobody in `except`.
bool takesBack(const Undo &undo, const Statement &statement);
// What an `undo` does to a list. The app shows it before the owner gives the order.
struct Undone {
    std::vector<std::string> out;            // whom the admin has let in
    std::map<std::string, Member> back;      // whom nobody but the admin has put out
    std::map<std::string, std::string> bans; // whose ban changes, and to whose; "": it is lifted
};
// `orders`: all that have been given, this `undo` among them or not: what any of their undos takes
// back speaks against nobody. `list`: the one the undo works on. `back` takes no account of the
// room there is.
Undone undoneBy(const Undo &undo, const std::vector<Given> &orders, const List &list,
                const Book &book, const Known &known, int64_t now);

struct Planned {
    List list; // with `applied` and `held`
    std::string name, about;
    bool requests = false, closed = false;
    bool moves = false;          // the chan takes a new number
    bool full = false;           // `applied` has no room for all that was said (Next::full)
    std::optional<int64_t> at;   // when it is to go out; nullopt: none is due
    std::vector<size_t> crowded; // orders, by their place, that a private group has no room for
    std::vector<std::string> keyless; // left out of a group that becomes private: no key is known
};
// `orders`: in the order in which they were given. `now`: the P of the next state.
Planned planNext(const State &current, const Book &book, const std::vector<Given> &orders,
                 const Known &known, int64_t now);
// The state itself, for writeState(): the next `rev`, the number, and the keys of the chan.
State stateFrom(const State &current, const Planned &planned, IdentityRef coordinator);
// What stands before the first state of a new group: `rev` 0, the number 1, the owner alone. And
// the book of a group that has nothing but this one, seen at `now`.
State newGroup(IdentityRef owner, IdentityRef coordinator, const std::string &title, Kind kind,
               int64_t created);
Book newBook(const State &first, const std::string &coordinator, int64_t now);
} // namespace bmc::group
