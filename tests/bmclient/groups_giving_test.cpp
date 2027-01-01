// What a member gives back to the coordinator (docs/groups.md, "Messages": `state` and
// `group-recover`): the newest state that their program has, when the coordinator asks for it, and
// by itself when the group has gone on without that state.
#include "group_world.h"
#include <bmc/hash.h>
#include <optional>
#include <set>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::GroupOut;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Restored;
using namespace fake;

namespace {
// The answer that the reader has of a group, without its body: at most one.
std::optional<GroupOut> answer(Reader &reader, const HandmadeGroup &group) {
    std::optional<GroupOut> found;
    for (auto &row : rowsOf(reader, group.address()))
        if (row.cmd == Cmd::State) {
            CHECK(!found);
            found = std::move(row);
        }
    return found;
}
// The coordinator asks at `now` for a state that is newer than `created` and `rev`, and the reader
// reads it, not online: nothing goes out by itself.
void ask(Reader &reader, const HandmadeGroup &group, int64_t created, int64_t rev, int64_t now) {
    reader.get(group.question(created, rev, now), now);
    reader.read(now);
}
// The objects of the `state` messages that the reader hands to its node at `now`, which the node
// takes. Only the coordinator opens them.
std::vector<Bytes> handed(Reader &reader, const HandmadeGroup &group, int64_t now) {
    handOut(reader, now);
    std::vector<Bytes> found;
    for (auto &object : spooled(reader))
        if (bmc::Wire::header(object)->type == 2 && opensWith(group.coordinator, object) &&
            opened(group.coordinator, object).cmd == Cmd::State)
            found.push_back(std::move(object));
    pass({&reader}, now);
    return found;
}
// The broadcast that such an object brings.
Bytes brought(const HandmadeGroup &group, const Bytes &object) {
    return opened(group.coordinator, object).object;
}
// The SHA-256 of the body of a state of the group, as `restored` names it.
Bytes shaOf(const HandmadeGroup &group, const Bytes &state) {
    const auto read = bmc::Wire::decodeBroadcast(state, group.address());
    CHECK(read);
    const auto found = bmc::group::readState(read->message.body, group.address());
    CHECK(found);
    return found->sha256;
}
// Another identity in the vault of a person, which other tests share, only for as long as this
// one.
struct Second {
    bmc::Vault &vault;
    const std::string address;
    ~Second() {
        vault.deleteIdentity(address);
    }
};
// A group of alice's that has carol, and carol's program, which takes part in it and has read the
// state `rev` of it.
struct Member {
    HandmadeGroup group;
    Reader carol{bmc::test::tempDir(), "carol"};
    Bytes state; // the broadcast that she has had
    explicit Member(const std::string &title, int64_t rev = 1, Kind kind = Kind::Private)
        : group("alice", title, kind, kCreated) {
        admit(group, {"carol"});
        group.draft.rev = rev - 1;
        state = group.state(kCreated + kHour);
        CHECK(opensAt(carol, group, kNow));
        read(state, kCreated + kHour, kNow);
    }
    // Comes to her node at `received`, and she reads at `now`.
    void read(const Bytes &object, int64_t received, int64_t now) {
        carol.get(object, received);
        carol.read(now);
    }
    // The coordinator goes on from its state `from`, `of`: its next state, published `now`.
    Bytes goesOn(int64_t from, const Bytes &of, int64_t now) {
        group.draft.restored = Restored{from, shaOf(group, of), from + 1000};
        group.draft.rev = from + 999;
        return group.state(now);
    }
};
} // namespace

// The coordinator asks for any state, and carol's answer goes to it within an hour: the broadcast
// that she had, byte for byte, in a message that only the coordinator opens.
TEST(groups_giving_back) {
    const EasyWork easy;
    Member member{"Yosemite"};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    ask(carol, group, 0, 0, kNow);
    const auto row = answer(carol, group);
    CHECK(row);
    CHECK(row->state == GroupOut::State::Waits);
    CHECK(row->next > kNow && row->next < kNow + kHour);
    CHECK_EQ(GroupStore(*carol.mailbox).gaveState(group.address()), kNow);
    // It is not shown, and nothing is done with it from outside.
    CHECK(carol.client->groups().outgoing(*carol.mailbox, group.address()).empty());
    CHECK(!cancel(carol, row->row));
    CHECK(handed(carol, group, row->next - 1).empty());
    const auto went = handed(carol, group, row->next);
    CHECK_EQ(went.size(), size_t(1));
    CHECK(brought(group, went[0]) == member.state);
    const auto read = bmc::Wire::decodeMessage(went[0], group.coordinator);
    CHECK_EQ(read->message.from, carol.me);
    CHECK(read->acknowledgment.empty());
    CHECK(!opensWith(person("alice"), went[0]));
    CHECK(!opensWith(person("ben"), went[0]));
    CHECK(!opensWith(person("carol"), went[0]));
    CHECK(!opensWith(group.chan(group.draft.number), went[0]));
    CHECK_EQ(bmc::Wire::header(went[0])->expires, row->next + 4 * kDay);
    CHECK(answer(carol, group)->state == GroupOut::State::Out);

    // A wait of its own for each answer, and never none.
    std::set<int64_t> waits;
    for (int i = 1; i <= 20; ++i) {
        const int64_t now = kNow + i * 2 * kDay;
        ask(carol, group, 0, 0, now);
        const auto next = answer(carol, group);
        CHECK(next && next->next > now && next->next < now + kHour);
        waits.insert(next->next - now);
    }
    CHECK(waits.size() > 1);

    // In a group with as many members, banned and tags as a state takes, it still fits.
    Member big{"Tenaya"};
    addCrowd(big.group, 0, 197);
    for (int i = 0; i < 500; ++i)
        (*big.group.draft.list.banned)[newcomer(1000 + i).address] = big.group.owner.address;
    for (uint64_t i = 0; i < 2000; ++i)
        big.group.draft.list.applied.push_back(0x9e3779b97f4a7c15ULL * (i + 1));
    for (int i = 0; i < 500; ++i)
        big.group.draft.about += "\xf0\x9f\x8c\xb2";
    CHECK_EQ(big.group.draft.list.members.size(), size_t(200));
    big.group.nextChan();
    const Bytes full = big.group.state(kCreated + 2 * kHour);
    CHECK(full.size() > 80000); // of the 190,000 that a state can have
    big.read(full, kCreated + 2 * kHour, kNow);
    ask(big.carol, big.group, 0, 0, kNow);
    const auto large = handed(big.carol, big.group, kNow + kHour);
    CHECK_EQ(large.size(), size_t(1));
    CHECK(brought(big.group, large[0]) == full);

    // What is too large for a message, as only another program may make a state, is not given back,
    // and nothing is tried again.
    Member huge{"Lyell"};
    const Bytes next = huge.group.state(kCreated + 2 * kHour);
    std::string body = bmc::Wire::decodeBroadcast(next, huge.group.address())->message.body;
    body.insert(body.size() - 1, ",\"pad\":\"" + std::string(200000, 'x') + "\"");
    const Bytes padded = bmc::Wire::encodeBroadcast(huge.group.coordinator, "", body,
                                                    kCreated + 2 * kHour + bmc::group::kStateLife);
    huge.read(padded, kCreated + 2 * kHour, kNow);
    CHECK_EQ(newestState(huge.carol, huge.group.address()).rev, int64_t(2));
    ask(huge.carol, huge.group, 0, 0, kNow);
    CHECK(!answer(huge.carol, huge.group));
    CHECK(handed(huge.carol, huge.group, kNow + kHour).empty());
    CHECK(groupJobs(huge.carol).empty());
}

// Only one who takes part, whose identity is in the vault and whom the newest state has.
TEST(groups_giving_back_who) {
    const EasyWork easy;
    // A follower: carol is on the list of a public group that this program only reads.
    {
        HandmadeGroup club{"alice", "Club", Kind::Public, kCreated};
        club.letIn("carol", kDayMade);
        Reader carol{bmc::test::tempDir(), "carol"};
        CHECK(opens(carol, club));
        carol.get(club.state(kCreated + kHour), kCreated + kHour);
        carol.read(kNow);
        CHECK(newestState(carol, club.address()).list.members.count(carol.me));
        ask(carol, club, 0, 0, kNow);
        CHECK(!answer(carol, club));
    }
    // Somebody who was put out.
    {
        Member member{"Meadow", 1, Kind::Public};
        member.group.putOut("carol");
        member.read(member.group.state(kCreated + 2 * kHour), kCreated + 2 * kHour, kNow);
        ask(member.carol, member.group, 0, 0, kNow);
        CHECK(!answer(member.carol, member.group));
    }
    // A member whose identity is not in the vault. Put back, the same question is answered.
    {
        Member member{"Yosemite"};
        {
            const Without without(member.carol, "carol");
            ask(member.carol, member.group, 0, 0, kNow);
            CHECK(!answer(member.carol, member.group));
        }
        ask(member.carol, member.group, 0, 0, kNow + kHour);
        CHECK(answer(member.carol, member.group));
    }
    // The newest state is closed to her, and the one before it has her.
    {
        Member member{"Tenaya"};
        member.group.putOut("carol");
        member.group.nextChan();
        member.read(member.group.state(kCreated + 2 * kHour), kCreated + 2 * kHour, kNow);
        CHECK(
            newestState(member.carol, member.group.address()).list.members.count(member.carol.me));
        ask(member.carol, member.group, 0, 0, kNow);
        CHECK(!answer(member.carol, member.group));
    }
}

// Only a question for a state newer than an older one is answered, and only with a state that was
// said before the question.
TEST(groups_giving_back_newer) {
    const EasyWork easy;
    Member member{"Yosemite", 2};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    ask(carol, group, kCreated, 2, kNow); // the state that she has
    CHECK(!answer(carol, group));
    ask(carol, group, kCreated, 3, kNow); // a newer one
    CHECK(!answer(carol, group));
    ask(carol, group, kCreated + 1, 1, kNow); // of a group that was made later
    CHECK(!answer(carol, group));
    // A question that has run out is none.
    ask(carol, group, kCreated, 1, kNow - bmc::group::kStateLife);
    CHECK(!answer(carol, group));
    carol.get(group.question(0, 0, kNow - bmc::group::kStateLife), kNow);
    carol.read(kNow);
    CHECK(!answer(carol, group));
    // The state is said again at the P of the question, so the coordinator has it.
    carol.get(group.question(kCreated, 1, kNow + kHour), kNow + kHour);
    member.read(group.again(kNow + kHour), kNow + kHour, kNow + kHour);
    CHECK(!answer(carol, group));
    // An older one, asked a second after that.
    ask(carol, group, kCreated, 1, kNow + kHour + 1);
    CHECK(answer(carol, group));
}

// One question gets one answer, and one group at most one a day.
TEST(groups_giving_back_once) {
    const EasyWork easy;
    Member member{"Yosemite"};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    const Bytes question = group.question(0, 0, kNow);
    member.read(question, kNow, kNow);
    CHECK_EQ(handed(carol, group, kNow + kHour).size(), size_t(1));
    // The same question again: as another object, and in a new scan of all of it.
    member.read(HandmadeGroup::copy(question), kNow + kHour, kNow + kHour);
    makeAnew(carol.folder);
    carol.get({member.state, question}, kNow + kHour);
    carol.read(kNow + kHour);
    CHECK_EQ(handed(carol, group, kNow + 2 * kHour).size(), size_t(0));
    // A second one on the same day.
    ask(carol, group, 0, 0, kNow + 3 * kHour);
    CHECK_EQ(handed(carol, group, kNow + 4 * kHour).size(), size_t(0));
    // One 25 hours later.
    ask(carol, group, 0, 0, kNow + 25 * kHour);
    CHECK_EQ(handed(carol, group, kNow + 26 * kHour).size(), size_t(1));
    // One whose P lies after now counts as now: the second of this day.
    member.read(group.question(0, 0, kNow + 60 * kHour), kNow + 26 * kHour, kNow + 26 * kHour);
    CHECK_EQ(handed(carol, group, kNow + 27 * kHour).size(), size_t(0));

    // An answer that was written while the clock was far ahead counts as written now.
    Member late{"Tenaya"};
    GroupStore(*late.carol.mailbox).setGaveState(late.group.address(), kNow + 100 * kDay);
    ask(late.carol, late.group, 0, 0, kNow + kDay);
    CHECK(!answer(late.carol, late.group));
    CHECK_EQ(GroupStore(*late.carol.mailbox).gaveState(late.group.address()), kNow + kDay);
    ask(late.carol, late.group, 0, 0, kNow + 2 * kDay + 1);
    CHECK(answer(late.carol, late.group));

    // A mailbox that a build from before has made has no column for it: it gets it.
    Member old{"Lyell"};
    damage(old.carol, "ALTER TABLE group_list DROP COLUMN gave");
    old.carol.restart();
    ask(old.carol, old.group, 0, 0, kNow);
    CHECK_EQ(GroupStore(*old.carol.mailbox).gaveState(old.group.address()), kNow);
}

// What the coordinator says afterwards can show that it has the state: the answer goes then.
TEST(groups_giving_back_silent) {
    const EasyWork easy;
    Member member{"Yosemite", 2};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    ask(carol, group, 0, 0, kNow);
    CHECK(answer(carol, group));
    // It names that state in another question.
    ask(carol, group, kCreated, 2, kNow + 60);
    CHECK(!answer(carol, group));
    CHECK(handed(carol, group, kNow + kHour).empty());
    CHECK(groupJobs(carol).empty());

    // A day later it asks again. The same state said again changes nothing, its next one does.
    const int64_t later = kNow + 2 * kDay;
    ask(carol, group, 0, 0, later);
    member.read(group.again(later + 60), later + 60, later + 60);
    CHECK(answer(carol, group));
    member.read(group.state(later + 120), later + 120, later + 120);
    CHECK(!answer(carol, group));
    CHECK(handed(carol, group, later + kHour).empty());

    // Also once it has gone out, so that it is not made again.
    const int64_t last = kNow + 4 * kDay;
    ask(carol, group, 0, 0, last);
    CHECK_EQ(handed(carol, group, last + kHour).size(), size_t(1));
    member.read(group.state(last + 2 * kHour), last + 2 * kHour, last + 2 * kHour);
    CHECK(!answer(carol, group));
}

// The coordinator may ask about the state that she has and then, having lost that one, for any.
// Only a question that is not older than the one that her answer was written for takes it away, in
// whatever order they come and however often they are read.
TEST(groups_giving_back_order) {
    const EasyWork easy;
    // The older one, which names her state, comes after the later one.
    {
        Member member{"Yosemite", 2};
        ask(member.carol, member.group, 0, 0, kNow);
        member.read(member.group.question(kCreated, 2, kNow - kHour), kNow + 60, kNow + 60);
        const auto went = handed(member.carol, member.group, kNow + kHour);
        CHECK_EQ(went.size(), size_t(1));
        CHECK(brought(member.group, went[0]) == member.state);
    }
    // Both in one step, whichever came to the node first.
    for (const bool older : {true, false}) {
        Member member{"Yosemite", 2};
        const Bytes named = member.group.question(kCreated, 2, kNow - kHour);
        const Bytes any = member.group.question(0, 0, kNow);
        member.carol.get(older ? std::vector<Bytes>{named, any} : std::vector<Bytes>{any, named},
                         kNow);
        member.carol.read(kNow);
        CHECK_EQ(handed(member.carol, member.group, kNow + kHour).size(), size_t(1));
    }
    // Read once more while the answer waits: the whole scan, as for a letter that is sent again,
    // and the broadcasts alone, as for an address that is watched from now on.
    for (const bool whole : {true, false}) {
        Member member{"Yosemite", 2};
        Reader &carol = member.carol;
        member.read(member.group.question(kCreated, 2, kNow - kHour), kNow, kNow);
        ask(carol, member.group, 0, 0, kNow + 60);
        CHECK(answer(carol, member.group));
        if (whole)
            carol.mailbox->advance(0); // what Delivery::retry() does to the scan
        else
            bmc::Delivery::rereadKept(*carol.mailbox);
        carol.read(kNow + 120);
        CHECK_EQ(handed(carol, member.group, kNow + 2 * kHour).size(), size_t(1));
    }
    // One that names her state and is as late as the one that she answered takes it away, and so
    // does a later one.
    for (const int64_t after : {int64_t(0), int64_t(60)}) {
        Member member{"Yosemite", 2};
        ask(member.carol, member.group, 0, 0, kNow);
        member.read(member.group.question(kCreated, 2, kNow + after), kNow + 60, kNow + 60);
        CHECK(!answer(member.carol, member.group));
    }
}

// Nobody but the coordinator opens it, so it never comes back: it is made anew when its object has
// run out, and given up after 12 days.
TEST(groups_giving_back_again) {
    const EasyWork easy;
    Member member{"Yosemite"};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    ask(carol, group, 0, 0, kNow);
    const auto asked = answer(carol, group);
    CHECK_EQ(handed(carol, group, asked->next).size(), size_t(1));
    auto row = answer(carol, group);
    CHECK(row && row->state == GroupOut::State::Out);
    CHECK_EQ(row->expires, asked->next + 4 * kDay);
    for (int time = 0; time < 2; ++time) { // on day 4 and day 8
        carol.restart();                   // so that it is looked at
        CHECK(handed(carol, group, row->expires - 1).empty());
        const auto went = handed(carol, group, row->expires);
        CHECK_EQ(went.size(), size_t(1));
        CHECK(brought(group, went[0]) == member.state);
        const auto made = answer(carol, group);
        CHECK(made && made->expires == row->expires + 4 * kDay);
        row = made;
    }
    carol.restart();
    CHECK(handed(carol, group, kNow + 12 * kDay - 1).empty());
    CHECK(answer(carol, group));
    CHECK(handed(carol, group, kNow + 12 * kDay).empty());
    CHECK(!answer(carol, group));
}

// Her clock was 5 hours ahead when she read the question, and is right at the next look: the
// answer counts as written then, and goes within the hour.
TEST(groups_giving_back_clock) {
    const EasyWork easy;
    Member member{"Yosemite"};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    member.read(group.question(0, 0, kNow), kNow + 5 * kHour, kNow + 5 * kHour);
    CHECK(answer(carol, group));
    CHECK(handed(carol, group, kNow).empty()); // it is looked at, and waits
    const auto row = answer(carol, group);
    CHECK(row && row->time == kNow * 1000 && row->next > kNow && row->next < kNow + kHour);
    const auto went = handed(carol, group, row->next);
    CHECK_EQ(went.size(), size_t(1));
    CHECK(brought(group, went[0]) == member.state);
}

// The answer goes with the identity that wrote it: when that one leaves the vault, and when
// another one of the vault takes part. While it waits, and once it is out.
TEST(groups_giving_back_gone) {
    const EasyWork easy;
    for (const bool out : {false, true}) {
        Member member{"Yosemite"};
        HandmadeGroup &group = member.group;
        Reader &carol = member.carol;
        ask(carol, group, 0, 0, kNow);
        if (out)
            CHECK_EQ(handed(carol, group, kNow + kHour).size(), size_t(1));
        CHECK(answer(carol, group));
        const Without without(carol, "carol");
        tick(carol, out ? kNow + kHour : kNow); // ahead of the time for the object
        CHECK(!answer(carol, group));
        CHECK(groupJobs(carol).empty());
    }
    // The owner restores the group on a computer where another identity of theirs was the member.
    for (const bool out : {false, true}) {
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
        group.letIn("alice2", kDayMade);
        group.nextChan();
        Reader alice{bmc::test::tempDir(), "alice"};
        const Second second{*alice.vault, alice.vault->addIdentity(person("alice2"))};
        CHECK(alice.client->groups().open(*alice.mailbox, group.address(), second.address, kNow));
        alice.get(group.state(kCreated + kHour), kCreated + kHour);
        alice.read(kNow);
        ask(alice, group, 0, 0, kNow);
        if (out)
            CHECK_EQ(handed(alice, group, kNow + kHour).size(), size_t(1));
        const auto row = answer(alice, group);
        CHECK(row && row->person == second.address);
        alice.client->groups().restore(*alice.mailbox, *alice.vault, alice.me, "Yosemite",
                                       kNow + kHour);
        tick(alice, kNow + kHour);
        CHECK(!answer(alice, group));
    }
}

// The program that runs the group hears its own question too: the answer is for another computer of
// the owner, and a question about the state that it has does not take it.
TEST(groups_giving_back_owners) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"carol"});
    group.draft.rev = 19;
    const Bytes state = group.state(kCreated + kHour); // rev 20
    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(alice, group, kNow));
    alice.get(state, kCreated + kHour);
    alice.read(kNow);
    ask(alice, group, kCreated, 17, kNow);
    const auto row = answer(alice, group);
    CHECK(row);
    ask(alice, group, kCreated, 20, kNow + 60);
    const auto still = answer(alice, group);
    CHECK(still && still->row == row->row);
    const auto went = handed(alice, group, kNow + kHour);
    CHECK_EQ(went.size(), size_t(1));
    CHECK(brought(group, went[0]) == state);
    // It has the keys that open it, and what has come to it does not end the row.
    alice.read(kNow + kHour);
    CHECK(answer(alice, group) && answer(alice, group)->state == GroupOut::State::Out);
}

// A question that came while the program was off is answered when it is back. Nothing goes while it
// has not caught up, or while a pass of the group is open.
TEST(groups_giving_back_late) {
    const EasyWork easy;
    {
        Member member{"Yosemite"};
        HandmadeGroup &group = member.group;
        Reader &carol = member.carol;
        const int64_t back = kNow + 20 * kDay;
        carol.get(group.question(0, 0, kNow + kDay), kNow + kDay);
        carol.restart();
        carol.read(back);
        const auto row = answer(carol, group);
        CHECK(row && row->next > back && row->next < back + kHour);
        carol.read(back + kHour);
        CHECK_EQ(outbox(carol, group.address()), std::string("state waits network"));
        deliver(carol, back + kHour);
        CHECK(groupJobs(carol).empty());
        CHECK_EQ(handed(carol, group, back + kHour).size(), size_t(1));
    }
    {
        HandmadeGroup group{"alice", "Tenaya", Kind::Private, kCreated};
        admit(group, {"carol"});
        Reader carol{bmc::test::tempDir(), "carol"};
        carol.get({group.state(kCreated + kHour), group.question(0, 0, kNow)}, kNow);
        carol.read(kNow); // passed before the group is open
        CHECK(opensAt(carol, group, kNow));
        carol.client->step(kNow, false);
        CHECK(openGroup(carol, group.address()).catchingUp);
        CHECK(answer(carol, group));
        CHECK(handed(carol, group, kNow + kHour).empty()); // caught up, but a pass is open
        CHECK(answer(carol, group)->state == GroupOut::State::Waits);
        carol.readAll(kNow + kHour);
        CHECK_EQ(handed(carol, group, kNow + kHour).size(), size_t(1));
    }
}

// The group has gone on from `rev` 17, and carol has 20: she sends it by herself, once.
TEST(groups_giving_back_unasked) {
    const EasyWork easy;
    Member member{"Yosemite", 20};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    group.draft.rev = 16;
    const Bytes named = group.state(kCreated + kHour); // 17, which carol has not got
    const Bytes restored = member.goesOn(17, named, kNow + kHour);
    member.read(restored, kNow + kHour, kNow + kHour);
    const auto row = answer(carol, group);
    CHECK(row && row->next > kNow + kHour && row->next < kNow + 2 * kHour);
    // A question that names the restored state leaves it: the coordinator does not have hers.
    ask(carol, group, kCreated, 1017, kNow + kHour + 1);
    CHECK(answer(carol, group) && answer(carol, group)->row == row->row);
    const auto went = handed(carol, group, kNow + 2 * kHour);
    CHECK_EQ(went.size(), size_t(1));
    CHECK(brought(group, went[0]) == member.state);
    // Once: what is said again, a later state of the restored group and a new scan bring nothing.
    member.read(group.again(kNow + 2 * kHour), kNow + 2 * kHour, kNow + 2 * kHour);
    const Bytes later = group.state(kNow + 2 * kHour); // 1018
    member.read(later, kNow + 2 * kHour, kNow + 2 * kHour);
    makeAnew(carol.folder);
    carol.get({member.state, restored, later}, kNow + 2 * kHour);
    carol.read(kNow + 3 * kHour);
    CHECK(answer(carol, group) && answer(carol, group)->row == row->row);
    CHECK(handed(carol, group, kNow + 3 * kHour).empty());
    // The coordinator takes hers over: its next state names it, and the row goes.
    group.draft.restored = Restored{20, shaOf(group, member.state), 2018};
    group.draft.rev = 2017;
    member.read(group.state(kNow + 4 * kHour), kNow + 4 * kHour, kNow + 4 * kHour);
    CHECK(!answer(carol, group));
    CHECK(handed(carol, group, kNow + 5 * kHour).empty());

    // Also when the new state does not have her, and stays closed to her.
    {
        Member out{"Tenaya", 20};
        out.group.draft.rev = 16;
        const Bytes from = out.group.state(kCreated + kHour);
        out.group.putOut("carol");
        out.group.nextChan();
        out.read(out.goesOn(17, from, kNow + kHour), kNow + kHour, kNow + kHour);
        const auto back = handed(out.carol, out.group, kNow + 2 * kHour);
        CHECK_EQ(back.size(), size_t(1));
        CHECK(brought(out.group, back[0]) == out.state);
    }
    // With 17, which is named, with 16, and with a state of the same `next`: nothing.
    group.draft.restored.reset();
    group.draft.rev = 15;
    const Bytes sixteen = group.state(kCreated + kHour);
    for (const Bytes &has : {sixteen, named, restored}) {
        Reader other{bmc::test::tempDir(), "carol"};
        CHECK(opensAt(other, group, kNow));
        other.get(has, kNow);
        other.read(kNow);
        other.get(has == restored ? later : restored, kNow + kHour);
        other.read(kNow + kHour);
        CHECK(!answer(other, group));
    }
    // At most one a day here too: none within a day of the answer before it, one after that.
    for (const int64_t hours : {2, 25}) {
        Member asked{"Lyell", 20};
        asked.group.draft.rev = 16;
        const Bytes from = asked.group.state(kCreated + kHour);
        ask(asked.carol, asked.group, 0, 0, kNow);
        ask(asked.carol, asked.group, kCreated, 20, kNow + 60); // it has that one
        CHECK(!answer(asked.carol, asked.group));
        const int64_t then = kNow + hours * kHour;
        asked.read(asked.goesOn(17, from, then), then, then);
        CHECK_EQ(bool(answer(asked.carol, asked.group)), hours > 24);
    }
    // Her newest state and the one that has gone on without it come in one step: she gives hers
    // back.
    {
        Member both{"Cathedral"};
        both.group.draft.rev = 19;
        const Bytes twenty = both.group.state(kCreated + 2 * kHour);
        both.group.draft.rev = 16;
        const Bytes from = both.group.state(kCreated + kHour);
        const Bytes after = both.goesOn(17, from, kNow + kHour);
        both.carol.get({twenty, after}, kNow + kHour);
        both.carol.read(kNow + kHour);
        const auto back = handed(both.carol, both.group, kNow + 2 * kHour);
        CHECK_EQ(back.size(), size_t(1));
        CHECK(brought(both.group, back[0]) == twenty);
    }
}

// Stopped after every step, there is one answer. What fails in the middle leaves nothing of it.
TEST(groups_giving_back_stopped) {
    const EasyWork easy;
    Member member{"Yosemite"};
    HandmadeGroup &group = member.group;
    Reader &carol = member.carol;
    carol.get(group.question(0, 0, kNow), kNow);
    for (const char *write : {"INSERT ON group_outbox", "UPDATE OF gave ON group_list"}) {
        damage(carol, std::string("CREATE TRIGGER full BEFORE ") + write +
                          " BEGIN SELECT RAISE(ABORT, 'full'); END");
        CHECK_THROWS(scanned(carol, kNow));
        CHECK(!answer(carol, group));
        CHECK_EQ(GroupStore(*carol.mailbox).gaveState(group.address()), int64_t(0));
        damage(carol, "DROP TRIGGER full");
    }
    const auto stop = [&] { carol.restart(); };
    scanned(carol, kNow);
    stop();
    CHECK(answer(carol, group));
    for (int round = 0; round < 5; ++round) {
        turn(carol, kNow + kHour);
        pass({&carol}, kNow + kHour);
        stop();
    }
    goOn({&carol}, kNow + kHour);
    size_t states = 0;
    for (const auto &object : arrived(carol))
        states += opensWith(group.coordinator, object) &&
                  opened(group.coordinator, object).cmd == Cmd::State;
    CHECK_EQ(states, size_t(1));
    CHECK(answer(carol, group) && answer(carol, group)->state == GroupOut::State::Out);
}
