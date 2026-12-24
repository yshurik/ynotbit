// What happened to a group, told in lines: who came, who went and who did it. Everybody sees them.
// Nothing here is stored and nothing asks for the clock: whoever keeps a group compares the list it
// had with the one it has now.
#pragma once
#include <bmc/group_book.h>
#include <cstdint>
#include <string>
#include <vector>

namespace bmc::group {
// The values are stored, so a new one goes to the end. They are also the order of the lines of one
// moment.
enum class Change {
    Added,
    Removed,
    Left,
    Banned,
    Unbanned,
    Appointed,
    Dismissed,
    Limits,
    Public,
    Private,
    Closed
};
struct Line {
    Change change = Change::Added;
    std::string person, by; // empty: nobody, or not known
    int64_t time = 0;       // milliseconds
    bool operator==(const Line &) const = default;
};
// What to say about the difference between two lists of a group. `book`: with which `is` was made.
// By time, then in the order of Change, then by person.
std::vector<Line> linesBetween(const Settled &was, const Book &book, const Settled &is);
} // namespace bmc::group
