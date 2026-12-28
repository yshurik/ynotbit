// From private to public and back, with the owner's real program (docs/groups.md, "Switching the
// kind" in the design): nothing of the private time gets into a public chan, and a member of a
// private group whose public key is not known stays on its list and is asked for.
#include "group_world.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/protocol.h>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using bmc::Bytes;
using bmc::GroupOut;
using bmc::GroupStore;
using bmc::group::Change;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Tag;
using namespace fake;

namespace {
// A public group of alice's that this program runs, as another computer of alice's has made it: ben
// an admin, and dave, erin and carol. `writers` have written into its chan, so alice's program
// knows their keys. Of the others it has none, and carol's program stays out of go().
struct Square {
    HandmadeGroup group{"alice", "Square", Kind::Public, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, ben{bmc::test::tempDir(), "ben"},
        dave{bmc::test::tempDir(), "dave"}, erin{bmc::test::tempDir(), "erin"},
        carol{bmc::test::tempDir(), "carol"};
    Bytes first;
    std::vector<std::string> writers{"ben", "dave", "erin"};
    Square() {
        for (const char *name : {"ben", "dave", "erin", "carol"})
            group.letIn(name, kDayMade);
        group.draft.list.admins = {person("ben").address};
    }
    std::string address() const {
        return group.address();
    }
    void start() {
        first = group.state(kCreated + kHour);
        for (Reader *one : {&alice, &ben, &dave, &erin, &carol}) {
            CHECK(opensAt(*one, group, kNow));
            one->get(first, kCreated + kHour);
        }
        for (const std::string &name : writers)
            alice.get(group.say(name, chat("hello"), kNow - 100), kNow - 100);
        go(kNow);
        carol.readAll(kNow);
    }
    void go(int64_t now) {
        goOn({&alice, &ben, &dave, &erin}, now);
    }
    // The order to make the group private, or public, and what follows from it.
    void switchTo(Kind kind, int64_t now) {
        give(alice, group, kindOf(kind), now);
        go(now);
    }
};

// The states that this reader's node has and had not then.
std::vector<Bytes> since(Reader &reader, const std::vector<Bytes> &then) {
    std::vector<Bytes> fresh;
    for (auto &object : broadcasts(reader))
        if (std::find(then.begin(), then.end(), object) == then.end())
            fresh.push_back(std::move(object));
    return fresh;
}
// The public key of somebody, as their program publishes it.
Bytes pubkeyOf(const std::string &name, int64_t now) {
    return bmc::Wire::encodePubkey(person(name), now + 28 * kDay);
}
// A letter that somebody has written to the reader: its program takes their keys from it.
void letterFrom(Reader &reader, const std::string &from, int64_t when) {
    const auto to = person(nameOf(reader.me));
    reader.get(bmc::Wire::encodeMessage(person(from), bmc::Wire::publicIdentity(to), "hello",
                                        "a letter", when + 2 * kDay),
               when);
    reader.read(when);
    CHECK(reader.mailbox->publicKey(person(from).address, 0));
}
// The objects of one type that the node of a reader has.
std::vector<Bytes> objectsOf(Reader &reader, uint32_t type) {
    std::vector<Bytes> found;
    for (auto &object : reader.client->cache().after(0, 2000))
        if (bmc::Wire::header(object.payload)->type == type)
            found.push_back(std::move(object.payload));
    return found;
}
// How many requests for somebody's key the node of a reader has.
int requestsFor(Reader &reader, const std::string &name) {
    int count = 0;
    for (const auto &object : objectsOf(reader, 0))
        count += bmc::Wire::requestsIdentity(object, person(name));
    return count;
}
// The program of `asked` hears what the node of `asker` asks for, and its answer comes back.
void answers(Reader &asker, Reader &asked, int64_t now) {
    pass({&asker, &asked}, now);
    asked.get(objectsOf(asker, 0), now);
    goOn({&asked}, now);
    asker.get(objectsOf(asked, 1), now);
}
// The persons of the requests for a key that the reader's program has jobs for.
std::vector<std::string> asking(Reader &reader) {
    std::vector<std::string> found;
    for (const auto &job : reader.mailbox->jobs())
        if (job.kind == "getpubkey")
            found.push_back(nameOf(job.address));
    return found;
}
// Whose keys the reader's program asks for in a group, "carol dave".
std::string awaitedBy(Reader &reader, const std::string &group) {
    std::vector<std::string> names;
    for (const auto &[person, next] : GroupStore(*reader.mailbox).awaited(group))
        names.push_back(nameOf(person));
    std::sort(names.begin(), names.end());
    std::string all;
    for (const auto &name : names)
        all += (all.empty() ? "" : " ") + name;
    return all;
}
// Whether the newest state that the reader has tells a key of this member.
bool keyed(Reader &reader, const std::string &group, const std::string &name) {
    return !newestState(reader, group).list.members.at(person(name).address).key.empty();
}
// The reader gets the states and the messages that the node of another has and reads them: whether
// it can open the newest state then.
bool opensFrom(Reader &reader, Reader &from, const std::string &group, int64_t now) {
    reader.get(broadcasts(from), now);
    reader.get(arrived(from), now);
    reader.readAll(now);
    return openGroup(reader, group).receives;
}
// The id of the chat of a reader's list with this text.
Bytes idOf(Reader &reader, const std::string &group, const std::string &text) {
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        if (message.body == text)
            return message.id;
    CHECK(!"the reader has the message");
    return {};
}
bool has(Reader &reader, const std::string &group, const std::string &text) {
    const auto messages = GroupStore(*reader.mailbox).messages(group, false);
    return std::any_of(messages.begin(), messages.end(),
                       [&text](const auto &one) { return one.body == text; });
}
int linesOf(Reader &reader, const std::string &group, Change change, const std::string &name) {
    int count = 0;
    for (const auto &line : GroupStore(*reader.mailbox).lines(group))
        count += line.change == change && line.person == person(name).address;
    return count;
}
// A letter that waits in the outbox for the recipient's key. queueDraft() looks at the time of
// day, so the row of the outbox is written here.
std::string waitingLetter(Reader &reader, const std::string &to) {
    const auto letter =
        reader.mailbox->saveDraft({}, reader.me, person(to).address, "hello", "a letter");
    damage(reader, "INSERT INTO outbox(id,kind,state,expires) VALUES('" + letter +
                       "','direct','queued'," + std::to_string(kNow + 20 * kDay) +
                       "); UPDATE messages SET folder='Outbox' WHERE hash='" + letter + "'");
    return letter;
}
// Somebody whose address is of version 3: their public key object shows no tag.
void makeOld(const std::string &name) {
    if (people().count(name))
        return;
    auto made = bmc::Protocol::channel("person " + name, name, 3);
    made.chan = false;
    people().emplace(name, std::move(made));
}
} // namespace

// What waits when the group becomes public does not go into the public chan, and whoever follows
// the public group from its start opens nothing of it.
TEST(groups_kind_nothing_leaks) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    say(r.dave, r.group, chat("from dave"), kNow * 1000);
    say(r.ben, r.group, chat("from ben"), kNow * 1000);
    r.go(kNow);
    const Bytes daves = idOf(r.ben, address, "from dave");
    // ben says more while his program does not run.
    say(r.ben, r.group, chat("waiting"), (kNow + 10) * 1000);
    say(r.ben, r.group, post("News", "waiting too"), (kNow + 10) * 1000);
    auto hide = said(Cmd::Hide);
    hide.messages = {daves};
    say(r.ben, r.group, std::move(hide), (kNow + 10) * 1000);
    say(r.ben, r.group, said(Cmd::Remove, "dave"), (kNow + 10) * 1000);
    CHECK_EQ(outbox(r.ben, address),
             std::string("chat waits; post waits; hide waits; remove waits"));
    give(r.alice, r.group, kindOf(Kind::Public), kNow + 20);
    goOn({&r.alice, &r.dave}, kNow + 20);
    CHECK_EQ(newestState(r.alice, address).number, int64_t(3));
    r.ben.get(broadcasts(r.alice), kNow + 30);
    readAndLook(r.ben, kNow + 30);
    CHECK_EQ(outbox(r.ben, address),
             std::string("chat failed public; post failed public; hide failed public; "
                         "remove works"));
    handOut(r.ben, kNow + 30);
    // One object goes out: the removal, into the private chan that was.
    const auto sent = spooled(r.ben);
    CHECK_EQ(sent.size(), size_t(1));
    CHECK(opened(r.group.chan(2), sent.at(0)).cmd == Cmd::Remove);
    const auto open = bmc::group::publicChan(address, kCreated, 3);
    CHECK(!opensWith(open, sent.at(0)));
    pass({&r.alice, &r.ben, &r.dave}, kNow + 40);
    // zoe follows the public group, with everything that was ever sent in her node's store.
    Reader zoe{bmc::test::tempDir(), "zoe"};
    CHECK(opens(zoe, r.group));
    zoe.get(broadcasts(r.alice), kNow + 40);
    zoe.get(arrived(r.alice), kNow + 40);
    zoe.get(arrived(r.ben), kNow + 40);
    zoe.readAll(kNow + 40);
    CHECK(newestState(zoe, address).list.kind == Kind::Public);
    CHECK(GroupStore(*zoe.mailbox).messages(address, false).empty());
    CHECK(GroupStore(*zoe.mailbox).messages(address, true).empty());
    CHECK(statementsOf(zoe, address).empty());
    CHECK(arrived(zoe).size() >= 3); // dave's chat, ben's chat and the removal
    for (const auto &object : arrived(zoe))
        CHECK(!opensWith(open, object));
    // alice's program takes the removal in.
    r.go(kNow + 50);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    r.go(kNow + 50 + kDay);
    CHECK(!newestState(r.alice, address).list.members.count(person("dave").address));
    CHECK_EQ(outbox(r.ben, address),
             std::string("chat failed public; post failed public; hide failed public; "
                         "remove done"));
}

// The same with objects that are made and mined when the state comes: none of the private time is
// handed to the node, also when the delivery has its turn before the groups have looked.
TEST(groups_kind_ready) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    say(r.dave, r.group, chat("from dave"), kNow * 1000);
    r.go(kNow);
    say(r.ben, r.group, chat("waiting"), (kNow + 10) * 1000);
    say(r.ben, r.group, post("News", "waiting too"), (kNow + 10) * 1000);
    auto hide = said(Cmd::Hide);
    hide.messages = {idOf(r.ben, address, "from dave")};
    say(r.ben, r.group, std::move(hide), (kNow + 10) * 1000);
    say(r.ben, r.group, said(Cmd::Remove, "dave"), (kNow + 10) * 1000);
    makeReady(r.ben, kNow + 10);
    CHECK_EQ(outbox(r.ben, address),
             std::string("chat works; post works; hide works; remove works"));
    give(r.alice, r.group, kindOf(Kind::Public), kNow + 20);
    goOn({&r.alice, &r.dave}, kNow + 20);
    r.ben.get(broadcasts(r.alice), kNow + 30);
    r.ben.client->delivery().scan(r.ben.client->cache(), *r.ben.mailbox, *r.ben.vault, kNow + 30,
                                  512, 150, &r.ben.client->groups());
    for (int i = 0; i < 5; ++i)
        deliver(r.ben, kNow + 30);
    CHECK_EQ(spooled(r.ben).size(), size_t(1));
    CHECK(opened(r.group.chan(2), spooled(r.ben).at(0)).cmd == Cmd::Remove);
    tick(r.ben, kNow + 30);
    CHECK_EQ(outbox(r.ben, address),
             std::string("chat failed public; post failed public; hide failed public; "
                         "remove out"));
    CHECK_EQ(groupJobs(r.ben).size(), size_t(1));
    handOut(r.ben, kNow + 30);
    CHECK_EQ(spooled(r.ben).size(), size_t(1));
}

// A statement of the private time goes into the former private chan for 7 days after the group has
// left it.
TEST(groups_kind_seven_days) {
    const EasyWork easy;
    for (const int64_t off : {8 * kDay, 6 * kDay}) {
        Run r;
        r.start();
        const std::string address = r.address();
        say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
        give(r.alice, r.group, kindOf(Kind::Public), kNow);
        goOn({&r.alice, &r.dave}, kNow);
        const int64_t back = kNow + off;
        r.ben.get(broadcasts(r.alice), back);
        readAndLook(r.ben, back);
        if (off > 7 * kDay) {
            CHECK_EQ(outbox(r.ben, address), std::string("remove failed public"));
            CHECK(groupJobs(r.ben).empty());
            continue;
        }
        CHECK_EQ(outbox(r.ben, address), std::string("remove works"));
        handOut(r.ben, back);
        CHECK(opened(r.group.chan(2), spooled(r.ben).at(0)).cmd == Cmd::Remove);
        pass({&r.alice, &r.ben, &r.dave}, back);
        r.go(back);
        CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    }
}

// A leave of the private time goes to the coordinator, and only alice can read it.
TEST(groups_kind_leave) {
    const EasyWork easy;
    Run r;
    r.group.letIn("carol", kDayMade);
    r.group.nextChan();
    Reader carol{bmc::test::tempDir(), "carol"};
    r.start();
    const std::string address = r.address();
    r.join(carol);
    carol.readAll(kNow);
    say(carol, r.group, said(Cmd::Leave), kNow * 1000);
    CHECK_EQ(outbox(carol, address), std::string("leave waits"));
    give(r.alice, r.group, kindOf(Kind::Public), kNow);
    r.go(kNow);
    carol.get(broadcasts(r.alice), kNow + 10);
    readAndLook(carol, kNow + 10);
    handOut(carol, kNow + 10);
    const auto sent = spooled(carol);
    CHECK_EQ(sent.size(), size_t(1));
    CHECK(opened(r.group.coordinator, sent.at(0)).cmd == Cmd::Leave);
    for (const char *name : {"alice", "ben", "dave", "carol"})
        CHECK(!opensWith(person(name), sent.at(0)));
    CHECK(!opensWith(r.group.chan(3), sent.at(0)));
    CHECK(!opensWith(bmc::group::publicChan(address, kCreated, 4), sent.at(0)));
    pass({&carol, &r.alice, &r.ben, &r.dave}, kNow + 10);
    r.go(kNow + 10);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
}

// Public, then private again while ben was off: his chat goes into the new chan.
TEST(groups_kind_back) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    say(r.ben, r.group, chat("while you were away"), kNow * 1000);
    makeReady(r.ben, kNow); // its object is for the chan of before
    CHECK_EQ(outbox(r.ben, address), std::string("chat works"));
    give(r.alice, r.group, kindOf(Kind::Public), kNow);
    goOn({&r.alice, &r.dave}, kNow);
    give(r.alice, r.group, kindOf(Kind::Private), kNow + 10);
    goOn({&r.alice, &r.dave}, kNow + 10);
    CHECK_EQ(newestState(r.alice, address).number, int64_t(4));
    r.ben.get(broadcasts(r.alice), kNow + 20);
    readAndLook(r.ben, kNow + 20);
    CHECK_EQ(outbox(r.ben, address), std::string("chat works"));
    handOut(r.ben, kNow + 20);
    const auto sent = spooled(r.ben);
    CHECK_EQ(sent.size(), size_t(1));
    CHECK(!opensWith(r.group.chan(1), sent.at(0))); // made anew for the chan of now
    CHECK(!opensWith(r.group.chan(2), sent.at(0)));
    CHECK(!opensWith(bmc::group::publicChan(address, kCreated, 3), sent.at(0)));
    pass({&r.alice, &r.ben, &r.dave}, kNow + 20);
    r.go(kNow + 20);
    CHECK(has(r.alice, address, "while you were away"));
    CHECK(has(r.dave, address, "while you were away"));
    CHECK_EQ(outbox(r.ben, address), std::string(""));
}

// The number goes up by one both ways, and the group keeps its address.
TEST(groups_kind_number) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    CHECK_EQ(newestState(r.ben, address).number, int64_t(2));
    give(r.alice, r.group, kindOf(Kind::Public), kNow + 10);
    r.go(kNow + 10);
    CHECK_EQ(newestState(r.ben, address).number, int64_t(3));
    CHECK(newestState(r.ben, address).list.kind == Kind::Public);
    CHECK(!newestState(r.ben, address).chan);
    give(r.alice, r.group, kindOf(Kind::Private), kNow + 20);
    r.go(kNow + 20);
    CHECK_EQ(newestState(r.ben, address).number, int64_t(4));
    CHECK(newestState(r.ben, address).list.kind == Kind::Private);
    CHECK(newestState(r.ben, address).chan);
    CHECK_EQ(r.ben.members(address), std::string("alice ben dave"));
    CHECK(openGroup(r.dave, address).receives);
}

// An order that would make a private group of more than 200 fails, and the next order still comes
// in.
TEST(groups_kind_too_many) {
    const EasyWork easy;
    HandmadeGroup big{"alice", "Big", Kind::Public, kCreated};
    addCrowd(big, 0, 199);
    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(alice, big, kNow));
    alice.get(big.state(kCreated + kHour), kCreated + kHour);
    alice.readAll(kNow);
    GroupStore store(*alice.mailbox);
    for (int i = 0; i < 199; ++i)
        store.setKey(big.address(), newcomer(i).address, newcomer(i).keys.encryption);
    store.setKey(big.address(), person("erin").address,
                 bmc::group::publicKeys(person("erin")).encryption);
    give(alice, big, kindOf(Kind::Private), kNow); // 200 are in it
    big.letIn("erin", kDayMade);
    alice.get(big.state(kNow), kNow);
    readAndLook(alice, kNow);
    CHECK_EQ(outbox(alice, big.address()), std::string("order failed crowd"));
    give(alice, big, about("still here"), kNow + 10);
    goOn({&alice}, kNow + 10);
    CHECK_EQ(outbox(alice, big.address()), std::string("order failed crowd; order done"));
    CHECK_EQ(newestState(alice, big.address()).about, std::string("still here"));
    CHECK(newestState(alice, big.address()).list.kind == Kind::Public);
}

// A group that becomes private keeps everybody, also whose public key is not known: they stand in
// its state without one, an admin as an admin, and cannot open it. Nothing is said about them, and
// nothing waits in the outbox.
TEST(groups_kind_to_private) {
    const EasyWork easy;
    Square s;
    s.group.draft.list.admins.push_back(person("carol").address);
    s.writers = {"ben", "erin"};
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK(newestState(s.alice, address).list.kind == Kind::Private);
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    CHECK_EQ(adminsOf(s.alice, address), std::string("ben carol"));
    CHECK(!keyed(s.alice, address, "carol"));
    CHECK(!keyed(s.alice, address, "dave"));
    for (Reader *one : {&s.ben, &s.erin}) {
        CHECK(openGroup(*one, address).receives);
        CHECK_EQ(one->members(address), std::string("alice ben carol dave erin"));
    }
    for (Reader *one : {&s.dave, &s.carol})
        CHECK(!opensFrom(*one, s.alice, address, kNow));
    for (const char *name : {"carol", "dave"})
        for (const auto &line : GroupStore(*s.alice.mailbox).lines(address))
            CHECK(line.person != person(name).address);
    CHECK_EQ(outbox(s.alice, address), std::string("order done"));
    CHECK(s.alice.client->groups().outgoing(*s.alice.mailbox, address).empty());
}

// Who is lacked is asked for: the first time an hour after the key was found missing, then once a
// day for as long as it is so. Not while the program has not caught up, or while no state could be
// made of what is here.
TEST(groups_kind_key_asked) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
    s.go(kNow + kHour - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.go(kNow + kHour - 5); // a clock that steps back by some seconds sends no second one
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.alice.restart(); // once a day lasts over a stop
    s.go(kNow + kHour + kDay - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.go(kNow + kHour + kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 2);
    for (int day = 2; day <= 13; ++day)
        s.go(kNow + kHour + day * kDay);
    // A state on its way holds no request back: the one that is said again after 14 days is out,
    // and nobody has it yet.
    handOut(s.alice, kNow + 14 * kDay + 60);
    CHECK(outbox(s.alice, address).find("state out") != std::string::npos);
    const size_t waiting = asking(s.alice).size();
    tick(s.alice, kNow + 14 * kDay + kHour);
    CHECK_EQ(asking(s.alice).size(), waiting + 1);
    for (int day = 14; day <= 40; ++day)
        s.go(kNow + kHour + day * kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 41);
    // Three days off, then one request and not three.
    const int64_t back = kNow + kHour + 43 * kDay;
    s.go(back);
    CHECK_EQ(requestsFor(s.alice, "carol"), 42);
    s.go(back + kDay - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 42);

    const auto jobs = [&] { return asking(s.alice).size(); };
    const int64_t later = back + 2 * kDay;
    const size_t had = jobs();
    s.alice.client->groups().tick(s.alice.client->cache(), *s.alice.mailbox, *s.alice.vault, later,
                                  false);
    CHECK_EQ(jobs(), had);
    tick(s.alice, later);
    CHECK_EQ(jobs(), had + 1);
    // A time of more than a day ahead is from a wrong clock, and has come.
    damage(s.alice, "UPDATE group_awaited SET next=" + std::to_string(later + 365 * kDay));
    s.alice.restart();
    tick(s.alice, later + 60);
    CHECK_EQ(jobs(), had + 2);
    tick(s.alice, later + 120);
    CHECK_EQ(jobs(), had + 2);
    // Nothing while the newest state is 28 days old: no state could be made of what is here.
    tick(s.alice, later + 30 * kDay);
    CHECK_EQ(jobs(), had + 2);
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
    // Stopped between the request and what is noted of it: neither is kept, so one comes.
    damage(s.alice, "CREATE TRIGGER stop BEFORE UPDATE ON group_awaited "
                    "BEGIN SELECT RAISE(ABORT,'stopped'); END");
    bool stopped = false;
    try {
        tick(s.alice, later + 2 * kDay);
    } catch (const std::exception &) {
        stopped = true;
    }
    CHECK(stopped);
    CHECK_EQ(jobs(), had + 2);
    damage(s.alice, "DROP TRIGGER stop");
    tick(s.alice, later + 2 * kDay);
    CHECK_EQ(jobs(), had + 3);
    tick(s.alice, later + 2 * kDay + 60);
    CHECK_EQ(jobs(), had + 3);
}

// carol's key comes 3 days after the switch: a state with it at once, with the same number. She
// opens it and reads what was said since the switch, and what she says as an admin counts. Also
// when that state is lost on its way or the node refuses it: it is made again. Two keys that come
// within the first hour make one state, an hour after the switch.
TEST(groups_kind_key_comes) {
    const EasyWork easy;
    for (const int what : {0, 1, 2}) { // 0: the state comes back, 1: it is lost, 2: it is refused
        Square s;
        s.group.draft.list.admins.push_back(person("carol").address);
        s.writers = {"ben", "erin"};
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        // dave stays away: his program would answer the request for his key.
        const auto go = [&](int64_t now) { goOn({&s.alice, &s.ben, &s.erin}, now); };
        say(s.ben, s.group, chat("after the switch"), (kNow + 10) * 1000);
        go(kNow + 10);
        for (const int64_t at : {kNow + kHour, kNow + kHour + kDay, kNow + kHour + 2 * kDay})
            go(at);
        CHECK_EQ(requestsFor(s.alice, "carol"), 3);
        const int64_t then = kNow + 3 * kDay, number = newestState(s.alice, address).number;
        s.alice.get(pubkeyOf("carol", then), then);
        int64_t later = then;
        if (what == 0) {
            go(then);
        } else {
            readAndLook(s.alice, then);
            handOut(s.alice, then);
            if (what == 1) {
                relay(s.alice.folder, {}, then, then); // nobody gets it
            } else {
                for (const auto &object : spooled(s.alice))
                    if (bmc::Wire::header(object)->type == 3)
                        reject(s.alice, groupJobs(s.alice).at(0), object, then + 60);
            }
            later = then + 60 + kHour;
            go(later);
        }
        CHECK(keyed(s.alice, address, "carol"));
        CHECK(!keyed(s.alice, address, "dave"));
        CHECK_EQ(newestState(s.alice, address).number, number);
        CHECK_EQ(awaitedBy(s.alice, address), std::string("dave"));
        CHECK(opensFrom(s.carol, s.alice, address, later));
        CHECK(has(s.carol, address, "after the switch"));
        say(s.carol, s.group, said(Cmd::Remove, "erin"), (later + 10) * 1000);
        handOut(s.carol, later + 10);
        pass({&s.carol, &s.alice, &s.ben}, later + 10);
        go(later + 10);
        go(later + 100);
        CHECK(!newestState(s.alice, address).list.members.count(person("erin").address));
        const int carols = requestsFor(s.alice, "carol"), daves = requestsFor(s.alice, "dave");
        go(later + kDay);
        CHECK_EQ(requestsFor(s.alice, "carol"), carols);
        CHECK(requestsFor(s.alice, "dave") > daves);
        s.alice.get(pubkeyOf("dave", later + kDay), later + kDay);
        go(later + kDay);
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        CHECK(keyed(s.alice, address, "dave"));
    }

    Square s;
    s.writers = {"ben", "erin"};
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    const size_t states = broadcasts(s.alice).size();
    s.alice.get(pubkeyOf("carol", kNow + 10), kNow + 10);
    s.go(kNow + 10);
    s.alice.get(pubkeyOf("dave", kNow + 20), kNow + 20);
    s.go(kNow + 20);
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    s.go(kNow + kHour - 1);
    CHECK_EQ(broadcasts(s.alice).size(), states);
    s.go(kNow + kHour);
    CHECK_EQ(broadcasts(s.alice).size(), states + 1);
    CHECK(keyed(s.alice, address, "carol"));
    CHECK(keyed(s.alice, address, "dave"));
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
}

// Keys that the vault or the mailbox has are not asked for: that of a letter from a year ago, and
// that of another identity of alice's. The same for the admins of a public group.
TEST(groups_kind_key_known) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Square", Kind::Public, kCreated};
    for (const char *name : {"ben", "dave", "erin", "frank"})
        group.letIn(name, kDayMade);
    group.draft.list.admins = {person("ben").address};
    Reader alice{bmc::test::tempDir(), "alice"};
    struct OtherIdentity {
        Reader &reader;
        const std::string address;
        OtherIdentity(Reader &reader, const std::string &name)
            : reader(reader), address(person(name).address) {
            reader.vault->addIdentity(person(name));
        }
        ~OtherIdentity() {
            reader.vault->deleteIdentity(address);
        }
    } other{alice, "frank"};
    letterFrom(alice, "ben", kNow - 365 * kDay);
    letterFrom(alice, "erin", kNow - 365 * kDay);
    Reader ben{bmc::test::tempDir(), "ben"}, dave{bmc::test::tempDir(), "dave"},
        erin{bmc::test::tempDir(), "erin"};
    const Bytes first = group.state(kCreated + kHour);
    for (Reader *one : {&alice, &ben, &dave, &erin}) {
        CHECK(opensAt(*one, group, kNow));
        one->get(first, kCreated + kHour);
    }
    alice.get(group.say("dave", chat("hello"), kNow - 100), kNow - 100);
    const auto go = [&](int64_t now) { goOn({&alice, &ben, &dave, &erin}, now); };
    go(kNow);
    const std::string address = group.address();
    // ben is an admin, and only a letter has told his key: he opens the box of the next state.
    give(alice, group, about("new"), kNow);
    go(kNow);
    CHECK_EQ(newestState(ben, address).rev, int64_t(2));
    CHECK(!newestState(erin, address).list.banned); // no admin yet
    CHECK(newestState(ben, address).list.banned);
    CHECK(!newestState(dave, address).list.banned);
    // The same for one whom an order makes an admin.
    auto wishes = bmc::group::Order{};
    wishes.admins = std::vector<std::string>{person("ben").address, person("erin").address};
    give(alice, group, std::move(wishes), kNow + 5);
    go(kNow + 5);
    CHECK(newestState(erin, address).list.banned);

    give(alice, group, kindOf(Kind::Private), kNow + 10);
    go(kNow + 10);
    CHECK(newestState(alice, address).list.kind == Kind::Private);
    CHECK_EQ(alice.members(address), std::string("alice ben dave erin frank"));
    for (const char *name : {"alice", "ben", "dave", "erin", "frank"})
        CHECK(keyed(alice, address, name));
    CHECK(openGroup(erin, address).receives);
    CHECK(openGroup(ben, address).receives);
    CHECK_EQ(awaitedBy(alice, address), std::string(""));
    go(kNow + 10 + kDay);
    CHECK(asking(alice).empty());
    for (const char *name : {"ben", "erin", "frank"})
        CHECK_EQ(requestsFor(alice, name), 0);
}

// The node has her key already: it is found without a request, and the state with it comes an hour
// after the switch.
TEST(groups_kind_key_is_here) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.alice.get(bmc::Wire::encodePubkey(person("carol"), kNow + 2 * kDay), kNow - 50);
    s.alice.readAll(kNow - 40);
    CHECK(!s.alice.mailbox->publicKey(person("carol").address, 0));
    s.switchTo(Kind::Private, kNow);
    // Kept as a sender's is, for longer than the object lives.
    CHECK(s.alice.mailbox->publicKey(person("carol").address, kNow + 27 * kDay));
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    s.go(kNow + kHour);
    CHECK(keyed(s.alice, address, "carol"));
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    CHECK(opensFrom(s.carol, s.alice, address, kNow + kHour));
}

// alice's second computer makes the group private and knows nobody's key. The first one knows them
// all: an hour later its state has them, and it asks for nobody. And when both learn of a key at
// once, each makes its state, and then the making ends.
TEST(groups_kind_key_other_computer) {
    const EasyWork easy;
    Square s;
    s.writers = {"ben", "dave", "erin", "carol"};
    s.start();
    const std::string address = s.address();
    Reader other{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(other, s.group, kNow));
    other.get(s.first, kCreated + kHour);
    goOn({&other}, kNow);
    give(other, s.group, kindOf(Kind::Private), kNow);
    goOn({&other}, kNow);
    CHECK(newestState(other, address).list.kind == Kind::Private);
    for (const char *name : {"ben", "carol", "dave", "erin"})
        CHECK(!keyed(other, address, name));
    for (Reader *one : {&s.alice, &s.ben})
        one->get(broadcasts(other), kNow + 10);
    s.go(kNow + 10);
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    CHECK(!openGroup(s.ben, address).receives);
    const size_t states = broadcasts(s.alice).size();
    s.go(kNow + kHour - 1);
    CHECK_EQ(broadcasts(s.alice).size(), states);
    s.go(kNow + kHour);
    CHECK_EQ(broadcasts(s.alice).size(), states + 1);
    for (const char *name : {"ben", "carol", "dave", "erin"}) {
        CHECK(keyed(s.alice, address, name));
        CHECK_EQ(requestsFor(s.alice, name), 0);
    }
    CHECK(openGroup(s.ben, address).receives);
    other.get(broadcasts(s.alice), kNow + kHour);
    goOn({&other}, kNow + kHour);
    CHECK(keyed(other, address, "carol"));
    CHECK_EQ(awaitedBy(other, address), std::string(""));
    for (const char *name : {"ben", "carol", "dave", "erin"})
        CHECK_EQ(requestsFor(other, name), 0);

    Square t;
    t.writers = {"ben", "erin"};
    t.start();
    Reader twin{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(twin, t.group, kNow));
    twin.get(t.first, kCreated + kHour);
    goOn({&twin}, kNow);
    t.switchTo(Kind::Private, kNow);
    twin.get(broadcasts(t.alice), kNow);
    goOn({&twin}, kNow);
    for (Reader *one : {&t.alice, &twin})
        for (const char *name : {"carol", "dave"})
            one->get(pubkeyOf(name, kNow + 10), kNow + 10);
    // Each on its own, before it has seen the state of the other.
    t.go(kNow + kHour);
    goOn({&twin}, kNow + kHour);
    CHECK(keyed(t.alice, address, "carol"));
    CHECK(keyed(twin, address, "carol"));
    const auto exchange = [&](int64_t now) {
        twin.get(broadcasts(t.alice), now);
        t.alice.get(broadcasts(twin), now);
        t.go(now);
        goOn({&twin}, now);
    };
    exchange(kNow + 2 * kHour);
    const size_t made = broadcasts(t.alice).size();
    exchange(kNow + kDay);
    exchange(kNow + 2 * kDay);
    CHECK_EQ(broadcasts(t.alice).size(), made);
    CHECK_EQ(broadcasts(twin).size(), made);
}

// Whom the group has no more, or no more reason to ask for: carol leaves, ben removes her, alice
// bans her, the group is closed, public again or run by a server, or its owner's identity is not
// here. Nothing is asked for, and her key brings no state.
TEST(groups_kind_key_no_more) {
    const EasyWork easy;
    for (const int what : {0, 1, 2, 3, 4, 5, 6}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
        int64_t then = kNow + 10;
        std::optional<Without> gone;
        if (what == 0) { // she says it before she has heard of the switch: to the coordinator
            say(s.carol, s.group, said(Cmd::Leave), then * 1000);
            handOut(s.carol, then);
            pass({&s.carol, &s.alice}, then);
        } else if (what == 1) {
            say(s.ben, s.group, said(Cmd::Remove, "carol"), then * 1000);
        } else if (what == 2) {
            say(s.alice, s.group, said(Cmd::Ban, "carol"), then * 1000);
        } else if (what == 3) {
            give(s.alice, s.group, closing(), then);
        } else if (what == 4) {
            give(s.alice, s.group, kindOf(Kind::Public), then);
        } else if (what == 5) {
            auto &draft = s.group.draft;
            draft.list = newestState(s.alice, address).list;
            draft.rev = newestState(s.alice, address).rev;
            draft.number = newestState(s.alice, address).number;
            draft.server = Bytes(8, 7);
            s.group.nextChan();
            s.alice.get(s.group.state(then), then);
        } else { // by then the order of the switch is gone from the outbox
            for (int day = 1; day <= 50; ++day)
                s.go(kNow + day * kDay);
            CHECK_EQ(outbox(s.alice, address), std::string(""));
            CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
            then = kNow + 50 * kDay + 10;
            gone.emplace(s.alice, "alice");
        }
        const int asked = requestsFor(s.alice, "carol");
        s.go(then);
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        s.go(then + kHour);
        s.go(then + 2 * kHour);
        const size_t states = broadcasts(s.alice).size();
        if (what == 6) // nothing of alice's can be read
            s.alice.get(pubkeyOf("carol", then + 2 * kHour), then + 2 * kHour);
        else
            letterFrom(s.alice, "carol", then + 2 * kHour);
        s.alice.restart(); // every group is looked at
        s.go(then + 2 * kHour);
        s.go(then + kDay);
        CHECK_EQ(broadcasts(s.alice).size(), states);
        CHECK_EQ(requestsFor(s.alice, "carol"), asked);
    }
}

// What ben says against her, and her own leave, written before either has heard of the switch and
// not handed over when they do: alice's program gets them, and she is out. Nothing is asked for
// then, and her key brings no state.
TEST(groups_kind_key_unsent) {
    const EasyWork easy;
    // 0: the group stays private. Else it is public again when the writer's program comes back,
    // which reads both states at once (1), or the newest one alone first, before it has caught up
    // (2) or after that (3).
    for (const bool leaves : {false, true})
        for (const bool working : {false, true})
            for (const int way : {0, 1, 2, 3}) {
                Square s;
                s.start();
                const std::string address = s.address();
                Reader &writer = leaves ? s.carol : s.ben;
                say(writer, s.group, leaves ? said(Cmd::Leave) : said(Cmd::Remove, "carol"),
                    kNow * 1000);
                if (working)
                    readAndLook(writer, kNow);
                CHECK_EQ(outbox(writer, address), std::string(leaves ? "leave " : "remove ") +
                                                      (working ? "works" : "waits"));
                give(s.alice, s.group, kindOf(Kind::Private), kNow + 10);
                goOn({&s.alice, &s.dave, &s.erin}, kNow + 10);
                const auto before = broadcasts(s.alice);
                if (way) {
                    give(s.alice, s.group, kindOf(Kind::Public), kNow + 20);
                    goOn({&s.alice, &s.dave, &s.erin}, kNow + 20);
                }
                // The program comes back, reads the states, and sends what it has written.
                if (way > 1) {
                    for (const auto &object : since(s.alice, before))
                        writer.get(object, kNow + 30);
                    writer.client->step(kNow + 30, true, way == 3);
                }
                const auto go = [&](int64_t now) {
                    goOn({&s.alice, &writer, &s.dave, &s.erin}, now);
                };
                writer.get(way > 1 ? before : broadcasts(s.alice), kNow + 31);
                go(kNow + 31);
                CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
                // A state without her is due: in a private group after a minute, else after a day.
                go(kNow + 100);
                go(kNow + kDay + 100);
                const size_t states = broadcasts(s.alice).size();
                const int64_t later = kNow + kDay + 200;
                s.alice.get(pubkeyOf("carol", later), later);
                go(later);
                go(later + kDay);
                CHECK_EQ(broadcasts(s.alice).size(), states);
                CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin"));
                CHECK(rowsOf(writer, address).at(0).out != 0);
                // ben's program reads his word in the list; carol's cannot open a private state.
                CHECK_EQ(outbox(writer, address),
                         std::string(!leaves ? "remove done" : (way ? "leave done" : "leave out")));
            }
}
// The list here shows what it says already, so the look after the handover finds it done. The node
// has not taken the object yet, and has to get it all the same.
TEST(groups_kind_key_unsent_stays) {
    const EasyWork easy;
    for (const bool leaves : {false, true}) {
        Square s;
        s.start();
        const std::string address = s.address();
        Reader &writer = leaves ? s.carol : s.ben;
        say(writer, s.group, leaves ? said(Cmd::Leave) : said(Cmd::Remove, "carol"), kNow * 1000);
        // alice puts carol out herself, and the group is private and public again meanwhile.
        const auto go = [&](int64_t now) { goOn({&s.alice, &s.dave, &s.erin}, now); };
        say(s.alice, s.group, said(Cmd::Remove, "carol"), kNow * 1000);
        go(kNow);
        go(kNow + 100);
        give(s.alice, s.group, kindOf(Kind::Private), kNow + 110);
        go(kNow + 110);
        give(s.alice, s.group, kindOf(Kind::Public), kNow + 120);
        go(kNow + 120);
        writer.get(broadcasts(s.alice), kNow + 130);
        readAndLook(writer, kNow + 130);
        handOut(writer, kNow + 130);
        CHECK_EQ(spooled(writer).size(), size_t(1));
        tick(writer, kNow + 131);
        CHECK_EQ(outbox(writer, address), std::string(leaves ? "leave done" : "remove done"));
        CHECK_EQ(spooled(writer).size(), size_t(1));
    }
}
// A removal of the private time that the list has already, more than 7 days after the group left
// its private chan: there is nowhere for it to go, and nothing that it asks for is missing.
TEST(groups_kind_key_unsent_nowhere) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    say(s.ben, s.group, said(Cmd::Remove, "dave"), (kNow + 10) * 1000); // his program stops here
    say(s.alice, s.group, said(Cmd::Remove, "dave"), (kNow + 10) * 1000);
    goOn({&s.alice, &s.erin}, kNow + 10);
    goOn({&s.alice, &s.erin}, kNow + 10 + kDay);
    CHECK(!newestState(s.alice, address).list.members.count(person("dave").address));
    give(s.alice, s.group, kindOf(Kind::Public), kNow + 20 + kDay);
    goOn({&s.alice, &s.erin}, kNow + 20 + kDay);
    const int64_t back = kNow + 20 + 9 * kDay;
    s.ben.get(broadcasts(s.alice), back);
    goOn({&s.alice, &s.ben, &s.erin}, back);
    CHECK_EQ(outbox(s.ben, address), std::string(""));
    CHECK(spooled(s.ben).empty());
}

// Months later she sees that the group is private and asks to get in: her request to the
// coordinator has her key, and the next state has it.
TEST(groups_kind_key_asks) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    for (int day = 1; day <= 70; ++day)
        s.go(kNow + day * kDay);
    const int64_t then = kNow + 70 * kDay + 100;
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
    auto request = said(Cmd::Request);
    request.words = "let me in";
    s.alice.get(s.group.tell("carol", std::move(request), then), then);
    s.go(then);
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    s.go(then + kHour); // the state was said again of late
    CHECK(keyed(s.alice, address, "carol"));
    CHECK(opensFrom(s.carol, s.alice, address, then + kHour));
}

// ben has removed her since the switch and alice takes that back: she is a member without a key
// again, is asked for, and her key lets her in. Where alice's mailbox has it by then, the first
// state with her has it.
TEST(groups_kind_key_undone) {
    const EasyWork easy;
    for (const bool known : {false, true}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        say(s.ben, s.group, said(Cmd::Remove, "carol"), (kNow + 10) * 1000);
        s.go(kNow + 10);
        s.go(kNow + 100); // the state without her
        CHECK(!newestState(s.alice, address).list.members.count(person("carol").address));
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        if (known)
            letterFrom(s.alice, "carol", kNow + 150);
        bmc::group::Order undo;
        undo.undo = bmc::group::Undo{person("ben").address, kNow, {}};
        give(s.alice, s.group, std::move(undo), kNow + 200);
        s.go(kNow + 200);
        CHECK(newestState(s.alice, address).list.members.count(person("carol").address));
        if (known) {
            CHECK(keyed(s.alice, address, "carol"));
            CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
            continue;
        }
        CHECK(!keyed(s.alice, address, "carol"));
        CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
        s.go(kNow + 200 + kHour);
        CHECK_EQ(requestsFor(s.alice, "carol"), 1);
        answers(s.alice, s.carol, kNow + 200 + kHour);
        s.go(kNow + 200 + kHour);
        CHECK(keyed(s.alice, address, "carol"));
        CHECK(opensFrom(s.carol, s.alice, address, kNow + 200 + kHour));
    }
}

// Public again before her key has come: she is a member all the time, and what she writes there
// carries her key, so it is known when the group becomes private once more.
TEST(groups_kind_key_round_trip) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    s.switchTo(Kind::Public, kNow + 10);
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    CHECK(opensFrom(s.carol, s.alice, address, kNow + 20));
    CHECK(newestState(s.carol, address).list.kind == Kind::Public);
    say(s.carol, s.group, chat("still here"), (kNow + 20) * 1000);
    handOut(s.carol, kNow + 20);
    pass({&s.carol, &s.alice}, kNow + 20);
    s.go(kNow + 20);
    CHECK(has(s.alice, address, "still here"));
    s.switchTo(Kind::Private, kNow + 30);
    CHECK(keyed(s.alice, address, "carol"));
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    s.go(kNow + 30 + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    CHECK(opensFrom(s.carol, s.alice, address, kNow + 30 + kHour));
}

// Stopped after every step of groups_kind_key_comes: one request, and one state with her key.
TEST(groups_kind_key_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) {
        Square s;
        s.start();
        const std::string address = s.address();
        int64_t now = kNow;
        const auto stop = [&] {
            s.alice.restart();
            now += off;
        };
        give(s.alice, s.group, kindOf(Kind::Private), now);
        stop(); // 0: ordered
        readAndLook(s.alice, now);
        stop(); // 1: the state is made, and nobody is asked for while the group is public
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        for (int i = 0; i < 3; ++i)
            deliver(s.alice, now, false);
        stop(); // 2: its proof of work has ended
        handOut(s.alice, now);
        stop(); // 3: it is out
        pass({&s.alice, &s.ben, &s.dave, &s.erin}, now);
        stop(); // 4: the node has it
        readAndLook(s.alice, now);
        stop(); // 5: it has come back
        CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
        const size_t switched = broadcasts(s.alice).size();
        now += kHour;
        readAndLook(s.alice, now);
        stop(); // 6: a request is made
        handOut(s.alice, now);
        stop(); // 7: and is out
        answers(s.alice, s.carol, now);
        stop(); // 8: the key is in the node
        readAndLook(s.alice, now);
        stop(); // 9: the state with it is made
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        handOut(s.alice, now);
        stop(); // 10: it is out
        s.go(now);
        stop(); // 11: it has come back
        now += kDay;
        s.go(now);
        CHECK_EQ(requestsFor(s.alice, "carol"), 1);
        CHECK_EQ(broadcasts(s.alice).size(), switched + 1);
        CHECK(keyed(s.alice, address, "carol"));
        CHECK(opensFrom(s.carol, s.alice, address, now));
    }
}

// Two groups lack the same key: each asks, and each has it when it comes once.
TEST(groups_kind_key_two_groups) {
    const EasyWork easy;
    HandmadeGroup square{"alice", "Square", Kind::Public, kCreated};
    HandmadeGroup market{"alice", "Market", Kind::Public, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    for (HandmadeGroup *group : {&square, &market}) {
        group->letIn("carol", kDayMade);
        CHECK(opensAt(alice, *group, kNow));
        alice.get(group->state(kCreated + kHour), kCreated + kHour);
    }
    alice.readAll(kNow);
    for (HandmadeGroup *group : {&square, &market})
        give(alice, *group, kindOf(Kind::Private), kNow);
    goOn({&alice}, kNow);
    tick(alice, kNow + kHour);
    CHECK_EQ(asking(alice).size(), size_t(2)); // one for each group
    goOn({&alice}, kNow + kHour);
    alice.get(pubkeyOf("carol", kNow + kHour), kNow + kHour + 60);
    goOn({&alice}, kNow + kHour + 60);
    for (HandmadeGroup *group : {&square, &market}) {
        CHECK_EQ(awaitedBy(alice, group->address()), std::string(""));
        CHECK(keyed(alice, group->address(), "carol"));
    }
}
// A key that a letter waits for and a group too serves both, and one that only a letter waits for
// serves the letter as before.
TEST(groups_kind_key_with_a_letter) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    const auto hers = waitingLetter(s.alice, "carol"), his = waitingLetter(s.alice, "frank");
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
    for (const auto &letter : {hers, his})
        CHECK_EQ(s.alice.mailbox->outgoing(letter).state, std::string("awaiting_pubkey"));
    s.alice.get(pubkeyOf("carol", kNow), kNow + 60);
    s.alice.get(pubkeyOf("frank", kNow), kNow + 60);
    s.go(kNow + 60);
    CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
    for (const auto &letter : {hers, his})
        CHECK(s.alice.mailbox->outgoing(letter).state != "awaiting_pubkey");
}
// Her key also comes with what she sends: a letter, a post of hers that alice listens for, read as
// it comes or read again, and a chat in the chan of the public time, written before she has heard
// of the switch. The group is looked at then, not with its next turn.
TEST(groups_kind_key_from_her) {
    const EasyWork easy;
    for (const int what : {0, 1, 2, 3}) {
        Square s;
        s.start();
        const std::string address = s.address();
        const auto post =
            bmc::Wire::encodeBroadcast(person("carol"), "news", "from carol", kNow + 2 * kDay);
        if (what == 1)
            s.alice.mailbox->subscribe(person("carol").address, "carol");
        if (what == 2) // in the node before alice listens for her
            s.alice.get(post, kNow - 10);
        s.switchTo(Kind::Private, kNow);
        CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
        if (what == 0)
            s.alice.get(bmc::Wire::encodeMessage(person("carol"),
                                                 bmc::Wire::publicIdentity(person("alice")),
                                                 "hello", "a letter", kNow + 2 * kDay),
                        kNow + 60);
        else if (what == 1) {
            s.alice.get(post, kNow + 60);
        } else if (what == 2) {
            s.alice.mailbox->subscribe(person("carol").address, "carol");
        } else {
            say(s.carol, s.group, chat("am I late?"), (kNow + 60) * 1000);
            handOut(s.carol, kNow + 60);
            pass({&s.carol, &s.alice}, kNow + 60);
        }
        s.go(kNow + 60);
        CHECK_EQ(awaitedBy(s.alice, address), std::string(""));
        s.go(kNow + kHour);
        CHECK(keyed(s.alice, address, "carol"));
    }
}
// Somebody with an address of version 3: their public key object has no tag, and is known by the
// keys that it shows.
TEST(groups_kind_key_old_address) {
    const EasyWork easy;
    makeOld("olga");
    Square s;
    s.group.letIn("olga", kDayMade);
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol olga"));
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "olga"), 1);
    s.alice.get(pubkeyOf("olga", kNow + kHour), kNow + 2 * kHour);
    s.go(kNow + 2 * kHour);
    CHECK_EQ(awaitedBy(s.alice, address), std::string("carol"));
    CHECK(keyed(s.alice, address, "olga"));
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin olga"));
}
