// A silent group (docs/groups.md, "The next state"): the program that runs a group whose newest
// state is 28 days old, or that has none, puts nothing into its chan and asks the members for a
// newer one with a `group-recover` of the coordinator, until a state that is that new has come. Or
// it goes on with what it has: by itself a day later, or on the owner's word.
#include "group_world.h"
#include <bmc/group_state.h>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::group::Cmd;
using bmc::group::Kind;
using namespace fake;

namespace {
// The P of the first state of a Run, and when a program that has nothing newer is silent.
constexpr int64_t kPublished = kCreated + kHour;
constexpr int64_t kSilent = kPublished + bmc::group::kStateLife;

// What somebody writes to get in.
bmc::group::Message request(const std::string &words) {
    auto message = said(Cmd::Request);
    message.words = words;
    return message;
}
// A hide of a message that is not here: the owner may hide any.
bmc::group::Message hide() {
    auto message = said(Cmd::Hide);
    message.messages = {Bytes(32, 1)};
    return message;
}
// The questions about a newer state that have come to the reader's node, each as "created:rev".
std::vector<std::string> questions(Reader &reader, const std::string &group) {
    std::vector<std::string> found;
    for (const auto &object : broadcasts(reader)) {
        const auto read = bmc::Wire::decodeBroadcast(object, group);
        if (!read)
            continue;
        if (const auto named = bmc::group::readRecover(read->message.body))
            found.push_back(std::to_string(named->created) + ":" + std::to_string(named->rev));
    }
    return found;
}
std::string named(int64_t created, int64_t rev) {
    return std::to_string(created) + ":" + std::to_string(rev);
}
// The requests for public keys that have come to the reader's node.
int getpubkeys(Reader &reader) {
    int count = 0;
    for (const auto &object : reader.client->cache().after(0, 2000))
        count += bmc::Wire::header(object.payload)->type == 0;
    return count;
}
std::string create(Reader &reader, const std::string &title) {
    return reader.client->groups().create(*reader.mailbox, *reader.vault, reader.me, title, {},
                                          kNow * 1000);
}
std::string restore(Reader &reader, const std::string &title, int64_t now) {
    return reader.client->groups().restore(*reader.mailbox, *reader.vault, reader.me, title, now);
}
// The groups' turn of a program that has not caught up with the network.
void behind(Reader &reader, int64_t now) {
    reader.client->groups().tick(reader.client->cache(), *reader.mailbox, *reader.vault, now,
                                 false);
}
} // namespace

// alice's program was off for 40 days. What she says waits, nothing goes out but the question,
// which names what she has, and `asked` tells since when it is out.
TEST(groups_asking_members) {
    const EasyWork easy;
    {
        Run r;
        r.group.draft.requests = true;
        // carol is on the list without a key, which her program would ask for.
        r.group.draft.list.members[person("carol").address] = {
            int(kDayMade), person("alice").address, {}};
        r.group.nextChan();
        r.alice.takeLetters();
        r.start();
        const std::string address = r.address();
        const Bytes first = newestState(r.alice, address).sha256;
        const int64_t now = kCreated + 40 * kDay;
        r.alice.get(r.group.tell("erin", request("Let me in"), now), now);
        scanned(r.alice, now);
        const size_t messages = arrived(r.alice).size();
        say(r.alice, r.group, chat("hello"), now * 1000);
        say(r.alice, r.group, post("News", "text"), now * 1000);
        say(r.alice, r.group, said(Cmd::Add, "zoe"), now * 1000);
        give(r.alice, r.group, about("walls"), now);
        goOn({&r.alice}, now);
        CHECK_EQ(outbox(r.alice, address),
                 std::string("chat waits members; post waits members; add waits members; "
                             "order waits members; question out"));
        CHECK(openGroup(r.alice, address).asked == now);
        CHECK(questions(r.alice, address) == std::vector<std::string>{named(kCreated, 1)});
        // It lives 28 days, and it is all that has gone out: no state, nothing into the chan, no
        // `owner` message, and no key is asked for.
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2)); // the first state, and the question
        CHECK_EQ(bmc::Wire::header(broadcasts(r.alice).back())->expires, now + 28 * kDay);
        CHECK_EQ(arrived(r.alice).size(), messages);
        CHECK_EQ(getpubkeys(r.alice), 0);
        CHECK(r.alice.mailbox->jobs().empty());
        // What waits can be taken back as ever: the question is no state that could have it.
        const auto rows = rowsOf(r.alice, address);
        CHECK(cancel(r.alice, rows.at(2).row)); // the add, which was said before the question
        CHECK(cancel(r.alice, rows.at(3).row)); // the order
        CHECK_EQ(outbox(r.alice, address),
                 std::string("chat waits members; post waits members; question out"));

        // A day after the members were asked first the group goes on by itself, and not before:
        // one state, a thousand higher, which says so, with all that waited in it. Then what she
        // said goes into its chan, and nothing is asked any more.
        say(r.alice, r.group, said(Cmd::Add, "zoe"), now * 1000);
        give(r.alice, r.group, about("walls"), now);
        goOn({&r.alice}, now + kDay - 1);
        CHECK(openGroup(r.alice, address).due == now + kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
        goOn({&r.alice, &r.dave}, now + kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
        const auto &next = newestState(r.alice, address);
        CHECK_EQ(next.rev, int64_t(1001));
        CHECK(next.restored);
        CHECK_EQ(next.restored->rev, int64_t(1));
        CHECK(next.restored->sha256 == first);
        CHECK_EQ(next.restored->next, int64_t(1001));
        CHECK(next.list.members.count(person("zoe").address));
        CHECK_EQ(next.about, std::string("walls"));
        CHECK(shown(r.dave, address) == list({"alice hello"}));
        CHECK(shown(r.dave, address, true) == list({"alice News: text"}));
        CHECK(!openGroup(r.alice, address).asked);
        // Nothing more is made of it.
        goOn({&r.alice}, now + 3 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
    }
    // What was in work when the group turns silent waits as well, and its object goes.
    Run r;
    r.group.draft.requests = true;
    r.alice.takeLetters();
    r.start();
    const std::string address = r.address();
    const int64_t before = kSilent - 60;
    r.alice.get(r.group.tell("erin", request("Let me in"), before), before);
    scanned(r.alice, before);
    say(r.alice, r.group, chat("hello"), before * 1000);
    say(r.alice, r.group, said(Cmd::Add, "zoe"), before * 1000);
    say(r.alice, r.group, hide(), before * 1000);
    give(r.alice, r.group, about("walls"), before);
    tick(r.alice, before);
    CHECK_EQ(outbox(r.alice, address),
             std::string("chat works; add works; hide works; order works; asks works; "
                         "state works; owner works"));
    tick(r.alice, kSilent);
    CHECK_EQ(outbox(r.alice, address),
             std::string("chat waits members; add waits members; hide waits members; "
                         "order waits members; asks waits members; question works"));
    CHECK_EQ(r.alice.mailbox->jobs().size(), size_t(1));
    CHECK(openGroup(r.alice, address).asked == 0); // the node has not been given it yet
    CHECK(cancel(r.alice, rowsOf(r.alice, address).at(3).row)); // the order
    CHECK_EQ(outbox(r.alice, address),
             std::string("chat waits members; add waits members; hide waits members; "
                         "asks waits members; question works"));
}

// What was made on the last day and is handed over after it does not go. A question goes only
// while the group is silent, names what is here, and only for a program that has caught up.
TEST(groups_asking_members_late) {
    const EasyWork easy;
    {
        Run r;
        r.alice.takeLetters();
        r.start();
        const std::string address = r.address();
        say(r.alice, r.group, chat("hello"), (kSilent - 60) * 1000);
        give(r.alice, r.group, about("walls"), kSilent - 60);
        makeReady(r.alice, kSilent - 60);
        CHECK_EQ(outbox(r.alice, address),
                 std::string("chat works; order works; state works; owner works"));
        deliver(r.alice, kSilent);
        CHECK(spooled(r.alice).empty());
        handOut(r.alice, kSilent);
        CHECK_EQ(spooled(r.alice).size(), size_t(1));
        CHECK_EQ(outbox(r.alice, address),
                 std::string("chat waits members; order waits members; question out"));
    }
    // What the node has already stays as it is: it is lost when it does not come back.
    {
        Run r;
        r.start();
        say(r.alice, r.group, chat("hello"), (kSilent - 60) * 1000);
        handOut(r.alice, kSilent - 60);
        tick(r.alice, kSilent);
        // Also the newest state, which was said again that day.
        CHECK_EQ(outbox(r.alice, r.address()), std::string("chat out; state out; question works"));
        tick(r.alice, kSilent + kHour);
        CHECK_EQ(outbox(r.alice, r.address()), std::string("chat failed lost; question works"));
    }
    const int64_t now = kCreated + 40 * kDay;
    // The newest state has been said again, so the group is silent no more, and the program has
    // not looked yet.
    {
        Run r;
        r.start();
        makeReady(r.alice, now);
        r.alice.get(r.group.again(now - kHour), now);
        scanned(r.alice, now);
        deliver(r.alice, now);
        CHECK(spooled(r.alice).empty());
        tick(r.alice, now);
        CHECK(rowsOf(r.alice, r.address()).empty());
        CHECK(!openGroup(r.alice, r.address()).asked);
    }
    // A newer state has come that is old too: the question names the wrong one.
    {
        Run r;
        r.start();
        makeReady(r.alice, now);
        r.alice.get(r.group.state(now - 30 * kDay), now);
        scanned(r.alice, now);
        deliver(r.alice, now);
        CHECK(spooled(r.alice).empty());
        handOut(r.alice, now);
        CHECK_EQ(spooled(r.alice).size(), size_t(1));
    }
    // The program is behind the network.
    Run r;
    r.start();
    makeReady(r.alice, now);
    behind(r.alice, now);
    deliver(r.alice, now);
    CHECK(spooled(r.alice).empty());
    tick(r.alice, now);
    deliver(r.alice, now);
    CHECK_EQ(spooled(r.alice).size(), size_t(1));
}

// Nothing fails because the group is silent: what cannot go waits for the members, and is judged
// when there is a state again.
TEST(groups_asking_members_nothing_fails) {
    const EasyWork easy;
    // An `add` that was said so long before the newest state that no list would go by it.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        say(r.alice, r.group, said(Cmd::Add, "zoe"), kNow * 1000);
        const int64_t published = kNow + 40 * kDay;
        r.alice.get(r.group.state(published), published);
        scanned(r.alice, published);
        tick(r.alice, published + 28 * kDay);
        CHECK_EQ(outbox(r.alice, address), std::string("add waits members; question works"));
    }
    // A chat that was written while the group was private goes into no public chan.
    Run r;
    r.start();
    const std::string address = r.address();
    say(r.alice, r.group, chat("between us"), kNow * 1000);
    r.group.draft.list.kind = Kind::Public;
    ++r.group.draft.number;
    const int64_t published = kNow + kHour;
    r.alice.get(r.group.state(published), published);
    scanned(r.alice, published);
    tick(r.alice, published + 28 * kDay);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits members; question works"));
}

// The question is made once the program has caught up, and `asked` is when it went out: not a day
// before, and not again for a program that is closed and opened.
TEST(groups_asking_members_day) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t now = kCreated + 40 * kDay;
    say(r.alice, r.group, chat("hello"), now * 1000);
    r.alice.client->step(now, true, false);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits network")); // that counts first
    CHECK(openGroup(r.alice, address).asked == 0);
    r.alice.restart();
    const int64_t later = now + 3 * kDay;
    goOn({&r.alice}, later);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits members; question out"));
    CHECK(openGroup(r.alice, address).asked == later);
    CHECK_EQ(questions(r.alice, address).size(), size_t(1));
    r.alice.restart();
    goOn({&r.alice}, later + kDay - 1); // the second before it goes on by itself
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits members; question out"));
    CHECK(openGroup(r.alice, address).asked == later);
    CHECK_EQ(questions(r.alice, address).size(), size_t(1));
    // A program that is behind the network goes on with nothing, however late it is.
    behind(r.alice, later + 2 * kDay);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits network; question out"));

    // A question that the node refuses has asked nobody: `asked` is that of the next one.
    Run s;
    s.start();
    handOut(s.alice, now);
    tick(s.alice, now); // the look after the handover
    CHECK(openGroup(s.alice, s.address()).asked == now);
    const auto job = jobOf(s.alice, rowsOf(s.alice, s.address()).at(0).row);
    reject(s.alice, job, bmc::test::readFile(spoolOf(s.alice, job.id)), now + 60);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("question waits later"));
    CHECK(openGroup(s.alice, s.address()).asked == 0);
    CHECK(!openGroup(s.alice, s.address()).due); // nothing goes on: nobody has been asked
    handOut(s.alice, now + 60 + kHour);
    tick(s.alice, now + 60 + kHour);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("question out"));
    CHECK(openGroup(s.alice, s.address()).asked == now + 60 + kHour);

    // A clock that was 5 hours ahead when the question went out: that time counts as now.
    Run t;
    t.start();
    handOut(t.alice, now + 5 * kHour);
    tick(t.alice, now);
    CHECK(openGroup(t.alice, t.address()).asked == now);
    CHECK(openGroup(t.alice, t.address()).due == now + kDay);

    // A question that the node has not been given has asked nobody, however old it is.
    Run u;
    u.start();
    tick(u.alice, now);
    tick(u.alice, now + 5 * kDay);
    CHECK_EQ(outbox(u.alice, u.address()), std::string("question works"));
    CHECK(!openGroup(u.alice, u.address()).due);
}

// A newer state that is old as well is asked about anew, and so is the same one after 28 days,
// while `asked` stays. A state that is alive ends it all, and what waited goes into its chan.
TEST(groups_asking_members_again) {
    const EasyWork easy;
    // alice's program has had the group only since long after that state was made, so it does not
    // go on by itself: it waits for her word.
    Run r;
    r.first = r.group.state(kPublished);
    CHECK(opensAt(r.alice, r.group, kCreated + 39 * kDay));
    r.alice.get(r.first, kPublished);
    r.join(r.dave);
    goOn({&r.dave}, kNow);
    const std::string address = r.address();
    const int64_t first = kCreated + 40 * kDay;
    r.alice.read(first);
    say(r.alice, r.group, chat("hello"), first * 1000);
    goOn({&r.alice}, first);
    CHECK(openGroup(r.alice, address).asked == first);

    const int64_t second = first + kHour;
    r.alice.get(r.group.state(second - 30 * kDay), second);
    goOn({&r.alice}, second);
    CHECK(questions(r.alice, address) ==
          (std::vector<std::string>{named(kCreated, 1), named(kCreated, 2)}));
    CHECK(openGroup(r.alice, address).asked == first);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits members; question out"));

    const int64_t third = second + 28 * kDay;
    goOn({&r.alice}, third - 1);
    CHECK_EQ(questions(r.alice, address).size(), size_t(2));
    goOn({&r.alice}, third);
    CHECK(questions(r.alice, address) ==
          (std::vector<std::string>{named(kCreated, 1), named(kCreated, 2), named(kCreated, 2)}));
    CHECK(openGroup(r.alice, address).asked == first);
    CHECK(!openGroup(r.alice, address).due);

    const int64_t alive = third + kHour;
    const Bytes state = r.group.state(alive);
    r.alice.get(state, alive);
    r.dave.get(state, alive);
    goOn({&r.alice, &r.dave}, alive);
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    CHECK(!openGroup(r.alice, address).asked);
    CHECK(shown(r.dave, address) == list({"alice hello"}));
}

// A question that is made anew after the node has had one, and that the node then refuses, or
// never gets, does not take back that the members were asked.
TEST(groups_asking_members_refused) {
    const EasyWork easy;
    for (const bool refused : {true, false}) {
        // alice's program has had the group only since long after these states were made, so it
        // does not go on by itself.
        Run r;
        r.first = r.group.state(kPublished);
        CHECK(opensAt(r.alice, r.group, kCreated + 39 * kDay));
        r.alice.get(r.first, kPublished);
        const std::string address = r.address();
        const int64_t first = kCreated + 40 * kDay;
        r.alice.read(first);
        handOut(r.alice, first);
        tick(r.alice, first);
        CHECK(openGroup(r.alice, address).asked == first);
        // A day later a newer state has come that is old as well: the question is made anew.
        const int64_t second = first + kDay;
        r.alice.get(r.group.state(second - 32 * kDay), second);
        scanned(r.alice, second);
        makeReady(r.alice, second);
        const int64_t row = rowsOf(r.alice, address).at(0).row;
        CHECK_EQ(rowAt(r.alice, row).body, bmc::group::writeRecover({kCreated, 2}));
        const auto job = jobOf(r.alice, row);
        if (refused) {
            deliver(r.alice, second); // the node gets it
            reject(r.alice, job, bmc::test::readFile(spoolOf(r.alice, job.id)), second + 60);
            CHECK_EQ(outbox(r.alice, address), std::string("question waits later"));
        } else {
            // Stopped between handedOver() and the writing of the file: the node never had it.
            CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, job, second));
            r.alice.client->groups().handedOver(*r.alice.mailbox, job, second);
            r.alice.restart();
            tick(r.alice, second);
            CHECK_EQ(outbox(r.alice, address), std::string("question works"));
        }
        CHECK(openGroup(r.alice, address).asked == first);
    }
}

// By its title with no state in the node, the question asks for any. No question where a group is
// being made, in a group of others, in one that alice only follows, and in one that a server runs.
TEST(groups_asking_members_none) {
    const EasyWork easy;
    {
        Reader laptop{bmc::test::tempDir(), "alice"};
        const std::string address = restore(laptop, "Yosemite", kNow);
        goOn({&laptop}, kNow);
        CHECK_EQ(outbox(laptop, address), std::string("question out"));
        CHECK(questions(laptop, address) == std::vector<std::string>{named(0, 0)});
        CHECK(openGroup(laptop, address).asked == kNow);
    }
    const int64_t now = kCreated + 40 * kDay;
    {
        // A state that is closed to this program is one of the network all the same: the group is
        // silent 28 days after it, also when nothing else is due then, and the question names it.
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
        group.draft.list.members.at(group.owner.address).key =
            bmc::group::publicKeys(person("carol")).encryption;
        Reader laptop{bmc::test::tempDir(), "alice"};
        laptop.get(group.state(kPublished), kPublished);
        const std::string address = restore(laptop, "Yosemite", kNow);
        goOn({&laptop}, kNow);
        CHECK(!openGroup(laptop, address).state);
        CHECK(rowsOf(laptop, address).empty());
        tick(laptop, kSilent);
        CHECK_EQ(outbox(laptop, address), std::string("question works"));
        goOn({&laptop}, kSilent);
        CHECK(questions(laptop, address) == std::vector<std::string>{named(kCreated, 1)});
        CHECK(openGroup(laptop, address).asked == kSilent);
        goOn({&laptop}, kSilent + 2 * kDay); // there is nothing that it could go on from
        CHECK_EQ(outbox(laptop, address), std::string("question out"));
        CHECK(!openGroup(laptop, address).due);
    }
    {
        Reader alice{bmc::test::tempDir(), "alice"};
        const std::string address = create(alice, "Lyell");
        alice.client->step(kNow, true, false);
        alice.client->step(now, true, false); // it waits for the network, however long
        CHECK_EQ(outbox(alice, address), std::string("order waits network"));
        CHECK(!openGroup(alice, address).asked);
        goOn({&alice}, now);
        CHECK_EQ(outbox(alice, address), std::string("order done"));
        CHECK(questions(alice, address).empty());
    }
    {
        Run r;
        r.start();
        goOn({&r.dave}, now);
        CHECK(rowsOf(r.dave, r.address()).empty());
        CHECK(!openGroup(r.dave, r.address()).asked);
    }
    {
        HandmadeGroup square{"alice", "Square", Kind::Public, kCreated};
        Reader alice{bmc::test::tempDir(), "alice"};
        CHECK(opens(alice, square));
        alice.get(square.state(kPublished), kPublished);
        goOn({&alice}, now);
        CHECK(openGroup(alice, square.address()).state);
        CHECK(rowsOf(alice, square.address()).empty());
        CHECK(!openGroup(alice, square.address()).asked);
    }
    Run r;
    r.group.draft.server = Bytes(8, 1);
    r.start();
    goOn({&r.alice}, now);
    CHECK(rowsOf(r.alice, r.address()).empty());
    CHECK(!openGroup(r.alice, r.address()).asked);
    CHECK(questions(r.alice, r.address()).empty());
}

// A group that was closed long ago: no question, and nothing goes on, also on a computer that
// comes to it by its title.
TEST(groups_restoring_closed) {
    const EasyWork easy;
    Run r;
    r.group.draft.closed = true;
    r.start();
    const std::string address = r.address();
    const int64_t now = kCreated + 40 * kDay;
    Reader laptop{bmc::test::tempDir(), "alice"};
    laptop.get(r.first, now);
    CHECK_EQ(restore(laptop, "Yosemite", now), address);
    goOn({&r.alice}, now);
    goOn({&laptop}, now);
    for (Reader *reader : {&r.alice, &laptop}) {
        CHECK(openGroup(*reader, address).settled.closed);
        CHECK(!openGroup(*reader, address).asked);
        CHECK(rowsOf(*reader, address).empty());
        CHECK_EQ(broadcasts(*reader).size(), size_t(1)); // the state that it has
        CHECK(reader->mailbox->jobs().empty());
    }
}

// A mailbox that is 10 days old: the states since then come by themselves, nobody is asked, and
// what waited goes into the chan that the group has now.
TEST(groups_restoring_old_copy) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t now = kCreated + 10 * kDay;
    say(r.alice, r.group, chat("hello"), now * 1000);
    r.alice.client->step(now, true, false);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits network"));
    CHECK(!openGroup(r.alice, address).asked);
    // Since then erin was let in, with a new chan.
    r.group.letIn("erin", kDayMade + 5);
    r.group.nextChan();
    const Bytes state = r.group.state(now - 2 * kDay);
    r.alice.get(state, now);
    r.dave.get(state, now);
    goOn({&r.alice, &r.dave}, now);
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    CHECK(!openGroup(r.alice, address).asked);
    CHECK(questions(r.alice, address).empty());
    CHECK(shown(r.dave, address) == list({"alice hello"}));
    CHECK_EQ(arrived(r.alice).size(), size_t(1));
    CHECK(opensWith(r.group.chan(3), arrived(r.alice)[0]));
}

// Stopped after every step, also between the handover and the writing of the file: the node is
// given one question, and `asked` is when it got it.
TEST(groups_asking_members_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) {
        Run r;
        r.start();
        const std::string address = r.address();
        int64_t now = kCreated + 40 * kDay;
        const auto stop = [&] {
            r.alice.restart();
            now += off;
        };
        readAndLook(r.alice, now);
        stop(); // 0: the question is made
        for (int i = 0; i < 3; ++i)
            deliver(r.alice, now, false);
        stop(); // 1: its proof of work has ended
        readAndLook(r.alice, now);
        const auto jobs = groupJobs(r.alice);
        CHECK_EQ(jobs.size(), size_t(1));
        CHECK_EQ(jobs[0].state, std::string("ready"));
        CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, jobs[0], now));
        r.alice.client->groups().handedOver(*r.alice.mailbox, jobs[0], now);
        stop(); // 2: the row says that it is out, and there is no file
        readAndLook(r.alice, now);
        deliver(r.alice, now);
        const int64_t asked = now;
        CHECK_EQ(spooled(r.alice).size(), size_t(1));
        stop(); // 3: the file is there
        pass({&r.alice, &r.ben, &r.dave}, now);
        stop(); // 4: the node has offered it
        readAndLook(r.alice, now);
        stop(); // 5: it has come back
        r.go(now);
        CHECK_EQ(outbox(r.alice, address), std::string("question out"));
        CHECK_EQ(questions(r.alice, address).size(), size_t(1));
        CHECK(openGroup(r.alice, address).asked == asked);
    }
}

// carol has a newer state than alice's program, and gives it back: the group goes on from that one,
// a day after the members were asked first.
TEST(groups_asking_members_newer) {
    const EasyWork easy;
    Run r;
    r.group.letIn("carol", kDayMade);
    r.group.nextChan();
    r.start();
    Reader carol{bmc::test::tempDir(), "carol"};
    r.join(carol);
    carol.read(kNow);
    const std::string address = r.address();
    // erin was let in by a state that has not come to alice's program.
    r.group.letIn("erin", kDayMade);
    r.group.nextChan();
    const Bytes second = r.group.state(kCreated + 2 * kHour);
    carol.get(second, kCreated + 2 * kHour);
    carol.read(kNow);

    const int64_t now = kCreated + 40 * kDay;
    goOn({&r.alice, &carol}, now);
    CHECK(openGroup(r.alice, address).sentBy.empty()); // it came as a broadcast
    goOn({&r.alice, &carol}, now + kHour);
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    CHECK(openGroup(r.alice, address).sentBy == carol.me);
    CHECK(questions(r.alice, address) ==
          (std::vector<std::string>{named(kCreated, 1), named(kCreated, 2)}));
    CHECK(openGroup(r.alice, address).asked == now);
    CHECK(openGroup(r.alice, address).due == now + kDay);
    goOn({&r.alice}, now + kDay - 1);
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    goOn({&r.alice}, now + kDay);
    const auto &next = newestState(r.alice, address);
    CHECK_EQ(next.rev, int64_t(1002));
    CHECK(next.restored);
    CHECK_EQ(next.restored->rev, int64_t(2));
    CHECK(next.list.members.count(person("erin").address));
    CHECK(openGroup(r.alice, address).sentBy.empty());
}

// Both computers of alice's ask, and no member is on: the one that knows less gets the newer state
// from the other one, and in the end both have the same one.
TEST(groups_asking_members_owners) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    group.draft.rev = 16;
    const Bytes seventeen = group.state(kCreated + kHour);
    group.draft.rev = 19;
    const Bytes twenty = group.state(kCreated + 2 * kHour);
    const std::string address = group.address();
    Reader desk{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(desk, group, kNow));
    desk.get(seventeen, kCreated + kHour);
    CHECK(opensAt(laptop, group, kNow));
    laptop.get({seventeen, twenty}, kCreated + 2 * kHour);
    goOn({&desk, &laptop}, kNow);
    CHECK_EQ(newestState(desk, address).rev, int64_t(17));

    const int64_t now = kCreated + 40 * kDay;
    goOn({&desk, &laptop}, now);
    goOn({&desk, &laptop}, now + kHour); // the laptop's answer has gone out
    CHECK_EQ(newestState(desk, address).rev, int64_t(20));
    CHECK(openGroup(desk, address).sentBy == laptop.me);
    CHECK(openGroup(laptop, address).sentBy.empty());
    goOn({&desk, &laptop}, now + kDay);
    CHECK_EQ(newestState(desk, address).rev, int64_t(1020));
    CHECK(newestState(desk, address).sha256 == newestState(laptop, address).sha256);
    CHECK_EQ(newestState(desk, address).restored->rev, int64_t(20));
    CHECK(rowsOf(desk, address).empty());
    CHECK(rowsOf(laptop, address).empty());
    CHECK(!openGroup(desk, address).asked);
    CHECK(!openGroup(laptop, address).asked);
}

// What carol gives back is not 28 days old: the group is silent no more, the question goes, and the
// next state is one higher as any.
TEST(groups_asking_members_live) {
    const EasyWork easy;
    Run r;
    r.group.letIn("carol", kDayMade);
    r.group.nextChan();
    r.start();
    Reader carol{bmc::test::tempDir(), "carol"};
    r.join(carol);
    carol.read(kNow);
    const std::string address = r.address();
    const int64_t now = kCreated + 40 * kDay;
    const Bytes second = r.group.state(now - 10 * kDay);
    carol.get(second, now - 10 * kDay);
    carol.read(now - 10 * kDay);
    goOn({&r.alice, &carol}, now);
    CHECK(openGroup(r.alice, address).asked == now);
    goOn({&r.alice, &carol}, now + kHour);
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    CHECK(!openGroup(r.alice, address).asked);
    CHECK(rowsOf(r.alice, address).empty());
    CHECK(openGroup(r.alice, address).sentBy == carol.me);
    { // a program that does not run the group says nothing of who sent what
        const Without without(r.alice, "alice");
        tick(r.alice, now + 2 * kHour);
        CHECK(openGroup(r.alice, address).sentBy.empty());
    }
    give(r.alice, r.group, about("walls"), now + 3 * kHour);
    goOn({&r.alice}, now + 3 * kHour);
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(3));
    CHECK(!newestState(r.alice, address).restored);
}

// *Go on*: the owner's word that the newest state here is the one to go on from.
TEST(groups_asking_members_go_on) {
    const EasyWork easy;
    const int64_t now = kCreated + 40 * kDay;
    // The state goes out at once.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const Bytes first = newestState(r.alice, address).sha256;
        goOn({&r.alice}, now);
        CHECK(openGroup(r.alice, address).asked == now);
        give(r.alice, r.group, takingOver(first), now + 600);
        goOn({&r.alice, &r.dave}, now + 600);
        CHECK_EQ(newestState(r.dave, address).rev, int64_t(1001));
        CHECK(newestState(r.dave, address).restored->sha256 == first);
        CHECK_EQ(outbox(r.alice, address), std::string("order done"));
        CHECK(!openGroup(r.alice, address).asked);
    }
    // The state before the newest one is not what would go on: the group still waits.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const Bytes before = newestState(r.alice, address).sha256;
        r.alice.get(r.group.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
        goOn({&r.alice}, kNow);
        goOn({&r.alice}, now);
        give(r.alice, r.group, takingOver(before), now);
        goOn({&r.alice}, now);
        CHECK_EQ(outbox(r.alice, address), std::string("question out; order failed gone"));
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
        CHECK(openGroup(r.alice, address).asked == now);
        CHECK(openGroup(r.alice, address).due == now + kDay);
    }
    // On both computers of alice's, before either sees what the other one makes: one list, both
    // orders done, and still done two states later.
    {
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
        admit(group, {"dave"});
        const Bytes first = group.state(kCreated + kHour);
        const std::string address = group.address();
        Reader desk{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"};
        for (Reader *one : {&desk, &laptop}) {
            CHECK(opensAt(*one, group, kNow));
            one->get(first, kCreated + kHour);
        }
        goOn({&desk, &laptop}, kNow);
        goOn({&desk, &laptop}, now);
        const Bytes newest = newestState(desk, address).sha256;
        give(desk, group, takingOver(newest), now + 600);
        give(laptop, group, takingOver(newest), now + 600);
        handOut(desk, now + 600);
        handOut(laptop, now + 600);
        goOn({&desk, &laptop}, now + 600);
        CHECK_EQ(newestState(desk, address).rev, int64_t(1001));
        CHECK(newestState(desk, address).sha256 == newestState(laptop, address).sha256);
        CHECK_EQ(outbox(desk, address), std::string("order done"));
        CHECK_EQ(outbox(laptop, address), std::string("order done"));
        for (const char *text : {"walls", "trees"}) {
            give(desk, group, about(text), now + 700);
            goOn({&desk, &laptop}, now + 700);
        }
        CHECK_EQ(newestState(laptop, address).rev, int64_t(1003));
        CHECK_EQ(outbox(laptop, address), std::string("order done"));
    }
    // Taken back before the state is out: the state goes too. While the program is behind, the
    // word waits.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        goOn({&r.alice}, now);
        const int64_t row =
            give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), now);
        behind(r.alice, now);
        CHECK_EQ(outbox(r.alice, address), std::string("question out; order waits network"));
        tick(r.alice, now);
        CHECK_EQ(outbox(r.alice, address), std::string("question out; order works; state works"));
        CHECK(cancel(r.alice, row));
        CHECK_EQ(outbox(r.alice, address), std::string("question out"));
        goOn({&r.alice}, now);
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(1));
        CHECK(r.alice.mailbox->jobs().empty());
    }
    // Without the identity nobody can tell whether the group is silent: the word waits.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        goOn({&r.alice}, now);
        give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), now);
        const Without without(r.alice, "alice");
        tick(r.alice, now);
        CHECK_EQ(outbox(r.alice, address), std::string("order waits network"));
    }
    // The other computer's state is here before this one has made its own: done without it, and
    // done it stays, also when the group goes on once more from a later state.
    {
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
        admit(group, {"dave"});
        const Bytes first = group.state(kCreated + kHour);
        const std::string address = group.address();
        Reader desk{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"};
        for (Reader *one : {&desk, &laptop}) {
            CHECK(opensAt(*one, group, kNow));
            one->get(first, kCreated + kHour);
        }
        goOn({&desk, &laptop}, kNow);
        goOn({&desk, &laptop}, now);
        const Bytes newest = newestState(desk, address).sha256;
        give(desk, group, takingOver(newest), now + 600);
        give(laptop, group, takingOver(newest), now + 600);
        handOut(desk, now + 600);
        pass({&desk, &laptop}, now + 600);
        goOn({&desk, &laptop}, now + 600);
        CHECK_EQ(outbox(laptop, address), std::string("order done"));
        CHECK_EQ(questions(laptop, address).size(), size_t(2));
        CHECK_EQ(broadcasts(laptop).size(), size_t(4)); // the first state, the questions, desk's
        const int64_t again = now + 600 + 28 * kDay;
        goOn({&desk}, again);
        CHECK_EQ(newestState(desk, address).rev, int64_t(1001)); // the old word counts no more
        goOn({&desk}, again + kDay);
        CHECK_EQ(newestState(desk, address).rev, int64_t(2001));
        laptop.get(broadcasts(desk).back(), again + kDay);
        goOn({&laptop}, again + kDay);
        CHECK_EQ(newestState(laptop, address).rev, int64_t(2001));
        CHECK_EQ(outbox(laptop, address), std::string("order done"));
    }
    // It stays done too when the other computer has gone on from a later state than this one had.
    {
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
        admit(group, {"dave"});
        const Bytes first = group.state(kCreated + kHour),
                    second = group.state(kCreated + 2 * kHour);
        const std::string address = group.address();
        Reader desk{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"};
        CHECK(opensAt(desk, group, kNow));
        desk.get({first, second}, kCreated + 2 * kHour);
        CHECK(opensAt(laptop, group, kNow));
        laptop.get(first, kCreated + kHour);
        for (Reader *one : {&desk, &laptop}) { // apart from each other
            goOn({one}, kNow);
            goOn({one}, now);
            give(*one, group, takingOver(newestState(*one, address).sha256), now);
            goOn({one}, now);
            CHECK_EQ(outbox(*one, address), std::string("order done"));
        }
        CHECK_EQ(newestState(laptop, address).rev, int64_t(1001));
        laptop.get(broadcasts(desk).back(), now);
        goOn({&laptop}, now);
        CHECK_EQ(newestState(laptop, address).rev, int64_t(1002));
        // What it had made itself is given back, as the group has gone on without that.
        CHECK_EQ(outbox(laptop, address), std::string("order done; state waits"));
    }
    // A group that is not silent has nothing to go on from, and the word stands alone.
    Run r;
    r.start();
    const std::string address = r.address();
    const Bytes newest = newestState(r.alice, address).sha256;
    auto both = takingOver(newest);
    both.about = "walls";
    CHECK(refusal(r.alice, address, ordered(both)) == bmc::Code::Argument);
    give(r.alice, r.group, takingOver(newest), kNow);
    goOn({&r.alice}, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order failed gone"));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(1));
}
