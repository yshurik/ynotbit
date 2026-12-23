// What a program takes from the chan of a group (docs/groups.md, "What a program takes from the
// chan"). A chan's key can leak and a member can be hostile, so every object that opens with it is
// judged: taken, folded (not stored, one line for each person and day) or dropped.
#pragma once
#include <bmc/group_message.h>
#include <bmc/group_state.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace bmc::group {
// The life that these rules give a message, in seconds: 7 days for a chat, a request and an asks,
// 28 days for all others.
int64_t lifeOf(Cmd cmd);
// The moment a message counts for, in seconds: its `sent` or `time` (milliseconds, 0 where it has
// none), but never before its expiry less its life, and never after its arrival, which has the
// last word: no message counts for a time to come.
int64_t momentOf(Cmd cmd, int64_t sent, int64_t expires, int64_t arrived);

// One object from a chan, opened. Before it is judged the caller has checked its signature
// (`sender` is who signed) and that `group` in its message is this group, and has dropped it if a
// message with the same id was taken or folded before: anybody can send a signed message again.
struct Arrival {
    Cmd cmd = Cmd::Chat;
    std::string sender;
    int64_t sent = 0;                 // milliseconds: `sent` or `time`, 0 where there is none
    int64_t expires = 0, arrived = 0; // seconds
    size_t bytes = 0;                 // of the body, of a post with the subject
};
Arrival arrivalOf(const Message &message, std::string_view sender, int64_t expires,
                  int64_t arrived);

// The group as it is, and the chan the object came from. `list`, `coordinator` and `chan` are not
// copied, so they have to live as long as this is used. Times are in seconds.
//
// `left` and `closed` are each the P of a state. A state that is said again gets a later P, so for
// both the earliest P counts that the program has seen of that state: with a later one a closed
// group would take what was written after it was closed, and a chan that was left would be read
// for longer.
struct Place {
    const List &list;                   // of listAfter()
    std::string_view coordinator, chan; // their addresses
    bool requests = false;              // as the newest state says
    bool boss = false;                  // this program is the owner's or an admin's
    std::optional<int64_t> left;        // P of the first state with a higher number than the chan's
    std::optional<int64_t> closed;      // P of the first state that says closed; unset while open
    std::optional<int64_t> wentOut;     // when the sender went out, if they were a member once
};
// How many of this sender's messages of the same command were taken in the hour of the clock and
// on the day (UTC) of a moment. Only what was taken counts, not what was folded. Asked for only
// when it matters.
struct Taken {
    int64_t hour = 0, day = 0;
};
enum class Verdict { Drop, Former, Over, Take }; // Former and Over are folded
// The first line of the document's list that fits. `taken` is called at most once, with the moment
// of the message.
Verdict judge(const Arrival &arrival, const Place &place,
              const std::function<Taken(int64_t moment)> &taken);
} // namespace bmc::group
