// What a program takes from the chan of a group (docs/groups.md, "What a program takes from the
// chan"), against the test vectors, and then what they leave alone.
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

// --- for what the vectors leave alone -----------------------------------------------------------

constexpr int64_t kNow = 1806243900; // a time in seconds, as the vectors have them

// An object that arrived at the time its message gives itself and expires that message's life
// later.
Arrival sentAt(Cmd cmd, const std::string &sender, int64_t moment, size_t bytes = 1) {
    return {cmd, sender, moment * 1000, moment + lifeOf(cmd), moment, bytes};
}
// A private group with the limits of a new one, in a chan that is neither left nor closed. Its
// people joined long ago.
struct Group {
    List list;
    std::string coordinator = "BM-coordinator", chan = "BM-chan";

    Group() {
        list.owner = "BM-owner";
        list.members = {{"BM-owner", {}}, {"BM-member", {}}};
    }
    Place place() const {
        return {list, list, coordinator, chan};
    }
};
} // namespace

TEST(group_chan_verdicts) {
    const auto &cases = groupRuleVectors().at("chans").items();
    CHECK(!cases.empty());
    const std::string coordinator = addressNamed("coordinator"), chan = addressNamed("chan");
    for (const auto &row : cases) {
        const List list = listIn(row);
        List state = list; // of which judge() asks who its admins are
        state.admins.clear();
        for (const auto &name : row.at("stateAdmins").items())
            state.admins.push_back(addressNamed(name.toString()));
        Place place{list, state, coordinator, chan};
        if (row.at("toCoordinator").toBool())
            place.chan = {};
        if (row.at("closed").toBool()) // the vectors' `published` is that of the first such state
            place.closed = row.at("published").toInteger();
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

// The life of every command, in days: no vector shows that of a message which is dropped in any
// case. And the earlier end of the moment, to the second: no vector notices it a second too early.
TEST(group_chan_moment) {
    const std::pair<Cmd, int> lives[] = {
        {Cmd::Chat, 7},    {Cmd::Post, 28},  {Cmd::Add, 28},    {Cmd::Remove, 28},
        {Cmd::Ban, 28},    {Cmd::Unban, 28}, {Cmd::Leave, 28},  {Cmd::Hide, 28},
        {Cmd::Unhide, 28}, {Cmd::Asks, 7},   {Cmd::Request, 7}, {Cmd::Accept, 4},
        {Cmd::Key, 4},     {Cmd::Owner, 28}, {Cmd::State, 4},   {Cmd::Order, 28}};
    for (const auto &[cmd, days] : lives)
        CHECK_EQ(lifeOf(cmd), days * kDay);

    const int64_t expires = kNow - 100 + 7 * kDay; // of a chat, which lives 7 days
    CHECK_EQ(momentOf(Cmd::Chat, (kNow - 500) * 1000, expires, kNow), kNow - 100);
}

// No vector goes through arrivalOf().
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

// A request to get in goes into the chan of a public group or to the coordinator of a private one.
// The vectors have the first only.
TEST(group_chan_request_to_coordinator) {
    Group group;
    const auto verdict = [&](bool toCoordinator) {
        Place place = group.place();
        if (toCoordinator)
            place.chan = {};
        place.boss = place.requests = true;
        return judge(sentAt(Cmd::Request, "BM-stranger", kNow), place,
                     [](int64_t) { return Taken{}; });
    };
    CHECK_EQ(verdict(true), Verdict::Take);
    CHECK_EQ(verdict(false), Verdict::Drop);
    group.list.kind = Kind::Public;
    CHECK_EQ(verdict(true), Verdict::Drop);
    CHECK_EQ(verdict(false), Verdict::Take);
}

// The vectors see the verdicts, not when `taken` is asked.
TEST(group_chan_asks_little) {
    const Group group;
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
