// What a program takes from the chan of a group (docs/groups.md, "What a program takes from the
// chan"), against the test vectors and against rules of the document that they leave alone.
#include "group_vectors.h"
#include <bmc/group_chan.h>
#include <bmc/group_message.h>
#include <bmc/json.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>

using namespace bmc::group;
using bmc::test::addressNamed;
using bmc::test::groupRuleVectors;
using bmc::test::kindNamed;
namespace json = bmc::json;

namespace {
constexpr int64_t kHour = 3600, kDay = 86400; // in seconds

// What was taken before, counted as a program counts it: by sender, command, hour and day.
struct Tally {
    std::map<std::tuple<std::string, Cmd, int64_t>, int64_t> hours, days;

    // judge() with these counts, which go up when it says to take the object.
    Verdict judged(const Arrival &arrival, const Place &place) {
        const Verdict verdict = judge(arrival, place, [&](int64_t moment) {
            return Taken{hours[{arrival.sender, arrival.cmd, moment / kHour}],
                         days[{arrival.sender, arrival.cmd, moment / kDay}]};
        });
        if (verdict == Verdict::Take) {
            const int64_t moment =
                momentOf(arrival.cmd, arrival.sent, arrival.expires, arrival.arrived);
            ++hours[{arrival.sender, arrival.cmd, moment / kHour}];
            ++days[{arrival.sender, arrival.cmd, moment / kDay}];
        }
        return verdict;
    }
};

// --- the vectors --------------------------------------------------------------------------------

Cmd cmdNamed(const std::string &name) {
    static const std::map<std::string, Cmd> commands{
        {"chat", Cmd::Chat},     {"post", Cmd::Post},       {"add", Cmd::Add},
        {"remove", Cmd::Remove}, {"ban", Cmd::Ban},         {"unban", Cmd::Unban},
        {"leave", Cmd::Leave},   {"hide", Cmd::Hide},       {"unhide", Cmd::Unhide},
        {"asks", Cmd::Asks},     {"request", Cmd::Request}, {"accept", Cmd::Accept},
        {"key", Cmd::Key},       {"owner", Cmd::Owner},     {"state", Cmd::State},
        {"order", Cmd::Order}};
    return commands.at(name);
}
const char *verdictName(Verdict verdict) {
    constexpr const char *names[] = {"drop", "former", "over", "take"};
    return names[static_cast<int>(verdict)];
}
Limits::Part partIn(const json::Value &part) {
    return {part.at("hour").toInteger(-1), part.at("day").toInteger(-1),
            part.at("first").toInteger(-1), part.at("bytes").toInteger(-1)};
}
// The list of a case, as listAfter() gives it.
List listIn(const json::Value &row) {
    List list;
    list.kind = kindNamed(row.at("kind"));
    list.owner = addressNamed(row.at("owner").toString());
    for (const auto &name : row.at("admins").items())
        list.admins.push_back(addressNamed(name.toString()));
    const auto &members = row.at("members");
    for (size_t i = 0; i < members.keys().size(); ++i)
        list.members[addressNamed(members.keys()[i])].day = int(members.values()[i].toInteger(-1));
    if (const auto &banned = row.at("banned"); !banned.isNull()) { // null: the box is closed
        list.banned.emplace();
        for (size_t i = 0; i < banned.keys().size(); ++i)
            (*list.banned)[addressNamed(banned.keys()[i])] =
                addressNamed(banned.values()[i].toString());
    }
    list.limits.chat = partIn(row.at("limits").at("chat"));
    list.limits.post = partIn(row.at("limits").at("post"));
    return list;
}

// --- a group of the tests' own ------------------------------------------------------------------

constexpr int kToday = 20905; // a day since 1970, as of Member::day
constexpr int64_t kNow = kToday * kDay + 12 * kHour;

// An object that arrived at the time its message gives itself and expires that message's life
// later.
Arrival sentAt(Cmd cmd, const std::string &sender, int64_t moment, size_t bytes = 1) {
    return {cmd, sender, moment * 1000, moment + lifeOf(cmd), moment, bytes};
}
// A private group with the limits of a new one, in a chan that is neither left nor closed.
struct Group {
    List list;
    std::string coordinator = "BM-coordinator", chan = "BM-chan";
    Tally tally;

    explicit Group(int joined) { // the day on which the owner and "BM-member" joined
        list.owner = "BM-owner";
        list.members["BM-owner"].day = joined;
        list.members["BM-member"].day = joined;
    }
    Place place() const {
        return {list, coordinator, chan};
    }
    Verdict judged(const Arrival &arrival) {
        return tally.judged(arrival, place());
    }
    // How many of `count` messages are taken when `sender` writes them from the start of today on,
    // `eachHour` of them in every hour, and they arrive `late` seconds after that. All others have
    // to be over.
    int takenOf(Cmd cmd, int count, int eachHour, const std::string &sender = "BM-member",
                int64_t late = 0) {
        int taken = 0;
        for (int i = 0; i < count; ++i) {
            const int64_t moment = kToday * kDay + i / eachHour * kHour + i % eachHour;
            Arrival arrival = sentAt(cmd, sender, moment);
            arrival.arrived += late;
            const Verdict verdict = judged(arrival);
            CHECK(verdict == Verdict::Take || verdict == Verdict::Over);
            taken += verdict == Verdict::Take;
        }
        return taken;
    }
};
} // namespace

TEST(group_chan_verdicts) {
    const auto &cases = groupRuleVectors().at("chans").items();
    CHECK(!cases.empty());
    const std::string coordinator = addressNamed("coordinator"), chan = addressNamed("chan");
    for (const auto &row : cases) {
        const List list = listIn(row);
        Place place{list, coordinator, chan};
        place.published = row.at("published").toInteger();
        place.closed = row.at("closed").toBool();
        place.requests = row.at("requests").toBool();
        place.boss = row.at("boss").toBool();
        if (const auto &left = row.at("left"); !left.isNull())
            place.left = left.toInteger();
        Tally tally;
        const auto &messages = row.at("messages").items();
        for (size_t i = 0; i < messages.size(); ++i) {
            // [command, sender, its time in ms, expiry in s, arrival in s, bytes, result]
            const auto &items = messages[i].items();
            CHECK_EQ(items.size(), size_t(7));
            const std::string sender = items[1].toString();
            const Arrival arrival{cmdNamed(items[0].toString()), addressNamed(sender),
                                  items[2].toInteger(),          items[3].toInteger(),
                                  items[4].toInteger(),          size_t(items[5].toInteger())};
            place.wentOut.reset();
            if (const auto &at = row.at("former").at(sender); !at.isUndefined())
                place.wentOut = at.toInteger();
            const std::string got = verdictName(tally.judged(arrival, place));
            if (got != items[6].toString())
                bmc::test::fail(__FILE__, __LINE__,
                                row.at("about").toString() + ", message " + std::to_string(i) +
                                    ": " + got + " != " + items[6].toString());
        }
    }
}

TEST(group_chan_new_group) {
    const int before = kToday - 30; // when somebody joined who is no longer new
    CHECK_EQ(Group(before).takenOf(Cmd::Chat, 121, 121), 120);
    CHECK_EQ(Group(before).takenOf(Cmd::Chat, 1001, 100), 1000);
    CHECK_EQ(Group(before).takenOf(Cmd::Post, 6, 6), 5);
    CHECK_EQ(Group(before).takenOf(Cmd::Post, 21, 4), 20);
    CHECK_EQ(Group(kToday).takenOf(Cmd::Chat, 101, 101), 100);
    CHECK_EQ(Group(kToday).takenOf(Cmd::Post, 4, 4), 3);

    Group group(before);
    CHECK_EQ(group.judged(sentAt(Cmd::Chat, "BM-member", kNow, 4096)), Verdict::Take);
    CHECK_EQ(group.judged(sentAt(Cmd::Chat, "BM-member", kNow, 4097)), Verdict::Over);
}

TEST(group_chan_moment) {
    for (const Cmd cmd : {Cmd::Chat, Cmd::Request, Cmd::Asks})
        CHECK_EQ(lifeOf(cmd), 7 * kDay);
    for (const Cmd cmd :
         {Cmd::Post, Cmd::Add, Cmd::Remove, Cmd::Ban, Cmd::Unban, Cmd::Leave, Cmd::Hide,
          Cmd::Unhide, Cmd::Accept, Cmd::Key, Cmd::Owner, Cmd::State, Cmd::Order})
        CHECK_EQ(lifeOf(cmd), 28 * kDay);

    for (const auto &[cmd, life] :
         {std::pair{Cmd::Chat, 7 * kDay}, std::pair{Cmd::Post, 28 * kDay}}) {
        const int64_t expires = kNow - 100 + life; // arrives at kNow
        CHECK_EQ(momentOf(cmd, (kNow - 500) * 1000, expires, kNow), kNow - 100);
        CHECK_EQ(momentOf(cmd, (kNow + 500) * 1000, expires, kNow), kNow);
        CHECK_EQ(momentOf(cmd, (kNow - 50) * 1000 + 999, expires, kNow), kNow - 50);
        CHECK_EQ(momentOf(cmd, 0, expires, kNow), kNow - 100); // a message with no time
        // An object that lives longer than its life: still never after its arrival.
        CHECK_EQ(momentOf(cmd, (kNow - 500) * 1000, kNow + life + 100, kNow), kNow);
    }
}

TEST(group_chan_arrival) {
    const int64_t expires = kNow + 7 * kDay, arrived = kNow + 9;
    Message chat;
    chat.time = kNow * 1000 + 7;
    chat.body = "\xD0\xB4\xD0\xB0"; // two Cyrillic letters
    const Arrival of = arrivalOf(chat, "BM-member", expires, arrived);
    CHECK_EQ(of.cmd, Cmd::Chat);
    CHECK_EQ(of.sender, "BM-member");
    CHECK_EQ(of.sent, kNow * 1000 + 7);
    CHECK_EQ(of.expires, expires);
    CHECK_EQ(of.arrived, arrived);
    CHECK_EQ(of.bytes, size_t(4));

    Message post;
    post.cmd = Cmd::Post;
    post.subject = "ab";
    post.body = "cde";
    CHECK_EQ(arrivalOf(post, "BM-member", expires, arrived).cmd, Cmd::Post);
    CHECK_EQ(arrivalOf(post, "BM-member", expires, arrived).bytes, size_t(5));

    Message request;
    request.cmd = Cmd::Request;
    request.words = "let me in";
    const Arrival asking = arrivalOf(request, "BM-stranger", expires, arrived);
    CHECK_EQ(asking.sent, 0);
    CHECK_EQ(asking.bytes, size_t(0));
}

TEST(group_chan_asks_little) {
    Group group(kToday - 30);
    const Place place = group.place();
    int asked = 0;
    const auto taken = [&](int64_t) {
        ++asked;
        return Taken{};
    };
    CHECK_EQ(judge(sentAt(Cmd::Chat, "BM-stranger", kNow), place, taken), Verdict::Drop);
    CHECK_EQ(judge(sentAt(Cmd::Remove, "BM-owner", kNow), place, taken), Verdict::Take);
    CHECK_EQ(judge(sentAt(Cmd::Chat, "BM-member", kNow, 4097), place, taken), Verdict::Over);
    CHECK_EQ(asked, 0);
    CHECK_EQ(judge(sentAt(Cmd::Chat, "BM-member", kNow), place, taken), Verdict::Take);
    CHECK_EQ(asked, 1);
}

// --- rules the vectors leave alone --------------------------------------------------------------

// Nobody writes anonymously, also where an admin has put the chan's address on the list: anybody
// can work out the keys of a public chan, and write as the chan.
TEST(group_chan_anonymous) {
    Group group(kToday - 30);
    group.list.admins = {group.chan};
    group.list.members[group.chan].day = kToday - 30;
    CHECK_EQ(group.judged(sentAt(Cmd::Chat, group.chan, kNow)), Verdict::Drop);
    CHECK_EQ(group.judged(sentAt(Cmd::Remove, group.chan, kNow)), Verdict::Drop);
}

// A closed group takes no request, also one that was written before it was closed.
TEST(group_chan_closed_to_requests) {
    Group group(kToday - 30);
    group.list.kind = Kind::Public;
    Place place = group.place();
    place.boss = place.requests = true;
    place.published = kNow;
    const Arrival request = sentAt(Cmd::Request, "BM-stranger", kNow - kDay);
    CHECK_EQ(group.tally.judged(request, place), Verdict::Take);
    place.closed = true;
    CHECK_EQ(group.tally.judged(request, place), Verdict::Drop);
}

// "Taken from the owner and from an admin" holds for their `leave` too, also in a public group,
// where the `leave` of another member goes to the coordinator.
TEST(group_chan_leaving_admin) {
    Group group(kToday - 30);
    group.list.kind = Kind::Public;
    group.list.admins = {"BM-member"};
    CHECK_EQ(group.judged(sentAt(Cmd::Leave, "BM-member", kNow)), Verdict::Take);
    CHECK_EQ(group.judged(sentAt(Cmd::Leave, "BM-owner", kNow)), Verdict::Take);
}

// What a former member wrote goes by its moment, not by the day it came in.
TEST(group_chan_former_read_late) {
    Group group(kToday - 30);
    Place place = group.place();
    place.wentOut = kNow;
    Arrival late = sentAt(Cmd::Chat, "BM-former", kNow - 60);
    late.arrived = kNow + kDay;
    CHECK_EQ(group.tally.judged(late, place), Verdict::Former);
}

// The first week goes by the day of the moment, and what is before the day of joining belongs to
// it. It does not hold for the owner, and `first` counts only where it is lower than `day`.
TEST(group_chan_first_week) {
    CHECK_EQ(Group(kToday + 30).takenOf(Cmd::Chat, 101, 101), 100);
    CHECK_EQ(Group(kToday - 6).takenOf(Cmd::Chat, 101, 101, "BM-member", 2 * kDay), 100);
    CHECK_EQ(Group(kToday).takenOf(Cmd::Chat, 101, 101, "BM-owner"), 101);
    Group few(kToday);
    few.list.limits.chat.day = 2;
    CHECK_EQ(few.takenOf(Cmd::Chat, 3, 3), 2);
}
