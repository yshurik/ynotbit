// What the `undo`s of the owner's orders make of a list (docs/groups.md, "The next state"). The
// planning of a state asks (group_next.cpp), and so does the coordinator's part of a look for who
// waits for a key (groups_running.cpp).
#pragma once
#include <bmc/group_next.h>

namespace bmc::group {
// settle() with every `undo` of these orders carried out, done or not: the list as it would be had
// its admin said nothing since. `fates`: one for each statement of the book, as nextState() takes
// them. `orders`: those that are not crowded out.
Settled settleUndone(const Book &book, const std::vector<Given> &orders, const Known &known,
                     int64_t now);
} // namespace bmc::group
