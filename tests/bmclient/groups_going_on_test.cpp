// How a silent group goes on (docs/groups.md, "The next state"): the program that runs it reads the
// states that the members give back, and makes the next state, a thousand higher than the newest
// one here, by itself a day after they were asked, or on the owner's word (`takeOver`).
#include "group_world.h"
#include <bmc/group_state.h>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using namespace fake;

namespace {
// The P of the first state of a Run, and when a program that has nothing newer is silent.
constexpr int64_t kPublished = kCreated + kHour;
constexpr int64_t kSilent = kPublished + bmc::group::kStateLife;

std::string restore(Reader &reader, const std::string &title, int64_t now) {
    return reader.client->groups().restore(*reader.mailbox, *reader.vault, reader.me, title, now);
}
} // namespace

// A state that was made on the last day before the silence does not go out once the group is
// silent. The one that the group goes on with does, also when the handover comes days later.
TEST(groups_going_on_before) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t before = kSilent - 60;
    give(r.alice, r.group, about("walls"), before);
    makeReady(r.alice, before);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    const auto old = jobOf(r.alice, rowsOf(r.alice, address).at(1).row);
    CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, old, before));
    CHECK(!r.alice.client->groups().mayGo(*r.alice.mailbox, old, kSilent));
    deliver(r.alice, kSilent);
    CHECK(spooled(r.alice).empty());

    goOn({&r.alice}, kSilent);
    CHECK(openGroup(r.alice, address).asked == kSilent);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2)); // the first state, and the question
    makeReady(r.alice, kSilent + kDay);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; question out; state works"));
    const auto next = jobOf(r.alice, rowsOf(r.alice, address).at(2).row);
    CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, next, kSilent + 4 * kDay));
    deliver(r.alice, kSilent + 4 * kDay);
    CHECK_EQ(spooled(r.alice).size(), size_t(1));
    goOn({&r.alice, &r.dave}, kSilent + 4 * kDay);
    CHECK_EQ(newestState(r.dave, address).rev, int64_t(1001));
    CHECK_EQ(newestState(r.dave, address).about, std::string("walls"));
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));

    // One that the node has had before is waited for as any state, and the owner's word waits for
    // the members all that while.
    Run s;
    s.start();
    give(s.alice, s.group, about("walls"), before);
    handOut(s.alice, before);
    give(s.alice, s.group, takingOver(newestState(s.alice, address).sha256), kSilent + 60);
    tick(s.alice, kSilent + 60);
    CHECK_EQ(outbox(s.alice, address),
             std::string("order out; state out; order waits members; question works"));
    tick(s.alice, before + kHour); // and then it is lost
    CHECK_EQ(outbox(s.alice, address),
             std::string("order works; order works; question works; state works"));
}

// A computer that has nothing but the title: nothing goes on by itself, and the newest of what the
// members give back counts. dave, who was put out, has an older state with himself in it.
TEST(groups_restoring_members) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol", "dave"});
    const Bytes old = group.state(kPublished);
    group.putOut("dave");
    group.nextChan();
    const Bytes last = group.state(kCreated + 2 * kHour);
    const std::string address = group.address();
    Reader ben{bmc::test::tempDir(), "ben"}, carol{bmc::test::tempDir(), "carol"},
        dave{bmc::test::tempDir(), "dave"};
    for (Reader *one : {&ben, &carol, &dave}) {
        CHECK(opensAt(*one, group, kNow));
        one->get(old, kPublished);
    }
    ben.get(last, kCreated + 2 * kHour);
    carol.get(last, kCreated + 2 * kHour);
    goOn({&ben, &carol, &dave}, kNow);

    // 50 days after the last state, on a new computer of alice's: its node has nothing.
    const int64_t now = kCreated + 2 * kHour + 50 * kDay;
    Reader laptop{bmc::test::tempDir(), "alice"};
    CHECK_EQ(restore(laptop, "Yosemite", now), address);
    goOn({&laptop}, now);
    const int64_t week = now + 7 * kDay;
    goOn({&laptop}, week);
    CHECK(!openGroup(laptop, address).state);
    CHECK(!openGroup(laptop, address).due);
    CHECK_EQ(outbox(laptop, address), std::string("question out"));

    laptop.get(group.tell("dave", givingBack(old), week), week);
    goOn({&laptop}, week);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(1));
    CHECK(newestState(laptop, address).list.members.count(dave.me));
    CHECK(openGroup(laptop, address).sentBy == dave.me);
    laptop.get(group.tell("carol", givingBack(last), week), week);
    goOn({&laptop}, week);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(2));
    CHECK(!newestState(laptop, address).list.members.count(dave.me));
    CHECK(openGroup(laptop, address).sentBy == carol.me);
    // States that old were not alive while this mailbox had the group: it still waits.
    goOn({&laptop}, week + 7 * kDay);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(2));
    CHECK(!openGroup(laptop, address).due);

    // In the other order dave's changes nothing.
    {
        Reader second{bmc::test::tempDir(), "alice"};
        CHECK_EQ(restore(second, "Yosemite", week), address);
        goOn({&second}, week);
        second.get(group.tell("carol", givingBack(last), week), week);
        second.get(group.tell("dave", givingBack(old), week), week);
        goOn({&second}, week);
        CHECK_EQ(newestState(second, address).rev, int64_t(2));
        CHECK(openGroup(second, address).sentBy == carol.me);
        CHECK_EQ(GroupStore(*second.mailbox).states(address).size(), size_t(1));
        // The same state said again, later than what is here: that P counts, so the group is
        // alive. Who gave it first stays.
        second.get(group.tell("ben", givingBack(group.again(week - kDay)), week), week);
        goOn({&second}, week);
        CHECK(!openGroup(second, address).asked);
        CHECK(openGroup(second, address).sentBy == carol.me);
    }

    // *Go on*: all members read the next state, dave does not.
    const int64_t word = week + 7 * kDay;
    give(laptop, group, takingOver(newestState(laptop, address).sha256), word);
    goOn({&laptop, &ben, &carol, &dave}, word);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(1002));
    CHECK_EQ(laptop.members(address), std::string("alice ben carol"));
    CHECK_EQ(newestState(ben, address).rev, int64_t(1002));
    CHECK_EQ(newestState(carol, address).rev, int64_t(1002));
    CHECK(!openGroup(dave, address).receives);
    CHECK_EQ(newestState(dave, address).rev, int64_t(1));
}

// What ben, an admin, has said into the chan of the state that comes back counts: the next state
// has whom he let in, and not whom he put out.
TEST(groups_restoring_reads) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol", "dave"});
    const Bytes state = group.state(kPublished);
    const std::string address = group.address();
    const int64_t now = kCreated + 52 * kDay;
    Reader laptop{bmc::test::tempDir(), "alice"};
    CHECK_EQ(restore(laptop, "Yosemite", now), address);
    laptop.get(group.say("ben", said(Cmd::Add, "erin"), now - 10 * kDay), now - 10 * kDay);
    laptop.get(group.say("ben", said(Cmd::Remove, "dave"), now - 9 * kDay), now - 9 * kDay);
    goOn({&laptop}, now);
    // A mailbox that a build from before has made has no column for who gave a state back.
    damage(laptop, "ALTER TABLE group_states DROP COLUMN sent_by");
    laptop.restart();
    laptop.get(group.tell("carol", givingBack(state), now), now);
    goOn({&laptop}, now);
    CHECK(openGroup(laptop, address).sentBy == person("carol").address);
    CHECK_EQ(laptop.members(address), std::string("alice ben carol erin"));
    give(laptop, group, takingOver(newestState(laptop, address).sha256), now);
    goOn({&laptop}, now);
    const auto &next = newestState(laptop, address);
    CHECK_EQ(next.rev, int64_t(1001));
    CHECK(next.list.members.count(person("erin").address));
    CHECK(!next.list.members.count(person("dave").address));
}

// What is no state of this group, or an older one than the newest here, is dropped, and what comes
// after it is read.
TEST(groups_restoring_wrong) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol"});
    const Bytes first = group.state(kPublished); // in the chan before erin came
    group.letIn("erin", kDayMade);
    group.nextChan();
    const Bytes second = group.state(kCreated + 2 * kHour);
    const std::string address = group.address();
    const int64_t now = kCreated + 40 * kDay;
    Reader laptop{bmc::test::tempDir(), "alice"};
    CHECK_EQ(restore(laptop, "Yosemite", now), address);
    goOn({&laptop}, now);
    const auto gives = [&](const Bytes &object) {
        laptop.get(group.tell("carol", givingBack(object), now), now);
    };
    gives(second);
    goOn({&laptop}, now);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(2));
    const auto held = [&] {
        const GroupStore store(*laptop.mailbox);
        return std::to_string(store.states(address).size()) + " states, " +
               std::to_string(store.chans(address).size()) + " chans, " +
               std::to_string(store.lines(address).size()) + " lines";
    };
    const std::string before = held();

    HandmadeGroup other{"alice", "Other", Kind::Private, kCreated};
    Bytes damaged = group.state(kCreated + 3 * kHour); // newer, with one byte changed
    damaged.back() ^= 1;
    // A newer state whose box does not open here: it is made for the owner with another's key.
    auto &mine = group.draft.list.members.at(group.owner.address).key;
    const auto real = mine;
    mine = bmc::group::publicKeys(person("carol")).encryption;
    const Bytes closed = group.state(kCreated + 3 * kHour);
    mine = real;
    const std::vector<Bytes> wrong{first,
                                   other.state(kPublished),
                                   group.question(0, 0, now),
                                   group.say("carol", chat("hi"), now),
                                   damaged,
                                   closed,
                                   Bytes(195000, 0)}; // a message of 260,000 bytes
    for (const Bytes &object : wrong)
        gives(object);
    // A `state` message with no object, which no program writes.
    const std::string bare = "{\"app\":\"ynotbit\",\"type\":\"group\",\"version\":1,"
                             "\"cmd\":\"state\",\"group\":\"" +
                             address + "\"}";
    laptop.get(bmc::Wire::encodeMessage(person("carol"),
                                        bmc::Wire::publicIdentity(group.coordinator), "", bare,
                                        now + 4 * kDay),
               now);
    // In the chan such a message is nothing, however good the state is.
    laptop.get(group.say("carol", givingBack(group.state(kCreated + 3 * kHour)), now), now);
    goOn({&laptop}, now);
    CHECK_EQ(held(), before);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(2));
    CHECK(openGroup(laptop, address).sentBy == person("carol").address);

    // What comes after all of that is read.
    for (const Bytes &object : wrong)
        gives(object);
    gives(group.state(kCreated + 4 * kHour));
    goOn({&laptop}, now);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(6));
    CHECK_EQ(GroupStore(*laptop.mailbox).states(address).size(), size_t(2));
}

// A new group with the title of one whose last state the node has, long ago: that one is the group,
// its members are asked, and it goes on only at the owner's word.
TEST(groups_restoring_dead) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    const Bytes state = group.state(kPublished);
    const std::string address = group.address();
    const int64_t now = kCreated + 40 * kDay;
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.get(state, kPublished);
    CHECK_EQ(alice.client->groups().create(*alice.mailbox, *alice.vault, alice.me, "Yosemite", {},
                                           now * 1000),
             address);
    goOn({&alice}, now);
    CHECK_EQ(outbox(alice, address), std::string("order failed exists; question out"));
    CHECK(openGroup(alice, address).asked == now);
    goOn({&alice}, now + 7 * kDay);
    CHECK(!openGroup(alice, address).due);
    CHECK_EQ(newestState(alice, address).rev, int64_t(1));
    CHECK_EQ(broadcasts(alice).size(), size_t(2)); // the old state, and the question
    give(alice, group, takingOver(newestState(alice, address).sha256), now + 7 * kDay);
    goOn({&alice}, now + 7 * kDay);
    CHECK_EQ(newestState(alice, address).rev, int64_t(1001));
}

// Stopped after every step, also between the handover and the writing of the file: the node is
// given one question and one state.
TEST(groups_going_on_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) {
        Run r;
        r.start();
        const std::string address = r.address();
        const int64_t asked = kCreated + 40 * kDay;
        goOn({&r.alice}, asked);
        int64_t now = asked + kDay;
        const auto stop = [&] {
            r.alice.restart();
            now += off;
        };
        readAndLook(r.alice, now);
        stop(); // 0: the state is made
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
        for (int i = 0; i < 3; ++i)
            deliver(r.alice, now);
        CHECK_EQ(spooled(r.alice).size(), size_t(1));
        stop(); // 3: the file is there
        pass({&r.alice, &r.ben, &r.dave}, now);
        stop(); // 4: the node has offered it
        readAndLook(r.alice, now);
        stop(); // 5: it has come back
        r.go(now);
        CHECK_EQ(outbox(r.alice, address), std::string(""));
        CHECK_EQ(broadcasts(r.alice).size(), size_t(3)); // first state, question, next state
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(1001));
        CHECK_EQ(newestState(r.ben, address).rev, int64_t(1001));
    }
}

// A silent group that turns live again while its going-on state is still in work drops that state
// and does not hand it over, whether a fresh copy of the same state moved its P forward or the
// clock stepped back across silentFrom.
TEST(groups_going_on_alive_again) {
    const EasyWork easy;
    // A fresh copy of the same state arrives while the going-on state is in work (both *Go on* and
    // by itself).
    for (const bool byWord : {true, false}) {
        Run r;
        r.start();
        const std::string address = r.address();
        int64_t now = kCreated + 40 * kDay;
        goOn({&r.alice}, now);
        if (byWord)
            give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), now);
        else
            now += kDay;
        makeReady(r.alice, now);
        const auto rows = rowsOf(r.alice, address);
        const auto stateRow = std::find_if(
            rows.begin(), rows.end(), [](const auto &row) { return !row.cmd && row.body.empty(); });
        CHECK(stateRow != rows.end());
        const auto job = jobOf(r.alice, stateRow->row);
        CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, job, now));

        r.alice.get(r.group.tell("ben", givingBack(r.group.again(now - kDay)), now), now);
        r.alice.client->delivery().scan(r.alice.client->cache(), *r.alice.mailbox, *r.alice.vault,
                                        now, 512, 150, &r.alice.client->groups());
        CHECK(!r.alice.client->groups().mayGo(*r.alice.mailbox, job, now));
        deliver(r.alice, now);
        CHECK(spooled(r.alice).empty());

        readAndLook(r.alice, now);
        CHECK_EQ(outbox(r.alice, address), std::string(byWord ? "order failed gone" : ""));
        CHECK(groupJobs(r.alice).empty());
        goOn({&r.alice, &r.ben, &r.dave}, now);
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(1));
        CHECK(!newestState(r.alice, address).restored);
        CHECK_EQ(newestState(r.dave, address).rev, int64_t(1));
    }
    // Another order waiting alongside *Go on* still goes out in a normal next state, not rev+1000.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const int64_t now = kCreated + 40 * kDay;
        goOn({&r.alice}, now);
        give(r.alice, r.group, about("live"), now);
        give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), now);
        makeReady(r.alice, now);
        r.alice.get(r.group.tell("ben", givingBack(r.group.again(now - kDay)), now), now);
        goOn({&r.alice, &r.dave}, now);
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
        CHECK(!newestState(r.alice, address).restored);
        CHECK_EQ(newestState(r.dave, address).about, std::string("live"));
        CHECK_EQ(outbox(r.alice, address), std::string("order done; order failed gone"));
    }
    // The clock steps back 2 hours across silentFrom while the going-on state is in work.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const int64_t fast = kSilent + kHour;
        goOn({&r.alice}, fast);
        give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), fast);
        makeReady(r.alice, fast);
        const auto rows = rowsOf(r.alice, address);
        const auto stateRow = std::find_if(
            rows.begin(), rows.end(), [](const auto &row) { return !row.cmd && row.body.empty(); });
        CHECK(stateRow != rows.end());
        const auto job = jobOf(r.alice, stateRow->row);
        CHECK(r.alice.client->groups().mayGo(*r.alice.mailbox, job, fast));

        const int64_t real = kSilent - kHour;
        CHECK(!r.alice.client->groups().mayGo(*r.alice.mailbox, job, real));
        deliver(r.alice, real);
        CHECK(spooled(r.alice).empty());

        readAndLook(r.alice, real);
        // The going-on state and its job are dropped; because 28 days minus an hour is past
        // kStateAgain (14 days), the live group instead starts a normal repeat of rev 1.
        CHECK(!GroupStore(*r.alice.mailbox).hasJob(job.id));
        CHECK_EQ(outbox(r.alice, address), std::string("order failed gone; state works"));
        const auto afterRows = rowsOf(r.alice, address);
        const auto repeatRow =
            std::find_if(afterRows.begin(), afterRows.end(),
                         [](const auto &row) { return !row.cmd && row.body.empty(); });
        CHECK(repeatRow != afterRows.end());
        CHECK(repeatRow->message == repeatRow->base);
        CHECK(!repeatRow->earlier);
        goOn({&r.alice, &r.dave}, real);
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(1));
        CHECK(!newestState(r.alice, address).restored);
        CHECK_EQ(newestState(r.dave, address).rev, int64_t(1));
    }
    // A going-on state whose handover was refused does not hold back a live group.
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const int64_t now = kCreated + 40 * kDay;
        goOn({&r.alice}, now);
        give(r.alice, r.group, takingOver(newestState(r.alice, address).sha256), now);
        handOut(r.alice, now);
        const auto rows = rowsOf(r.alice, address);
        const auto stateRow = std::find_if(
            rows.begin(), rows.end(), [](const auto &row) { return !row.cmd && row.body.empty(); });
        CHECK(stateRow != rows.end());
        const auto job = jobOf(r.alice, stateRow->row);
        reject(r.alice, job, bmc::test::readFile(spoolOf(r.alice, job.id)), now);
        CHECK_EQ(outbox(r.alice, address),
                 std::string("question out; order waits later; state waits later"));

        r.alice.get(r.group.tell("ben", givingBack(r.group.again(now - kDay)), now), now);
        readAndLook(r.alice, now);
        CHECK_EQ(outbox(r.alice, address), std::string("order failed gone"));
    }
}
