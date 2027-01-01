// What an owner and an admin say to a group, what somebody says who leaves, and what folds messages
// (bmc/groups.h): the statements, which count at home at once and go out until a state has them,
// and the hides, which count when they are back. The coordinator is the test itself.
#include "group_world.h"
#include <algorithm>
#include <bmc/error.h>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::Code;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Tag;
using fake::admit;
using fake::arrived;
using fake::cancel;
using fake::chat;
using fake::damage;
using fake::deliver;
using fake::EasyWork;
using fake::groupJobs;
using fake::HeldWork;
using fake::jobOf;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::makeReady;
using fake::nameOf;
using fake::opened;
using fake::opens;
using fake::opensAt;
using fake::outbox;
using fake::pass;
using fake::person;
using fake::readAndLook;
using fake::refusal;
using fake::reject;
using fake::rowAt;
using fake::said;
using fake::say;
using fake::setRow;
using fake::spooled;
using fake::tick;
using fake::Without;

namespace {
// A group of alice's with ben as its admin, and carol and dave as members. The programs of ben and
// carol take part.
struct Club {
    fake::HandmadeGroup group;
    fake::Reader ben{bmc::test::tempDir(), "ben"}, carol{bmc::test::tempDir(), "carol"};

    explicit Club(Kind kind = Kind::Private) : group("alice", "Friends", kind, kCreated) {
        admit(group, {"carol", "dave"});
        for (fake::Reader *reader : {&ben, &carol})
            CHECK(opensAt(*reader, group, kNow));
        publish(kCreated + kHour);
    }
    std::string address() const {
        return group.address();
    }
    // The next state, which both programs get and read at `now`, without being caught up.
    void publish(int64_t at, int64_t now = kNow) {
        const auto state = group.state(at);
        for (fake::Reader *reader : {&ben, &carol}) {
            reader->get(state, at);
            reader->read(now);
        }
    }
    // What somebody writes into the chan as it is, which both get and read at `now`.
    void heard(const std::string &who, bmc::group::Message message, int64_t now) {
        const auto object = group.say(who, std::move(message), now);
        for (fake::Reader *reader : {&ben, &carol}) {
            reader->get(object, now);
            reader->read(now);
        }
    }
    void goOn(int64_t now) {
        fake::goOn({&ben, &carol}, now);
    }
};

// The lines of a group, the times in seconds after kNow.
std::string linesAt(fake::Reader &reader, const std::string &group) {
    return fake::told(GroupStore(*reader.mailbox).lines(group), kNow);
}
// What the row of a statement says, and its tag.
bmc::group::Message saidBy(fake::Reader &reader, int64_t row) {
    auto message = bmc::group::readMessage(rowAt(reader, row).body);
    CHECK(message);
    return std::move(*message);
}
Tag tagAt(fake::Reader &reader, int64_t row) {
    return bmc::group::tagOf(reader.me, saidBy(reader, row).id);
}
// The id of the chat of this body that a reader has.
Bytes idOfChat(fake::Reader &reader, const std::string &group, const std::string &body) {
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        if (message.body == body)
            return message.id;
    CHECK(!"the chat is there");
    return {};
}
// Who has folded each chat that a reader has, by time: "noise ben; more -".
std::string foldedBy(fake::Reader &reader, const std::string &group) {
    std::string all;
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        all += (all.empty() ? "" : "; ") + message.body + " " +
               (message.hiddenBy.empty() ? "-" : nameOf(message.hiddenBy));
    return all;
}
bmc::group::Message naming(Cmd cmd, std::vector<Bytes> ids) {
    auto message = said(cmd);
    message.messages = std::move(ids);
    return message;
}
// The node gets a new object of a row, made at `now`, and passes nothing on.
void handOver(fake::Reader &reader, int64_t row, int64_t now) {
    tick(reader, now);
    CHECK(rowAt(reader, row).state == bmc::GroupOut::State::Works);
    for (int i = 0; i < 10 && rowAt(reader, row).state == bmc::GroupOut::State::Works; ++i)
        deliver(reader, now);
    CHECK(rowAt(reader, row).state == bmc::GroupOut::State::Out);
}
// The job that the row has. An older one can still be Delivery's.
bmc::NetworkJob currentJob(fake::Reader &reader, int64_t row) {
    const std::string id = rowAt(reader, row).job;
    for (auto &job : groupJobs(reader))
        if (job.id == id)
            return job;
    CHECK(!"the row has a job");
    return {};
}
// The group has come to rest: a chat that is written past Groups is not noticed by the next steps.
void unnoticed(fake::Reader &reader, const std::string &group, int64_t now, bool online) {
    const std::string before = outbox(reader, group);
    auto message = chat("behind its back");
    message.group = group;
    message.time = now * 1000;
    bmc::GroupOut out;
    out.group = group;
    out.cmd = Cmd::Chat;
    out.kind = Kind::Private;
    out.body = bmc::group::writeMessage(message);
    out.time = now * 1000;
    GroupStore(*reader.mailbox).addOut(out);
    for (int i = 0; i < 10; ++i)
        reader.client->step(now, online, true);
    CHECK_EQ(outbox(reader, group), before + "; chat waits");
}
} // namespace

// A statement counts at the one who says it at once, and at the others when they have it.
TEST(groups_say_at_once) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
    CHECK_EQ(linesAt(c.ben, address), std::string("removed dave by ben 0"));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    const auto rows = c.ben.client->groups().outgoing(*c.ben.mailbox, address);
    CHECK_EQ(rows.size(), size_t(1));
    CHECK_EQ(rows[0].person, person("dave").address);
    CHECK(rows[0].kind == Kind::Private);
    CHECK_EQ(rows[0].time, kNow * 1000);
    const auto written = saidBy(c.ben, row);
    CHECK(written.cmd == Cmd::Remove);
    CHECK_EQ(written.address, person("dave").address);
    CHECK_EQ(written.group, address);
    CHECK_EQ(written.time, kNow * 1000);
    CHECK_EQ(written.id.size(), size_t(8));

    c.ben.read(kNow); // not caught up
    CHECK_EQ(outbox(c.ben, address), std::string("remove waits network"));
    CHECK(groupJobs(c.ben).empty());
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
    CHECK_EQ(linesAt(c.carol, address), std::string("removed dave by ben 0"));
    CHECK_EQ(linesAt(c.ben, address), std::string("removed dave by ben 0"));
    const auto went = arrived(c.carol);
    CHECK_EQ(went.size(), size_t(1));
    CHECK(opened(c.group.chan(c.group.draft.number), went[0]).id == written.id);
}

// What would not do what it asks for is not said, and neither is what a program would not take.
TEST(groups_say_refused) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const auto state = [&](fake::Reader &reader, bmc::group::Message message) {
        CHECK(refusal(reader, address, std::move(message)) == Code::State);
    };
    // The list shows it already.
    state(c.ben, said(Cmd::Add, "dave"));
    state(c.ben, said(Cmd::Remove, "erin"));
    state(c.ben, said(Cmd::Unban, "erin"));
    // Who has no right to it, and an admin about the owner.
    state(c.carol, said(Cmd::Add, "erin"));
    state(c.carol, said(Cmd::Remove, "dave"));
    state(c.ben, said(Cmd::Remove, "alice"));
    state(c.ben, said(Cmd::Ban, "alice"));
    // Not a member, or not a command of this way.
    fake::Reader reads(bmc::test::tempDir(), "dave");
    CHECK(opens(reads, c.group));
    reads.get(c.group.again(kCreated + kHour), kCreated + kHour);
    reads.read(kNow);
    state(reads, said(Cmd::Leave));
    CHECK(refusal(c.ben, person("erin").address, said(Cmd::Leave)) == Code::State);
    for (const Cmd cmd : {Cmd::Asks, Cmd::Request, Cmd::Accept, Cmd::Key, Cmd::Owner, Cmd::State})
        CHECK(refusal(c.ben, address, said(cmd)) == Code::Argument);
    // An order is the owner's to their own program.
    CHECK(refusal(c.ben, address, said(Cmd::Order)) == Code::State);
    // What no program would take.
    const Bytes id(32, 1);
    const auto argument = [&](bmc::group::Message message) {
        CHECK(refusal(c.ben, address, std::move(message)) == Code::Argument);
    };
    argument(naming(Cmd::Hide, {id, Bytes(32, 2)}));
    argument(naming(Cmd::Hide, {}));
    argument(naming(Cmd::Hide, {Bytes(31, 1)}));
    argument(naming(Cmd::Unhide, {}));
    argument(naming(Cmd::Unhide, std::vector<Bytes>(101, id)));
    auto wrong = said(Cmd::Add, "erin");
    wrong.keys = bmc::group::publicKeys(person("carol"));
    argument(std::move(wrong));
    auto junk = said(Cmd::Remove);
    junk.address = "BM-nobody";
    argument(std::move(junk));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    CHECK_EQ(linesAt(c.ben, address), std::string(""));
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));

    // The owner's own leave.
    fake::Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opensAt(alice, c.group, kNow));
    alice.get(c.group.again(kCreated + kHour), kCreated + kHour);
    alice.read(kNow);
    state(alice, said(Cmd::Leave));
    CHECK_EQ(outbox(alice, address), std::string(""));

    // Another admin, somebody banned by the owner, and a remove that no state has yet.
    Club g;
    g.group.draft.list.admins = {person("ben").address, person("carol").address};
    (*g.group.draft.list.banned)[person("erin").address] = g.group.owner.address;
    g.publish(kCreated + 2 * kHour);
    CHECK(refusal(g.ben, g.address(), said(Cmd::Remove, "carol")) == Code::State);
    CHECK(refusal(g.ben, g.address(), said(Cmd::Unban, "erin")) == Code::State);
    CHECK(refusal(g.ben, g.address(), said(Cmd::Add, "erin")) == Code::State);
    say(g.carol, g.group, said(Cmd::Remove, "dave"), kNow * 1000);
    g.goOn(kNow);
    CHECK_EQ(g.ben.members(g.address()), std::string("alice ben carol"));
    CHECK(refusal(g.ben, g.address(), said(Cmd::Add, "dave")) == Code::State);

    // Into a group that is full: a private one takes 200.
    Club f;
    for (int i = 0; f.group.draft.list.members.size() < 200; ++i) {
        const auto made = fake::newcomer(i);
        f.group.draft.list.members[made.address] = {int(kDayMade), f.group.owner.address,
                                                    made.keys.encryption};
    }
    f.publish(kCreated + 2 * kHour);
    CHECK_EQ(fake::openGroup(f.ben, f.address()).settled.list.members.size(), size_t(200));
    CHECK(refusal(f.ben, f.address(), said(Cmd::Add, "erin")) == Code::State);

    // A closed group, and an identity that is not in the vault.
    Club h;
    {
        const Without without(h.ben, "ben");
        CHECK(refusal(h.ben, h.address(), said(Cmd::Remove, "dave")) == Code::State);
    }
    h.group.draft.closed = true;
    h.publish(kCreated + 2 * kHour);
    CHECK(refusal(h.ben, h.address(), said(Cmd::Remove, "dave")) == Code::State);

    // Folding is for the owner and the admins, and an admin does nothing to what the owner wrote.
    Club k;
    k.heard("alice", chat("from the owner"), kNow);
    k.heard("dave", chat("from dave"), kNow);
    const Bytes owners = idOfChat(k.ben, k.address(), "from the owner");
    const Bytes daves = idOfChat(k.ben, k.address(), "from dave");
    CHECK(refusal(k.carol, k.address(), naming(Cmd::Hide, {daves})) == Code::State);
    CHECK(refusal(k.carol, k.address(), naming(Cmd::Unhide, {daves})) == Code::State);
    CHECK(refusal(k.ben, k.address(), naming(Cmd::Hide, {owners})) == Code::State);
    CHECK_EQ(outbox(k.ben, k.address()), std::string(""));
    CHECK(refusal(k.ben, k.address(), naming(Cmd::Unhide, {owners})) == Code(0));
    CHECK(refusal(k.ben, k.address(), naming(Cmd::Hide, {daves})) == Code(0));
    CHECK_EQ(outbox(k.ben, k.address()), std::string("unhide waits; hide waits"));
}

// It goes out again in every new chan, the same statement in a later object, until a state has it.
TEST(groups_say_new_chan) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("add out"));
    CHECK_EQ(arrived(c.carol).size(), size_t(1));
    const bmc::Bytes first = arrived(c.carol)[0];
    const int64_t former = c.group.draft.number;

    c.group.nextChan();
    c.publish(kNow + 60, kNow + 60);
    c.goOn(kNow + 60);
    const auto went = arrived(c.carol);
    CHECK_EQ(went.size(), size_t(2));
    const auto one = opened(c.group.chan(former), first);
    const auto two = opened(c.group.chan(c.group.draft.number), went[1]);
    CHECK(one.id == two.id && one.id == saidBy(c.ben, row).id);
    CHECK_EQ(one.time, two.time);
    CHECK(bmc::Wire::header(went[1])->expires > bmc::Wire::header(first)->expires);
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave erin"));

    c.group.letIn("erin", kDayMade + 3);
    c.group.draft.list.applied = {tagAt(c.ben, row)};
    c.publish(kNow + 120, kNow + 120);
    c.goOn(kNow + 120);
    CHECK_EQ(outbox(c.ben, address), std::string("add done"));
    c.goOn(kNow + 120 + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(2));
    CHECK(c.ben.mailbox->jobs().empty());
}

// While no state has it, it goes out again every 14 days, until a state is 28 days past it.
TEST(groups_say_14_days) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
    c.goOn(kNow);
    const auto sent = [&] { return arrived(c.carol).size(); };
    CHECK_EQ(sent(), size_t(1));
    c.goOn(kNow + 13 * kDay);
    CHECK_EQ(sent(), size_t(1));
    c.goOn(kNow + 14 * kDay - 1);
    CHECK_EQ(sent(), size_t(1));
    c.goOn(kNow + 14 * kDay);
    CHECK_EQ(sent(), size_t(2));
    // The owner is silent for two months.
    for (const int64_t day : {28, 42, 56})
        c.goOn(kNow + day * kDay);
    CHECK_EQ(sent(), size_t(5));
    // A state whose time is 28 days past the statement, and no more: it still may be taken in.
    c.publish(kNow + 28 * kDay, kNow + 57 * kDay);
    c.goOn(kNow + 57 * kDay);
    CHECK_EQ(outbox(c.ben, address), std::string("add out"));
    // One second more, and no state takes it any more.
    c.publish(kNow + 28 * kDay + 1, kNow + 57 * kDay);
    c.goOn(kNow + 57 * kDay);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    c.goOn(kNow + 70 * kDay);
    CHECK_EQ(sent(), size_t(5));
    CHECK(c.ben.mailbox->jobs().empty());

    // An `out` that is more than 3 hours ahead, as after a clock that was wrong, is long ago. The
    // statement itself is older: one from far ahead would be said anew.
    Club d;
    say(d.ben, d.group, said(Cmd::Add, "erin"), (kNow - kDay) * 1000);
    d.goOn(kNow);
    d.goOn(kNow - 3 * kHour);
    CHECK_EQ(arrived(d.carol).size(), size_t(1));
    d.goOn(kNow - 3 * kHour - 1);
    CHECK_EQ(arrived(d.carol).size(), size_t(2));
}

// One that waits for the owner goes out until the state lists it as held.
TEST(groups_say_held) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    c.group.draft.list.limits.add = 1;
    c.publish(kNow + 60, kNow + 60);
    const int64_t erin = say(c.ben, c.group, said(Cmd::Add, "erin"), (kNow + 100) * 1000);
    const int64_t frank = say(c.ben, c.group, said(Cmd::Add, "frank"), (kNow + 100) * 1000);
    CHECK_EQ(saidBy(c.ben, frank).time, saidBy(c.ben, erin).time + 1); // each after the last
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave erin"));
    c.goOn(kNow + 100);
    CHECK_EQ(arrived(c.carol).size(), size_t(2));
    c.group.letIn("erin", kDayMade + 3);
    c.group.draft.list.applied = {tagAt(c.ben, erin)};
    c.publish(kNow + 200, kNow + 200);
    c.goOn(kNow + 200);
    CHECK_EQ(outbox(c.ben, address), std::string("add done; add out"));
    c.goOn(kNow + 100 + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(3));

    c.group.draft.list.held = {tagAt(c.ben, frank)};
    c.publish(kNow + 160 + 14 * kDay, kNow + 160 + 14 * kDay);
    c.goOn(kNow + 160 + 14 * kDay);
    CHECK_EQ(outbox(c.ben, address), std::string("add done; add done"));
    c.goOn(kNow + 160 + 28 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(3));
    CHECK(c.ben.mailbox->jobs().empty());

    // What has come back counts for the day it arrived, and no more for the day it was said.
    Club d;
    d.group.draft.list.limits.add = 1;
    d.publish(kNow + 60, kNow + 60);
    const int64_t midnight = kNow + kDay;
    say(d.ben, d.group, said(Cmd::Add, "erin"), (midnight - 60) * 1000);
    d.goOn(midnight + 60);
    say(d.ben, d.group, said(Cmd::Add, "frank"), (midnight + 120) * 1000);
    CHECK_EQ(d.ben.members(d.address()), std::string("alice ben carol dave erin"));
}

// Who may say it no more says it no more, also when they may again later.
TEST(groups_say_dismissed) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
    c.group.draft.list.admins.clear();
    c.publish(kNow + 60, kNow + 60);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    CHECK_EQ(
        linesAt(c.ben, address),
        std::string("removed dave by ben 0; added dave by alice 60; dismissed ben by alice 60"));
    CHECK_EQ(outbox(c.ben, address), std::string("remove waits network"));
    c.goOn(kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("remove failed gone"));

    c.group.draft.list.admins = {person("ben").address};
    c.publish(kNow + 120, kNow + 120);
    c.goOn(kNow + 120);
    CHECK_EQ(outbox(c.ben, address), std::string("remove failed gone"));
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    CHECK(arrived(c.carol).empty());
    CHECK(c.ben.mailbox->jobs().empty());

    // Nor what an identity said that the vault has no more. The list is settled without it.
    Club d;
    say(d.ben, d.group, said(Cmd::Remove, "dave"), kNow * 1000);
    {
        const Without without(d.ben, "ben");
        tick(d.ben, kNow);
        CHECK_EQ(outbox(d.ben, d.address()), std::string("remove failed gone"));
        CHECK_EQ(d.ben.members(d.address()), std::string("alice ben carol dave"));
        CHECK_EQ(linesAt(d.ben, d.address()),
                 std::string("removed dave by ben 0; added dave by nobody 0"));
    }

    // Nor what somebody said whom a state puts out that they cannot read.
    Club e;
    say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
    e.group.putOut("ben");
    e.group.nextChan();
    e.publish(kNow + 60, kNow + 60);
    e.goOn(kNow + 60);
    CHECK_EQ(outbox(e.ben, e.address()), std::string("remove failed gone"));
    CHECK(arrived(e.carol).empty());
}

// The computer was off for five weeks, and the owner's was not.
TEST(groups_say_too_late) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
    c.ben.restart();
    c.publish(kNow + 35 * kDay, kNow + 35 * kDay);
    c.goOn(kNow + 35 * kDay);
    CHECK_EQ(outbox(c.ben, address), std::string("remove failed old"));
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    CHECK(arrived(c.carol).empty());
}

// The owner has done it before it went out, or has made it something that may not be asked for.
TEST(groups_say_no_need) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const Tag tag = tagAt(c.ben, say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000));
    c.group.putOut("dave");
    c.group.nextChan();
    c.publish(kNow + 60, kNow + 60);
    c.goOn(kNow + 60);
    // Nobody else has heard it, so it goes out all the same, once.
    CHECK_EQ(outbox(c.ben, address), std::string("remove done"));
    CHECK_EQ(arrived(c.carol).size(), size_t(1));
    CHECK(c.ben.mailbox->jobs().empty());
    CHECK_EQ(linesAt(c.ben, address), std::string("removed dave by ben 0"));
    c.goOn(kNow + 60 + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(1));
    // The owner, who has heard it, lets dave in again. The state has it in `applied`, so it
    // counts no more.
    c.group.letIn("dave", kDayMade + 3);
    c.group.draft.list.applied = {tag};
    c.publish(kNow + 120 + 14 * kDay, kNow + 120 + 14 * kDay);
    c.goOn(kNow + 120 + 14 * kDay);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    CHECK_EQ(arrived(c.carol).size(), size_t(1));

    // A state that has it and closes the group: nothing is left to say, and nothing has failed.
    Club g;
    say(g.ben, g.group, said(Cmd::Remove, "dave"), kNow * 1000);
    g.group.putOut("dave");
    g.group.draft.closed = true;
    g.group.nextChan();
    g.publish(kNow + 60, kNow + 60);
    g.goOn(kNow + 60);
    CHECK_EQ(outbox(g.ben, g.address()), std::string(""));
    CHECK(arrived(g.carol).empty());

    Club d;
    say(d.ben, d.group, said(Cmd::Remove, "dave"), kNow * 1000);
    d.group.draft.list.admins.push_back(person("dave").address);
    d.publish(kNow + 60, kNow + 60);
    d.goOn(kNow + 60);
    CHECK_EQ(outbox(d.ben, d.address()), std::string("remove failed gone"));
    CHECK_EQ(d.ben.members(d.address()), std::string("alice ben carol dave"));
    CHECK(arrived(d.carol).empty());

    // A closed group takes nothing.
    Club e;
    say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
    e.group.draft.closed = true;
    e.publish(kNow + 60, kNow + 60);
    e.goOn(kNow + 60);
    CHECK_EQ(outbox(e.ben, e.address()), std::string("remove failed closed"));
    CHECK(arrived(e.carol).empty());

    // What the node has had stays out, whatever becomes of the group: others have it.
    Club f;
    say(f.ben, f.group, said(Cmd::Remove, "dave"), kNow * 1000);
    f.goOn(kNow);
    f.group.draft.closed = true;
    f.publish(kNow + 60, kNow + 60);
    f.goOn(kNow + 60);
    f.goOn(kNow + 14 * kDay);
    CHECK_EQ(outbox(f.ben, f.address()), std::string("remove out"));
    CHECK_EQ(arrived(f.carol).size(), size_t(1));
    CHECK(f.ben.mailbox->jobs().empty());
}

// It can be taken back until the node has had it once.
TEST(groups_say_cancel) {
    // While it waits.
    {
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        CHECK(cancel(c.ben, row));
        CHECK_EQ(outbox(c.ben, address), std::string(""));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
        CHECK_EQ(linesAt(c.ben, address),
                 std::string("removed dave by ben 0; added dave by nobody 0"));
        CHECK(!cancel(c.ben, row));
    }
    // While it works.
    {
        const HeldWork held;
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.ben.client->step(kNow, true, true);
        CHECK(c.ben.client->step(kNow, true, true).working);
        CHECK(cancel(c.ben, row));
        CHECK_EQ(outbox(c.ben, address), std::string(""));
        CHECK(c.ben.mailbox->jobs().empty());
        CHECK(!c.ben.client->step(kNow, true, true).working);
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    }
    // After it has gone out, also while it is worked on again.
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
    CHECK(!cancel(c.ben, row));
    c.group.nextChan();
    c.publish(kNow + 60, kNow + 60);
    tick(c.ben, kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("remove works"));
    CHECK(!cancel(c.ben, row));
    CHECK_EQ(outbox(c.ben, address), std::string("remove works"));
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
    // Nor when the node has refused the new object, which takes `out` away: it has come back.
    c.ben.client->groups().rejected(*c.ben.mailbox, jobOf(c.ben, row), kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("remove waits later"));
    CHECK(!cancel(c.ben, row));
    // Nor once it is done: the others have it.
    c.group.putOut("dave");
    c.group.draft.list.applied = {tagAt(c.ben, row)};
    c.publish(kNow + 120, kNow + 120);
    c.goOn(kNow + 120);
    CHECK_EQ(outbox(c.ben, address), std::string("remove done"));
    CHECK(!cancel(c.ben, row));

    // What has failed goes.
    Club d;
    const int64_t failed = say(d.ben, d.group, said(Cmd::Remove, "dave"), kNow * 1000);
    d.group.draft.list.admins.clear();
    d.publish(kNow + 60, kNow + 60);
    d.goOn(kNow + 60);
    CHECK_EQ(outbox(d.ben, d.address()), std::string("remove failed gone"));
    CHECK(cancel(d.ben, failed));
    CHECK_EQ(outbox(d.ben, d.address()), std::string(""));

    // A first object that the node refuses leaves it as one that nobody has.
    {
        Club e;
        const int64_t first = say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
        handOver(e.ben, first, kNow);
        e.ben.client->groups().rejected(*e.ben.mailbox, currentJob(e.ben, first), kNow);
        CHECK(cancel(e.ben, first));
        CHECK_EQ(e.ben.members(e.address()), std::string("alice ben carol dave"));
    }
    // A second one that the node refuses does not take back what it had of the first, also when
    // nothing has come back.
    {
        Club e;
        const int64_t first = say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
        handOver(e.ben, first, kNow);
        CHECK(!cancel(e.ben, first)); // the node has it, and nothing has come back
        handOver(e.ben, first, kNow + 14 * kDay);
        e.ben.client->groups().rejected(*e.ben.mailbox, currentJob(e.ben, first), kNow + 14 * kDay);
        CHECK_EQ(outbox(e.ben, e.address()), std::string("remove waits later"));
        CHECK(!cancel(e.ben, first));
        CHECK_EQ(e.ben.members(e.address()), std::string("alice ben carol"));
    }
    // Nor when the node never had the second: the program stopped ahead of writing its file.
    {
        Club e;
        const int64_t first = say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
        handOver(e.ben, first, kNow);
        tick(e.ben, kNow + 14 * kDay);
        for (int i = 0; i < 10; ++i)
            deliver(e.ben, kNow + 14 * kDay, true, false); // made, and not handed over
        const auto job = currentJob(e.ben, first);
        CHECK_EQ(job.state, std::string("ready"));
        CHECK(e.ben.client->groups().mayGo(*e.ben.mailbox, job, kNow + 14 * kDay));
        e.ben.client->groups().handedOver(*e.ben.mailbox, job, kNow + 14 * kDay);
        tick(e.ben, kNow + 14 * kDay);
        CHECK_EQ(outbox(e.ben, e.address()), std::string("remove works"));
        CHECK(!cancel(e.ben, first));
    }
}

// What is said later about somebody goes out as long as an earlier word about them counts: without
// it the earlier one would have its way.
TEST(groups_say_contrary) {
    const EasyWork easy;
    // ben lets erin in and puts her out again, and neither has gone out when the state is said
    // again.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Remove, "erin"), kNow * 1000);
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("add out; remove out"));
        CHECK_EQ(arrived(c.carol).size(), size_t(2));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
        // While nobody makes a state that takes them in, both go out again.
        c.goOn(kNow + 60 + 14 * kDay);
        CHECK_EQ(arrived(c.carol).size(), size_t(4));
        CHECK_EQ(outbox(c.ben, address), std::string("add out; remove out"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
    // The same the other way round: dave is put out and let in again.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Add, "dave"), kNow * 1000);
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out; add out"));
        CHECK_EQ(arrived(c.carol).size(), size_t(2));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
    // Between two words that count: the last one has its way, and the one between them goes out
    // all the same.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Remove, "erin"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("add out; remove out; add out"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave erin"));
    }
    // An earlier word that waits for the owner: without the later one the owner could still let
    // erin in.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Remove, "erin"), kNow * 1000);
        c.group.draft.list.limits.add = 0;
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("add out; remove out"));
    }
    // A later word of somebody else wakes none that a state has.
    {
        Club c;
        const std::string address = c.address();
        c.group.draft.list.admins = {person("ben").address, person("carol").address};
        c.publish(kCreated + 2 * kHour);
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.goOn(kNow);
        c.group.putOut("dave");
        c.group.draft.list.applied = {tagAt(c.ben, row)};
        c.group.nextChan();
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        c.heard("carol", said(Cmd::Add, "dave"), kNow + 120);
        c.goOn(kNow + 14 * kDay);
        CHECK_EQ(outbox(c.ben, address), std::string("remove done"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
    // ben puts erin out whom carol, an admin too, has let in, and no state has that yet.
    {
        Club c;
        const std::string address = c.address();
        c.group.draft.list.admins = {person("ben").address, person("carol").address};
        c.publish(kCreated + 2 * kHour);
        c.heard("carol", said(Cmd::Add, "erin"), kNow);
        say(c.ben, c.group, said(Cmd::Remove, "erin"), (kNow + 1) * 1000);
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
    // erin leaves, whom only such an add lets in.
    {
        Club c(Kind::Public);
        const std::string address = c.address();
        fake::Reader erin(bmc::test::tempDir(), "erin");
        CHECK(opensAt(erin, c.group, kNow));
        erin.get(c.group.again(kCreated + kHour), kCreated + kHour);
        erin.get(c.group.say("ben", said(Cmd::Add, "erin"), kNow), kNow);
        erin.read(kNow);
        say(erin, c.group, said(Cmd::Leave), (kNow + 1) * 1000);
        erin.get(c.group.state(kNow + 60), kNow + 60);
        erin.read(kNow + 60);
        fake::goOn({&erin}, kNow + 60);
        CHECK_EQ(outbox(erin, address), std::string("leave out"));
        CHECK_EQ(erin.members(address), std::string("alice ben carol dave"));
    }
}

// What was said by a clock far ahead is said anew when it is to go out: else everybody would drop
// it.
TEST(groups_say_far_ahead) {
    const EasyWork easy;
    const int64_t fast = kNow + 11 * kHour;
    // ben's clock is 11 hours ahead when he says it, and right when the network is there.
    {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        const Bytes noise = idOfChat(c.ben, address, "noise");
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        say(c.ben, c.group, naming(Cmd::Hide, {noise}), fast * 1000);
        const auto before = saidBy(c.ben, row);
        c.goOn(kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
        CHECK_EQ(foldedBy(c.ben, address), std::string("noise ben"));
        CHECK_EQ(foldedBy(c.carol, address), std::string("noise ben"));
        CHECK(saidBy(c.ben, row).id != before.id);
        CHECK_EQ(saidBy(c.ben, row).time, kNow * 1000);
        CHECK_EQ(rowAt(c.ben, row).time, kNow * 1000);
        CHECK(c.ben.mailbox->jobs().empty());
    }
    // Three hours ahead is far ahead, and a second less is not.
    for (const int64_t ahead : {3 * kHour - 1, 3 * kHour}) {
        Club c;
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), (kNow + ahead) * 1000);
        const Bytes id = saidBy(c.ben, row).id;
        c.goOn(kNow);
        CHECK((saidBy(c.ben, row).id == id) == (ahead < 3 * kHour));
        CHECK_EQ(c.carol.members(c.address()), std::string("alice ben carol"));
        CHECK_EQ(linesAt(c.ben, c.address()),
                 std::string("removed dave by ben ") + (ahead < 3 * kHour ? "10799" : "0"));
    }
    // They keep their order, and each is later than the one before, whomever it is about.
    {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        const Bytes noise = idOfChat(c.ben, address, "noise");
        const int64_t add = say(c.ben, c.group, said(Cmd::Add, "erin"), fast * 1000);
        const int64_t remove = say(c.ben, c.group, said(Cmd::Remove, "erin"), fast * 1000);
        const int64_t frank = say(c.ben, c.group, said(Cmd::Add, "frank"), fast * 1000);
        say(c.ben, c.group, naming(Cmd::Hide, {noise}), fast * 1000);
        say(c.ben, c.group, naming(Cmd::Unhide, {noise}), fast * 1000);
        c.goOn(kNow);
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave frank"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave frank"));
        CHECK_EQ(foldedBy(c.carol, address), std::string("noise -"));
        CHECK(saidBy(c.ben, add).time < saidBy(c.ben, remove).time);
        CHECK(saidBy(c.ben, remove).time < saidBy(c.ben, frank).time);
    }
    // What has come back while the clock was wrong goes from the mailbox, and counts no more.
    {
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        c.goOn(fast);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        const Tag old = tagAt(c.ben, row);
        tick(c.ben, kNow);
        CHECK(tagAt(c.ben, row) != old);
        for (const auto &seen : fake::statementsOf(c.ben, address))
            CHECK(seen.statement.tag != old);
        // ben lets him in again at once, which the old one would be later than.
        say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 60) * 1000);
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    }
    // What is said anew has been handed to nobody, also when two objects of the old one have.
    {
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        handOver(c.ben, row, fast);
        handOver(c.ben, row, fast + 14 * kDay);
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("remove works"));
        CHECK(rowAt(c.ben, row).outTo.empty());
        CHECK(cancel(c.ben, row));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    }
    // The object that was made while the clock was wrong goes with its job.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        makeReady(c.ben, fast);
        c.goOn(kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        CHECK_EQ(arrived(c.carol).size(), size_t(1));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
        CHECK(c.ben.mailbox->jobs().empty());
    }
    // Not before the program has caught up, not even a leave to the coordinator, which does not
    // wait for the network: only then the clock is taken to be right.
    {
        Club c(Kind::Public);
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        const int64_t row = say(dave, c.group, said(Cmd::Leave), fast * 1000);
        const Bytes id = saidBy(dave, row).id;
        dave.client->groups().tick(dave.client->cache(), *dave.mailbox, *dave.vault, kNow, false);
        CHECK(saidBy(dave, row).id == id);
        CHECK_EQ(saidBy(dave, row).time, fast * 1000);
    }
    // Nor by a clock that says 1970, when the program has caught up.
    {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        const Bytes noise = idOfChat(c.ben, address, "noise");
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        const int64_t hide = say(c.ben, c.group, naming(Cmd::Hide, {noise}), kNow * 1000);
        const auto before = saidBy(c.ben, row), folded = saidBy(c.ben, hide);
        tick(c.ben, 60);
        CHECK(saidBy(c.ben, row).id == before.id);
        CHECK_EQ(saidBy(c.ben, row).time, before.time);
        CHECK(saidBy(c.ben, hide).id == folded.id);
    }
    // A clock is wrong for this when it is 3 hours behind the newest state, here of kCreated +
    // kHour, and not yet with a second less.
    for (const int64_t behind : {3 * kHour - 1, 3 * kHour}) {
        Club c;
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        const Bytes id = saidBy(c.ben, row).id;
        tick(c.ben, kCreated + kHour - behind);
        CHECK((saidBy(c.ben, row).id == id) == (behind >= 3 * kHour));
    }
    // What he said about a message with the right clock stays the last word, for a hide and for
    // an unhide: the one from the wrong clock is said anew before it.
    for (const bool hidden : {true, false}) {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        const Bytes noise = idOfChat(c.ben, address, "noise");
        say(c.ben, c.group, naming(hidden ? Cmd::Unhide : Cmd::Hide, {noise}), fast * 1000);
        say(c.ben, c.group, naming(hidden ? Cmd::Hide : Cmd::Unhide, {noise}), kNow * 1000);
        c.goOn(kNow);
        CHECK_EQ(foldedBy(c.ben, address), std::string(hidden ? "noise ben" : "noise -"));
        CHECK_EQ(foldedBy(c.carol, address), std::string(hidden ? "noise ben" : "noise -"));
    }
    // Two from the wrong clock keep their order before it.
    {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        const Bytes noise = idOfChat(c.ben, address, "noise");
        const int64_t first = say(c.ben, c.group, naming(Cmd::Hide, {noise}), fast * 1000);
        const int64_t second = say(c.ben, c.group, naming(Cmd::Unhide, {noise}), fast * 1000);
        const int64_t last = say(c.ben, c.group, naming(Cmd::Hide, {noise}), kNow * 1000);
        tick(c.ben, kNow);
        CHECK(saidBy(c.ben, first).time < saidBy(c.ben, second).time);
        CHECK(saidBy(c.ben, second).time < saidBy(c.ben, last).time);
    }
    // Only what is about the same holds it back: of another message or person, it is later.
    {
        Club c;
        const std::string address = c.address();
        c.heard("dave", chat("noise"), kNow);
        c.heard("dave", chat("more"), kNow + 1);
        const int64_t hide = say(
            c.ben, c.group, naming(Cmd::Hide, {idOfChat(c.ben, address, "noise")}), fast * 1000);
        const int64_t remove = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        const int64_t other =
            say(c.ben, c.group, naming(Cmd::Hide, {idOfChat(c.ben, address, "more")}), kNow * 1000);
        const int64_t add = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        tick(c.ben, kNow);
        CHECK(saidBy(c.ben, hide).time > saidBy(c.ben, other).time);
        CHECK(saidBy(c.ben, remove).time > saidBy(c.ben, add).time);
    }
    // The same for statements. An add that waits for the owner is taken after a remove from the
    // wrong clock, and stays the later of the two.
    for (const bool newer : {false, true}) {
        Club c;
        const std::string address = c.address();
        c.group.draft.list.limits.add = 0; // what an admin adds waits for the owner
        c.publish(kNow + 60, kNow + 60);
        const int64_t remove = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        const int64_t add = say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 100) * 1000);
        // A newer state has dave, as the add asks. The add goes out all the same: without it the
        // remove would have its way.
        if (newer)
            c.publish(kNow + 200, kNow + 200);
        c.goOn(kNow + 300);
        CHECK_EQ(c.ben.members(address),
                 std::string(newer ? "alice ben carol dave" : "alice ben carol"));
        CHECK_EQ(c.carol.members(address),
                 std::string(newer ? "alice ben carol dave" : "alice ben carol"));
        CHECK(saidBy(c.ben, remove).time < saidBy(c.ben, add).time);
        // That dave is in again is told behind the line about the remove.
        CHECK_EQ(linesAt(c.ben, address),
                 std::string("limits by alice 60; removed dave by ben 300") +
                     (newer ? "; added dave by nobody 300" : ""));
    }
    // The line of a statement stands at now when it is said anew, and a later one about the same
    // person has its own time and name. What was told of the past stays, and so does what is
    // about somebody else.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), (kNow + 10) * 1000);
        say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 20) * 1000);
        CHECK(cancel(c.ben, say(c.ben, c.group, said(Cmd::Add, "erin"), fast * 1000)));
        say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        const std::string past = "removed dave by ben 10; added dave by ben 20; ";
        const std::string erin = "added erin by ben 39600; removed erin by nobody 39600";
        CHECK_EQ(linesAt(c.ben, address), past + erin + "; removed dave by ben 39600.001");
        c.goOn(kNow + 30);
        CHECK_EQ(linesAt(c.ben, address), past + "removed dave by ben 30; " + erin);
        say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 60) * 1000);
        CHECK_EQ(linesAt(c.ben, address),
                 past + "removed dave by ben 30; added dave by ben 60; " + erin);
    }
    // What a clock that is a little ahead has told stays where it is, and the line of the wrong
    // clock stays behind it: the last line says what the list says.
    {
        Club c;
        say(c.ben, c.group, said(Cmd::Remove, "dave"), (kNow + 2 * kHour) * 1000);
        say(c.ben, c.group, said(Cmd::Add, "dave"), fast * 1000);
        c.goOn(kNow);
        CHECK_EQ(c.ben.members(c.address()), std::string("alice ben carol dave"));
        CHECK_EQ(linesAt(c.ben, c.address()),
                 std::string("removed dave by ben 7200; added dave by ben 7200"));
    }
    // The last time that this run has given does not go back for one that is said anew: what is
    // said next is later than the add, not only than the remove that now lies before the add.
    {
        Club c;
        c.group.draft.list.limits.add = 0;
        c.publish(kNow + 60, kNow + 60);
        say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        const int64_t add = say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 100) * 1000);
        tick(c.ben, kNow + 100);
        const int64_t next = say(c.ben, c.group, said(Cmd::Add, "erin"), (kNow + 100) * 1000);
        CHECK_EQ(saidBy(c.ben, next).time, saidBy(c.ben, add).time + 1);
    }
    // But one from the wrong clock does not stay: what is said next is later than what was said
    // anew.
    {
        Club c;
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), fast * 1000);
        tick(c.ben, kNow);
        const int64_t next = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        CHECK_EQ(saidBy(c.ben, next).time, saidBy(c.ben, row).time + 1);
    }
}

// Two about one person in one millisecond: the second is the later one, whatever their tags are.
TEST(groups_say_two_at_once) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    for (int i = 0; i < 8; ++i) {
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        say(c.ben, c.group, said(Cmd::Remove, "erin"), kNow * 1000);
        c.goOn(kNow);
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
}

// A clock that is some minutes ahead does not make what is said later do nothing. One that was
// wrong by hours counts for nothing.
TEST(groups_say_fast_clock) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    c.group.draft.list.admins = {person("ben").address, person("carol").address};
    c.publish(kCreated + 2 * kHour);
    const int64_t removed = say(c.carol, c.group, said(Cmd::Remove, "dave"), (kNow + 300) * 1000);
    c.goOn(kNow);
    c.group.putOut("dave");
    c.group.draft.list.applied = {tagAt(c.carol, removed)};
    c.group.nextChan();
    c.publish(kNow + 30, kNow + 30);
    c.goOn(kNow + 30);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
    const int64_t added = say(c.ben, c.group, said(Cmd::Add, "dave"), (kNow + 60) * 1000);
    CHECK_EQ(saidBy(c.ben, added).time, (kNow + 300) * 1000 + 1);
    c.goOn(kNow + 60);
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave"));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));

    // The same for what folds a message.
    c.heard("dave", chat("noise"), kNow + 90);
    const Bytes noise = idOfChat(c.ben, address, "noise");
    say(c.carol, c.group, naming(Cmd::Hide, {noise}), (kNow + 400) * 1000);
    c.goOn(kNow + 100);
    CHECK_EQ(foldedBy(c.ben, address), std::string("noise carol"));
    say(c.ben, c.group, naming(Cmd::Unhide, {noise}), (kNow + 160) * 1000);
    c.goOn(kNow + 160);
    CHECK_EQ(foldedBy(c.ben, address), std::string("noise -"));
    CHECK_EQ(foldedBy(c.carol, address), std::string("noise -"));
    // Also after one that has not gone out yet, when the program has been started again.
    const int64_t hidden = say(c.ben, c.group, naming(Cmd::Hide, {noise}), (kNow + 500) * 1000);
    c.ben.restart();
    const int64_t shown = say(c.ben, c.group, naming(Cmd::Unhide, {noise}), (kNow + 200) * 1000);
    CHECK_EQ(saidBy(c.ben, shown).time, saidBy(c.ben, hidden).time + 1);

    // A year ahead is no reason for another time, not from another computer and not from a clock
    // of this one that was wrong.
    Club d;
    d.group.draft.list.admins = {person("ben").address, person("carol").address};
    d.publish(kCreated + 2 * kHour);
    d.heard("carol", said(Cmd::Add, "erin"), kNow);
    const int64_t year = kNow + 365 * kDay;
    d.ben.get(d.group.say("carol", said(Cmd::Add, "frank"), year), kNow);
    d.ben.read(kNow);
    say(d.ben, d.group, said(Cmd::Add, "grace"), year * 1000);
    const int64_t erin = say(d.ben, d.group, said(Cmd::Remove, "erin"), kNow * 1000);
    CHECK_EQ(saidBy(d.ben, erin).time, kNow * 1000 + 1); // after carol's add of the same moment
    const int64_t frank = say(d.ben, d.group, said(Cmd::Remove, "frank"), kNow * 1000);
    CHECK_EQ(saidBy(d.ben, frank).time, kNow * 1000 + 2); // after the last one only
}

// Another state wins that does not have it: a statement that was done goes out again.
TEST(groups_say_another) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
    c.goOn(kNow);
    c.group.letIn("erin", kDayMade + 3);
    c.group.draft.list.applied = {tagAt(c.ben, row)};
    c.publish(kNow + 60, kNow + 60);
    c.goOn(kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("add done"));

    c.group.putOut("erin");
    c.group.draft.list.applied.clear();
    c.publish(kNow + 120, kNow + 120);
    c.goOn(kNow + 120);
    // The node had it less than 14 days ago, so it is out.
    CHECK_EQ(outbox(c.ben, address), std::string("add out"));
    CHECK_EQ(arrived(c.carol).size(), size_t(1));
    c.goOn(kNow + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(2));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave erin"));
}

// A hide and an unhide go out once, and count when they are back.
TEST(groups_say_hide) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    c.heard("dave", chat("noise"), kNow);
    const Bytes noise = idOfChat(c.ben, address, "noise");
    say(c.ben, c.group, naming(Cmd::Hide, {noise}), kNow * 1000);
    CHECK_EQ(foldedBy(c.ben, address), std::string("noise -"));
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    CHECK_EQ(foldedBy(c.ben, address), std::string("noise ben"));
    CHECK_EQ(foldedBy(c.carol, address), std::string("noise ben"));
    say(c.ben, c.group, naming(Cmd::Unhide, {noise}), (kNow + 1) * 1000);
    c.goOn(kNow + 1);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    CHECK_EQ(foldedBy(c.carol, address), std::string("noise -"));
    // Neither goes again, in a new chan or after 14 days.
    c.group.nextChan();
    c.publish(kNow + 60, kNow + 60);
    c.goOn(kNow + 60);
    c.goOn(kNow + 60 + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(3)); // the chat, the hide and the unhide

    // One that waits goes into the chan that the group has when it goes.
    const int64_t later = kNow + 15 * kDay;
    say(c.ben, c.group, naming(Cmd::Hide, {noise}), later * 1000);
    c.group.nextChan();
    c.publish(later, later);
    c.goOn(later);
    const auto went = arrived(c.carol);
    CHECK_EQ(went.size(), size_t(4));
    CHECK(opened(c.group.chan(c.group.draft.number), went[3]).cmd == Cmd::Hide);

    // One that the node has and that never comes back is lost after an hour.
    const int64_t row = say(c.ben, c.group, naming(Cmd::Unhide, {noise}), (later + 1) * 1000);
    c.ben.client->step(later + 1, true, true);
    c.ben.client->step(later + 1, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("unhide out"));
    const auto job = jobOf(c.ben, row);
    const auto sent = spooled(c.ben);
    CHECK_EQ(sent.size(), size_t(1));
    std::filesystem::create_directories(bmc::path(c.ben.folder + "/receipts"));
    const auto text =
        "{\"state\":\"offered\",\"hash\":\"" + bmc::Protocol::inventoryHash(sent[0]) + "\"}";
    bmc::test::writeFile(c.ben.folder + "/receipts/" + job.id + ".json", bmc::view(text));
    std::filesystem::remove(bmc::path(c.ben.folder + "/publish/" + job.id + ".object"));
    c.ben.client->step(later + 2, true, true);
    c.ben.client->step(later + 1 + kHour, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("unhide failed lost"));
    c.goOn(later + 14 * kDay);
    CHECK_EQ(arrived(c.carol).size(), size_t(4));

    // Who is dismissed while it waits folds nothing any more.
    Club d;
    d.heard("dave", chat("noise"), kNow);
    say(d.ben, d.group, naming(Cmd::Hide, {idOfChat(d.ben, d.address(), "noise")}), kNow * 1000);
    d.group.draft.list.admins.clear();
    d.publish(kNow + 60, kNow + 60);
    d.goOn(kNow + 60);
    CHECK_EQ(outbox(d.ben, d.address()), std::string("hide failed gone"));
    CHECK_EQ(arrived(d.carol).size(), size_t(1)); // the chat of dave
}

// Who leaves says so into the chan, in a public group to the coordinator, and says it again until a
// state has them no more.
TEST(groups_say_leave) {
    const EasyWork easy;
    // A private group: into the chan, and only once the program has caught up.
    {
        Club c;
        const std::string address = c.address();
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        say(dave, c.group, chat("bye"), kNow * 1000);
        say(dave, c.group, said(Cmd::Leave), kNow * 1000);
        CHECK_EQ(dave.members(address), std::string("alice ben carol"));
        CHECK_EQ(linesAt(dave, address), std::string("left dave by nobody 0"));
        dave.client->step(kNow, true);
        CHECK_EQ(outbox(dave, address), std::string("chat waits network; leave waits network"));
        CHECK(groupJobs(dave).empty());
        fake::goOn({&dave, &c.ben, &c.carol}, kNow);
        CHECK_EQ(outbox(dave, address), std::string("chat failed gone; leave out"));
        const auto went = arrived(c.carol);
        CHECK_EQ(went.size(), size_t(1));
        CHECK(opened(c.group.chan(c.group.draft.number), went[0]).cmd == Cmd::Leave);
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
        // Again after 14 days, while the state has him.
        fake::goOn({&dave, &c.ben, &c.carol}, kNow + 14 * kDay);
        CHECK_EQ(arrived(c.carol).size(), size_t(2));
        // A state without him, which he cannot read: nothing more goes out.
        c.group.putOut("dave");
        c.group.nextChan();
        const auto gone = c.group.state(kNow + 14 * kDay + 60);
        for (fake::Reader *reader : {&dave, &c.ben, &c.carol})
            reader->get(gone, kNow + 14 * kDay + 60);
        fake::goOn({&dave, &c.ben, &c.carol}, kNow + 14 * kDay + 60);
        fake::goOn({&dave, &c.ben, &c.carol}, kNow + 28 * kDay + 60);
        CHECK_EQ(arrived(c.carol).size(), size_t(2));
    }
    // A public group: to the coordinator, caught up or not.
    {
        Club c(Kind::Public);
        const std::string address = c.address();
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        say(dave, c.group, chat("bye"), kNow * 1000);
        const int64_t leave = say(dave, c.group, said(Cmd::Leave), kNow * 1000);
        for (int i = 0; i < 3; ++i)
            dave.client->step(kNow, true);
        CHECK_EQ(outbox(dave, address), std::string("chat waits network; leave out"));
        const auto first = spooled(dave);
        CHECK_EQ(first.size(), size_t(1));
        const auto read = bmc::Wire::decodeMessage(first[0], c.group.coordinator);
        CHECK(read);
        CHECK_EQ(read->sender.address, dave.me);
        CHECK(read->acknowledgment.empty());
        CHECK(bmc::Wire::acknowledgmentToken(first[0]).empty());
        const auto message = opened(c.group.coordinator, first[0]);
        CHECK(message.cmd == Cmd::Leave);
        CHECK(message.id == saidBy(dave, leave).id);
        CHECK_EQ(message.time, kNow * 1000);
        CHECK_EQ(bmc::Wire::header(first[0])->expires, kNow + 28 * kDay);
        pass({&dave}, kNow);
        // Again after 14 days, while the state has him.
        for (int i = 0; i < 3; ++i)
            dave.client->step(kNow + 14 * kDay, true);
        CHECK_EQ(spooled(dave).size(), size_t(1));
        pass({&dave}, kNow + 14 * kDay);
        dave.client->step(kNow + 14 * kDay, true);
        CHECK_EQ(arrived(dave).size(), size_t(2));
        // Done when a state has him no more, caught up or not.
        c.group.putOut("dave");
        dave.get(c.group.state(kNow + 14 * kDay + 60), kNow + 14 * kDay + 60);
        dave.read(kNow + 14 * kDay + 60);
        CHECK_EQ(outbox(dave, address), std::string("chat waits network; leave done"));
        dave.client->step(kNow + 14 * kDay + 60, true, true);
        CHECK_EQ(outbox(dave, address), std::string("chat failed gone; leave done"));
        for (int i = 0; i < 3; ++i)
            dave.client->step(kNow + 28 * kDay + 60, true, true);
        CHECK(spooled(dave).empty());
        CHECK(dave.mailbox->jobs().empty());
    }
    // Somebody whom an add has let in and no state yet.
    {
        Club c(Kind::Public);
        const std::string address = c.address();
        fake::Reader erin(bmc::test::tempDir(), "erin");
        CHECK(opensAt(erin, c.group, kNow));
        erin.get(c.group.again(kCreated + kHour), kCreated + kHour);
        erin.get(c.group.say("ben", said(Cmd::Add, "erin"), kNow), kNow);
        erin.read(kNow);
        CHECK_EQ(erin.members(address), std::string("alice ben carol dave erin"));
        say(erin, c.group, said(Cmd::Leave), (kNow + 1) * 1000);
        for (int i = 0; i < 3; ++i)
            erin.client->step(kNow + 1, true);
        CHECK_EQ(outbox(erin, address), std::string("leave out"));
        const auto sent = spooled(erin);
        CHECK_EQ(sent.size(), size_t(1));
        CHECK(opened(c.group.coordinator, sent[0]).cmd == Cmd::Leave);
    }
    // Where the coordinator's keys cannot be read, it waits.
    {
        Club c(Kind::Public);
        const std::string address = c.address();
        damage(c.ben, "UPDATE group_states SET object=X'00' WHERE object<>X''");
        say(c.ben, c.group, said(Cmd::Leave), kNow * 1000);
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("leave waits later"));
        CHECK(groupJobs(c.ben).empty());
    }
}

// A leave that settle() does not take says nothing of its author, who is still on the list: where
// it cannot go out, the row has failed. Who is on no list any more has nothing left to say.
TEST(groups_say_leave_ignored) {
    const EasyWork easy;
    // alice has closed the group, and dave says that he leaves before he has heard of it.
    {
        Club c;
        const std::string address = c.address();
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        say(dave, c.group, said(Cmd::Leave), (kNow + 100) * 1000);
        c.group.draft.closed = true;
        dave.get(c.group.state(kNow + 10), kNow + 10);
        readAndLook(dave, kNow + 100);
        CHECK_EQ(outbox(dave, address), std::string("leave failed closed"));
    }
    // The same with a clock a year ahead, and then a private state comes that he cannot open.
    {
        Club c;
        const std::string address = c.address();
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        say(dave, c.group, said(Cmd::Leave), (kNow + 365 * kDay) * 1000);
        c.group.draft.list.members.at(person("dave").address).key.clear();
        dave.get(c.group.state(kNow + 10), kNow + 10);
        readAndLook(dave, kNow + 100);
        CHECK(!dave.group(address)->receives);
        CHECK_EQ(outbox(dave, address), std::string("leave failed gone"));
    }
    // He is on the list no more, and the group is closed.
    {
        Club c(Kind::Public);
        const std::string address = c.address();
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, c.group, kNow));
        dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
        dave.read(kNow);
        say(dave, c.group, said(Cmd::Leave), (kNow + 100) * 1000);
        c.group.putOut("dave");
        c.group.draft.closed = true;
        dave.get(c.group.state(kNow + 10), kNow + 10);
        readAndLook(dave, kNow + 100);
        CHECK_EQ(outbox(dave, address), std::string(""));
    }
}

// What was written while the group was private goes into the chan that it had then, for 7 days.
TEST(groups_say_was_private) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    fake::Reader dave(bmc::test::tempDir(), "dave");
    CHECK(opensAt(dave, c.group, kNow));
    dave.get(c.group.again(kCreated + kHour), kCreated + kHour);
    dave.read(kNow);
    c.heard("carol", chat("between us"), kNow);
    say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("add out"));
    const int64_t former = c.group.draft.number;
    const std::string formerChan = c.group.chanAddress();
    // Not out when the group turns public.
    const int64_t removed = say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
    say(c.ben, c.group, naming(Cmd::Hide, {idOfChat(c.ben, address, "between us")}), kNow * 1000);
    say(dave, c.group, said(Cmd::Leave), kNow * 1000);
    c.group.draft.list.kind = Kind::Public;
    ++c.group.draft.number;
    const auto state = c.group.state(kNow + 60);
    for (fake::Reader *reader : {&dave, &c.ben, &c.carol}) {
        reader->get(state, kNow + 60);
        reader->read(kNow + 60);
    }
    fake::goOn({&dave, &c.ben, &c.carol}, kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("add out; remove out; hide failed public"));
    CHECK_EQ(outbox(dave, address), std::string("leave out"));
    // The add does not go again, the remove goes into the former chan, the leave to the
    // coordinator, and nothing into the public chan.
    int inFormer = 0, toCoordinator = 0, inPublic = 0;
    for (const auto &object : arrived(c.carol)) {
        inFormer += bmc::Wire::decodeMessage(object, c.group.chan(former)) ? 1 : 0;
        toCoordinator += bmc::Wire::decodeMessage(object, c.group.coordinator) ? 1 : 0;
        inPublic += bmc::Wire::decodeMessage(object, c.group.chan(c.group.draft.number)) ? 1 : 0;
    }
    CHECK_EQ(inFormer, 3); // the chat of carol, the add and the remove
    CHECK_EQ(toCoordinator, 1);
    CHECK_EQ(inPublic, 0);
    CHECK_EQ(rowAt(c.ben, removed).outTo, formerChan);

    // Up to 7 days after the group left that chan, and then no more.
    for (const bool late : {false, true}) {
        Club d;
        const int64_t row = say(d.ben, d.group, said(Cmd::Remove, "dave"), kNow * 1000);
        const std::string chan = d.group.chanAddress();
        d.group.draft.list.kind = Kind::Public;
        ++d.group.draft.number;
        const int64_t left = kNow + 60;
        d.publish(left, left);
        makeReady(d.ben, left + 7 * kDay);
        CHECK_EQ(rowAt(d.ben, row).chan, chan);
        const int64_t handed = left + 7 * kDay + (late ? 1 : 0);
        deliver(d.ben, handed); // mayGo() asks what time it is
        CHECK_EQ(spooled(d.ben).size(), size_t(late ? 0 : 1));
        if (late) {
            tick(d.ben, handed);
            CHECK_EQ(outbox(d.ben, d.address()), std::string("remove failed public"));
            CHECK_EQ(d.ben.members(d.address()), std::string("alice ben carol dave"));
            CHECK(d.ben.mailbox->jobs().empty());
        }
    }

    // It goes nowhere where the chan of the last private state is not known here.
    Club e;
    say(e.ben, e.group, said(Cmd::Remove, "dave"), kNow * 1000);
    e.group.putOut("ben");
    e.group.nextChan();
    e.publish(kNow + 60, kNow + 60);
    admit(e.group, {});
    e.group.draft.list.kind = Kind::Public;
    e.publish(kNow + 120, kNow + 120);
    e.goOn(kNow + 120);
    CHECK_EQ(outbox(e.ben, e.address()), std::string("remove failed public"));
    CHECK(arrived(e.carol).empty());
}

// The program is stopped and started again after every single step of a statement's way, also after
// handedOver() with no file written: one statement, one line. With another chan while it is stopped
// it goes into that one, and into the former one too where the node has it already.
TEST(groups_say_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour})
        for (int change = -1; change < 8; ++change) { // the stop with another chan; -1: none
            Club c;
            const std::string address = c.address();
            const int64_t former = c.group.draft.number;
            int stops = 0;
            int64_t now = kNow;
            const auto stop = [&] {
                c.ben.restart();
                now += off;
                if (stops++ != change)
                    return;
                c.group.nextChan();
                const auto state = c.group.state(now);
                c.ben.get(state, now);
                c.carol.get(state, now);
            };
            const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), now * 1000);
            const Bytes id = saidBy(c.ben, row).id;
            stop(); // 0: written
            readAndLook(c.ben, now);
            stop(); // 1: the object is made
            readAndLook(c.ben, now);
            deliver(c.ben, now, false);
            stop(); // 2: its proof of work has started
            readAndLook(c.ben, now);
            deliver(c.ben, now, false);
            deliver(c.ben, now, false);
            stop(); // 3: and ended
            readAndLook(c.ben, now);
            // As a delivery does, up to the line before it writes the file.
            if (const auto jobs = groupJobs(c.ben);
                !jobs.empty() && jobs[0].state == "ready" &&
                c.ben.client->groups().mayGo(*c.ben.mailbox, jobs[0], now))
                c.ben.client->groups().handedOver(*c.ben.mailbox, jobs[0], now);
            stop(); // 4: the row says that it is out, and there is no file
            readAndLook(c.ben, now);
            deliver(c.ben, now);
            stop(); // 5: the file is there
            pass({&c.ben, &c.carol}, now);
            stop(); // 6: the node has offered it
            readAndLook(c.ben, now);
            stop(); // 7: it has come back
            CHECK_EQ(stops, 8);
            c.goOn(now);

            CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
            CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
            CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
            CHECK_EQ(linesAt(c.ben, address), std::string("removed dave by ben 0"));
            CHECK_EQ(linesAt(c.carol, address), std::string("removed dave by ben 0"));
            CHECK(c.ben.mailbox->jobs().empty());
            CHECK(spooled(c.ben).empty());
            // One object into the chan that was there when the node got it, and one more into the
            // next one when that came after. Each says the same statement.
            const auto went = arrived(c.carol);
            CHECK_EQ(went.size(), size_t(change > 4 ? 2 : 1));
            const int64_t got = change < 0 || change > 4 ? former : c.group.draft.number;
            for (size_t i = 0; i < went.size(); ++i) {
                const auto message = opened(c.group.chan(i ? c.group.draft.number : got), went[i]);
                CHECK(message.id == id);
                CHECK_EQ(message.time, kNow * 1000);
            }
        }
}

// A tick makes ten objects, and the next ones the rest: each goes out once.
TEST(groups_say_many) {
    const EasyWork easy;
    fake::HandmadeGroup group{"alice", "Crowd", Kind::Public, kCreated};
    fake::Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opensAt(alice, group, kNow));
    alice.get(group.state(kCreated + kHour), kCreated + kHour);
    alice.read(kNow);
    for (int i = 0; i < 60; ++i)
        say(alice, group, fake::newcomer(i), kNow * 1000);
    for (const size_t made : {10, 20, 30}) {
        tick(alice, kNow);
        CHECK_EQ(groupJobs(alice).size(), made);
    }
    fake::goOn({&alice}, kNow);
    std::set<Tag> tags;
    const auto went = arrived(alice);
    CHECK_EQ(went.size(), size_t(60));
    for (const auto &object : went)
        tags.insert(bmc::group::tagOf(alice.me, opened(group.chan(group.draft.number), object).id));
    CHECK_EQ(tags.size(), size_t(60));
    const auto rows = fake::rowsOf(alice, group.address());
    CHECK(std::all_of(rows.begin(), rows.end(), [](const bmc::GroupOut &row) {
        return row.state == bmc::GroupOut::State::Out;
    }));
    CHECK_EQ(rows.size(), size_t(60));
    CHECK(groupJobs(alice).empty());
}

// A statement in the outbox that no program can read, as only a damaged mailbox has it, stops
// nothing else.
TEST(groups_say_damaged) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    const int64_t broken = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
    auto row = rowAt(c.ben, broken);
    row.body = "junk";
    setRow(c.ben, row);
    say(c.ben, c.group, said(Cmd::Add, "frank"), kNow * 1000);
    c.ben.restart();
    // The word behind it counts here at once all the same.
    CHECK_EQ(c.ben.members(address), std::string("alice ben carol dave frank"));
    c.goOn(kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("add waits later; add out"));
    CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave frank"));
}

// Of two words about a person that count, the one that came later can be the earlier one. A word of
// one's own that a state has, and that lies between them, is held against that one and goes out
// again.
TEST(groups_say_came_later) {
    const EasyWork easy;
    Club c;
    const std::string address = c.address();
    c.group.letIn("erin", kDayMade);
    c.group.nextChan();
    c.group.draft.list.admins = {person("ben").address, person("carol").address};
    c.group.draft.list.limits.add = 0; // what lets somebody in waits for the owner
    c.publish(kCreated + 2 * kHour);
    const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "erin"), (kNow + 10) * 1000);
    c.goOn(kNow + 10);
    // carol's words come now: one from after ben's, and then one from before it.
    c.heard("carol", said(Cmd::Add, "erin"), kNow + 20);
    auto early = said(Cmd::Add, "erin");
    early.time = kNow * 1000;
    c.heard("carol", std::move(early), kNow + 30);
    c.group.putOut("erin");
    c.group.draft.list.applied = {tagAt(c.ben, row)};
    c.group.nextChan();
    c.publish(kNow + 60, kNow + 60);
    c.goOn(kNow + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
    CHECK_EQ(arrived(c.carol).size(), size_t(4));
}

// A look that has changed nothing settles nothing anew. Whatever has become of its statements, a
// group comes to rest.
TEST(groups_say_at_rest) {
    const EasyWork easy;
    // One that has failed, one that is done and one that is out.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.group.draft.list.admins.clear();
        c.publish(kNow + 10, kNow + 10);
        c.goOn(kNow + 10);
        c.group.draft.list.admins = {person("ben").address};
        c.publish(kNow + 20, kNow + 20);
        c.goOn(kNow + 20);
        const int64_t erin = say(c.ben, c.group, said(Cmd::Add, "erin"), (kNow + 30) * 1000);
        say(c.ben, c.group, said(Cmd::Add, "frank"), (kNow + 30) * 1000);
        c.goOn(kNow + 30);
        c.group.letIn("erin", kDayMade);
        c.group.draft.list.applied = {tagAt(c.ben, erin)};
        c.group.nextChan();
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("remove failed gone; add done; add out"));
        unnoticed(c.ben, address, kNow + 60, true);
    }
    // Out, and its author may say it no more: others have it, so it stays out.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.goOn(kNow);
        c.group.draft.list.admins.clear();
        c.publish(kNow + 60, kNow + 60);
        c.goOn(kNow + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        unnoticed(c.ben, address, kNow + 60, true);
    }
    // It waits for the network.
    {
        Club c;
        say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        c.ben.read(kNow);
        CHECK_EQ(outbox(c.ben, c.address()), std::string("add waits network"));
        unnoticed(c.ben, c.address(), kNow, false);
    }
    // It waits for a later time, as the node did not take it.
    {
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        handOver(c.ben, row, kNow);
        reject(c.ben, currentJob(c.ben, row), spooled(c.ben).at(0), kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("add waits later"));
        unnoticed(c.ben, address, kNow, true);
    }
}

// A statement that is being said again, whose object is still worked on, when a state comes that
// has it, or one that puts its author out: the job of that object is gone.
TEST(groups_say_again_overtaken) {
    const EasyWork easy;
    for (const bool putOut : {false, true}) {
        Club c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, said(Cmd::Add, "erin"), kNow * 1000);
        c.goOn(kNow);
        const int64_t later = kNow + 14 * kDay;
        tick(c.ben, later); // it is said again
        CHECK(rowAt(c.ben, row).state == bmc::GroupOut::State::Works);
        CHECK_EQ(groupJobs(c.ben).size(), size_t(1));
        if (putOut) {
            c.group.putOut("ben");
        } else {
            c.group.letIn("erin", kDayMade);
            c.group.draft.list.applied = {tagAt(c.ben, row)};
        }
        c.group.nextChan();
        c.publish(later, later);
        c.goOn(later);
        CHECK_EQ(outbox(c.ben, address), std::string(putOut ? "add out" : "add done"));
        CHECK(groupJobs(c.ben).empty());
        CHECK_EQ(arrived(c.carol).size(), size_t(1)); // the new object never went
    }
}

// A statement heard back in a chan that a winning state had left more than 7 days earlier is
// dropped by judge() in that chan, so it must still be sent into the current chan. One ignored in
// the current chan, or by a dismissed admin, does not go out again.
TEST(groups_say_losing_chan) {
    const EasyWork easy;
    // ben removes dave in chan 0, 8 days after a winning state had moved the group to chan 1.
    for (const bool rejectOnce : {false, true}) {
        Club c;
        const std::string address = c.address();
        c.group.nextChan();
        const Bytes winning = c.group.state(kNow);
        const int64_t later = kNow + 8 * kDay;
        const int64_t row = say(c.ben, c.group, said(Cmd::Remove, "dave"), later * 1000);
        c.goOn(later);
        CHECK_EQ(arrived(c.carol).size(), size_t(1));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));

        for (fake::Reader *reader : {&c.ben, &c.carol}) {
            reader->get(winning, kNow);
            reader->read(later + 60);
        }
        if (rejectOnce) {
            handOver(c.ben, row, later + 60);
            reject(c.ben, currentJob(c.ben, row), spooled(c.ben).at(0), later + 60);
            CHECK_EQ(outbox(c.ben, address), std::string("remove waits later"));
            c.goOn(later + 60 + kHour);
        } else {
            c.goOn(later + 60);
        }
        CHECK_EQ(arrived(c.carol).size(), size_t(2));
        CHECK_EQ(c.ben.members(address), std::string("alice ben carol"));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol"));
        CHECK_EQ(rowAt(c.ben, row).outTo, c.group.chan(c.group.draft.number).address);
    }
    // Dismissed by the winning state: ben does not send into the new chan.
    {
        Club c;
        const std::string address = c.address();
        c.group.draft.list.admins.clear();
        c.group.nextChan();
        const Bytes winning = c.group.state(kNow);
        const int64_t later = kNow + 8 * kDay;
        say(c.ben, c.group, said(Cmd::Remove, "dave"), later * 1000);
        c.goOn(later);
        CHECK_EQ(arrived(c.carol).size(), size_t(1));

        for (fake::Reader *reader : {&c.ben, &c.carol}) {
            reader->get(winning, kNow);
            reader->read(later + 60);
        }
        c.goOn(later + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        CHECK_EQ(arrived(c.carol).size(), size_t(1));
        CHECK_EQ(c.carol.members(address), std::string("alice ben carol dave"));
    }
    // Ignored in the current chan (owner is putting ben out): fails before handover, stays out
    // after handover without sending again.
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.heard("alice", said(Cmd::Remove, "ben"), kNow + 10);
        c.goOn(kNow + 10);
        CHECK_EQ(outbox(c.ben, address), std::string("remove failed gone"));
        CHECK_EQ(arrived(c.carol).size(), size_t(1)); // only alice's removal
    }
    {
        Club c;
        const std::string address = c.address();
        say(c.ben, c.group, said(Cmd::Remove, "dave"), kNow * 1000);
        c.goOn(kNow);
        CHECK_EQ(arrived(c.carol).size(), size_t(1));
        c.heard("alice", said(Cmd::Remove, "ben"), kNow + 10);
        c.goOn(kNow + 10);
        c.goOn(kNow + 15 * kDay);
        CHECK_EQ(outbox(c.ben, address), std::string("remove out"));
        CHECK_EQ(arrived(c.carol).size(), size_t(2)); // ben's first copy and alice's removal
    }
}
