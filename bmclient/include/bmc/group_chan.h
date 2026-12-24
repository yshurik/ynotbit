// What a program takes from the chan of a group (docs/groups.md, "What a program takes from the
// chan"). A chan's key can leak and a member can be hostile, so every object that opens with it is
// judged: taken, folded (not stored, one line for each person and day of the moment) or dropped.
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
// The life of a message, in seconds, as the table of messages in docs/groups.md gives it, for
// sending too.
int64_t lifeOf(Cmd cmd);
// The moment a message counts for, in seconds: its `sent` or `time` (milliseconds, 0 where it has
// none), but never before its expiry less its life, and never after its arrival, which has the
// last word: no message counts for a time to come.
int64_t momentOf(Cmd cmd, int64_t sent, int64_t expires, int64_t arrived);
// Whether the `time` (milliseconds) of a statement, a hide or an unhide fits the expiry (seconds)
// of its object, as line 6 of the list asks: at most 3 hours after the expiry less the life of the
// command. The author signs both, so what fails here fails in every program, at every time.
bool timeFits(Cmd cmd, int64_t time, int64_t expires);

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

// The group as it is, and the chan the object came from. `list`, `state`, `coordinator` and `chan`
// are not copied, so they have to live as long as this is used. Times are in seconds.
//
// `left` and `closed` are each the P of a state, its signed expiry less 28 days. A state said again
// gets a later P, and the first that fits may have been missed, so the earliest P counts that the
// program has seen of any state that fits.
struct Place {
    const List &list; // of listAfter()
    // That of the newest state, without the statements: every admin of it is heard about the list.
    const List &state;
    // Their addresses. `chan` is empty for what was sent to the coordinator: a `leave`, or a
    // `request` to get into a private group.
    std::string_view coordinator, chan;
    bool requests = false; // as the newest state says
    bool boss = false;     // this program is the owner's or an admin's
    // The P of the first state that is newer than every state with this chan. Unset while the group
    // is in it.
    std::optional<int64_t> left;
    // The P of the first state that is newer than every state in which the group was open. Unset
    // while it is open.
    std::optional<int64_t> closed;
    // If the sender was a member once: the `time` of the statement that put them out or the P of a
    // state without them, the earliest known since they were last a member.
    std::optional<int64_t> wentOut;
};
// Of this sender's messages of the same command that were taken before, from any of the group's
// chans: how many have a momentOf() of their own in the hour of the clock of a moment, and how
// many on its day (UTC). Asked for only when it matters.
struct Taken {
    int64_t hour = 0, day = 0;
};
// Former and Over are folded. What was dropped is judged again when its sender becomes a member or
// an admin: the news of that may come after the first thing they say. Whenever a state comes, also
// an older one or one that is said again, all statements are judged again, also those that were
// taken: it may tell that the group is closed or in another chan, or since when.
enum class Verdict { Drop, Former, Over, Take };
// The first line of the document's list that fits. `taken` is called at most once, with the moment
// of the message.
Verdict judge(const Arrival &arrival, const Place &place,
              const std::function<Taken(int64_t moment)> &taken);
} // namespace bmc::group
