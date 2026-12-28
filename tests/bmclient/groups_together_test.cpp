// Several programs of one group, two of them the computers of its owner, that send to each other
// through their own outboxes (docs/groups.md, "Which state is newer" and "The next state"). After
// the first state, which all of them start from, alice's programs make every one.
#include "group_world.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

using bmc::Bytes;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Order;
using namespace fake;

namespace {
// The group of all these tests: private, with `history` on, of alice, who has two computers, ben as
// an admin, carol and dave. All of them have the first state and are caught up.
struct Together {
    // Makes the first state. Later it writes by hand, gives the chan of the first state and opens
    // the group on a computer that has not got it.
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"},
        ben{bmc::test::tempDir(), "ben"}, carol{bmc::test::tempDir(), "carol"},
        dave{bmc::test::tempDir(), "dave"};
    Bytes first;
    Together() {
        group.letIn("ben", kDayMade);
        group.draft.list.admins = {person("ben").address};
        group.letIn("carol", kDayMade);
        group.letIn("dave", kDayMade);
        group.draft.list.history = true;
        first = group.state(kCreated + kHour);
        for (Reader *one : {&alice, &laptop, &ben, &carol, &dave})
            join(*one);
        go(kNow);
        for (Reader *one : {&alice, &laptop, &ben, &carol, &dave})
            CHECK(openGroup(*one, address()).receives);
    }
    std::string address() const {
        return group.address();
    }
    // The reader takes part and has the first state.
    void join(Reader &reader) {
        CHECK(opensAt(reader, group, kNow));
        reader.get(first, kCreated + kHour);
    }
    void go(int64_t now) {
        goOn({&alice, &laptop, &ben, &carol, &dave}, now);
    }
};

// The node of somebody who was off or cut off gets what another node has and what has not run out
// yet, all of it arriving now.
void late(Reader &reader, Reader &from, int64_t now) {
    std::vector<Bytes> objects;
    for (auto &object : from.client->cache().after(0, 100000))
        if (bmc::Wire::header(object.payload)->expires > now)
            objects.push_back(std::move(object.payload));
    reader.get(objects, now);
}
// The objects with a state of the group that the reader's node has.
std::vector<Bytes> states(Reader &reader, const std::string &group) {
    std::vector<Bytes> found;
    for (auto &object : broadcasts(reader))
        if (bmc::Wire::decodeBroadcast(object, group))
            found.push_back(std::move(object));
    return found;
}
// What a plain member of a public group can know of the list. Who is banned and who let whom in is
// in the box, which is for the owner and the admins (docs/groups.md, "The wraps and the box").
bmc::group::List inTheClear(bmc::group::List list) {
    list.banned.reset();
    for (auto &[address, member] : list.members) {
        member.by.clear();
        member.key.clear();
    }
    return list;
}
// All of these have the same newest state, number, members, admins and settled list, as far as each
// can know the list.
void same(std::initializer_list<Reader *> all, const std::string &group) {
    Reader &first = **all.begin();
    const Bytes body = newestState(first, group).sha256;
    const int64_t number = newestState(first, group).number;
    const std::string members = first.members(group), admins = adminsOf(first, group);
    const bmc::group::List list = openGroup(first, group).settled.list;
    for (Reader *one : all) {
        CHECK(newestState(*one, group).sha256 == body);
        CHECK_EQ(newestState(*one, group).number, number);
        CHECK_EQ(one->members(group), members);
        CHECK_EQ(adminsOf(*one, group), admins);
        const bool boxOpen = list.kind == Kind::Private || one->me == list.owner ||
                             std::count(list.admins.begin(), list.admins.end(), one->me) > 0;
        CHECK(openGroup(*one, group).settled.list == (boxOpen ? list : inTheClear(list)));
    }
}
// The chat or the posts of a reader in one string, "ben hello; carol hi".
std::string chatAt(Reader &reader, const std::string &group, bool posts = false) {
    std::string all;
    for (const auto &line : shown(reader, group, posts))
        all += (all.empty() ? "" : "; ") + line;
    return all;
}
// What opens the private chan with this number, from the row that the reader has of it.
bmc::Identity chanOf(Reader &reader, const std::string &group, int64_t number) {
    for (const auto &chan : GroupStore(*reader.mailbox).chans(group))
        if (chan.number == number && !chan.open) {
            bmc::Identity made;
            made.address = chan.address;
            made.chan = true;
            std::memcpy(made.keys.data() + 32, chan.key.data(), 32);
            return made;
        }
    CHECK(!"the reader has the chan");
    return {};
}
// What one person has said into a chan, as the reader's node has it.
std::vector<bmc::group::Message> saidInto(Reader &reader, const bmc::Identity &chan,
                                          const std::string &who) {
    std::vector<bmc::group::Message> found;
    for (const auto &object : arrived(reader)) {
        const auto read = bmc::Wire::decodeMessage(object, chan);
        if (read && nameOf(read->sender.address) == who)
            found.push_back(opened(chan, object));
    }
    return found;
}
int countOf(const std::vector<bmc::group::Message> &messages, Cmd cmd) {
    return int(std::count_if(messages.begin(), messages.end(),
                             [cmd](const auto &one) { return one.cmd == cmd; }));
}

// All five go on, the clock of alice's second computer `off` seconds ahead of the others, or
// behind.
void goOnApart(Together &t, int64_t now, int64_t off) {
    goOn({&t.alice, &t.laptop, &t.ben, &t.carol, &t.dave}, now, &t.laptop, off);
}
// The two computers are together again, at `now` by the clock of the first one: each node gets what
// the other one has, the others of the group what both have, and all go on.
void meet(Together &t, int64_t now, int64_t off = 0) {
    late(t.alice, t.laptop, now);
    late(t.laptop, t.alice, now + off);
    for (Reader *one : {&t.ben, &t.carol, &t.dave}) {
        late(*one, t.alice, now);
        late(*one, t.laptop, now);
    }
    goOnApart(t, now, off);
}
// Whether the newest state of the first program counts over that of the second one. Both have the
// same `rev`, so the one whose body has the lower SHA-256 does.
bool firstWins(Reader &first, Reader &second, const std::string &group) {
    const auto mine = bmc::group::versionOf(newestState(first, group));
    const auto theirs = bmc::group::versionOf(newestState(second, group));
    CHECK_EQ(mine.rev, theirs.rev);
    CHECK(mine.sha256 != theirs.sha256);
    return bmc::group::newer(mine, theirs);
}
// Which of two states with the same rev wins follows from a random key. A test with such races is
// run until each of alice's two computers has won each of them once. `run` says for each race
// whether her first computer has won it.
void untilEachHasWon(const std::function<std::vector<bool>()> &run) {
    std::vector<std::array<bool, 2>> seen;
    for (int i = 0; i < 40; ++i) {
        const std::vector<bool> won = run();
        seen.resize(won.size());
        for (size_t race = 0; race < won.size(); ++race)
            seen[race][won[race]] = true;
        if (std::all_of(seen.begin(), seen.end(), [](const auto &one) { return one[0] && one[1]; }))
            return;
    }
    CHECK(!"each computer has won each race once");
}

// Cut off, the two computers of alice's take out one member each. Both make a state with the number
// 2, and whichever of the two counts, the next one is without both of them. `off` is how far the
// clock of the second computer is off.
std::vector<bool> removedApart(int64_t off) {
    Together t;
    const std::string address = t.address();
    const int64_t now = kNow + 10 * kHour;
    say(t.alice, t.group, said(Cmd::Remove, "carol"), now * 1000);
    say(t.laptop, t.group, said(Cmd::Remove, "dave"), (now + off) * 1000);
    goOn({&t.alice}, now);
    goOn({&t.laptop}, now + off);
    goOn({&t.alice}, now + 60);
    goOn({&t.laptop}, now + off + 60);
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK_EQ(newestState(t.laptop, address).number, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben dave"));
    CHECK_EQ(t.laptop.members(address), std::string("alice ben carol"));
    const bool aliceWins = firstWins(t.alice, t.laptop, address);

    // Together again, a minute after their states: the computer whose state has lost makes the next
    // one at once, as its removal is more than a minute old.
    meet(t, now + 60, off);
    same({&t.alice, &t.laptop, &t.ben}, address);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(3));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(3));
    CHECK_EQ(t.alice.members(address), std::string("alice ben"));
    CHECK_EQ(adminsOf(t.alice, address), std::string("ben"));

    // carol and dave receive nothing more, though ben's next chat comes to their nodes.
    const int64_t later = now + 120;
    goOnApart(t, later, off);
    say(t.ben, t.group, chat("without them"), later * 1000);
    goOnApart(t, later, off);
    for (Reader *one : {&t.alice, &t.laptop, &t.ben})
        CHECK_EQ(chatAt(*one, address), std::string("ben without them"));
    const bmc::Identity third = chanOf(t.alice, address, 3);
    for (Reader *one : {&t.carol, &t.dave}) {
        CHECK_EQ(saidInto(*one, third, "ben").size(), size_t(1));
        CHECK(!openGroup(*one, address).receives);
        CHECK_EQ(chatAt(*one, address), std::string(""));
    }
    // Ten days more, once a day: no other state than the first, the two with the number 2 and the
    // one after them.
    CHECK_EQ(states(t.alice, address).size(), size_t(4));
    for (int day = 1; day <= 10; ++day) {
        goOnApart(t, later + day * kDay, off);
        CHECK_EQ(states(t.alice, address).size(), size_t(4));
    }
    return {aliceWins};
}

// Cut off, one computer sets the text about the group and the other one the admins, at the same
// second. Both orders come through, and of two texts that follow one stays.
std::vector<bool> orderedApart() {
    Together t;
    const std::string address = t.address();
    const auto all = {&t.alice, &t.laptop, &t.ben, &t.carol, &t.dave};
    const int64_t now = kNow + 10 * kHour;
    Order admins;
    admins.admins = std::vector<std::string>{person("ben").address, person("carol").address};
    give(t.alice, t.group, about("A park"), now);
    give(t.laptop, t.group, admins, now);
    goOn({&t.alice}, now);
    goOn({&t.laptop}, now);
    const bool aliceFirst = firstWins(t.alice, t.laptop, address);
    meet(t, now);
    same(all, address);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(3));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(1));
    CHECK_EQ(newestState(t.alice, address).about, std::string("A park"));
    CHECK_EQ(adminsOf(t.alice, address), std::string("ben carol"));
    CHECK_EQ(outbox(t.alice, address), std::string("order done"));
    CHECK_EQ(outbox(t.laptop, address), std::string("order done"));

    // Then both set the text, each to its own. The one whose state has lost says its order again,
    // so that text stays.
    const int64_t later = now + kHour;
    give(t.alice, t.group, about("Roses"), later);
    give(t.laptop, t.group, about("Tulips"), later);
    goOn({&t.alice}, later);
    goOn({&t.laptop}, later);
    const bool aliceSecond = firstWins(t.alice, t.laptop, address);
    meet(t, later);
    same(all, address);
    CHECK_EQ(newestState(t.alice, address).about, std::string(aliceSecond ? "Tulips" : "Roses"));
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(5));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(1));
    CHECK_EQ(adminsOf(t.alice, address), std::string("ben carol"));
    CHECK_EQ(outbox(t.alice, address), std::string("order done; order done"));
    CHECK_EQ(outbox(t.laptop, address), std::string("order done; order done"));

    CHECK_EQ(states(t.alice, address).size(), size_t(7));
    for (int day = 1; day <= 10; ++day) {
        t.go(later + day * kDay);
        CHECK_EQ(states(t.alice, address).size(), size_t(7));
    }
    return {aliceFirst, aliceSecond};
}

// What one person has said that whoever has no key of the group could read: into one of the chans
// of the group while it is public, whatever its number.
std::vector<bmc::group::Message> saidInPublic(Reader &reader, const std::string &group,
                                              const std::string &who) {
    std::vector<bmc::group::Message> found;
    for (int64_t number = 1; number <= 5; ++number)
        for (auto &one : saidInto(reader, bmc::group::publicChan(group, kCreated, number), who))
            found.push_back(std::move(one));
    return found;
}

// Cut off, one computer makes the group public and the other one takes out dave, and then the other
// way round: one makes it private again and the other takes out carol.
std::vector<bool> switchedApart() {
    Together t;
    const std::string address = t.address();
    const int64_t now = kNow + 10 * kHour;
    // ben writes, and takes dave out as well, while his program does not run.
    say(t.ben, t.group, chat("between us"), now * 1000);
    say(t.ben, t.group, post("Garden", "between us too"), now * 1000);
    say(t.ben, t.group, said(Cmd::Remove, "dave"), now * 1000);
    give(t.alice, t.group, kindOf(Kind::Public), now);
    say(t.laptop, t.group, said(Cmd::Remove, "dave"), now * 1000);
    goOn({&t.alice}, now);
    goOn({&t.laptop}, now);
    goOn({&t.alice}, now + 60);
    goOn({&t.laptop}, now + 60);
    CHECK(newestState(t.alice, address).list.kind == Kind::Public);
    CHECK(newestState(t.laptop, address).list.kind == Kind::Private);
    CHECK_EQ(t.laptop.members(address), std::string("alice ben carol"));
    const bool aliceFirst = firstWins(t.alice, t.laptop, address);

    // The two computers come together first, and then ben's program runs again. The group is public
    // without dave at once. Where the public state has won, the state that says so follows a day
    // after the removal has arrived, else it is made at once.
    late(t.alice, t.laptop, now + 60);
    late(t.laptop, t.alice, now + 60);
    goOn({&t.alice, &t.laptop}, now + 60);
    meet(t, now + 60);
    const auto members = {&t.alice, &t.laptop, &t.ben, &t.carol};
    for (Reader *one : members) {
        CHECK(openGroup(*one, address).settled.list.kind == Kind::Public);
        CHECK_EQ(one->members(address), std::string("alice ben carol"));
    }
    t.go(now + kDay);
    same(members, address);
    CHECK(newestState(t.alice, address).list.kind == Kind::Public);
    CHECK(!newestState(t.alice, address).list.members.count(person("dave").address));
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(3));
    const int64_t number = aliceFirst ? 2 : 3;
    CHECK_EQ(newestState(t.alice, address).number, number);
    // What he said about the list still has to go out, to those of that time: into the last private
    // chan, which is the one of the state that took dave out.
    CHECK_EQ(outbox(t.ben, address),
             std::string("chat failed public; post failed public; remove done"));
    CHECK_EQ(countOf(saidInto(t.alice, chanOf(t.alice, address, 2), "ben"), Cmd::Remove), 1);
    say(t.ben, t.group, chat("out loud"), (now + kDay) * 1000);
    t.go(now + kDay);
    for (Reader *one : members)
        CHECK_EQ(chatAt(*one, address), std::string("ben out loud"));

    const int64_t later = now + 2 * kDay;
    give(t.alice, t.group, kindOf(Kind::Private), later);
    say(t.laptop, t.group, said(Cmd::Remove, "carol"), later * 1000);
    goOn({&t.alice}, later);
    goOn({&t.laptop}, later);
    goOn({&t.alice}, later + kDay);
    goOn({&t.laptop}, later + kDay);
    CHECK(newestState(t.alice, address).list.kind == Kind::Private);
    CHECK(newestState(t.laptop, address).list.kind == Kind::Public);
    CHECK(!newestState(t.laptop, address).list.members.count(person("carol").address));
    const bool aliceSecond = firstWins(t.alice, t.laptop, address);
    meet(t, later + kDay);
    same({&t.alice, &t.laptop, &t.ben}, address);
    CHECK(newestState(t.alice, address).list.kind == Kind::Private);
    CHECK_EQ(t.alice.members(address), std::string("alice ben"));
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(5));
    // The private chan has a new number: for the missing member where the private state has won,
    // and for the kind where the public one has.
    CHECK_EQ(newestState(t.alice, address).number, number + (aliceSecond ? 2 : 1));
    CHECK(!openGroup(t.carol, address).receives);
    CHECK_EQ(states(t.alice, address).size(), size_t(7));
    // Of all that ben has said, only what he wrote when the group was public is in a public chan.
    const auto loud = saidInPublic(t.alice, address, "ben");
    CHECK_EQ(loud.size(), size_t(1));
    CHECK(loud[0].cmd == Cmd::Chat);
    CHECK_EQ(loud[0].body, std::string("out loud"));
    return {aliceFirst, aliceSecond};
}

// The object of the one `add` that the reader's node has in this chan.
Bytes theAdd(Reader &reader, const bmc::Identity &chan) {
    std::vector<Bytes> found;
    for (auto &object : arrived(reader))
        if (opensWith(chan, object) && opened(chan, object).cmd == Cmd::Add)
            found.push_back(std::move(object));
    CHECK_EQ(found.size(), size_t(1));
    return found[0];
}
// erin is let in and, ten days later, out again, and everybody has all of it. The `add` comes once
// more, as another object, to a computer that does not have the removal: she stays out.
void addComesAgain() {
    Together t;
    const std::string address = t.address();
    Reader erin{bmc::test::tempDir(), "erin"};
    t.join(erin);
    const auto all = [&](int64_t now) { goOn({&t.alice, &t.ben, &t.carol, &t.dave, &erin}, now); };
    const int64_t day0 = kNow + 10 * kHour;
    say(t.ben, t.group, said(Cmd::Add, "erin"), day0 * 1000);
    all(day0);
    all(day0 + kDay);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben carol dave erin"));
    CHECK(openGroup(erin, address).receives);
    const Bytes add = theAdd(t.ben, t.group.chan(1));
    const int64_t day10 = day0 + 10 * kDay;
    say(t.alice, t.group, said(Cmd::Remove, "erin"), day10 * 1000);
    all(day10);
    all(day10 + 60);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(3));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben carol dave"));

    const int64_t day21 = day0 + 21 * kDay;
    Reader fresh{bmc::test::tempDir(), "alice"}; // a new computer of alice's, its mailbox empty
    CHECK(opensAt(fresh, t.group, day21));
    fresh.get(states(t.alice, address), day21);
    const Bytes again = HandmadeGroup::copy(add);
    for (Reader *one : {&t.alice, &t.ben, &t.carol, &t.dave, &erin, &fresh})
        one->get(again, day21);
    for (int day = 0; day <= 2; ++day)
        goOn({&t.alice, &t.ben, &t.carol, &t.dave, &erin, &fresh}, day21 + day * kDay);
    // The new computer has the add, and nothing else that was said about the list.
    CHECK_EQ(statementsOf(fresh, address).size(), size_t(1));
    CHECK(statementsOf(fresh, address)[0].statement.act == Cmd::Add);
    CHECK_EQ(states(t.alice, address).size(), size_t(3));
    CHECK_EQ(states(fresh, address).size(), size_t(3));
    for (Reader *one : {&t.alice, &t.ben, &t.carol, &t.dave, &erin, &fresh})
        CHECK_EQ(one->members(address), std::string("alice ben carol dave"));
    CHECK(!openGroup(erin, address).receives);
}
// alice's node gets the removal of frank, and the `add` before it only 20 days later: he does not
// get in. Whoever let him in may have given him the key, so the chan's number goes up, once. With
// `runs` her program runs every day in between, so that a state has been said again since the
// removal, which is then done. Without it the computer is off, and the removal still counts.
void addTurnsUp(bool runs) {
    Together t;
    const std::string address = t.address();
    const int64_t day0 = kNow + 10 * kHour, day1 = day0 + kDay, day21 = day0 + 21 * kDay;
    auto add = said(Cmd::Add, "frank"), removal = said(Cmd::Remove, "frank");
    add.time = day0 * 1000; // ben's program says it once more, with the time it had
    t.alice.get(t.group.say("ben", std::move(removal), day1), day1);
    goOn({&t.alice}, day1);
    CHECK_EQ(states(t.alice, address).size(), size_t(1));
    for (int day = 2; runs && day <= 20; ++day)
        goOn({&t.alice}, day0 + day * kDay);
    const size_t before = runs ? 2 : 1; // the first state, and once more
    CHECK_EQ(states(t.alice, address).size(), before);
    t.alice.get(t.group.say("ben", std::move(add), day21), day21);
    goOn({&t.alice}, day21);
    CHECK_EQ(statementsOf(t.alice, address).size(), size_t(2)); // the removal and the add
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben carol dave"));
    CHECK(!newestState(t.alice, address).list.members.count(person("frank").address));
    for (int day = 1; day <= 10; ++day) {
        goOn({&t.alice}, day21 + day * kDay);
        CHECK_EQ(states(t.alice, address).size(), before + 1);
        CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
        CHECK_EQ(t.alice.members(address), std::string("alice ben carol dave"));
    }
}
} // namespace

TEST(groups_together_two_owners_remove) {
    const EasyWork easy;
    // The clocks of the two computers agree, or the second one is 10 minutes ahead or behind.
    for (const int64_t off : {int64_t(0), int64_t(600), int64_t(-600)})
        untilEachHasWon([off] { return removedApart(off); });
}

TEST(groups_together_two_owners_orders) {
    const EasyWork easy;
    untilEachHasWon(orderedApart);
}

TEST(groups_together_two_owners_kind) {
    const EasyWork easy;
    untilEachHasWon(switchedApart);
}

// The owner's computer is off for 20 days. What the others have said meanwhile is all in the next
// state, and of the chat what has not run out comes in.
TEST(groups_together_owner_off) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    Reader erin{bmc::test::tempDir(), "erin"};
    t.join(erin);
    const auto others = [&](int64_t now) { goOn({&t.ben, &t.carol, &t.dave, &erin}, now); };
    const int64_t start = kNow + 10 * kHour;
    std::string week; // the chat of the last 7 days
    const auto adds = [&] { return countOf(saidInto(t.ben, t.group.chan(1), "ben"), Cmd::Add); };
    for (int day = 1; day < 20; ++day) {
        const int64_t now = start + day * kDay;
        const std::string text = "day " + std::to_string(day);
        if (day == 1)
            say(t.ben, t.group, said(Cmd::Add, "erin"), now * 1000);
        if (day == 2)
            say(t.ben, t.group, said(Cmd::Remove, "dave"), now * 1000);
        say(t.carol, t.group, chat(text), now * 1000);
        others(now);
        say(t.ben, t.group, chat(text), (now + 1) * 1000);
        others(now + 1);
        // ben's add of day 1 goes out again 14 days later, not sooner.
        if (day == 14)
            CHECK_EQ(adds(), 1);
        if (day == 15)
            CHECK_EQ(adds(), 2);
        if (day >= 13)
            week += (week.empty() ? "" : "; ") + ("carol " + text + "; ben " + text);
    }
    // ben's statements have gone out once more, 14 days after the first time.
    const auto statements = saidInto(t.ben, t.group.chan(1), "ben");
    CHECK_EQ(countOf(statements, Cmd::Add), 2);
    CHECK_EQ(countOf(statements, Cmd::Remove), 2);

    // Day 20, an hour earlier than the time of the day before: the chat of day 13 is still there.
    const int64_t back = start + 20 * kDay - kHour;
    late(t.alice, t.ben, back);
    const auto all = [&](int64_t now) { goOn({&t.alice, &t.ben, &t.carol, &t.dave, &erin}, now); };
    all(back);
    // The state that is there is said once more, as 14 days are over. The next one follows a minute
    // after the removal that has arrived now.
    CHECK_EQ(states(t.alice, address).size(), size_t(2));
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(1));
    all(back + 59);
    CHECK_EQ(states(t.alice, address).size(), size_t(2));
    all(back + 60);
    CHECK_EQ(states(t.alice, address).size(), size_t(3));
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben carol erin"));
    CHECK_EQ(chatAt(t.alice, address), week);

    say(t.carol, t.group, chat("welcome"), (back + 120) * 1000);
    all(back + 120);
    CHECK_EQ(chatAt(erin, address), std::string("carol welcome"));
    CHECK_EQ(saidInto(t.dave, chanOf(t.alice, address, 2), "carol").size(), size_t(1));
    CHECK(!openGroup(t.dave, address).receives);
    // All 19 days of the old chan, also those after ben took him out, and nothing of the new one.
    CHECK_EQ(messagesOf(t.dave, address).size(), size_t(2 * 19));
    for (int day = 1; day <= 10; ++day) {
        all(back + 60 + day * kDay);
        CHECK_EQ(states(t.alice, address).size(), size_t(3));
    }
}

// An admin removes somebody while their computer is off the network. Meanwhile the chan moves, and
// the removal goes into the new one, with its id and its time.
TEST(groups_together_admin_off) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    const int64_t offline = kNow + 10 * kHour;
    const int64_t row = say(t.ben, t.group, said(Cmd::Remove, "dave"), offline * 1000);
    say(t.ben, t.group, chat("without dave"), offline * 1000);
    t.ben.read(offline);
    CHECK_EQ(outbox(t.ben, address), std::string("remove waits network; chat waits network"));
    const auto removal = bmc::group::readMessage(rowAt(t.ben, row).body);
    CHECK(removal);

    const int64_t removed = offline + kDay;
    say(t.alice, t.group, said(Cmd::Remove, "carol"), removed * 1000);
    goOn({&t.alice, &t.carol, &t.dave}, removed);
    goOn({&t.alice, &t.carol, &t.dave}, removed + 60);
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK_EQ(t.alice.members(address), std::string("alice ben dave"));

    // ben's node gets it. While his program has not caught up, nothing goes out.
    const int64_t back = removed + kDay;
    late(t.ben, t.alice, back);
    for (int i = 0; i < 3; ++i)
        t.ben.client->step(back, true, false);
    CHECK_EQ(newestState(t.ben, address).number, int64_t(2));
    CHECK_EQ(outbox(t.ben, address), std::string("remove waits network; chat waits network"));
    CHECK(groupJobs(t.ben).empty());
    CHECK(spooled(t.ben).empty());

    const auto all = [&](int64_t now) { goOn({&t.alice, &t.ben, &t.carol, &t.dave}, now); };
    all(back);
    const bmc::Identity &former = t.group.chan(1);
    const bmc::Identity current = chanOf(t.alice, address, 2);
    const auto bens = saidInto(t.alice, current, "ben");
    CHECK_EQ(bens.size(), size_t(2));
    const auto sent = std::find_if(bens.begin(), bens.end(),
                                   [](const auto &one) { return one.cmd == Cmd::Remove; });
    CHECK(sent != bens.end());
    CHECK(sent->id == removal->id);
    CHECK_EQ(sent->time, removal->time);
    // It counts, and a minute later the next state says so.
    all(back + 59);
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    all(back + 60);
    CHECK_EQ(newestState(t.alice, address).number, int64_t(3));
    CHECK_EQ(t.alice.members(address), std::string("alice ben"));
    same({&t.alice, &t.ben}, address);
    const auto chats = messagesOf(t.alice, address);
    CHECK_EQ(chats.size(), size_t(1));
    CHECK_EQ(chats[0].body, std::string("without dave"));
    CHECK_EQ(chats[0].time, back * 1000);
    CHECK(saidInto(t.alice, former, "ben").empty());
}

// The coordinator's program misses an `add`. ben's program says it again in the next chan.
TEST(groups_together_missed_add) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    Reader erin{bmc::test::tempDir(), "erin"};
    t.join(erin);
    const auto atBenAndCarol = [&](const std::string &members) {
        CHECK_EQ(t.ben.members(address), members);
        CHECK_EQ(t.carol.members(address), members);
    };
    const int64_t now = kNow + 10 * kHour;
    const int64_t row = say(t.ben, t.group, said(Cmd::Add, "erin"), now * 1000);
    goOn({&t.ben, &t.carol, &t.dave, &erin}, now); // alice's computers are cut off
    const auto add = bmc::group::readMessage(rowAt(t.ben, row).body);
    CHECK(add);
    atBenAndCarol("alice ben carol dave erin");

    const int64_t removed = now + kHour;
    say(t.alice, t.group, said(Cmd::Remove, "dave"), removed * 1000);
    const auto all = [&](int64_t at) { goOn({&t.alice, &t.ben, &t.carol, &t.dave, &erin}, at); };
    all(removed);
    atBenAndCarol("alice ben carol erin");
    // The state without her comes to all of them, and nothing is said after it yet.
    goOn({&t.alice}, removed + 60);
    for (Reader *one : {&t.ben, &t.carol, &t.dave, &erin}) {
        late(*one, t.alice, removed + 60);
        one->read(removed + 60);
    }
    CHECK(!newestState(t.carol, address).list.members.count(person("erin").address));
    atBenAndCarol("alice ben carol erin");
    all(removed + 60);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK(!newestState(t.alice, address).list.members.count(person("erin").address));
    const auto again = saidInto(t.alice, chanOf(t.alice, address, 2), "ben");
    CHECK_EQ(again.size(), size_t(1));
    CHECK(again[0].cmd == Cmd::Add);
    CHECK(again[0].id == add->id);
    CHECK_EQ(again[0].time, add->time);
    atBenAndCarol("alice ben carol erin");

    all(removed + 60 + kDay - 1);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(2));
    all(removed + 60 + kDay);
    CHECK_EQ(newestState(t.alice, address).rev, int64_t(3));
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));
    CHECK(newestState(t.alice, address).list.members.count(person("erin").address));
    atBenAndCarol("alice ben carol erin");
    CHECK(openGroup(erin, address).receives);
    say(t.carol, t.group, chat("there you are"), (removed + 60 + kDay) * 1000);
    all(removed + 60 + kDay);
    CHECK_EQ(chatAt(erin, address), std::string("carol there you are"));
}

TEST(groups_together_old_add) {
    const EasyWork easy;
    addComesAgain();
    addTurnsUp(true);
    addTurnsUp(false);
}

// A computer wakes up with a post that is worked out and not handed over, after the chan has moved.
TEST(groups_together_wake) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    const int64_t asleep = kNow + 10 * kHour;
    say(t.carol, t.group, post("Garden", "roses"), asleep * 1000);
    makeReady(t.carol, asleep);
    CHECK_EQ(outbox(t.carol, address), std::string("post works"));
    CHECK_EQ(rowsOf(t.carol, address).at(0).chan, t.group.chan(1).address);
    const int64_t removed = asleep + kHour;
    say(t.alice, t.group, said(Cmd::Remove, "dave"), removed * 1000);
    goOn({&t.alice, &t.ben, &t.dave}, removed);
    goOn({&t.alice, &t.ben, &t.dave}, removed + 60);
    CHECK_EQ(newestState(t.alice, address).number, int64_t(2));

    // Awake in that second, she writes before her node has got anything.
    const int64_t woke = removed + 60;
    say(t.carol, t.group, chat("good morning"), woke * 1000);
    t.carol.client->step(woke, true, false);
    CHECK(spooled(t.carol).empty());
    late(t.carol, t.alice, woke);
    for (int i = 0; i < 3; ++i)
        t.carol.client->step(woke, true, false);
    CHECK_EQ(newestState(t.carol, address).number, int64_t(2));
    CHECK(spooled(t.carol).empty());
    CHECK_EQ(outbox(t.carol, address), std::string("post works; chat waits network"));

    goOn({&t.alice, &t.ben, &t.carol, &t.dave}, woke);
    CHECK_EQ(outbox(t.carol, address), std::string(""));
    CHECK_EQ(saidInto(t.alice, chanOf(t.alice, address, 2), "carol").size(), size_t(2));
    CHECK(saidInto(t.alice, t.group.chan(1), "carol").empty());
    for (Reader *one : {&t.alice, &t.ben}) {
        CHECK_EQ(chatAt(*one, address), std::string("carol good morning"));
        CHECK_EQ(chatAt(*one, address, true), std::string("carol Garden: roses"));
    }
    CHECK_EQ(saidInto(t.dave, chanOf(t.alice, address, 2), "carol").size(), size_t(2));
    CHECK(!openGroup(t.dave, address).receives);
    CHECK(messagesOf(t.dave, address).empty());
    CHECK(messagesOf(t.dave, address, true).empty());
}

// The owner sets a lower limit while somebody has written in the hour already.
TEST(groups_together_limits) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    const auto all = {&t.alice, &t.laptop, &t.ben, &t.carol, &t.dave};
    const int64_t hour = kNow + 10 * kHour; // an hour of the clock begins
    for (const char *text : {"one", "two", "three"})
        say(t.carol, t.group, chat(text), (hour + 600) * 1000);
    t.go(hour + 600);
    Order four;
    four.limits = newestState(t.alice, address).list.limits;
    four.limits->chat.hour = 4;
    give(t.alice, t.group, four, hour + 700);
    t.go(hour + 700);
    CHECK_EQ(newestState(t.carol, address).list.limits.chat.hour, int64_t(4));
    say(t.carol, t.group, chat("four"), (hour + 800) * 1000);
    say(t.carol, t.group, chat("five"), (hour + 800) * 1000);
    t.go(hour + 800);
    CHECK_EQ(outbox(t.carol, address), std::string("chat waits room"));
    // Ten minutes into the next hour: at its turn a slow reader still counts it in this one.
    CHECK_EQ(rowsOf(t.carol, address).at(0).next, hour + kHour + 600);
    const std::string upToFour = "carol one; carol two; carol three; carol four";
    for (Reader *one : all)
        CHECK_EQ(chatAt(*one, address), upToFour);
    for (const int64_t now : {hour + kHour, hour + kHour + 599}) {
        t.go(now);
        CHECK_EQ(outbox(t.carol, address), std::string("chat waits room"));
    }
    t.go(hour + kHour + 600);
    CHECK_EQ(outbox(t.carol, address), std::string(""));
    for (Reader *one : all) {
        CHECK_EQ(chatAt(*one, address), upToFour + "; carol five");
        CHECK(GroupStore(*one->mailbox).folds(address).empty());
    }
}

// The chats or the posts of three months, written by the members in turn.
struct Written {
    bmc::group::Cmd cmd;
    int count = 0;
    std::string all, kept; // and those that the computer that was away has
    // The next one is written. Of what it was away for, the computer that comes back at `back` gets
    // what has not run out by then.
    void next(const Together &t, const std::vector<Reader *> &here, int64_t now, bool away,
              int64_t back) {
        Reader &writer = *here[count % here.size()];
        const bool isPost = cmd == Cmd::Post;
        const std::string text = (isPost ? "post " : "chat ") + std::to_string(count);
        ++count;
        say(writer, t.group, isPost ? post("News", text) : chat(text), now * 1000);
        const std::string line = nameOf(writer.me) + (isPost ? " News: " : " ") + text;
        all += (all.empty() ? "" : "; ") + line;
        if (!away || now + bmc::group::lifeOf(cmd) > back)
            kept += (kept.empty() ? "" : "; ") + line;
    }
};

// Three months in which nothing changes. The second computer of alice's is off for five weeks.
TEST(groups_together_months) {
    const EasyWork easy;
    Together t;
    const std::string address = t.address();
    const int64_t goesOff = 20, comesBack = 55; // the second computer, in days
    const int64_t back = kNow + comesBack * kDay + kHour;
    Written chats{Cmd::Chat}, posts{Cmd::Post};
    for (int round = 0; round < 90 * 8; ++round) {
        const int64_t now = kNow + kHour + round * 3 * kHour, day = round / 8;
        const bool away = day >= goesOff && day < comesBack;
        if (round == comesBack * 8)
            late(t.laptop, t.alice, now);
        // Whoever is there writes in turn: a chat every day and a post every week, in another round
        // of the day than the one in which the state is said again. A computer that is busy with a
        // message of its own may see the other one say it, and then says none.
        const std::vector<Reader *> here =
            away ? std::vector<Reader *>{&t.alice, &t.ben, &t.carol}
                 : std::vector<Reader *>{&t.alice, &t.laptop, &t.ben, &t.carol};
        if (round % 8 == 3)
            chats.next(t, here, now, away, back);
        if (round % 56 == 3)
            posts.next(t, here, now, away, back);
        if (away)
            goOn({&t.alice, &t.ben, &t.carol}, now);
        else
            goOn({&t.alice, &t.laptop, &t.ben, &t.carol}, now);
    }
    CHECK_EQ(chats.count, 90);
    CHECK_EQ(posts.count, 13);
    // Something had run out by day 55, of the chat and of the posts.
    CHECK(chats.kept != chats.all);
    CHECK(posts.kept != posts.all);
    for (Reader *one : {&t.alice, &t.laptop, &t.ben, &t.carol}) {
        CHECK_EQ(newestState(*one, address).rev, int64_t(1));
        CHECK_EQ(newestState(*one, address).number, int64_t(1));
        CHECK_EQ(outbox(*one, address), std::string(""));
        const bool second = one == &t.laptop;
        CHECK_EQ(chatAt(*one, address), second ? chats.kept : chats.all);
        CHECK_EQ(chatAt(*one, address, true), second ? posts.kept : posts.all);
    }
    // The first state, and six times once more, 14 days after the last one. Which computers of
    // alice's say it each time may change without a fault.
    const size_t objects = states(t.alice, address).size();
    CHECK(objects >= 7 && objects <= 14);
}

// ben removes carol, and then carol leaves, or alice removes her on her laptop, or neither. The
// laptop hears all of it. alice's first computer has heard none of it and may make a state that
// still has her. The laptop takes her out, and alice undoes ben there: carol stays out, for her own
// word and alice's are not ben's to take back. When ben alone has put her out, she is back.
TEST(groups_together_undo_after_leave) {
    const EasyWork easy;
    enum class Also { Leaves, Alice, Nothing };
    const std::vector<std::pair<Also, bool>> cases{{Also::Leaves, false},
                                                   {Also::Leaves, true},
                                                   {Also::Alice, false},
                                                   {Also::Alice, true},
                                                   {Also::Nothing, true}};
    for (const auto &[also, between] : cases) {
        Together t;
        const std::string address = t.address(), carol = person("carol").address;
        say(t.ben, t.group, said(Cmd::Remove, "carol"), (kNow + 100) * 1000);
        handOut(t.ben, kNow + 100);
        Reader &other = also == Also::Alice ? t.laptop : t.carol;
        if (also == Also::Leaves)
            say(t.carol, t.group, said(Cmd::Leave), (kNow + 110) * 1000);
        else if (also == Also::Alice)
            say(t.laptop, t.group, said(Cmd::Remove, "carol"), (kNow + 110) * 1000);
        handOut(other, kNow + 110);
        pass({&t.ben, &t.carol, &t.laptop}, kNow + 120);
        t.laptop.readAll(kNow + 120);
        if (between) {
            give(t.alice, t.group, about("new words"), kNow + 200);
            goOn({&t.alice}, kNow + 200);
            t.laptop.get(broadcasts(t.alice), kNow + 300);
            goOn({&t.laptop}, kNow + 300);
        }
        goOn({&t.laptop}, kNow + kDay + 200);
        CHECK(!newestState(t.laptop, address).list.members.count(carol));
        bmc::group::Order order;
        order.undo = bmc::group::Undo{person("ben").address, kNow, {}};
        give(t.laptop, t.group, order, kNow + kDay + 300);
        goOn({&t.laptop}, kNow + kDay + 300);
        goOn({&t.laptop}, kNow + 2 * kDay + 400);
        CHECK_EQ(newestState(t.laptop, address).list.members.count(carol),
                 size_t(also == Also::Nothing));
    }
}
