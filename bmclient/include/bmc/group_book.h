// What a program has got of one group, and the list that follows from it (docs/groups.md, "The
// list" and "What a program takes from the chan"). The list is worked out anew from all of it each
// time, so it cannot depend on the order in which things came. Nothing here is stored and nothing
// asks for the clock: whoever keeps a book adds what has come and asks again.
#pragma once
#include <bmc/group_chan.h>
#include <bmc/group_rules.h>
#include <bmc/group_state.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
// A state that came, whether its box opened or not.
struct SeenState {
    Version version;
    int64_t number = 0;
    std::string chan;    // its address; empty when a private group's box stayed closed
    bool listed = false; // its list is known: always that of a public group
    bool closed = false;
    int64_t first = 0, last = 0; // the earliest and the latest P it came with
};
// A statement that came.
struct SeenStatement {
    Statement statement;
    int64_t expires = 0; // of its object, as its author signed it
    std::string chan; // the address of the chan it came from; empty: it was sent to the coordinator
};
// What a program has got of one group.
struct Book {
    std::string coordinator;
    List state;                         // of the newest listed state
    bool requests = false;              // as the newest state says
    std::vector<SeenState> states;      // in any order; at least one is listed
    std::map<std::string, size_t> once; // who was a member in a state: the place of the newest one
    std::vector<SeenStatement> statements; // in any order
};
const SeenState &newestOf(const Book &book);  // of all states
const SeenState &currentOf(const Book &book); // of the listed ones

struct Settled {
    List list;
    std::vector<Fate> fates; // one for each statement, copies share one; Ignored for what judge()
                             // takes no copy of
    bool closed = false;
};
// The list with the statements that count. Of what was sent to the coordinator only a `leave` is
// one. `answers`: only the coordinator's program has them.
Settled settle(const Book &book, const Answers &answers = {});

// Since when the group is not in this chan any more. nullopt while it is.
std::optional<int64_t> leftAt(const Book &book, std::string_view chan);
// Since when the group is closed. nullopt while it is open.
std::optional<int64_t> closedAt(const Book &book);
// When somebody who is not on the list last went out, as far as the book tells. nullopt for who is
// on it, and for who never went out. Throws Error(Argument) for another number of fates than there
// are statements.
std::optional<int64_t> wentOutAt(const Book &book, const Settled &settled, const std::string &who);
// Whether somebody was put out at `put` or later, or went by themselves at `went` or later, both in
// seconds. What was said tells it: a remove or a ban about them that counts or is done, also a ban
// that has been lifted since, and every leave of theirs. Only when no such word is here, or
// somebody has said an `add` about them after the last, whatever has become of it, do the states
// tell it (wentOutAt()): an undo puts people out without a word, and takes back the `add` that
// had let them in. Throws as wentOutAt() does.
bool outSince(const Book &book, const Settled &settled, const std::string &who, int64_t put,
              int64_t went);
// For judge(), about a message that is no statement. `book`, `settled`, `chan` have to outlive it.
Place placeOf(const Book &book, const Settled &settled, std::string_view chan,
              const std::string &sender, bool boss);
} // namespace bmc::group
