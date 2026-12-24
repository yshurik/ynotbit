// docs/groups.md, "What a program takes from the chan": judge() is its numbered list, in its order.
#include <algorithm>
#include <bmc/group_chan.h>

namespace bmc::group {
namespace {
constexpr int64_t kHour = 3600, kDay = 86400; // in seconds
constexpr int64_t kClockSkew = 3 * kHour;     // allowed to a sender whose clock is wrong
constexpr int64_t kNotice = 7 * kDay;         // for members to notice that the chan has changed

Verdict takeIf(bool fits) {
    return fits ? Verdict::Take : Verdict::Drop;
}
bool among(const std::vector<std::string> &addresses, const std::string &who) {
    return std::find(addresses.begin(), addresses.end(), who) != addresses.end();
}
// A statement, a hide or an unhide: from Add to Unhide in the order of Cmd.
bool statementOrHide(Cmd cmd) {
    return cmd >= Cmd::Add && cmd <= Cmd::Unhide;
}
} // namespace

int64_t lifeOf(Cmd cmd) {
    switch (cmd) {
    case Cmd::Chat:
    case Cmd::Asks:
    case Cmd::Request:
        return 7 * kDay;
    case Cmd::Accept:
    case Cmd::Key:
    case Cmd::State:
        return 4 * kDay;
    default:
        return 28 * kDay;
    }
}
int64_t momentOf(Cmd cmd, int64_t sent, int64_t expires, int64_t arrived) {
    // The milliseconds are cut off where they meet seconds. The arrival has the last word, so it
    // is applied last: it also holds for an object that lives longer than its life.
    return std::min(std::max(sent / 1000, expires - lifeOf(cmd)), arrived);
}
bool timeFits(Cmd cmd, int64_t time, int64_t expires) {
    return time / 1000 <= expires - lifeOf(cmd) + kClockSkew;
}
Arrival arrivalOf(const Message &message, std::string_view sender, int64_t expires,
                  int64_t arrived) {
    // A message has only what its command has, so none but a post has a subject.
    const size_t bytes = message.subject.size() + message.body.size();
    return {message.cmd, std::string(sender), message.time, expires, arrived, bytes};
}

Verdict judge(const Arrival &arrival, const Place &place,
              const std::function<Taken(int64_t moment)> &taken) {
    const List &list = place.list;
    const Cmd cmd = arrival.cmd;
    const std::string &sender = arrival.sender;
    const int64_t moment = momentOf(cmd, arrival.sent, arrival.expires, arrival.arrived);
    const auto member = list.members.find(sender);
    const bool isMember = member != list.members.end();
    const bool isOwner = sender == list.owner;
    const bool isAdmin = among(list.admins, sender);

    // 1. Nobody writes anonymously.
    if (sender == place.chan)
        return Verdict::Drop;
    // 2. A chan the group has left.
    if (place.left && arrival.expires > *place.left + lifeOf(cmd) + kNotice)
        return Verdict::Drop;
    // 3. A closed group.
    if (place.closed && (cmd == Cmd::Asks || cmd == Cmd::Request || moment > *place.closed))
        return Verdict::Drop;
    // 4. A request that is passed on to the members.
    if (cmd == Cmd::Asks)
        return takeIf(list.kind == Kind::Private && (isOwner || sender == place.coordinator));
    // 5. A request to get in: into the chan of a public group, or to the coordinator of a private
    // one. The programs of the owner and the admins take it. An admin whose key the coordinator
    // lacks cannot open the box, does not know who is banned, and takes it.
    if (cmd == Cmd::Request) {
        const bool banned = list.banned && list.banned->count(sender);
        const Kind asked = place.chan.empty() ? Kind::Private : Kind::Public;
        return takeIf(list.kind == asked && place.boss && place.requests && !isMember && !banned &&
                      arrival.expires <= arrival.arrived + lifeOf(cmd) + kClockSkew);
    }
    // 6. A statement, a hide or an unhide.
    if (statementOrHide(cmd)) {
        if (!timeFits(cmd, arrival.sent, arrival.expires))
            return Verdict::Drop;
        // Also from a former member, and also when the group is public now: a `leave` from the
        // private chan can arrive after that.
        if (cmd == Cmd::Leave)
            return takeIf(isMember || place.wentOut);
        if (cmd == Cmd::Hide || cmd == Cmd::Unhide)
            return takeIf(isOwner || isAdmin);
        // Also from an admin who has left or was put out since, or what they asked for before would
        // be lost when the news of that comes first. listAfter() says what becomes of it.
        return takeIf(isOwner || among(place.state.admins, sender));
    }
    // 7 and 8 are about chats and posts. 9: all else is dropped.
    if (cmd != Cmd::Chat && cmd != Cmd::Post)
        return Verdict::Drop;
    // 7. Somebody who is no member.
    if (!isMember)
        return place.wentOut && moment < *place.wentOut ? Verdict::Former : Verdict::Drop;
    // 8. A member, within the limits.
    const Limits::Part &limit = cmd == Cmd::Chat ? list.limits.chat : list.limits.post;
    if (int64_t(arrival.bytes) > limit.bytes)
        return Verdict::Over;
    int64_t perDay = limit.day;
    // The first week: every moment up to the end of the 6th day after the day of joining, also one
    // before that day.
    if (!isOwner && !isAdmin && moment / kDay <= member->second.day + 6)
        perDay = std::min(perDay, limit.first);
    const Taken before = taken(moment);
    return before.hour >= limit.hour || before.day >= perDay ? Verdict::Over : Verdict::Take;
}
} // namespace bmc::group
