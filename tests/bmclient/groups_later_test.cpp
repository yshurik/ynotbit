// A state that turns up late (docs/groups.md, "The next state"): a member comes back with a state
// that the group has gone on without. The program that runs the group keeps it aside, its next
// state names it, and the owner may take it over (`takeOver`).
#include "group_world.h"
#include <bmc/group_state.h>
#include <bmc/hash.h>
#include <optional>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using namespace fake;

namespace {
// The P of `rev` 17, when a program that has nothing newer is silent, when alice's computer goes on
// by itself, and when carol is back.
constexpr int64_t kPublished = kCreated + kHour;
constexpr int64_t kSilent = kPublished + bmc::group::kStateLife;
constexpr int64_t kGoneOn = kSilent + kDay;
constexpr int64_t kBack = kGoneOn + 10 * kDay;

// The SHA-256 of the body of the state in this object.
Bytes shaOf(const std::string &group, const Bytes &object) {
    const auto read = bmc::Wire::decodeBroadcast(object, group);
    CHECK(read);
    return bmc::hash(bmc::Digest::Sha256, bmc::view(read->message.body));
}
// The object of the state with this SHA-256, as the node of the reader has it.
Bytes objectOf(Reader &reader, const std::string &group, const Bytes &sha256) {
    for (const Bytes &object : states(reader, group))
        if (shaOf(group, object) == sha256)
            return object;
    CHECK(!"the node has the state");
    return {};
}
// The state in this object, as somebody opens it.
bmc::group::State openedBy(const std::string &name, const std::string &group, const Bytes &object) {
    const auto read = bmc::Wire::decodeBroadcast(object, group);
    CHECK(read);
    const auto who = person(name);
    auto state = bmc::group::readState(read->message.body, group, {encryptionKey(who), {}});
    CHECK(state);
    return std::move(*state);
}

// alice's group: her computer has `rev` 17 and no more. ben and carol have `rev` 20 too, which lets
// erin in: another computer of alice's made it, and is gone. ben is an admin.
struct Late {
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, ben{bmc::test::tempDir(), "ben"},
        carol{bmc::test::tempDir(), "carol"};
    std::string address;
    Bytes first, branch; // the objects of 17 and 20

    // `alike`: 20 has the same people and settings as 17. `closed`: 20 closes the group.
    explicit Late(bool alike = false, bool closed = false) : address(group.address()) {
        admit(group, {"carol", "dave"});
        group.draft.rev = 16;
        first = group.state(kPublished);
        group.draft.rev = 19;
        if (!alike) {
            group.letIn("erin", kDayMade);
            group.nextChan();
        }
        group.draft.closed = closed;
        branch = group.state(kPublished + kDay);
        for (Reader *one : {&alice, &ben, &carol}) {
            CHECK(opensAt(*one, group, kNow));
            one->get(first, kPublished);
            if (one != &alice)
                one->get(branch, kPublished + kDay);
            goOn({one}, kNow);
        }
    }
    // alice's computer hears nothing of the group for 28 days: it asks the members, and goes on by
    // itself a day later.
    void goesOn() {
        goOn({&alice}, kSilent);
        goOn({&alice}, kGoneOn);
        CHECK_EQ(newestState(alice, address).rev, int64_t(1017));
    }
    // `who` is back at `now` with what alice's node has by then, and sends what it has to send.
    void comesBack(Reader &who, int64_t now) {
        late(who, alice, now);
        goOn({&who}, now);
        goOn({&who, &alice}, now + kHour);
    }
    std::optional<bmc::GroupSent> sentBack(Reader &reader) {
        return reader.client->groups().sentBack(*reader.mailbox, *reader.vault, address);
    }
    // The one that waits for an answer at this reader, and can be taken over: its SHA-256.
    Bytes waiting(Reader &reader) {
        const auto sent = sentBack(reader);
        CHECK(sent && sent->canTakeOver);
        return sent->state.sha256;
    }
    // The state of the draft as `rev`, given back by carol to this reader at `now`.
    Bytes givesBack(Reader &reader, int64_t rev, int64_t now) {
        group.draft.rev = rev - 1;
        const Bytes object = group.state(now);
        reader.get(group.tell("carol", givingBack(object), now), now);
        return object;
    }
    // It waits, cannot be taken over, and an order to do so has failed.
    void refused(Reader &reader, int64_t rev, int64_t now) {
        const auto sent = sentBack(reader);
        CHECK(sent);
        CHECK_EQ(sent->state.rev, rev);
        CHECK(!sent->canTakeOver);
        give(reader, group, takingOver(sent->state.sha256), now);
        goOn({&reader}, now);
        CHECK_EQ(outbox(reader, address), std::string("order failed gone"));
    }
};
} // namespace

// alice has gone on from 17. carol comes back with 20: the next state names it at once, and ben,
// who has it too, sends nothing. Nothing else changes.
TEST(groups_later) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    const std::string members = w.alice.members(w.address);
    CHECK(!w.sentBack(w.alice));
    w.comesBack(w.carol, kBack);
    const auto &newest = newestState(w.alice, w.address);
    CHECK_EQ(newest.rev, int64_t(1018));
    CHECK(newest.restored && newest.restored->rev == 20 && newest.restored->next == 1017);
    CHECK_EQ(w.alice.members(w.address), members);
    const auto sent = w.sentBack(w.alice);
    CHECK(sent);
    CHECK_EQ(nameOf(sent->sender), std::string("carol"));
    CHECK_EQ(sent->published, kPublished + kDay);
    CHECK_EQ(sent->state.rev, int64_t(20));
    CHECK(sent->state.list.members.count(person("erin").address));
    CHECK(sent->canTakeOver);
    w.comesBack(w.ben, kBack + 2 * kHour);
    CHECK_EQ(outbox(w.ben, w.address), std::string(""));
    CHECK(groupJobs(w.ben).empty());
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
}

// *Take it over*: erin, whom 20 has, and frank, whom alice has let in since, are both members.
// dave, whom she has put out since, is not. The number is above both, and everybody opens the
// state.
TEST(groups_later_over) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    say(w.alice, w.group, said(Cmd::Add, "frank"), (kBack + 2 * kHour) * 1000);
    say(w.alice, w.group, said(Cmd::Remove, "dave"), (kBack + 2 * kHour) * 1000);
    goOn({&w.alice}, kBack + 2 * kHour);
    goOn({&w.alice}, kBack + 2 * kDay);
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol frank"));
    const auto sent = w.sentBack(w.alice);
    CHECK(sent && sent->canTakeOver);
    const int64_t number = std::max(sent->state.number, newestState(w.alice, w.address).number);
    const int64_t when = kBack + 3 * kDay;
    give(w.alice, w.group, takingOver(sent->state.sha256), when);
    goOn({&w.alice}, when);
    CHECK_EQ(outbox(w.alice, w.address), std::string("add done; remove done; order done"));
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol erin frank"));
    CHECK(!w.sentBack(w.alice));
    const auto &made = newestState(w.alice, w.address);
    CHECK(made.number > number);
    CHECK(made.restored && made.restored->rev == 20);
    const Bytes object = objectOf(w.alice, w.address, made.sha256);
    for (const char *name : {"alice", "ben", "carol", "erin", "frank"})
        CHECK(openedBy(name, w.address, object).opened);
    CHECK(!openedBy("dave", w.address, object).opened);
    late(w.ben, w.alice, when);
    late(w.carol, w.alice, when);
    goOn({&w.alice, &w.ben, &w.carol}, when + kHour);
    same({&w.alice, &w.ben, &w.carol}, w.address);
}

// *Keep the list*: nothing goes out and nothing waits, also after a new scan. An older one changes
// nothing, and a newer one waits for an answer again.
TEST(groups_later_keep) {
    const EasyWork easy;
    Late w;
    w.group.draft.rev = 17;
    const Bytes older = w.group.state(kPublished + kHour); // 18
    w.group.draft.rev = 20;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    w.alice.client->groups().keepList(*w.alice.mailbox, w.address);
    CHECK(!w.sentBack(w.alice));
    const size_t made = states(w.alice, w.address).size();
    goOn({&w.alice, &w.carol}, kBack + 2 * kHour);
    goOn({&w.alice, &w.carol}, kBack + 2 * kDay);
    CHECK_EQ(states(w.alice, w.address).size(), made);

    int64_t now = kBack + 2 * kDay;
    std::vector<Bytes> objects = broadcasts(w.alice);
    for (Bytes &object : arrived(w.alice))
        objects.push_back(std::move(object));
    makeAnew(w.alice.folder);
    w.alice.get(objects, now);
    goOn({&w.alice}, now + kHour);
    CHECK(!w.sentBack(w.alice));
    CHECK_EQ(states(w.alice, w.address).size(), made);

    now += 2 * kHour;
    w.alice.get(w.group.tell("mallory", givingBack(older), now), now);
    goOn({&w.alice}, now);
    CHECK(!w.sentBack(w.alice));
    CHECK_EQ(states(w.alice, w.address).size(), made);

    w.givesBack(w.alice, 21, now + kHour);
    goOn({&w.alice}, now + kHour);
    const auto sent = w.sentBack(w.alice);
    CHECK(sent && sent->canTakeOver);
    CHECK_EQ(sent->state.rev, int64_t(21));
}

// Both computers of alice's get it, and one state names it in the end. Taken over on one, the other
// has nothing to answer, and takes over the next one of the branch: whom alice has put out since
// does not come back.
TEST(groups_later_two) {
    const EasyWork easy;
    Late w;
    Reader laptop = copyOf(w.alice);
    w.goesOn();
    late(laptop, w.alice, kGoneOn + kHour);
    goOn({&laptop}, kGoneOn + kHour);
    CHECK_EQ(newestState(laptop, w.address).rev, int64_t(1017));
    late(w.carol, w.alice, kBack);
    goOn({&w.carol}, kBack);
    goOn({&w.carol, &w.alice, &laptop}, kBack + kHour);
    same({&w.alice, &laptop}, w.address);
    CHECK_EQ(newestState(laptop, w.address).restored->rev, int64_t(20));
    w.waiting(laptop);
    const int64_t when = kBack + 2 * kHour;
    give(w.alice, w.group, takingOver(w.waiting(w.alice)), when);
    goOn({&w.alice, &laptop}, when);
    CHECK(!w.sentBack(w.alice));
    CHECK(!w.sentBack(laptop));
    same({&w.alice, &laptop}, w.address);
    CHECK_EQ(laptop.members(w.address), std::string("alice ben carol dave erin"));

    say(laptop, w.group, said(Cmd::Remove, "erin"), (when + kHour) * 1000);
    goOn({&w.alice, &laptop}, when + kHour);
    goOn({&w.alice, &laptop}, when + 2 * kDay);
    CHECK_EQ(laptop.members(w.address), std::string("alice ben carol dave"));
    // Past 28 days so the removal statement is forgotten: only the promoted base 20 knows that
    // erin was put out since.
    goOn({&w.alice, &laptop}, when + 17 * kDay);
    goOn({&w.alice, &laptop}, when + 32 * kDay);

    // carol's side has gone on to 21, with gina, and with erin still on it.
    const int64_t next = when + 33 * kDay;
    w.group.letIn("gina", kDayMade);
    w.group.nextChan();
    w.group.draft.rev = 20;
    const Bytes object = w.group.state(next);
    const Bytes given = w.group.tell("carol", givingBack(object), next);
    w.alice.get(given, next);
    laptop.get(given, next);
    goOn({&w.alice, &laptop}, next);
    give(laptop, w.group, takingOver(w.waiting(laptop)), next + kHour);
    goOn({&w.alice, &laptop}, next + kHour);
    CHECK_EQ(laptop.members(w.address), std::string("alice ben carol dave gina"));
    same({&w.alice, &laptop}, w.address);
}

// Taken over, and then a state of the other computer without it has the same `rev` and wins: the
// next state has it all the same, and the order is done.
TEST(groups_later_rival) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    const int64_t when = kBack + 2 * kHour;
    const Bytes named = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
    give(w.alice, w.group, takingOver(w.waiting(w.alice)), when);
    handOut(w.alice, when);
    Bytes ours;
    for (const Bytes &object : spooled(w.alice))
        if (bmc::Wire::decodeBroadcast(object, w.address))
            ours = shaOf(w.address, object);
    CHECK(!ours.empty());

    // What the other computer has said from the same state, with a lower hash.
    auto draft = openedBy("alice", w.address, named);
    ++draft.rev;
    draft.about = "walls";
    std::string body;
    do
        body = bmc::group::writeState(draft, w.group.coordinator, bmc::group::Seal::draw());
    while (!(bmc::hash(bmc::Digest::Sha256, bmc::view(body)) < ours));
    const Bytes rival =
        bmc::Wire::encodeBroadcast(w.group.coordinator, "", body, when + bmc::group::kStateLife);

    goOn({&w.alice}, when);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
    CHECK(!w.sentBack(w.alice));
    w.alice.get(rival, when + kHour);
    goOn({&w.alice}, when + kHour);
    const auto &made = newestState(w.alice, w.address);
    CHECK_EQ(made.rev, int64_t(1020));
    CHECK_EQ(made.about, std::string("walls"));
    CHECK(made.list.members.count(person("erin").address));
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
}

// The group falls silent once more before the owner answers: the order waits for the members, and
// the state that goes on carries it out.
TEST(groups_later_silent) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    const int64_t when = kBack + 40 * kDay;
    give(w.alice, w.group, takingOver(w.waiting(w.alice)), when);
    goOn({&w.alice}, when);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order waits members; question out"));
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
    goOn({&w.alice}, when + kDay);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(2018));
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol dave erin"));
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
    CHECK(!w.sentBack(w.alice));
}

// 20 has the same people and settings as 17: it is named, and nobody is asked.
TEST(groups_later_same) {
    const EasyWork easy;
    Late w(true);
    w.goesOn();
    w.comesBack(w.carol, kBack);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
    CHECK_EQ(newestState(w.alice, w.address).restored->rev, int64_t(20));
    CHECK(!w.sentBack(w.alice));
    goOn({&w.alice}, kBack + 2 * kDay);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
}

// Where this program does not know where the two parted, it cannot be taken over: a computer of
// alice's that never had 17, one that went on from 20 while 1017 is given back to it, and one that
// saw only the state which names 20.
TEST(groups_later_no_base) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    const Bytes going = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
    const Bytes given = w.group.tell("carol", givingBack(w.branch), kBack);
    {
        Reader laptop{bmc::test::tempDir(), "alice"};
        CHECK(opensAt(laptop, w.group, kNow));
        laptop.get(going, kBack);
        laptop.get(given, kBack);
        goOn({&laptop}, kBack);
        w.refused(laptop, 20, kBack + kHour);
    }
    {
        Reader other{bmc::test::tempDir(), "alice"};
        CHECK(opensAt(other, w.group, kNow));
        other.get(w.branch, kPublished + kDay);
        goOn({&other}, kNow);
        const int64_t silent = kSilent + kDay + kHour; // 28 days after the P of 20
        goOn({&other}, silent);
        goOn({&other}, silent + kDay);
        CHECK_EQ(newestState(other, w.address).rev, int64_t(1020));
        const int64_t then = silent + kDay + kHour;
        other.get(w.group.tell("dave", givingBack(going), then), then);
        goOn({&other}, then);
        w.refused(other, 1017, then + kHour);
    }
    w.comesBack(w.carol, kBack);
    const Bytes naming = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
    Reader third{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(third, w.group, kNow));
    third.get(naming, kBack + 2 * kHour);
    third.get(given, kBack + 2 * kHour);
    goOn({&third}, kBack + 2 * kHour);
    w.refused(third, 20, kBack + 3 * kHour);
}

// 20 closes the group: taken over, the group is closed everywhere, and nothing is kept any more.
TEST(groups_later_closed) {
    const EasyWork easy;
    Late w(false, true);
    w.goesOn();
    w.comesBack(w.carol, kBack);
    CHECK(!newestState(w.alice, w.address).closed);
    const auto sent = w.sentBack(w.alice);
    CHECK(sent && sent->canTakeOver && sent->state.closed);
    const int64_t when = kBack + 2 * kHour;
    give(w.alice, w.group, takingOver(sent->state.sha256), when);
    goOn({&w.alice}, when);
    CHECK(newestState(w.alice, w.address).closed);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
    CHECK(!w.sentBack(w.alice));
    CHECK(!GroupStore(*w.alice.mailbox).aside(w.address, 1017, true));
    CHECK(!GroupStore(*w.alice.mailbox).aside(w.address, 1017, false));
    for (Reader *one : {&w.ben, &w.carol}) {
        late(*one, w.alice, when);
        goOn({one}, when);
        CHECK(newestState(*one, w.address).closed);
    }
}

// 20 comes back while the state that goes on from 17 is on its way, and is the newest for a moment.
// alice's own program gives it back once more, and it can be taken over.
TEST(groups_later_race) {
    const EasyWork easy;
    Late w;
    goOn({&w.alice}, kSilent);
    handOut(w.alice, kGoneOn);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(17));
    w.alice.get(w.group.tell("carol", givingBack(w.branch), kGoneOn), kGoneOn);
    readAndLook(w.alice, kGoneOn);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(20));
    CHECK(!w.sentBack(w.alice));
    pass({&w.alice}, kGoneOn);
    goOn({&w.alice}, kGoneOn);
    goOn({&w.alice}, kGoneOn + kHour);
    const auto sent = w.sentBack(w.alice);
    CHECK(sent && sent->canTakeOver);
    CHECK_EQ(nameOf(sent->sender), std::string("alice"));
    CHECK_EQ(sent->state.rev, int64_t(20));
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
    CHECK_EQ(newestState(w.alice, w.address).restored->rev, int64_t(20));
    give(w.alice, w.group, takingOver(sent->state.sha256), kGoneOn + 2 * kHour);
    goOn({&w.alice}, kGoneOn + 2 * kHour);
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol dave erin"));
}

// 30 states of the branch come one after another, within three hours: at most one state an hour.
TEST(groups_later_storm) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    const int64_t first = newestState(w.alice, w.address).rev;
    const int64_t start = kBack + 2 * kHour;
    for (int i = 0; i < 30; ++i) {
        const int64_t now = start + i * 6 * 60;
        w.givesBack(w.alice, 21 + i, now);
        goOn({&w.alice}, now);
    }
    CHECK(newestState(w.alice, w.address).rev <= first + 3);
    goOn({&w.alice}, start + 5 * kHour);
    CHECK_EQ(newestState(w.alice, w.address).restored->rev, int64_t(50));
}

// What comes back has a higher `rev` than the newest here: it is taken as it is, and nothing is
// asked.
TEST(groups_later_higher) {
    const EasyWork easy;
    Late w;
    w.alice.get(w.group.tell("carol", givingBack(w.branch), kNow + kHour), kNow + kHour);
    goOn({&w.alice}, kNow + kHour);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(20));
    CHECK(!w.sentBack(w.alice));

    Late x;
    x.goesOn();
    x.group.draft.restored = bmc::group::Restored{20, shaOf(x.address, x.branch), 1020};
    x.givesBack(x.alice, 1020, kBack);
    goOn({&x.alice}, kBack);
    CHECK_EQ(newestState(x.alice, x.address).rev, int64_t(1020));
    CHECK(!x.sentBack(x.alice));
}

// The group goes on a second time after another silence: what was kept aside is gone.
TEST(groups_later_gap) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    w.comesBack(w.carol, kBack);
    const Bytes waiting = w.waiting(w.alice);
    const int64_t silent = kBack + 40 * kDay;
    goOn({&w.alice}, silent);
    goOn({&w.alice}, silent + kDay);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(2018));
    CHECK(!w.sentBack(w.alice));
    CHECK(!GroupStore(*w.alice.mailbox).aside(w.address, 1017, true));
    give(w.alice, w.group, takingOver(waiting), silent + 2 * kDay);
    goOn({&w.alice}, silent + 2 * kDay);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order failed gone"));
}

// Stopped after every step of groups_later and groups_later_over: the same state names what carol
// gives, and the order takes it over, once.
TEST(groups_later_stopped) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    const size_t before = states(w.alice, w.address).size();
    late(w.carol, w.alice, kBack);
    readAndLook(w.carol, kBack);
    w.carol.restart();
    const int64_t sends = kBack + kHour;
    handOut(w.carol, sends);
    w.carol.restart();
    pass({&w.carol, &w.alice}, sends);
    w.alice.restart();
    readAndLook(w.alice, sends); // kept, and the state that names it is made
    w.alice.restart();
    handOut(w.alice, sends);
    w.alice.restart();
    pass({&w.alice}, sends);
    w.alice.restart();
    readAndLook(w.alice, sends);
    w.alice.restart();
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1018));
    const Bytes waiting = w.waiting(w.alice);

    const int64_t when = kBack + 2 * kHour;
    give(w.alice, w.group, takingOver(waiting), when);
    w.alice.restart();
    readAndLook(w.alice, when);
    w.alice.restart();
    handOut(w.alice, when);
    w.alice.restart();
    pass({&w.alice}, when);
    w.alice.restart();
    readAndLook(w.alice, when);
    w.alice.restart();
    goOn({&w.alice}, when);
    CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1019));
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
    CHECK(!w.sentBack(w.alice));
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol dave erin"));
    CHECK_EQ(states(w.alice, w.address).size(), before + 2);
}

// Taking over a state that would put more than 200 members into a private group: the order fails
// `Crowd`, and another order beside it is still carried out.
TEST(groups_later_crowd) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol"});
    group.draft.rev = 16;
    const Bytes first = group.state(kPublished);
    const auto branchCrowd = addCrowd(group, 0, 110);
    group.draft.rev = 19;
    group.nextChan();
    const Bytes branch = group.state(kPublished + kDay);
    const std::string address = group.address();

    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(alice, group, kNow));
    alice.get(first, kPublished);
    goOn({&alice}, kNow);
    goOn({&alice}, kSilent);
    goOn({&alice}, kGoneOn);
    CHECK_EQ(newestState(alice, address).rev, int64_t(1017));

    // alice's side adds 110 different people in 1018 (still under 200, merged would be > 200).
    auto draft =
        openedBy("alice", address, objectOf(alice, address, newestState(alice, address).sha256));
    ++draft.rev;
    for (int i = 110; i < 220; ++i) {
        const auto one = newcomer(i);
        draft.list.members[one.address] = {kDayMade, group.owner.address, one.keys.encryption};
    }
    const std::string body =
        bmc::group::writeState(draft, group.coordinator, bmc::group::Seal::draw());
    alice.get(bmc::Wire::encodeBroadcast(group.coordinator, "", body,
                                         kGoneOn + kHour + bmc::group::kStateLife),
              kGoneOn + kHour);
    alice.get(group.tell("carol", givingBack(branch), kBack), kBack);
    goOn({&alice}, kBack);
    const auto sent = alice.client->groups().sentBack(*alice.mailbox, *alice.vault, address);
    CHECK(sent && sent->canTakeOver);

    const int64_t when = kBack + 2 * kHour;
    give(alice, group, takingOver(sent->state.sha256), when);
    give(alice, group, about("walls"), when);
    goOn({&alice}, when);
    CHECK_EQ(outbox(alice, address), std::string("order failed crowd; order done"));
    CHECK_EQ(newestState(alice, address).about, std::string("walls"));
    CHECK(!newestState(alice, address).list.members.count(branchCrowd.front()));
}

// Two orders for the same sent state are carried out in one state. An order on another computer of
// the owner that was never carried out becomes done once the first takes it over, and stays done.
TEST(groups_later_twice) {
    const EasyWork easy;
    Late w;
    Reader laptop = copyOf(w.alice);
    w.goesOn();
    late(laptop, w.alice, kGoneOn + kHour);
    goOn({&laptop}, kGoneOn + kHour);
    late(w.carol, w.alice, kBack);
    goOn({&w.carol}, kBack);
    goOn({&w.carol, &w.alice, &laptop}, kBack + kHour);
    const Bytes target = w.waiting(w.alice);
    CHECK(w.waiting(laptop) == target);

    const int64_t when = kBack + 2 * kHour;
    // laptop gets the order offline, before alice takes it over.
    give(laptop, w.group, takingOver(target), when);
    const size_t before = states(w.alice, w.address).size();
    give(w.alice, w.group, takingOver(target), when);
    give(w.alice, w.group, takingOver(target), when + 1);
    goOn({&w.alice}, when + 1);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order done; order done"));
    CHECK_EQ(states(w.alice, w.address).size(), before + 1);
    CHECK_EQ(w.alice.members(w.address), std::string("alice ben carol dave erin"));

    late(laptop, w.alice, when + 2);
    goOn({&laptop}, when + 2);
    CHECK_EQ(outbox(laptop, w.address), std::string("order done"));
    CHECK_EQ(newestState(laptop, w.address).rev, newestState(w.alice, w.address).rev);
    // Still done on later ticks, past the day after the last P, without making another state.
    goOn({&laptop}, when + 2 * kDay);
    CHECK_EQ(outbox(laptop, w.address), std::string("order done"));
    CHECK_EQ(newestState(laptop, w.address).rev, newestState(w.alice, w.address).rev);
}

// A non-owner keeps no rows aside. Giving back the base does nothing, and an order naming the base
// fails. keepList() works also where a sent state cannot be taken over.
TEST(groups_later_guards) {
    const EasyWork easy;
    Late w;
    w.goesOn();
    late(w.ben, w.alice, kGoneOn + kHour);
    goOn({&w.ben}, kGoneOn + kHour);
    CHECK(!w.sentBack(w.ben));
    CHECK(!GroupStore(*w.ben.mailbox).aside(w.address, 1017, false));
    CHECK(!GroupStore(*w.ben.mailbox).aside(w.address, 1017, true));

    // Giving back 17 (the base that 1017 went on from) changes nothing, also without a base.
    const size_t before = states(w.alice, w.address).size();
    w.alice.get(w.group.tell("carol", givingBack(w.first), kBack), kBack);
    goOn({&w.alice}, kBack);
    CHECK(!w.sentBack(w.alice));
    CHECK(!GroupStore(*w.alice.mailbox).aside(w.address, 1017, true));
    CHECK_EQ(states(w.alice, w.address).size(), before);
    // Once 20 is named, an order naming the base 17 fails Gone.
    w.comesBack(w.carol, kBack + kHour);
    give(w.alice, w.group, takingOver(shaOf(w.address, w.first)), kBack + 3 * kHour);
    goOn({&w.alice}, kBack + 3 * kHour);
    CHECK_EQ(outbox(w.alice, w.address), std::string("order failed gone"));

    // keepList() clears a sent state that cannot be taken over, and giving back 17 is ignored.
    const Bytes going = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
    Reader laptop{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(laptop, w.group, kNow));
    laptop.get(going, kBack);
    laptop.get(w.group.tell("carol", givingBack(w.first), kBack), kBack);
    goOn({&laptop}, kBack);
    CHECK(!w.sentBack(laptop));
    laptop.get(w.group.tell("carol", givingBack(w.branch), kBack), kBack);
    goOn({&laptop}, kBack);
    const auto sent = w.sentBack(laptop);
    CHECK(sent && !sent->canTakeOver);
    laptop.client->groups().keepList(*laptop.mailbox, w.address);
    CHECK(!w.sentBack(laptop));
}

// A ban that the owner has made their own on the branch is not the same as an admin's ban: the
// sent state waits for the owner's answer, and taking it over upgrades the ban to the owner's.
TEST(groups_later_ban_owner) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol", "dave"});
    const std::string zoe = person("zoe").address;
    group.draft.list.banned->emplace(zoe, person("ben").address);
    group.draft.rev = 16;
    const Bytes first = group.state(kPublished);
    group.draft.rev = 19;
    (*group.draft.list.banned)[zoe] = person("alice").address;
    const Bytes branch = group.state(kPublished + kDay);
    const std::string address = group.address();

    Reader alice{bmc::test::tempDir(), "alice"}, carol{bmc::test::tempDir(), "carol"};
    CHECK(opensAt(alice, group, kNow));
    CHECK(opensAt(carol, group, kNow));
    alice.get(first, kPublished);
    carol.get(first, kPublished);
    carol.get(branch, kPublished + kDay);
    goOn({&alice}, kNow);
    goOn({&carol}, kNow);

    goOn({&alice}, kSilent);
    goOn({&alice}, kGoneOn);
    late(carol, alice, kBack);
    goOn({&carol}, kBack);
    goOn({&carol, &alice}, kBack + kHour);

    const auto sent = alice.client->groups().sentBack(*alice.mailbox, *alice.vault, address);
    CHECK(sent && sent->canTakeOver);
    CHECK_EQ(newestState(alice, address).list.banned->at(zoe), person("ben").address);

    const int64_t when = kBack + 2 * kHour;
    give(alice, group, takingOver(sent->state.sha256), when);
    goOn({&alice}, when);
    CHECK_EQ(newestState(alice, address).list.banned->at(zoe), person("alice").address);
    CHECK_EQ(outbox(alice, address), std::string("order done"));
    CHECK(!alice.client->groups().sentBack(*alice.mailbox, *alice.vault, address));
}

// Both computers of the owner press Take it over at the same time: the loser does not run its
// order again after the winner's state arrives, also when the winner has already moved on and
// dismissed an admin whom the taken state had appointed.
TEST(groups_later_two_takeover) {
    const EasyWork easy;
    // Part 1: simultaneous takeover does not publish a second takeover state.
    {
        Late w;
        Reader pc2 = copyOf(w.alice);
        w.goesOn();
        late(pc2, w.alice, kGoneOn + kHour);
        goOn({&pc2}, kGoneOn + kHour);
        late(w.carol, w.alice, kBack);
        goOn({&w.carol}, kBack);
        goOn({&w.carol, &w.alice, &pc2}, kBack + kHour);

        const int64_t when = kBack + 2 * kHour;
        const Bytes waiting = w.waiting(w.alice);
        give(w.alice, w.group, takingOver(waiting), when);
        give(pc2, w.group, takingOver(waiting), when);
        handOut(w.alice, when);
        handOut(pc2, when);
        pass({&w.alice, &pc2}, when);
        goOn({&w.alice, &pc2}, when);
        CHECK_EQ(newestState(w.alice, w.address).rev, int64_t(1019));
        CHECK_EQ(newestState(pc2, w.address).rev, int64_t(1019));
        CHECK_EQ(outbox(w.alice, w.address), std::string("order done"));
        CHECK_EQ(outbox(pc2, w.address), std::string("order done"));
    }

    // Part 2: winner takes over (ben becomes admin) and dismisses ben in rev 1020 before loser
    // hears any of it; loser gets S1, S2 and 1020 together and does not re-appoint ben.
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol", "dave"});
    group.draft.list.admins.clear();
    group.draft.rev = 16;
    const Bytes first = group.state(kPublished);
    group.draft.rev = 19;
    group.draft.list.admins = {person("ben").address};
    group.letIn("erin", kDayMade);
    group.nextChan();
    const Bytes branch = group.state(kPublished + kDay);
    const std::string address = group.address();

    Reader pc1{bmc::test::tempDir(), "alice"}, carol{bmc::test::tempDir(), "carol"};
    CHECK(opensAt(pc1, group, kNow));
    CHECK(opensAt(carol, group, kNow));
    pc1.get(first, kPublished);
    carol.get(first, kPublished);
    carol.get(branch, kPublished + kDay);
    goOn({&pc1}, kNow);
    goOn({&carol}, kNow);
    Reader pc2 = copyOf(pc1);

    goOn({&pc1}, kSilent);
    goOn({&pc1}, kGoneOn);
    late(pc2, pc1, kGoneOn + kHour);
    goOn({&pc2}, kGoneOn + kHour);
    late(carol, pc1, kBack);
    goOn({&carol}, kBack);
    goOn({&carol, &pc1, &pc2}, kBack + kHour);

    const Bytes named = objectOf(pc1, address, newestState(pc1, address).sha256);
    const int64_t when = kBack + 2 * kHour;
    const auto sent = pc1.client->groups().sentBack(*pc1.mailbox, *pc1.vault, address);
    CHECK(sent && sent->canTakeOver);
    give(pc1, group, takingOver(sent->state.sha256), when);
    give(pc2, group, takingOver(sent->state.sha256), when);
    handOut(pc1, when);
    handOut(pc2, when);

    Bytes b1, b2;
    for (const Bytes &o : spooled(pc1))
        if (bmc::Wire::decodeBroadcast(o, address))
            b1 = o;
    for (const Bytes &o : spooled(pc2))
        if (bmc::Wire::decodeBroadcast(o, address))
            b2 = o;
    Reader *winner = &pc1, *loser = &pc2;
    if (shaOf(address, b2) < shaOf(address, b1))
        std::swap(winner, loser);

    pass({winner}, when);
    goOn({winner}, when);
    CHECK(std::count(newestState(*winner, address).list.admins.begin(),
                     newestState(*winner, address).list.admins.end(), person("ben").address) == 1);

    bmc::group::Order dismiss;
    dismiss.admins.emplace();
    give(*winner, group, std::move(dismiss), when + 600);
    goOn({winner}, when + 600);
    CHECK(newestState(*winner, address).list.admins.empty());

    pass({loser}, when + 600);
    late(*loser, *winner, when + 600);
    goOn({loser, winner}, when + 600);
    CHECK_EQ(newestState(*winner, address).rev, int64_t(1020));
    CHECK_EQ(newestState(*loser, address).rev, int64_t(1020));
    CHECK(newestState(*winner, address).list.admins.empty());
    CHECK_EQ(outbox(*loser, address), std::string("order done"));
    CHECK(!winner->client->groups().sentBack(*winner->mailbox, *winner->vault, address));
    CHECK(!loser->client->groups().sentBack(*loser->mailbox, *loser->vault, address));
    // Staying idle past a day publishes no extra state for the loser's unlisted takeOver tag.
    goOn({loser, winner}, when + 2 * kDay);
    CHECK_EQ(newestState(*winner, address).rev, int64_t(1020));
    CHECK_EQ(newestState(*loser, address).rev, int64_t(1020));

    // A stale rival at rev 1019 arriving after rev 1020 is already newest must not roll back Taken.
    const Bytes win1019 = std::min(shaOf(address, b1), shaOf(address, b2));
    auto staleDraft = openedBy("alice", address, named);
    ++staleDraft.rev;
    staleDraft.about = "stale";
    std::string staleBody;
    do
        staleBody = bmc::group::writeState(staleDraft, group.coordinator, bmc::group::Seal::draw());
    while (!(bmc::hash(bmc::Digest::Sha256, bmc::view(staleBody)) < win1019));
    const Bytes stale =
        bmc::Wire::encodeBroadcast(group.coordinator, "", staleBody, when + bmc::group::kStateLife);
    winner->get(stale, when + 2 * kDay + 60);
    loser->get(stale, when + 2 * kDay + 60);
    goOn({winner, loser}, when + 2 * kDay + 60);
    CHECK_EQ(newestState(*winner, address).rev, int64_t(1020));
    CHECK(newestState(*winner, address).list.admins.empty());
    CHECK(!winner->client->groups().sentBack(*winner->mailbox, *winner->vault, address));
    CHECK(!loser->client->groups().sentBack(*loser->mailbox, *loser->vault, address));

    // Part 3: pc1 takes over 20 in 1019 (ben admin) and dismisses ben in 1020, while pc2 made
    // another 1019 (without 20) and took over 20 in 1020. When pc1's 1020 beats pc2's 1020, pc1's
    // 1019 lowers takenRev on pc2 so pc2 keeps Taken and does not re-appoint ben.
    {
        Reader a{bmc::test::tempDir(), "alice"}, c{bmc::test::tempDir(), "carol"};
        CHECK(opensAt(a, group, kNow));
        CHECK(opensAt(c, group, kNow));
        a.get(first, kPublished);
        c.get(first, kPublished);
        c.get(branch, kPublished + kDay);
        goOn({&a}, kNow);
        goOn({&c}, kNow);
        Reader b = copyOf(a);
        goOn({&a}, kSilent);
        goOn({&a}, kGoneOn);
        late(b, a, kGoneOn + kHour);
        goOn({&b}, kGoneOn + kHour);
        late(c, a, kBack);
        goOn({&c}, kBack);
        goOn({&c, &a, &b}, kBack + kHour);

        const auto sb = a.client->groups().sentBack(*a.mailbox, *a.vault, address);
        CHECK(sb && sb->canTakeOver);
        // a takes over 20 in 1019 (ben becomes admin), then dismisses ben in 1020.
        give(a, group, takingOver(sb->state.sha256), when);
        goOn({&a}, when);
        CHECK_EQ(newestState(a, address).rev, int64_t(1019));
        bmc::group::Order dim;
        dim.admins.emplace();
        give(a, group, std::move(dim), when + 60);
        goOn({&a}, when + 60);
        CHECK_EQ(newestState(a, address).rev, int64_t(1020));
        CHECK(newestState(a, address).list.admins.empty());
        const Bytes a1020Sha = newestState(a, address).sha256;

        // b has an unrelated 1019 (without 20), then takes over 20 in 1020 with a higher hash so
        // a's 1020 wins rev 1020 when they sync.
        auto b1019 =
            openedBy("alice", address, objectOf(b, address, newestState(b, address).sha256));
        ++b1019.rev;
        b1019.about = "other";
        const std::string b1019Body =
            bmc::group::writeState(b1019, group.coordinator, bmc::group::Seal::draw());
        b.get(bmc::Wire::encodeBroadcast(group.coordinator, "", b1019Body,
                                         when + bmc::group::kStateLife),
              when);
        goOn({&b}, when);
        CHECK_EQ(newestState(b, address).rev, int64_t(1019));
        // Craft b's takeover at 1020 with a higher sha256 than a's 1020, and keep b's order done.
        auto b1020 = bmc::group::takenOver(sb->state, openedBy("alice", address, first), b1019);
        b1020.chan = std::move(b1019.chan);
        ++b1020.rev;
        std::string b1020Body;
        do
            b1020Body = bmc::group::writeState(b1020, group.coordinator, bmc::group::Seal::draw());
        while (!(a1020Sha < bmc::hash(bmc::Digest::Sha256, bmc::view(b1020Body))));
        b.get(bmc::Wire::encodeBroadcast(group.coordinator, "", b1020Body,
                                         when + bmc::group::kStateLife),
              when + 30);
        give(b, group, takingOver(sb->state.sha256), when + 30);
        goOn({&b}, when + 30);
        CHECK_EQ(newestState(b, address).rev, int64_t(1020));
        CHECK_EQ(GroupStore(*b.mailbox).aside(address, 1017, true)->takenRev, int64_t(1020));

        // Sync a and b: a's 1020 beats b's 1020, and a's 1019 lowers b's takenRev to 1019.
        late(b, a, when + 120);
        late(a, b, when + 120);
        goOn({&a, &b}, when + 120);
        CHECK_EQ(newestState(a, address).rev, int64_t(1020));
        CHECK_EQ(newestState(b, address).rev, int64_t(1020));
        CHECK(newestState(b, address).list.admins.empty());
        CHECK_EQ(outbox(b, address), std::string("order done"));
        CHECK_EQ(GroupStore(*b.mailbox).aside(address, 1017, true)->takenRev, int64_t(1019));
        CHECK(!b.client->groups().sentBack(*b.mailbox, *b.vault, address));
    }
}

// A rival at the same rev that beats the state which took 20 over takes Taken back: an offline
// order runs on top of the rival, and without an order 20 is offered again so a later 21 does not
// promote 20 to base and lose erin.
TEST(groups_later_rival_taken) {
    const EasyWork easy;
    const auto makeRival = [](Late &w, const Bytes &named, const Bytes &s1Sha, int64_t when) {
        auto draft = openedBy("alice", w.address, named);
        ++draft.rev;
        draft.about = "rival";
        std::string body;
        do
            body = bmc::group::writeState(draft, w.group.coordinator, bmc::group::Seal::draw());
        while (!(bmc::hash(bmc::Digest::Sha256, bmc::view(body)) < s1Sha));
        return bmc::Wire::encodeBroadcast(w.group.coordinator, "", body,
                                          when + bmc::group::kStateLife);
    };

    // Part 1: an offline order on pc2 became Done on S1, then rival R beats S1, so the order runs
    // on top of R.
    {
        Late w;
        Reader pc2 = copyOf(w.alice);
        w.goesOn();
        late(pc2, w.alice, kGoneOn + kHour);
        goOn({&pc2}, kGoneOn + kHour);
        late(w.carol, w.alice, kBack);
        goOn({&w.carol}, kBack);
        goOn({&w.carol, &w.alice, &pc2}, kBack + kHour);

        const Bytes named = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
        const Bytes waiting = w.waiting(w.alice);
        const int64_t when = kBack + 2 * kHour;
        give(pc2, w.group, takingOver(waiting), when); // stays offline
        give(w.alice, w.group, takingOver(waiting), when);
        goOn({&w.alice}, when);
        const Bytes s1Sha = newestState(w.alice, w.address).sha256;

        late(pc2, w.alice, when + 60);
        goOn({&pc2}, when + 60);
        CHECK_EQ(outbox(pc2, w.address), std::string("order done"));

        pc2.get(makeRival(w, named, s1Sha, when), when + 120);
        goOn({&pc2}, when + 120);
        const auto &made = newestState(pc2, w.address);
        CHECK_EQ(made.rev, int64_t(1020));
        CHECK_EQ(made.about, std::string("rival"));
        CHECK(made.list.members.count(person("erin").address) != 0);
        CHECK_EQ(outbox(pc2, w.address), std::string("order done"));
    }

    // Part 2: pc2 had no order. S1 marked 20 Taken, then rival R beats S1, so 20 is offered again.
    // When 21 arrives (with erin and gina), 20 is not promoted to base, so erin stays on takeover.
    Late w;
    Reader pc2 = copyOf(w.alice);
    w.goesOn();
    late(pc2, w.alice, kGoneOn + kHour);
    goOn({&pc2}, kGoneOn + kHour);
    late(w.carol, w.alice, kBack);
    goOn({&w.carol}, kBack);
    goOn({&w.carol, &w.alice, &pc2}, kBack + kHour);

    const Bytes named = objectOf(w.alice, w.address, newestState(w.alice, w.address).sha256);
    const int64_t when = kBack + 2 * kHour;
    give(w.alice, w.group, takingOver(w.waiting(w.alice)), when);
    goOn({&w.alice}, when);
    const Bytes s1Sha = newestState(w.alice, w.address).sha256;

    late(pc2, w.alice, when + 60);
    goOn({&pc2}, when + 60);
    CHECK(!w.sentBack(pc2));
    pc2.restart();
    const auto takenRow = GroupStore(*pc2.mailbox).aside(w.address, 1017, true);
    CHECK(takenRow && takenRow->answer == GroupStore::Aside::Answer::Taken);
    CHECK_EQ(takenRow->takenRev, int64_t(1019));
    CHECK(takenRow->takenSha256 == s1Sha);

    pc2.get(makeRival(w, named, s1Sha, when), when + 120);
    goOn({&pc2}, when + 120);
    const auto back = w.sentBack(pc2);
    CHECK(back && back->canTakeOver && back->state.rev == 20);
    const auto resetRow = GroupStore(*pc2.mailbox).aside(w.address, 1017, true);
    CHECK(resetRow && resetRow->answer == GroupStore::Aside::Answer::None);
    CHECK_EQ(resetRow->takenRev, int64_t(0));
    CHECK(resetRow->takenSha256.empty());

    w.group.letIn("gina", kDayMade);
    w.group.nextChan();
    w.group.draft.rev = 20;
    const Bytes s21 = w.group.state(when + 200);
    pc2.get(w.group.tell("carol", givingBack(s21), when + 200), when + 200);
    goOn({&pc2}, when + 200);
    const auto back21 = w.sentBack(pc2);
    CHECK(back21 && back21->canTakeOver && back21->state.rev == 21);
    give(pc2, w.group, takingOver(back21->state.sha256), when + 300);
    goOn({&pc2}, when + 300);
    CHECK_EQ(pc2.members(w.address), std::string("alice ben carol dave erin gina"));
}
