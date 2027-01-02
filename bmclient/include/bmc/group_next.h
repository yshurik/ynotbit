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
    int64_t given = 0; // when the owner gave it, in seconds
};
// The owner's answers in these orders, done or not. Of two about one statement the later order
// counts. An `allow` is for what had arrived when it was given.
Answers answersOf(const std::vector<Given> &orders);

// What the program knows beside the book.
struct Known {
    std::map<std::string, Member> people; // GroupStore::people()
    // What judge() has dropped of those whom an order makes admins: their statements but a leave.
    std::vector<Statement> dropped;
    std::set<Tag> old; // tags that have stood in the states for 28 days
};

struct Planned {
    List list; // with `applied` and `held`
    std::string name, about;
    std::string doorCard, doorChecker;
    bool requests = false, closed = false;
    bool moves = false;          // the chan takes a new number
    bool full = false;           // `applied` has no room for all that was said (Next::full)
    std::optional<int64_t> at;   // when it is to go out; nullopt: none is due
    std::vector<size_t> crowded; // orders, by their place, that a private group has no room for
};
// `orders`: in the order in which they were given. `now`: the P of the next state.
Planned planNext(const State &current, const Book &book, const std::vector<Given> &orders,
                 const Known &known, int64_t now);
// The state itself, for writeState(): the next `rev`, the number, and the keys of the chan.
State stateFrom(const State &current, const Planned &planned, IdentityRef coordinator);
// The next state of a group that goes on from a state which is no longer on the network: a `rev`
// kGap higher than that one, which it names in `restored`.
constexpr int64_t kGap = 1000;
State goingOn(State next, const State &from);
// Whether `state`, or one before it, has gone on from this one: `restored` names it, and `next` is
// its `rev` and kGap. Otherwise `restored` names a state that has turned up since.
bool wentOnFrom(const State &state, const Version &from);
// The state `sent`, which the group has gone on without, with all that has changed from `base`, the
// state that it went on from, to `current`. planNext() goes on from it.
State takenOver(const State &sent, const State &base, const State &current);
// Whether two states say the same of the group: its people, admins, bans and settings, without the
// tags, the numbers and who let somebody in on which day.
bool sayTheSame(const State &a, const State &b);
// What stands before the first state of a new group: `rev` 0, the number 1, the owner alone. And
// the book of a group that has nothing but this one, seen at `now`.
State newGroup(IdentityRef owner, IdentityRef coordinator, const std::string &title, Kind kind,
               int64_t created);
Book newBook(const State &first, const std::string &coordinator, int64_t now);
} // namespace bmc::group
