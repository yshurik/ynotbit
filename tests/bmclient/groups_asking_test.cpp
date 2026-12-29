// A silent group (docs/groups.md, "The next state"): the program that runs a group whose newest
// state is 28 days old, or that has none, puts nothing into its chan and asks the members for a
// newer one with a `group-recover` of the coordinator, until a state that is that new has come.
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
    goOn({&r.alice}, later + kDay);
    CHECK_EQ(outbox(r.alice, address), std::string("chat waits members; question out"));
    CHECK(openGroup(r.alice, address).asked == later);
    CHECK_EQ(questions(r.alice, address).size(), size_t(1));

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
}

// A newer state that is old as well is asked about anew, and so is the same one after 28 days,
// while `asked` stays. A state that is alive ends it all, and what waited goes into its chan.
TEST(groups_asking_members_again) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t first = kCreated + 40 * kDay;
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

    const int64_t alive = third + kHour;
    const Bytes state = r.group.state(alive);
    r.alice.get(state, alive);
    r.dave.get(state, alive);
    goOn({&r.alice, &r.dave}, alive);
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    CHECK(!openGroup(r.alice, address).asked);
    CHECK(shown(r.dave, address) == list({"alice hello"}));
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
