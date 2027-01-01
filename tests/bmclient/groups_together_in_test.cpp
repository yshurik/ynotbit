// Several programs of one group, in which every state, letter and answer is made by the programs,
// and by the test only the requests of a crowd: people get into it by an invite or by a request,
// and it comes back by its title, from an old copy or from two branches (docs/groups.md,
// "Messages" and "The next state"). Days pass in the few steps that matter.
#include "group_world.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using bmc::Code;
using bmc::GroupInvitation;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Order;
using namespace fake;

namespace {
// What alice's program is asked to make. A public group takes requests from the start. With
// `history` a newcomer of a private one reads what was said before.
Order wishes(Kind kind, bool history) {
    Order order;
    order.kind = kind;
    order.history = history;
    order.requests = kind == Kind::Public;
    return order;
}
std::string creates(Reader &owner, Order order, int64_t now) {
    return owner.client->groups().create(*owner.mailbox, *owner.vault, owner.me, "Yosemite",
                                         std::move(order), now * 1000);
}
std::string restores(Reader &owner, const std::string &title, int64_t now) {
    return owner.client->groups().restore(*owner.mailbox, *owner.vault, owner.me, title, now);
}
std::optional<bmc::GroupSent> sentBackOf(Reader &owner, const std::string &group) {
    return owner.client->groups().sentBack(*owner.mailbox, *owner.vault, group);
}
// How many `state` messages to the coordinator of `title` have reached this node.
int givenStates(Reader &reader, const std::string &ownerName, const std::string &title) {
    const bmc::Identity coordinator = bmc::group::coordinatorOf(person(ownerName), title);
    int count = 0;
    for (const auto &object : arrived(reader)) {
        const auto read = bmc::Wire::decodeMessage(object, coordinator);
        if (!read || !read->message.subject.empty())
            continue;
        const auto message = bmc::group::readMessage(read->message.body);
        if (message && message->cmd == Cmd::State && message->group == coordinator.address)
            ++count;
    }
    return count;
}
// Whether this node has any `group-recover` broadcast of the group.
bool hasQuestion(Reader &reader, const std::string &group) {
    for (const auto &object : broadcasts(reader)) {
        const auto read = bmc::Wire::decodeBroadcast(object, group);
        if (read && read->message.subject.empty() && bmc::group::readRecover(read->message.body))
            return true;
    }
    return false;
}
void invites(Reader &inviter, const std::string &group, const std::string &name, int64_t now) {
    inviter.client->groups().invite(*inviter.mailbox, *inviter.vault, group, person(name).address,
                                    "Yosemite", "Come along.", now * 1000);
}
// The newest first.
std::vector<GroupInvitation> invitationsOf(Reader &reader) {
    return reader.client->groups().invitations(*reader.mailbox, *reader.vault);
}
// The reader takes the newest invitation.
void joins(Reader &reader, int64_t now) {
    const auto found = invitationsOf(reader);
    CHECK(!found.empty());
    reader.client->groups().join(*reader.mailbox, *reader.vault, found.front(), now * 1000);
}
void declines(Reader &reader) {
    const auto found = invitationsOf(reader);
    CHECK(!found.empty());
    reader.client->groups().decline(*reader.mailbox, found.front());
}
void says(Reader &reader, const std::string &group, bmc::group::Message message, int64_t now) {
    reader.client->groups().send(*reader.mailbox, *reader.vault, group, std::move(message),
                                 now * 1000);
}
void writes(Reader &reader, const std::string &group, const std::string &text, int64_t now) {
    says(reader, group, chat(text), now);
}
void orders(Reader &owner, const std::string &group, Order order, int64_t now) {
    says(owner, group, ordered(std::move(order)), now);
}
Order appointing(const std::string &name) {
    Order order;
    order.admins = std::vector<std::string>{person(name).address};
    return order;
}
void asks(Reader &reader, const std::string &group, int64_t now) {
    reader.client->groups().ask(*reader.mailbox, *reader.vault, group, reader.me, "Let me in",
                                now * 1000);
}
void allows(Reader &boss, const std::string &group, const std::string &name, int64_t now) {
    boss.client->groups().allow(boss.client->cache(), *boss.mailbox, *boss.vault, group,
                                person(name).address, now * 1000);
}
// What a call refuses with; the code 0 when it does what it is asked.
template <class Call> Code refused(Call call) {
    try {
        call();
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
std::string inOneLine(std::vector<std::string> names) {
    std::sort(names.begin(), names.end());
    std::string all;
    for (const auto &name : names)
        all += (all.empty() ? "" : " ") + name;
    return all;
}
// Who waits to get in, as this program lists them: "erin frank".
std::string asking(Reader &reader, const std::string &group, int64_t now) {
    std::vector<std::string> names;
    for (const auto &one :
         reader.client->groups().waiting(*reader.mailbox, *reader.vault, group, now))
        names.push_back(nameOf(one.person));
    return inOneLine(std::move(names));
}
// Whom this program has invited and still waits for.
std::string expected(Reader &reader, const std::string &group, int64_t now) {
    std::vector<std::string> names;
    for (const auto &one :
         reader.client->groups().invited(*reader.mailbox, *reader.vault, group, now))
        names.push_back(nameOf(one.person));
    return inOneLine(std::move(names));
}
// What the user has said and is still to go out, or has failed.
size_t unsent(Reader &reader, const std::string &group) {
    return reader.client->groups().outgoing(*reader.mailbox, group).size();
}
// Nothing that people tell each other about a group is mail: no letter in any folder, no chat.
void noMail(Reader &reader) {
    CHECK(reader.mailbox->messages().empty());
    CHECK(reader.mailbox->chatSummaries().empty());
    CHECK_EQ(reader.mailbox->incomingLetterCount(), uint64_t(0));
    CHECK_EQ(reader.mailbox->incomingChatCount(), uint64_t(0));
}

// A group of alice's as the programs have made it: private, with history. ben, carol and dave have
// got in by invites, and ben is an admin. It is made once, and every test that begins with it goes
// on with copies of the mailboxes and of the nodes: to make it takes as long as most tests take.
struct Made {
    std::vector<std::unique_ptr<Reader>> programs; // alice, ben, carol and dave
    std::string group;
};
const Made &made() {
    static const Made world = [] {
        Made made;
        for (const char *name : {"alice", "ben", "carol", "dave"}) {
            made.programs.push_back(std::make_unique<Reader>(bmc::test::tempDir(), name));
            made.programs.back()->takeLetters();
        }
        Reader &alice = *made.programs[0], &ben = *made.programs[1], &carol = *made.programs[2],
               &dave = *made.programs[3];
        const auto go = [&] { goOn({&alice, &ben, &carol, &dave}, kNow); };
        made.group = creates(alice, wishes(Kind::Private, true), kNow);
        go();
        for (const char *name : {"ben", "carol", "dave"})
            invites(alice, made.group, name, kNow);
        go();
        for (Reader *one : {&ben, &carol, &dave})
            joins(*one, kNow);
        go();
        orders(alice, made.group, appointing("ben"), kNow);
        go();
        for (const auto &one : made.programs) {
            CHECK(openGroup(*one, made.group).receives);
            CHECK_EQ(one->members(made.group), std::string("alice ben carol dave"));
            CHECK_EQ(adminsOf(*one, made.group), std::string("ben"));
            one->client.reset(); // the node's store is closed before it is copied
        }
        return made;
    }();
    return world;
}
// The same program on another computer's disk: its mailbox and all that its node has.
Reader again(const Reader &seed) {
    const std::filesystem::path folder = bmc::path(bmc::test::tempDir());
    for (const auto &entry : std::filesystem::directory_iterator(bmc::path(seed.folder)))
        if (entry.path().filename() != "m.bmmail")
            std::filesystem::copy(entry.path(), folder / entry.path().filename(),
                                  std::filesystem::copy_options::recursive);
    return Reader(folder.string(), seed);
}
struct Founded {
    std::string group = made().group;
    Reader alice = again(*made().programs[0]), ben = again(*made().programs[1]),
           carol = again(*made().programs[2]), dave = again(*made().programs[3]);
    void go(int64_t now) {
        goOn({&alice, &ben, &carol, &dave}, now);
    }
};
} // namespace

// alice creates a private group and invites ben, carol and dave. ben answers at once, carol after
// three days with alice's computer off, dave after 15 days. alice makes ben an admin.
TEST(groups_together_founding) {
    const EasyWork easy;
    Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        carol(bmc::test::tempDir(), "carol"), dave(bmc::test::tempDir(), "dave");
    const auto readers = {&alice, &ben, &carol, &dave};
    for (Reader *one : readers)
        one->takeLetters();
    const auto all = [&](int64_t now) { goOn({&alice, &ben, &carol, &dave}, now); };
    const std::string group = creates(alice, wishes(Kind::Private, false), kNow);
    all(kNow);
    for (const char *name : {"ben", "carol", "dave"})
        invites(alice, group, name, kNow);
    all(kNow);
    CHECK_EQ(expected(alice, group, kNow), std::string("ben carol dave"));
    for (Reader *one : {&ben, &carol, &dave})
        CHECK_EQ(invitationsOf(*one).size(), size_t(1));

    joins(ben, kNow);
    all(kNow);
    all(kNow + 60); // without history the number goes up, a minute after the add
    CHECK(openGroup(ben, group).receives);
    orders(alice, group, appointing("ben"), kNow + 60);
    all(kNow + 60);
    writes(alice, group, "welcome", kNow + 100);
    writes(ben, group, "hello", kNow + 101);
    all(kNow + 101);

    // alice is off for five days. On the third carol joins, and only alice can let her in.
    alice.restart();
    const int64_t third = kNow + 3 * kDay;
    writes(ben, group, "still here", third);
    joins(carol, third);
    goOn({&ben, &carol, &dave}, third);
    CHECK(invitationsOf(carol).at(0).state == GroupInvitation::State::Joined);
    CHECK(!openGroup(carol, group).receives);
    CHECK_EQ(ben.members(group), std::string("alice ben"));
    const int64_t back = kNow + 5 * kDay;
    lost({&alice, &ben, &carol, &dave}, back);
    late(alice, ben, back);
    all(back);
    all(back + 60);
    CHECK(invitationsOf(carol).empty());
    writes(carol, group, "good evening", back + 100);
    all(back + 100);

    // dave answers after 15 days: the invite has run out, and his invitation can only go.
    const int64_t fifteen = kNow + 15 * kDay;
    lost({&alice, &ben, &carol, &dave}, fifteen);
    all(fifteen);
    CHECK_EQ(expected(alice, group, fifteen), std::string());
    CHECK_EQ(refused([&] { joins(dave, fifteen); }), Code::State);
    CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Waits);
    declines(dave);
    all(fifteen);
    CHECK(invitationsOf(dave).empty());

    same({&alice, &ben, &carol}, group);
    CHECK_EQ(alice.members(group), std::string("alice ben carol"));
    CHECK_EQ(adminsOf(alice, group), std::string("ben"));
    CHECK(!newestState(alice, group).list.members.count(dave.me));
    CHECK(!dave.group(group));
    const auto everything =
        list({"alice welcome", "ben hello", "ben still here", "carol good evening"});
    CHECK_EQ(shown(alice, group), everything);
    CHECK_EQ(shown(ben, group), everything);
    CHECK_EQ(shown(carol, group), list({"carol good evening"}));
    for (Reader *one : readers)
        noMail(*one);
    for (Reader *one : {&alice, &ben, &carol})
        CHECK_EQ(unsent(*one, group), size_t(0));
}

// alice's computer is off for 20 days. ben invites erin on the first of them: she reads what was
// said in the last week, writes, and carol answers. ben takes dave out on the second day. alice
// comes back: one state with erin and without dave, with a new number. erin reads on.
TEST(groups_together_owner_off_join) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    Reader erin(bmc::test::tempDir(), "erin");
    erin.takeLetters();
    writes(f.carol, group, "long ago", kNow + 100);
    f.go(kNow + 100);
    const int64_t off = kNow + 7 * kDay;
    writes(f.dave, group, "last week", off - kDay);
    f.go(off - kDay);
    const int64_t rev = newestState(f.alice, group).rev,
                  number = newestState(f.alice, group).number;

    const auto others = [&](int64_t now) {
        lost({&f.ben, &f.carol, &f.dave, &erin}, now);
        goOn({&f.ben, &f.carol, &f.dave, &erin}, now);
    };
    const int64_t first = off + kDay;
    lost({&f.ben}, first);
    late(erin, f.ben, first);
    invites(f.ben, group, "erin", first);
    others(first);
    joins(erin, first);
    others(first);
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin})
        CHECK_EQ(one->members(group), std::string("alice ben carol dave erin"));
    CHECK(openGroup(erin, group).receives);
    CHECK_EQ(shown(erin, group), list({"dave last week"}));
    writes(erin, group, "new here", first + 60);
    others(first + 60);
    writes(f.carol, group, "welcome", first + 120);
    others(first + 120);
    says(f.ben, group, said(Cmd::Remove, "dave"), off + 2 * kDay);
    others(off + 2 * kDay);
    for (const int day : {8, 15, 16})
        others(off + day * kDay);
    writes(f.carol, group, "day sixteen", off + 16 * kDay);
    others(off + 16 * kDay);
    CHECK_EQ(shown(erin, group),
             list({"dave last week", "erin new here", "carol welcome", "carol day sixteen"}));

    f.ben.restart();
    erin.restart();
    const int64_t back = off + 20 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, back);
    late(f.alice, f.ben, back);
    const auto all = [&](int64_t now) { goOn({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, now); };
    all(back);
    CHECK_EQ(newestState(f.alice, group).rev, rev); // a new number waits a minute
    all(back + 60);
    CHECK_EQ(newestState(f.alice, group).rev, rev + 1);
    CHECK_EQ(newestState(f.alice, group).number, number + 1);
    writes(f.carol, group, "after", back + 120);
    all(back + 120);
    for (const int day : {1, 2, 3}) {
        all(back + day * kDay);
        CHECK_EQ(newestState(f.alice, group).rev, rev + 1);
    }
    same({&f.alice, &f.ben, &f.carol, &erin}, group);
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol erin"));
    CHECK(newestState(erin, group).list.members.count(erin.me));
    CHECK(!openGroup(f.dave, group).receives);
    CHECK_EQ(shown(erin, group), list({"dave last week", "erin new here", "carol welcome",
                                       "carol day sixteen", "carol after"}));
    // What was said more than a week before alice came back is gone for her.
    CHECK_EQ(shown(f.alice, group),
             list({"carol long ago", "dave last week", "carol day sixteen", "carol after"}));
    // Only the owner's computer can shut dave out: he read on until it was back.
    CHECK(shown(f.dave, group).back() == std::string("carol day sixteen"));
    CHECK(invitationsOf(erin).empty());
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &f.dave, &erin})
        noMail(*one);
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &erin})
        CHECK_EQ(unsent(*one, group), size_t(0));
}

// ben lets erin in, and alice never gets that add. alice takes dave out: a number without erin.
// ben says the add again in the new chan and sends erin the key of the new state: she reads on
// within the hour, and the next state has her.
TEST(groups_together_missed_join) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    Reader erin(bmc::test::tempDir(), "erin");
    erin.takeLetters();
    const int64_t start = kNow + 10 * kHour;
    late(erin, f.ben, start);
    const auto apart = [&](int64_t now) { goOn({&f.ben, &f.carol, &f.dave, &erin}, now); };
    invites(f.ben, group, "erin", start);
    apart(start);
    joins(erin, start);
    apart(start);
    CHECK(openGroup(erin, group).receives);
    CHECK_EQ(f.carol.members(group), std::string("alice ben carol dave erin"));
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol dave"));
    f.ben.restart();
    erin.restart();

    const int64_t rev = newestState(f.alice, group).rev;
    const int64_t removed = start + kHour;
    says(f.alice, group, said(Cmd::Remove, "dave"), removed);
    goOn({&f.alice}, removed);
    goOn({&f.alice}, removed + 60);
    CHECK_EQ(newestState(f.alice, group).rev, rev + 1);
    CHECK_EQ(newestState(f.alice, group).number, int64_t(2));
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin})
        late(*one, f.alice, removed + 60);
    const auto all = [&](int64_t now) { goOn({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, now); };
    all(removed + 60);
    writes(f.carol, group, "there you are", removed + 1800);
    all(removed + 1800);
    CHECK_EQ(shown(erin, group), list({"carol there you are"}));
    CHECK(openGroup(erin, group).receives);
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol erin"));
    writes(erin, group, "here I am", removed + 1900);
    all(removed + 1900);
    CHECK_EQ(shown(f.alice, group), list({"carol there you are", "erin here I am"}));

    all(removed + 60 + kDay - 1);
    CHECK_EQ(newestState(f.alice, group).rev, rev + 1);
    CHECK(!newestState(erin, group).list.members.count(erin.me));
    all(removed + 60 + kDay);
    CHECK_EQ(newestState(f.alice, group).rev, rev + 2);
    CHECK_EQ(newestState(f.alice, group).number, int64_t(2));
    same({&f.alice, &f.ben, &f.carol, &erin}, group);
    CHECK(newestState(erin, group).list.members.count(erin.me));
    CHECK(!openGroup(f.dave, group).receives);
    CHECK(invitationsOf(erin).empty());
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &erin}) {
        CHECK_EQ(unsent(*one, group), size_t(0));
        noMail(*one);
    }
}

// ben invites erin and frank, and alice bans them while ben's computer is off. It lets erin in all
// the same when she joins, and she reads along until alice's computer hears of it and takes the
// chan away. Then she is in no list and can open nothing more. ben's computer has heard of the ban
// when frank joins, and does nothing. alice lifts erin's ban and invites her: she is in.
TEST(groups_together_uninvited) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    Reader erin(bmc::test::tempDir(), "erin"), frank(bmc::test::tempDir(), "frank");
    const int64_t start = kNow + 10 * kHour;
    for (Reader *one : {&erin, &frank}) {
        one->takeLetters();
        late(*one, f.ben, start);
    }
    const auto all = [&](int64_t now) {
        goOn({&f.alice, &f.ben, &f.carol, &f.dave, &erin, &frank}, now);
    };
    invites(f.ben, group, "erin", start);
    invites(f.ben, group, "frank", start);
    all(start);
    says(f.alice, group, said(Cmd::Ban, "erin"), start + 60);
    says(f.alice, group, said(Cmd::Ban, "frank"), start + 60);
    goOn({&f.alice, &f.carol, &f.dave}, start + 60);

    // erin joins, and only ben's computer is there to hear it.
    const int64_t joined = start + 2 * kHour;
    joins(erin, joined);
    goOn({&f.ben, &erin}, joined);
    writes(f.carol, group, "who is there", joined + 60);
    goOn({&f.carol, &f.ben, &erin}, joined + 60);
    CHECK_EQ(f.ben.members(group), std::string("alice ben carol dave erin"));
    CHECK_EQ(shown(erin, group), list({"carol who is there"}));
    const int64_t rev = newestState(f.alice, group).rev;
    late(f.alice, f.ben, joined + 120);
    goOn({&f.alice}, joined + 120);
    goOn({&f.alice}, joined + 180);
    CHECK_EQ(newestState(f.alice, group).rev, rev + 1);
    CHECK_EQ(newestState(f.alice, group).number, int64_t(2));
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin, &frank})
        late(*one, f.alice, joined + 180);
    all(joined + 240);
    writes(f.carol, group, "without erin", joined + 300);
    all(joined + 300);
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &f.dave})
        CHECK_EQ(one->members(group), std::string("alice ben carol dave"));
    CHECK(!openGroup(erin, group).receives);
    CHECK_EQ(shown(erin, group), list({"carol who is there"}));

    joins(frank, joined + 400);
    all(joined + 400);
    CHECK_EQ(outbox(f.ben, group), std::string("add done")); // erin's, and none of frank
    for (const auto &letter : bmc::GroupStore(*f.ben.mailbox).letters(group))
        CHECK(letter.what != bmc::GroupStore::Letter::What::Key || letter.to == erin.me);
    CHECK(!openGroup(frank, group).state);
    CHECK(shown(frank, group).empty());
    CHECK(invitationsOf(frank).at(0).state == GroupInvitation::State::Joined);

    const int64_t lifted = joined + kHour;
    says(f.alice, group, said(Cmd::Unban, "erin"), lifted);
    all(lifted);
    invites(f.alice, group, "erin", lifted + 1);
    all(lifted + 1);
    joins(erin, lifted + 2);
    all(lifted + 2);
    writes(f.carol, group, "there she is", lifted + 100);
    all(lifted + 100);
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &f.dave, &erin})
        CHECK_EQ(one->members(group), std::string("alice ben carol dave erin"));
    CHECK(openGroup(erin, group).receives);
    CHECK_EQ(shown(erin, group),
             list({"carol who is there", "carol without erin", "carol there she is"}));
    CHECK(invitationsOf(erin).empty());
    all(lifted + kDay + 100);
    same({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, group);
    CHECK(newestState(erin, group).list.members.count(erin.me));
    CHECK(newestState(f.alice, group).list.banned->count(frank.me));
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &f.dave, &erin, &frank})
        noMail(*one);
}

// alice's second computer starts with an empty mailbox while the first one is on, and then the
// first one goes off for good. The second one runs the group from then on: a removal, orders, a
// request. The first one comes back after ten days: one list, and the making of states ends.
TEST(groups_together_second_computer) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    writes(f.carol, group, "before the laptop", kNow + 100);
    f.go(kNow + 100);
    Reader laptop(bmc::test::tempDir(), "alice"), frank(bmc::test::tempDir(), "frank");
    laptop.takeLetters();
    frank.takeLetters();
    const int64_t start = kNow + 3 * kDay;
    late(laptop, f.alice, start);
    goOn({&f.alice, &f.ben, &f.carol, &f.dave, &laptop}, start);
    CHECK_EQ(openGroup(laptop, group).title, std::string("Yosemite"));
    CHECK_EQ(laptop.members(group), std::string("alice ben carol dave"));
    CHECK_EQ(shown(laptop, group), list({"carol before the laptop"}));

    const auto others = [&](int64_t now) {
        goOn({&laptop, &f.ben, &f.carol, &f.dave, &frank}, now);
    };
    says(laptop, group, said(Cmd::Remove, "dave"), start + 60);
    others(start + 60);
    others(start + 120);
    CHECK_EQ(newestState(laptop, group).number, int64_t(2));
    Order settings;
    settings.about = "Roses";
    settings.requests = true;
    orders(laptop, group, settings, start + 200);
    others(start + 200);
    CHECK(newestState(f.carol, group).requests);
    late(frank, f.ben, start + 300);
    CHECK(frank.client->groups().open(*frank.mailbox, group, "", start + 300));
    others(start + 300);
    asks(frank, group, start + 300);
    others(start + 300);
    CHECK_EQ(asking(laptop, group, start + 300), std::string("frank"));
    CHECK_EQ(asking(f.ben, group, start + 300), std::string("frank")); // the laptop tells him
    allows(laptop, group, "frank", start + 400);
    others(start + 400);
    others(start + 400 + kDay);
    CHECK(openGroup(frank, group).receives);
    CHECK_EQ(asking(laptop, group, start + 400 + kDay), std::string());
    CHECK_EQ(asking(f.ben, group, start + 400 + kDay), std::string());
    writes(f.ben, group, "two days on", start + 2 * kDay);
    others(start + 2 * kDay);
    // What was said before dave was taken out is in a chan whose key nobody is given any more.
    CHECK_EQ(shown(frank, group), list({"ben two days on"}));
    others(start + 5 * kDay);

    laptop.restart();
    f.alice.restart();
    const int64_t rev = newestState(laptop, group).rev, number = newestState(laptop, group).number;
    const int64_t back = start + 10 * kDay;
    lost({&f.alice, &laptop, &f.ben, &f.carol, &f.dave, &frank}, back);
    late(f.alice, laptop, back);
    const auto all = [&](int64_t now) {
        goOn({&f.alice, &laptop, &f.ben, &f.carol, &f.dave, &frank}, now);
    };
    all(back);
    all(back + 120);
    same({&f.alice, &laptop, &f.ben, &f.carol, &frank}, group);
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol frank"));
    CHECK_EQ(asking(f.alice, group, back + 120), std::string());
    CHECK_EQ(newestState(f.alice, group).about, std::string("Roses"));
    CHECK_EQ(newestState(f.alice, group).rev, rev); // the first computer made none of its own
    const size_t objects = states(f.alice, group).size();
    for (int day = 1; day <= 10; ++day) {
        all(back + day * kDay);
        CHECK_EQ(newestState(f.alice, group).rev, rev);
        CHECK_EQ(newestState(laptop, group).rev, rev);
        CHECK_EQ(newestState(f.alice, group).number, number);
        if (day <= 3) // nothing is said at all until it is said again, 14 days after the last time
            CHECK_EQ(states(f.alice, group).size(), objects);
    }
    same({&f.alice, &laptop, &f.ben, &f.carol, &frank}, group);
    for (Reader *one : {&f.alice, &laptop, &f.ben, &f.carol, &frank}) {
        CHECK_EQ(unsent(*one, group), size_t(0));
        noMail(*one);
    }
}

// alice removes the group and, after everything has run out, makes it anew with the same title. The
// former members' programs say that they receive nothing more, answer no question of the new group,
// and get in by an invite.
TEST(groups_together_anew) {
    const EasyWork easy;
    Founded f;
    const std::string group = f.group;
    writes(f.carol, group, "old days", kNow + 100);
    f.go(kNow + 100);
    f.alice.client->groups().remove(*f.alice.mailbox, group);
    CHECK(!f.alice.group(group));

    const int64_t anew = kNow + 40 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave}, anew);
    CHECK_EQ(creates(f.alice, wishes(Kind::Private, true), anew), group);
    // carol's computer is off from now on.
    goOn({&f.alice, &f.ben, &f.dave}, anew);
    CHECK_EQ(f.alice.members(group), std::string("alice"));
    for (Reader *one : {&f.ben, &f.dave}) {
        CHECK(!openGroup(*one, group).receives);
        CHECK_EQ(refused([&] { writes(*one, group, "hello?", anew); }), Code::State);
    }
    writes(f.alice, group, "a new start", anew + 60);
    goOn({&f.alice, &f.ben, &f.dave}, anew + 60);
    CHECK_EQ(shown(f.ben, group), list({"carol old days"}));

    invites(f.alice, group, "ben", anew + 120);
    goOn({&f.alice, &f.ben, &f.dave}, anew + 120);
    joins(f.ben, anew + 130);
    goOn({&f.alice, &f.ben, &f.dave}, anew + 130);
    goOn({&f.alice, &f.ben, &f.dave}, anew + 130 + kDay);
    CHECK(openGroup(f.ben, group).receives);
    CHECK_EQ(f.ben.members(group), std::string("alice ben"));
    CHECK_EQ(shown(f.ben, group), list({"carol old days", "alice a new start"}));
    CHECK(newestState(f.alice, group).list.members.count(f.ben.me));
    CHECK(!openGroup(f.dave, group).receives);
    CHECK_EQ(shown(f.dave, group), list({"carol old days"}));

    // carol comes back after ten days.
    const int64_t tenth = anew + 10 * kDay;
    lost({&f.carol, &f.ben}, tenth);
    late(f.carol, f.ben, tenth);
    goOn({&f.carol}, tenth);
    CHECK(!openGroup(f.carol, group).receives);
    CHECK_EQ(refused([&] { writes(f.carol, group, "hello?", tenth); }), Code::State);
    for (Reader *one : {&f.alice, &f.ben, &f.carol, &f.dave})
        noMail(*one);

    // alice's first computer is off for a month, and a fresh one restores the group by its title
    // and asks for any state (0, 0). ben, who is in the new group, answers with its state; carol
    // and dave, who are not, answer nothing.
    const int64_t quiet = anew + 32 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave}, quiet);
    Reader laptop(bmc::test::tempDir(), "alice");
    laptop.takeLetters();
    CHECK_EQ(restores(laptop, "Yosemite", quiet), group);
    const auto asked = [&](int64_t now) { goOn({&laptop, &f.ben, &f.carol, &f.dave}, now); };
    asked(quiet);
    CHECK_EQ(openGroup(laptop, group).asked.value(), quiet);
    CHECK(outbox(f.ben, group).find("state") != std::string::npos);
    for (Reader *one : {&f.carol, &f.dave})
        CHECK(outbox(*one, group).find("state") == std::string::npos);
    asked(quiet + kHour);
    CHECK(newestState(laptop, group).sha256 == newestState(f.alice, group).sha256);
    CHECK_EQ(openGroup(laptop, group).sentBy, f.ben.me);
    CHECK_EQ(givenStates(laptop, "alice", "Yosemite"), 1);
    for (Reader *one : {&f.carol, &f.dave})
        CHECK(outbox(*one, group).find("state") == std::string::npos);
    noMail(laptop);
}

// alice's computer is lost. 60 days later she restores the group by its title. carol, ben (an
// admin) and dave (put out on day 50) come online one after the other over two days. *Go on* after
// the last: the list of the last state with what ben has done since; the next chat reaches all
// members, and dave opens none of it.
TEST(groups_together_by_title) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    Reader erin(bmc::test::tempDir(), "erin");
    erin.takeLetters();

    // Just before alice's computer is lost, she changes the key and description while carol and
    // dave are off, so ben holds a newer state than theirs.
    Order update;
    update.about = "Valley";
    update.changeKey = true;
    orders(f.alice, group, update, kNow + 60);
    goOn({&f.alice, &f.ben}, kNow + 60);
    const int64_t lastRev = newestState(f.ben, group).rev;
    const int64_t lastNumber = newestState(f.ben, group).number;
    CHECK(lastRev > newestState(f.carol, group).rev);
    CHECK_EQ(lastNumber, int64_t(2));

    // alice's computer is lost from now on. On day 50 ben puts dave out and lets erin in.
    const int64_t day50 = kNow + 50 * kDay;
    lost({&f.ben, &f.carol, &f.dave, &erin}, day50);
    invites(f.ben, group, "erin", day50);
    goOn({&f.ben, &erin}, day50);
    joins(erin, day50);
    goOn({&f.ben, &erin}, day50);
    says(f.ben, group, said(Cmd::Remove, "dave"), day50 + 60);
    goOn({&f.ben, &erin}, day50 + 60);
    CHECK_EQ(f.ben.members(group), std::string("alice ben carol erin"));

    // 60 days after the loss alice restores the group by its title on a fresh computer.
    const int64_t day60 = kNow + 60 * kDay;
    lost({&f.ben, &f.carol, &f.dave, &erin}, day60);
    Reader laptop(bmc::test::tempDir(), "alice");
    laptop.takeLetters();
    CHECK_EQ(restores(laptop, "Yosemite", day60), group);
    goOn({&laptop}, day60);
    CHECK(!openGroup(laptop, group).state);
    CHECK(!openGroup(laptop, group).due);
    CHECK_EQ(openGroup(laptop, group).asked.value(), day60);

    // carol comes online first and gives back her older state.
    const int64_t carolOn = day60 + 6 * kHour;
    late(f.carol, laptop, carolOn);
    goOn({&laptop, &f.carol}, carolOn);
    goOn({&laptop, &f.carol}, carolOn + kHour);
    CHECK_EQ(newestState(laptop, group).rev, newestState(f.carol, group).rev);
    CHECK_EQ(openGroup(laptop, group).sentBy, f.carol.me);
    CHECK(!openGroup(laptop, group).due);

    // ben comes online the next day: he gives back the last state, and his day 50 statements are
    // still on the network for laptop to open with that state's chan key.
    const int64_t benOn = day60 + kDay;
    late(f.ben, laptop, benOn);
    late(laptop, f.ben, benOn);
    goOn({&laptop, &f.ben}, benOn);
    goOn({&laptop, &f.ben}, benOn + kHour);
    CHECK_EQ(newestState(laptop, group).rev, lastRev);
    CHECK_EQ(openGroup(laptop, group).sentBy, f.ben.me);
    CHECK_EQ(newestState(laptop, group).about, std::string("Valley"));
    CHECK_EQ(laptop.members(group), std::string("alice ben carol erin"));
    CHECK(!openGroup(laptop, group).due);

    // dave comes online on the second day: his older state does not displace ben's.
    const int64_t daveOn = day60 + 2 * kDay;
    late(f.dave, laptop, daveOn);
    goOn({&laptop, &f.dave}, daveOn);
    goOn({&laptop, &f.dave}, daveOn + kHour);
    CHECK_EQ(newestState(laptop, group).rev, lastRev);
    CHECK_EQ(openGroup(laptop, group).sentBy, f.ben.me);
    CHECK_EQ(laptop.members(group), std::string("alice ben carol erin"));
    CHECK(!openGroup(laptop, group).due);

    // *Go on* after the last: the list of the last state with what ben has done since.
    const int64_t goTime = daveOn + 2 * kHour;
    orders(laptop, group, takingOver(newestState(laptop, group).sha256), goTime);
    goOn({&laptop}, goTime);
    CHECK_EQ(newestState(laptop, group).rev, lastRev + 1000);
    CHECK(newestState(laptop, group).number > lastNumber);
    CHECK_EQ(laptop.members(group), std::string("alice ben carol erin"));
    CHECK_EQ(adminsOf(laptop, group), std::string("ben"));
    CHECK_EQ(newestState(laptop, group).about, std::string("Valley"));

    // All come together: the next chat reaches all members, and dave opens none of it.
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin})
        late(*one, laptop, goTime);
    const auto all = [&](int64_t now) { goOn({&laptop, &f.ben, &f.carol, &f.dave, &erin}, now); };
    all(goTime);
    writes(laptop, group, "back together", goTime + 60);
    writes(erin, group, "glad to be here", goTime + 120);
    all(goTime + 120);
    same({&laptop, &f.ben, &f.carol, &erin}, group);
    CHECK(openGroup(erin, group).receives);
    CHECK(!openGroup(f.dave, group).receives);
    CHECK(!newestState(laptop, group).list.members.count(f.dave.me));
    CHECK(invitationsOf(erin).empty());
    for (Reader *one : {&laptop, &f.ben, &f.carol, &erin}) {
        CHECK_EQ(shown(*one, group), list({"alice back together", "erin glad to be here"}));
        CHECK_EQ(unsent(*one, group), size_t(0));
    }
    CHECK(shown(f.dave, group).empty());
    for (Reader *one : {&laptop, &f.ben, &f.carol, &f.dave, &erin})
        noMail(*one);
}

// alice goes on with a copy of her mailbox that is 40 days old, while the group has gone on for 30
// days and then fell silent: nothing of hers goes into the former chan; carol gives back the last
// state; a day later the group goes on from it. With a copy of 10 days: no question, and she is
// where the others are.
TEST(groups_together_old_copy) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    const int64_t day10 = kNow + 10 * kDay;
    orders(f.alice, group, about("day 10"), day10);
    f.go(day10);

    // Backup taken on day 20, while dave is still in chan 1.
    const int64_t day20 = kNow + 20 * kDay;
    f.go(day20);
    Reader backup = copyOf(f.alice);
    Reader copy10 = copyOf(backup);

    // The group goes on until day 30: dave is removed (moving to chan 2) and the description
    // changes again.
    const int64_t day25 = kNow + 25 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave}, day25);
    says(f.alice, group, said(Cmd::Remove, "dave"), day25);
    f.go(day25);
    f.go(day25 + 60);
    CHECK_EQ(newestState(f.alice, group).number, int64_t(2));
    const int64_t day30 = kNow + 30 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave}, day30);
    orders(f.alice, group, about("day 30"), day30);
    f.go(day30);
    const int64_t lastRev = newestState(f.carol, group).rev;
    CHECK_EQ(f.carol.members(group), std::string("alice ben carol"));

    // With a copy of 10 days (day 20 opened on day 30): no question, and she is where the others
    // are.
    late(copy10, f.carol, day30);
    goOn({&copy10}, day30);
    CHECK(!openGroup(copy10, group).asked);
    CHECK(!hasQuestion(copy10, group));
    same({&copy10, &f.alice, &f.ben, &f.carol}, group);
    CHECK_EQ(newestState(copy10, group).about, std::string("day 30"));
    noMail(copy10);

    // The group then falls silent for 30 days. On day 60 the backup from day 20 is 40 days old.
    const int64_t day60 = kNow + 60 * kDay;
    lost({&backup, &f.ben, &f.carol, &f.dave}, day60);
    const size_t beforeChat = arrived(backup).size();
    writes(backup, group, "from the backup", day60);
    goOn({&backup, &f.dave}, day60);
    CHECK_EQ(openGroup(backup, group).asked.value(), day60);
    CHECK(outbox(backup, group).find("chat waits members; question out") != std::string::npos);
    CHECK_EQ(arrived(backup).size(), beforeChat); // nothing went into the former chan
    CHECK(shown(f.dave, group).empty());

    // carol comes online and gives back the last state; the chat still waits while the group is
    // silent.
    const int64_t carolOn = day60 + 2 * kHour;
    late(f.carol, backup, carolOn);
    goOn({&backup, &f.carol}, carolOn);
    goOn({&backup, &f.carol}, carolOn + kHour);
    CHECK_EQ(newestState(backup, group).rev, lastRev);
    CHECK_EQ(openGroup(backup, group).sentBy, f.carol.me);
    CHECK_EQ(backup.members(group), std::string("alice ben carol"));
    CHECK_EQ(openGroup(backup, group).due.value(), day60 + kDay);
    CHECK(outbox(backup, group).find("chat waits members; question out") != std::string::npos);
    goOn({&backup, &f.carol}, day60 + kDay - 1);
    CHECK_EQ(newestState(backup, group).rev, lastRev);

    // A day later the group goes on from it by itself, and the waiting chat goes into the new chan.
    const int64_t day61 = day60 + kDay;
    goOn({&backup, &f.ben, &f.carol, &f.dave}, day61);
    CHECK_EQ(newestState(backup, group).rev, lastRev + 1000);
    CHECK(!openGroup(backup, group).asked);
    same({&backup, &f.ben, &f.carol}, group);
    CHECK_EQ(newestState(backup, group).about, std::string("day 30"));
    for (Reader *one : {&backup, &f.ben, &f.carol}) {
        CHECK_EQ(shown(*one, group), list({"alice from the backup"}));
        CHECK_EQ(unsent(*one, group), size_t(0));
    }
    CHECK(!openGroup(f.dave, group).receives);
    CHECK(shown(f.dave, group).empty());
    for (Reader *one : {&backup, &f.ben, &f.carol, &f.dave})
        noMail(*one);
}

// alice's laptop is off from day 0. Her desktop goes on with the group until day 30 and is off
// then. On day 90 the laptop is on, and nobody who has anything newer: a day later it goes on from
// day 0 and lets in frank. Then the desktop and all the others come on: every program has the
// laptop's state, the last one of the desktop has come back, once. The laptop can take it over,
// the desktop cannot. Taken over: everybody whom either had let in is a member, whoever was put
// out by either is out, and all have the same state. The desktop shows what came back until
// *Keep the list* is pressed there too.
TEST(groups_together_branches) {
    const EasyWork easy;
    Founded f; // f.alice is alice's desktop
    const std::string &group = f.group;
    Reader laptop = copyOf(f.alice); // off from day 0
    Reader erin(bmc::test::tempDir(), "erin"), frank(bmc::test::tempDir(), "frank");
    erin.takeLetters();
    frank.takeLetters();
    const int64_t day0Rev = newestState(laptop, group).rev;

    // The desktop goes on with the group until day 30: lets in erin, puts out dave, sets about.
    const auto deskAll = [&](int64_t now) {
        goOn({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, now);
    };
    const int64_t day5 = kNow + 5 * kDay;
    late(erin, f.alice, day5);
    invites(f.alice, group, "erin", day5);
    deskAll(day5);
    joins(erin, day5);
    deskAll(day5);
    deskAll(day5 + kDay);
    CHECK(openGroup(erin, group).receives);
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol dave erin"));

    const int64_t day15 = kNow + 15 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, day15);
    says(f.alice, group, said(Cmd::Remove, "dave"), day15);
    deskAll(day15);
    deskAll(day15 + 60);
    CHECK_EQ(f.alice.members(group), std::string("alice ben carol erin"));
    CHECK(!openGroup(f.dave, group).receives);

    const int64_t day30 = kNow + 30 * kDay;
    lost({&f.alice, &f.ben, &f.carol, &f.dave, &erin}, day30);
    orders(f.alice, group, about("from desktop"), day30);
    deskAll(day30);
    const int64_t deskRev = newestState(f.alice, group).rev;
    const bmc::Bytes deskSha = newestState(f.alice, group).sha256;
    same({&f.alice, &f.ben, &f.carol, &erin}, group);

    // On day 90 the laptop is on alone: nobody who has anything newer is on.
    const int64_t day90 = kNow + 90 * kDay;
    lost({&laptop, &f.alice, &f.ben, &f.carol, &f.dave, &erin, &frank}, day90);
    goOn({&laptop}, day90);
    CHECK_EQ(openGroup(laptop, group).asked.value(), day90);
    CHECK_EQ(openGroup(laptop, group).due.value(), day90 + kDay);

    // A day later it goes on from day 0, lets in frank and puts out carol.
    const int64_t day91 = day90 + kDay;
    goOn({&laptop}, day91);
    CHECK_EQ(newestState(laptop, group).rev, day0Rev + 1000);
    invites(laptop, group, "frank", day91 + 60);
    goOn({&laptop, &frank}, day91 + 60);
    joins(frank, day91 + 60);
    goOn({&laptop, &frank}, day91 + 60);
    says(laptop, group, said(Cmd::Remove, "carol"), day91 + 120);
    goOn({&laptop, &frank}, day91 + 120);
    goOn({&laptop, &frank}, day91 + 180);
    const int64_t lapRev = newestState(laptop, group).rev;
    CHECK(openGroup(frank, group).receives);
    CHECK_EQ(laptop.members(group), std::string("alice ben dave frank"));

    // The desktop comes on: it gets the laptop's state and gives back its last state, once.
    const int64_t day93 = day91 + 2 * kDay;
    late(f.alice, laptop, day93);
    goOn({&laptop, &f.alice, &frank}, day93);
    goOn({&laptop, &f.alice, &frank}, day93 + kHour);
    CHECK_EQ(newestState(laptop, group).rev, lapRev + 1);
    CHECK(newestState(laptop, group).restored &&
          newestState(laptop, group).restored->rev == deskRev);

    // All the others come on: every program has the laptop's state, and none sends the desktop's
    // state again.
    const int64_t othersOn = day93 + 2 * kHour;
    const auto all = [&](int64_t now) {
        goOn({&laptop, &f.alice, &f.ben, &f.carol, &f.dave, &erin, &frank}, now);
    };
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin})
        late(*one, laptop, othersOn);
    all(othersOn);
    all(othersOn + kHour);
    same({&laptop, &f.alice, &f.ben, &f.dave, &frank}, group);
    const bmc::Bytes namedSha = newestState(laptop, group).sha256;
    for (Reader *one : {&f.carol, &erin}) {
        CHECK(!openGroup(*one, group).receives);
        const auto rows = bmc::GroupStore(*one->mailbox).states(group);
        CHECK(std::any_of(rows.begin(), rows.end(),
                          [&](const auto &row) { return row.seen.version.sha256 == namedSha; }));
    }
    CHECK_EQ(givenStates(laptop, "alice", "Yosemite"), 1);
    for (Reader *one : {&f.ben, &f.carol, &f.dave, &erin})
        CHECK(outbox(*one, group).find("state") == std::string::npos);

    // The laptop can take it over, the desktop cannot.
    const auto lapSent = sentBackOf(laptop, group);
    const auto deskSent = sentBackOf(f.alice, group);
    CHECK(lapSent && lapSent->canTakeOver);
    CHECK_EQ(lapSent->state.rev, deskRev);
    CHECK(lapSent->state.sha256 == deskSha);
    CHECK(deskSent && !deskSent->canTakeOver);
    CHECK_EQ(deskSent->state.rev, deskRev);
    CHECK(deskSent->state.sha256 == deskSha);
    const int64_t tryDesk = othersOn + 2 * kHour;
    orders(f.alice, group, takingOver(deskSent->state.sha256), tryDesk);
    all(tryDesk);
    CHECK(outbox(f.alice, group).find("order failed gone") != std::string::npos);
    CHECK(cancel(f.alice, rowsOf(f.alice, group).back().row));

    // Taken over on the laptop: everybody whom either had let in is a member, whoever was put out
    // by either is out, and all have the same state.
    const int64_t taken = tryDesk + kHour;
    orders(laptop, group, takingOver(lapSent->state.sha256), taken);
    all(taken);
    CHECK(!sentBackOf(laptop, group));
    same({&laptop, &f.alice, &f.ben, &erin, &frank}, group);
    CHECK_EQ(laptop.members(group), std::string("alice ben erin frank"));
    CHECK_EQ(adminsOf(laptop, group), std::string("ben"));
    CHECK_EQ(newestState(laptop, group).about, std::string("from desktop"));
    CHECK(openGroup(erin, group).receives);
    CHECK(openGroup(frank, group).receives);
    CHECK(!openGroup(f.carol, group).receives);
    CHECK(!openGroup(f.dave, group).receives);
    writes(laptop, group, "all together", taken + 60);
    all(taken + 60);
    for (Reader *one : {&laptop, &f.alice, &f.ben, &erin, &frank}) {
        CHECK_EQ(shown(*one, group), list({"alice all together"}));
        CHECK_EQ(unsent(*one, group), size_t(0));
    }
    CHECK(shown(f.carol, group).empty());
    CHECK(shown(f.dave, group).empty());

    // The desktop still shows what came back until *Keep the list* is pressed there too.
    const auto deskStill = sentBackOf(f.alice, group);
    CHECK(deskStill && !deskStill->canTakeOver);
    CHECK_EQ(deskStill->state.rev, deskRev);
    f.alice.client->groups().keepList(*f.alice.mailbox, group);
    CHECK(!sentBackOf(f.alice, group));
    const size_t madeStates = states(laptop, group).size();
    all(taken + kDay);
    CHECK_EQ(states(laptop, group).size(), madeStates);
    CHECK(!sentBackOf(f.alice, group));
    for (Reader *one : {&laptop, &f.alice, &f.ben, &f.carol, &f.dave, &erin, &frank})
        noMail(*one);
}

// A public group. erin follows it and asks, ben allows her. frank asks and is refused. mallory asks
// a hundred times under a hundred addresses: erin is a member everywhere, frank and mallory are
// not, and invites go on working.
TEST(groups_together_public_door) {
    const EasyWork easy;
    Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        carol(bmc::test::tempDir(), "carol"), erin(bmc::test::tempDir(), "erin"),
        frank(bmc::test::tempDir(), "frank");
    const auto readers = {&alice, &ben, &carol, &erin, &frank};
    for (Reader *one : readers)
        one->takeLetters();
    const auto all = [&](int64_t now) { goOn({&alice, &ben, &carol, &erin, &frank}, now); };
    const std::string group = creates(alice, wishes(Kind::Public, false), kNow);
    all(kNow);
    invites(alice, group, "ben", kNow);
    all(kNow);
    joins(ben, kNow);
    all(kNow);
    orders(alice, group, appointing("ben"), kNow);
    all(kNow);

    const int64_t start = kNow + 2 * kHour;
    for (Reader *one : {&erin, &frank})
        CHECK(one->client->groups().open(*one->mailbox, group, "", start));
    all(start);
    writes(ben, group, "welcome all", start);
    all(start);
    CHECK_EQ(shown(erin, group), list({"ben welcome all"}));
    asks(erin, group, start);
    all(start);
    CHECK_EQ(asking(alice, group, start), std::string("erin"));
    CHECK_EQ(asking(ben, group, start), std::string("erin"));
    allows(ben, group, "erin", start + 10);
    all(start + 10);
    asks(frank, group, start + 20);
    all(start + 20);
    CHECK_EQ(asking(ben, group, start + 20), std::string("frank"));
    ben.client->groups().refuse(*ben.mailbox, group, frank.me);
    all(start + 20);
    CHECK_EQ(asking(ben, group, start + 20), std::string());
    CHECK_EQ(asking(alice, group, start + 20), std::string("frank")); // a refusal is one's own

    // mallory's hundred requests, made by the test: nobody has to run a program for them.
    const auto &state = newestState(alice, group);
    const bmc::Identity chan = bmc::group::publicChan(group, state.created, state.number);
    std::vector<bmc::Bytes> flood;
    for (int i = 0; i < 100; ++i) {
        const auto keys = bmc::hash(bmc::Digest::Sha512, bmc::view("mallory " + std::to_string(i)));
        const auto address =
            bmc::group::addressOf(bmc::group::publicKeys(bmc::IdentityRef("", false, keys.data())));
        auto message = said(Cmd::Request);
        message.group = group;
        message.words = "Me too";
        flood.push_back(bmc::Wire::encodeMessage(
            bmc::IdentityRef(address, false, keys.data()), bmc::Wire::publicIdentity(chan), "",
            bmc::group::writeMessage(message), start + 30 + bmc::group::lifeOf(Cmd::Request)));
    }
    for (Reader *one : readers)
        one->get(flood, start + 30);
    all(start + 30);
    CHECK_EQ(alice.client->groups().waiting(*alice.mailbox, *alice.vault, group, start + 30).size(),
             size_t(101)); // with frank
    CHECK_EQ(ben.client->groups().waiting(*ben.mailbox, *ben.vault, group, start + 30).size(),
             size_t(100));
    for (Reader *one : {&alice, &ben, &erin, &frank}) // carol does not follow the group yet
        CHECK_EQ(one->members(group), std::string("alice ben erin"));

    invites(ben, group, "carol", start + 40);
    all(start + 40);
    joins(carol, start + 40);
    all(start + 40);
    for (Reader *one : readers)
        CHECK_EQ(one->members(group), std::string("alice ben carol erin"));
    writes(carol, group, "hi", start + 50);
    all(start + 50);
    CHECK_EQ(shown(erin, group), list({"ben welcome all", "carol hi"}));
    ben.client->groups().refuseAll(*ben.mailbox, group);
    CHECK_EQ(asking(ben, group, start + 50), std::string());

    // After seven days frank is told that there was no answer, and nobody waits any more.
    const int64_t week = start + 7 * kDay + kHour;
    lost({&alice, &ben, &carol, &erin, &frank}, week);
    all(week);
    CHECK_EQ(outbox(frank, group), std::string("request failed noanswer"));
    CHECK_EQ(outbox(erin, group), std::string());
    CHECK_EQ(asking(alice, group, week), std::string());
    same(readers, group);
    CHECK_EQ(alice.members(group), std::string("alice ben carol erin"));
    CHECK_EQ(newestState(alice, group).list.members.size(), size_t(4));
    for (Reader *one : readers)
        noMail(*one);
}

// A copy of a mailbox is a program of its own, which can be run on another day.
TEST(groups_together_copy) {
    const EasyWork easy;
    Founded f;
    const std::string &group = f.group;
    writes(f.carol, group, "before the copy", kNow + 100);
    f.go(kNow + 100);
    Reader copy = copyOf(f.alice);
    const int64_t later = kNow + kHour;
    says(f.alice, group, said(Cmd::Remove, "dave"), later);
    f.go(later);
    f.go(later + 60);
    writes(f.carol, group, "after the copy", later + 120);
    f.go(later + 120);
    CHECK_EQ(copy.members(group), std::string("alice ben carol dave"));

    const int64_t day = kNow + 2 * kDay;
    late(copy, f.alice, day);
    goOn({&copy}, day);
    same({&f.alice, &copy}, group);
    CHECK_EQ(copy.members(group), std::string("alice ben carol"));
    CHECK_EQ(shown(copy, group), list({"carol before the copy", "carol after the copy"}));
    CHECK_EQ(unsent(copy, group), size_t(0));
}
