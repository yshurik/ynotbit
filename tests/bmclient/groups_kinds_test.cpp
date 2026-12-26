// From private to public and back, with the owner's real program (docs/groups.md, "Switching the
// kind" in the design): nothing of the private time gets into a public chan, and whoever a private
// group would leave out for want of a public key is asked for until the key comes, 28 days are
// over, or there is no reason any more.
#include "group_world.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/protocol.h>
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
// an admin, and dave, erin and carol. ben, dave and erin have written into its chan, so alice's
// program knows their keys. Of carol's it has none, and carol's program stays out of go().
struct Square {
    HandmadeGroup group{"alice", "Square", Kind::Public, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, ben{bmc::test::tempDir(), "ben"},
        dave{bmc::test::tempDir(), "dave"}, erin{bmc::test::tempDir(), "erin"},
        carol{bmc::test::tempDir(), "carol"};
    Bytes first;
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
        for (const char *name : {"ben", "dave", "erin"})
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

bmc::group::Message post(const std::string &subject, const std::string &body) {
    auto message = said(Cmd::Post);
    message.subject = subject;
    message.body = body;
    return message;
}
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
// The rows of the outbox that are an `add` without a body: they wait, or have waited, for a key.
std::vector<GroupOut> keyRows(Reader &reader, const std::string &group) {
    std::vector<GroupOut> found;
    for (auto &row : rowsOf(reader, group))
        if (row.cmd == Cmd::Add && row.body.empty())
            found.push_back(std::move(row));
    return found;
}
// The rows of the outbox that are an `add`, with a body or without.
std::vector<GroupOut> addRows(Reader &reader, const std::string &group) {
    std::vector<GroupOut> found;
    for (auto &row : rowsOf(reader, group))
        if (row.cmd == Cmd::Add)
            found.push_back(std::move(row));
    return found;
}
// The authors of the statements about somebody that the reader has, "alice ben".
std::string addedBy(Reader &reader, const std::string &group, const std::string &name) {
    std::string authors;
    for (const auto &seen : statementsOf(reader, group))
        if (seen.statement.act == Cmd::Add && seen.statement.address == person(name).address)
            authors += (authors.empty() ? "" : " ") + nameOf(seen.statement.author);
    return authors;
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
// Whether this identity opens the message in the object.
bool opensWith(const bmc::Identity &identity, const Bytes &object) {
    return bmc::Wire::decodeMessage(object, identity).has_value();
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
// A public group of alice's with 200 members: of carol alice's program has no key, so the private
// group that it becomes has 199, and there is room for one more.
struct Full {
    HandmadeGroup big{"alice", "Big", Kind::Public, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    std::vector<std::string> crowd = addCrowd(big, 0, 197);
    Full() {
        big.letIn("ben", kDayMade);
        big.draft.list.admins = {person("ben").address};
        big.letIn("carol", kDayMade);
        CHECK(opensAt(alice, big, kNow));
        alice.get(big.state(kCreated + kHour), kCreated + kHour);
        alice.readAll(kNow);
        GroupStore store(*alice.mailbox);
        for (int i = 0; i < 197; ++i)
            store.setKey(big.address(), newcomer(i).address, newcomer(i).keys.encryption);
        store.setKey(big.address(), person("ben").address,
                     bmc::group::publicKeys(person("ben")).encryption);
        give(alice, big, kindOf(Kind::Private), kNow);
        goOn({&alice}, kNow);
        CHECK_EQ(newestState(alice, big.address()).list.members.size(), size_t(199));
        say(alice, big, said(Cmd::Add, "erin"), (kNow + 10) * 1000); // 200
        goOn({&alice}, kNow + 10);
    }
};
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

// Who has no key is left out of the private state and asked for once a day, the first an hour after
// the switch. When the key comes they are added, and no more is asked.
TEST(groups_kind_to_private) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key"));
    const auto rows = keyRows(s.alice, address);
    CHECK_EQ(rows.size(), size_t(1));
    CHECK_EQ(rows.at(0).person, person("carol").address);
    CHECK(rows.at(0).kind == Kind::Public); // her place on the list is from the public time
    CHECK_EQ(rows.at(0).time, kNow * 1000);
    // The four of them are in the private state and can open it.
    CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin"));
    for (Reader *one : {&s.ben, &s.dave, &s.erin}) {
        CHECK(openGroup(*one, address).receives);
        CHECK(newestState(*one, address).list.kind == Kind::Private);
        CHECK_EQ(one->members(address), std::string("alice ben dave erin"));
    }
    s.carol.get(broadcasts(s.alice), kNow);
    s.carol.readAll(kNow);
    CHECK(!openGroup(s.carol, address).receives);
    // The app is told whom it waits for.
    const auto outgoing = s.alice.client->groups().outgoing(*s.alice.mailbox, address);
    CHECK_EQ(outgoing.size(), size_t(1));
    CHECK(outgoing.at(0).cmd == Cmd::Add);
    CHECK_EQ(outgoing.at(0).person, person("carol").address);
    CHECK(outgoing.at(0).why == GroupOut::Why::Key);

    s.go(kNow + kHour - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.alice.restart(); // once a day lasts over a stop
    s.go(kNow + kHour + kDay - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.go(kNow + kHour + kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 2);

    // Her program hears it and answers.
    const int64_t came = kNow + kHour + kDay + 60;
    answers(s.alice, s.carol, came);
    readAndLook(s.alice, came);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits"));
    CHECK(keyRows(s.alice, address).empty());
    tick(s.alice, came); // it goes out with the next look, not with a later one
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add works"));
    const auto added = bmc::group::readMessage(rowAt(s.alice, rows.at(0).row).body);
    CHECK(added && added->cmd == Cmd::Add && added->address == person("carol").address);
    CHECK(added->keys == bmc::group::publicKeys(person("carol")));
    CHECK_EQ(added->time, came * 1000);
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    CHECK_EQ(linesOf(s.alice, address, Change::Added, "carol"), 1);
    s.go(came + kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 2);
    CHECK(asking(s.alice).empty());
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add done"));
    s.carol.get(broadcasts(s.alice), came + kDay);
    s.carol.readAll(came + kDay);
    CHECK(openGroup(s.carol, address).receives);
    CHECK(newestState(s.carol, address).list.members.count(person("carol").address));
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
    CHECK(keyRows(alice, address).empty());
    go(kNow + 10 + kDay);
    CHECK(asking(alice).empty());
    for (const char *name : {"ben", "erin", "frank"})
        CHECK_EQ(requestsFor(alice, name), 0);
    CHECK(openGroup(erin, address).receives);
    CHECK(openGroup(ben, address).receives);
}

// The node has her key already: with the row the kept objects are read again, and no request goes
// out.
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
    CHECK(keyRows(s.alice, address).empty());
    CHECK_EQ(addRows(s.alice, address).size(), size_t(1));
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    s.go(kNow + kDay);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add done"));
}
TEST(groups_kind_key_too_late) {
    const EasyWork easy;
    for (const int what : {0, 1, 2}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        const int64_t then = kNow + 10;
        if (what == 0)
            say(s.alice, s.group, said(Cmd::Ban, "carol"), then * 1000);
        else if (what == 1)
            say(s.ben, s.group, said(Cmd::Add, "carol"), then * 1000);
        else
            give(s.alice, s.group, closing(), then);
        s.go(then);
        CHECK(keyRows(s.alice, address).empty());
        CHECK_EQ(addRows(s.alice, address).size(), size_t(0));
        s.alice.get(pubkeyOf("carol", then), then + 10);
        s.go(then + 10);
        CHECK(addRows(s.alice, address).empty());
        CHECK_EQ(addedBy(s.alice, address, "carol"), std::string(what == 1 ? "ben" : ""));
        s.go(then + kDay);
        CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    }
}
// Public again before her key has come: she is not on the public list either, so her row waits on,
// and with her key she is a member again, however late it comes.
TEST(groups_kind_key_round_trip) {
    const EasyWork easy;
    for (const int days : {2, 8, 20}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        s.switchTo(Kind::Public, kNow + 10);
        CHECK(newestState(s.ben, address).list.kind == Kind::Public);
        CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin"));
        CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key; order done"));
        s.go(kNow + kHour);
        CHECK_EQ(requestsFor(s.alice, "carol"), 1);
        const int64_t then = kNow + days * kDay;
        for (int64_t at = kNow + kDay; at < then; at += kDay)
            s.go(at);
        s.alice.get(pubkeyOf("carol", then - kHour), then);
        s.go(then);
        CHECK_EQ(addedBy(s.alice, address, "carol"), std::string("alice"));
        s.go(then + kDay + kHour);
        CHECK(newestState(s.ben, address).list.kind == Kind::Public);
        CHECK(newestState(s.ben, address).list.members.count(person("carol").address));
        CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    }
    // Her key comes in the private time, and the add has not gone out when alice's other computer
    // makes the group public. More than 7 days after that it still goes out.
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    s.alice.get(pubkeyOf("carol", kNow + kHour), kNow + kHour);
    readAndLook(s.alice, kNow + kHour); // her row is the add now,
    tick(s.alice, kNow + kHour);        // and it has an object that is not handed over
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add works"));
    const auto &had = newestState(s.alice, address);
    s.group.draft.list = had.list;
    s.group.draft.rev = had.rev;
    s.group.draft.number = had.number;
    s.group.draft.list.kind = Kind::Public;
    s.group.nextChan();
    const auto other = s.group.state(kNow + kDay);
    for (Reader *one : {&s.alice, &s.ben, &s.dave, &s.erin})
        one->get(other, kNow + kDay);
    s.go(kNow + 9 * kDay); // alice's computer was off until now
    CHECK(newestState(s.ben, address).list.kind == Kind::Public);
    CHECK(newestState(s.ben, address).list.members.count(person("carol").address));
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
}

// She left before she heard of the switch, or ben had removed her: no add. A removal that alice has
// refused does not count: she comes in.
TEST(groups_kind_key_left) {
    const EasyWork easy;
    for (const int what : {0, 1, 2}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        const int64_t then = kNow + 10;
        auto removal = said(Cmd::Remove, "carol");
        removal.id = newId();
        const Tag tag = bmc::group::tagOf(person("ben").address, removal.id);
        if (what == 0) {
            say(s.carol, s.group, said(Cmd::Leave), then * 1000);
            handOut(s.carol, then);
            pass({&s.carol, &s.alice}, then);
        } else {
            if (what == 2) {
                give(s.alice, s.group, refusing({tag}), then);
                s.go(then);
            }
            s.alice.get(s.group.say("ben", std::move(removal), then), then);
        }
        s.go(then + 10);
        if (what == 2) {
            CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        } else {
            CHECK(keyRows(s.alice, address).empty());
        }
        s.alice.get(pubkeyOf("carol", then), then + 20);
        s.go(then + 20);
        CHECK_EQ(addRows(s.alice, address).size(), size_t(what == 2));
        CHECK_EQ(s.alice.members(address),
                 std::string(what == 2 ? "alice ben carol dave erin" : "alice ben dave erin"));
    }
}

// 28 days without an answer: the row has failed, and no request goes out any more.
TEST(groups_kind_key_never) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), 1);
    s.go(kNow + 14 * kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 2);
    s.go(kNow + 28 * kDay - 1);
    CHECK_EQ(requestsFor(s.alice, "carol"), 3);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key"));
    s.go(kNow + 28 * kDay);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add failed key"));
    s.go(kNow + 30 * kDay);
    s.go(kNow + 31 * kDay);
    CHECK_EQ(requestsFor(s.alice, "carol"), 3);
    CHECK(asking(s.alice).empty());
    const int64_t row = keyRows(s.alice, address).at(0).row;
    CHECK(cancel(s.alice, row));
    CHECK(keyRows(s.alice, address).empty());
    CHECK(!cancel(s.alice, row));
}
// The order is taken back while its state is worked on: the row goes with it. The row alone can
// not be cancelled while she is still a member, and once it is cancelled it stays so.
TEST(groups_kind_key_cancel) {
    const EasyWork easy;
    for (const bool ordered : {true, false}) {
        Square s;
        s.start();
        const std::string address = s.address();
        const int64_t order = give(s.alice, s.group, kindOf(Kind::Private), kNow);
        readAndLook(s.alice, kNow);
        CHECK_EQ(outbox(s.alice, address), std::string("order works; state works; add waits key"));
        if (ordered) {
            CHECK(cancel(s.alice, order));
            tick(s.alice, kNow);
            CHECK(keyRows(s.alice, address).empty());
        } else {
            const int64_t row = keyRows(s.alice, address).at(0).row;
            CHECK(!cancel(s.alice, row));
            handOut(s.alice, kNow);
            CHECK(!cancel(s.alice, row));
            s.go(kNow);
            CHECK(cancel(s.alice, row));
            give(s.alice, s.group, about("Nine nine"), kNow + 10);
            s.go(kNow + 10);
        }
        s.go(kNow + 2 * kHour);
        CHECK(keyRows(s.alice, address).empty());
        CHECK_EQ(requestsFor(s.alice, "carol"), 0);
        CHECK(newestState(s.ben, address).list.kind == (ordered ? Kind::Public : Kind::Private));
    }
}
// With the vault locked no group is open here: the row just goes.
TEST(groups_kind_key_cancel_locked) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    give(s.alice, s.group, kindOf(Kind::Private), kNow);
    readAndLook(s.alice, kNow);
    const int64_t row = keyRows(s.alice, address).at(0).row;
    const Reopen reopen{s.alice};
    s.alice.vault->lock();
    CHECK(cancel(s.alice, row));
    CHECK(keyRows(s.alice, address).empty());
}

// Stopped after every step of groups_kind_to_private: one row, one add.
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
        stop(); // 1: the state and the row are made
        for (int i = 0; i < 3; ++i)
            deliver(s.alice, now, false);
        stop(); // 2: its proof of work has ended
        handOut(s.alice, now);
        stop(); // 3: it is out
        pass({&s.alice, &s.ben, &s.dave, &s.erin}, now);
        stop(); // 4: the node has it
        readAndLook(s.alice, now);
        stop(); // 5: it has come back
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        now += kHour;
        readAndLook(s.alice, now);
        stop(); // 6: a request is made
        handOut(s.alice, now);
        stop(); // 7: and is out
        answers(s.alice, s.carol, now);
        stop(); // 8: the key is in the node
        readAndLook(s.alice, now);
        stop(); // 9: the add is made
        CHECK(keyRows(s.alice, address).empty());
        CHECK_EQ(addRows(s.alice, address).size(), size_t(1));
        readAndLook(s.alice, now);
        handOut(s.alice, now);
        stop(); // 10: the add is out
        s.go(now);
        stop(); // 11: it has come back
        now += kDay;
        s.go(now);
        CHECK_EQ(outbox(s.alice, address), std::string("order done; add done"));
        CHECK_EQ(addedBy(s.alice, address, "carol"), std::string("alice"));
        CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
        CHECK_EQ(linesOf(s.alice, address, Change::Added, "carol"), 1);
    }
}

// The rows go without the coordinator's keys, and when a server runs the group.
TEST(groups_kind_key_gone) {
    const EasyWork easy;
    for (const bool served : {false, true}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        if (!served) {
            const Without gone{s.alice, "alice"};
            tick(s.alice, kNow + 10);
            CHECK(keyRows(s.alice, address).empty());
        } else {
            auto &draft = s.group.draft;
            draft.list.kind = Kind::Private;
            draft.list.members.erase(person("carol").address);
            draft.rev = newestState(s.alice, address).rev;
            draft.number = newestState(s.alice, address).number;
            draft.server = Bytes(8, 7);
            s.group.nextChan();
            s.alice.get(s.group.state(kNow + 10), kNow + 10);
            readAndLook(s.alice, kNow + 10);
            CHECK(!newestState(s.alice, address).server.empty());
            CHECK(keyRows(s.alice, address).empty());
        }
        s.go(kNow + kHour);
        CHECK_EQ(requestsFor(s.alice, "carol"), 0);
    }
}

// Nothing is added and nothing is asked for while the program has not caught up: what it has not
// read may say that she left.
TEST(groups_kind_key_waits_to_catch_up) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    const auto behind = [&](int64_t now) {
        s.alice.client->groups().tick(s.alice.client->cache(), *s.alice.mailbox, *s.alice.vault,
                                      now, false);
    };
    behind(kNow + kHour);
    CHECK(asking(s.alice).empty());
    behind(kNow + 30 * kDay);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key"));
    s.alice.get(pubkeyOf("carol", kNow + kHour), kNow + kHour);
    s.alice.client->delivery().scan(s.alice.client->cache(), *s.alice.mailbox, *s.alice.vault,
                                    kNow + kHour, 512, 150, &s.alice.client->groups());
    behind(kNow + kHour);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key"));
    tick(s.alice, kNow + kHour);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits"));
}
TEST(groups_kind_key_room) {
    const EasyWork easy;
    Full f;
    const std::string address = f.big.address();
    f.alice.get(pubkeyOf("carol", kNow + 20), kNow + 20);
    goOn({&f.alice}, kNow + 20);
    CHECK_EQ(keyRows(f.alice, address).size(), size_t(1));
    CHECK(keyRows(f.alice, address).at(0).why == GroupOut::Why::Crowd);
    tick(f.alice, kNow + 2 * kHour); // the key is here: there is nothing to ask for
    CHECK(asking(f.alice).empty());
    auto removal = said(Cmd::Remove);
    removal.address = f.crowd[0];
    say(f.alice, f.big, std::move(removal), (kNow + 2 * kHour + 30) * 1000);
    goOn({&f.alice}, kNow + 2 * kHour + 30);
    CHECK(keyRows(f.alice, address).empty());
    CHECK_EQ(openGroup(f.alice, address).settled.list.members.size(), size_t(200));
    CHECK(openGroup(f.alice, address).settled.list.members.count(person("carol").address));
}
// Whom only room keeps out has failed for it after 28 days. A group that is public again has room
// for 1000, and no more.
TEST(groups_kind_key_crowd) {
    const EasyWork easy;
    for (const int what : {0, 1, 2}) {
        Full f;
        const std::string address = f.big.address();
        if (what != 0) {
            give(f.alice, f.big, kindOf(Kind::Public), kNow + 20);
            goOn({&f.alice}, kNow + 20);
        }
        if (what == 2) {
            // Another computer of alice's has let in 800 more: the group is full.
            auto &draft = f.big.draft;
            draft.list = newestState(f.alice, address).list;
            draft.rev = newestState(f.alice, address).rev;
            draft.number = newestState(f.alice, address).number;
            addCrowd(f.big, 1000, 800);
            f.alice.get(f.big.state(kNow + 30), kNow + 30);
            readAndLook(f.alice, kNow + 30);
            CHECK_EQ(openGroup(f.alice, address).settled.list.members.size(), size_t(1000));
        }
        f.alice.get(pubkeyOf("carol", kNow + 40), kNow + 40);
        goOn({&f.alice}, kNow + 40);
        if (what == 1) {
            CHECK(keyRows(f.alice, address).empty());
            CHECK_EQ(openGroup(f.alice, address).settled.list.members.size(), size_t(201));
            continue;
        }
        CHECK(keyRows(f.alice, address).at(0).why == GroupOut::Why::Crowd);
        CHECK(asking(f.alice).empty());
        goOn({&f.alice}, kNow + 14 * kDay);
        goOn({&f.alice}, kNow + 28 * kDay);
        CHECK(keyRows(f.alice, address).at(0).state == GroupOut::State::Failed);
        CHECK(keyRows(f.alice, address).at(0).why == GroupOut::Why::Crowd);
    }
}

// Two groups wait for the same person: each asks, and each gets the add when the key comes once.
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
        CHECK(keyRows(alice, group->address()).empty());
        CHECK_EQ(alice.members(group->address()), std::string("alice carol"));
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
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    for (const auto &letter : {hers, his})
        CHECK_EQ(s.alice.mailbox->outgoing(letter).state, std::string("awaiting_pubkey"));
    s.alice.get(pubkeyOf("carol", kNow), kNow + 60);
    s.alice.get(pubkeyOf("frank", kNow), kNow + 60);
    s.go(kNow + 60);
    CHECK(keyRows(s.alice, address).empty());
    for (const auto &letter : {hers, his})
        CHECK(s.alice.mailbox->outgoing(letter).state != "awaiting_pubkey");
}
// Her key also comes with what she sends: a letter, and a post of hers that alice listens for,
// read as it comes or read again. The row does not wait for its next turn then.
TEST(groups_kind_key_from_her) {
    const EasyWork easy;
    for (const int what : {0, 1, 2}) {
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
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        if (what == 0)
            s.alice.get(bmc::Wire::encodeMessage(person("carol"),
                                                 bmc::Wire::publicIdentity(person("alice")),
                                                 "hello", "a letter", kNow + 2 * kDay),
                        kNow + 60);
        else if (what == 1)
            s.alice.get(post, kNow + 60);
        else
            s.alice.mailbox->subscribe(person("carol").address, "carol");
        s.go(kNow + 60);
        CHECK(keyRows(s.alice, address).empty());
        CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    }
}

// A row that has failed goes when the group is public again, and the next switch makes a new one.
TEST(groups_kind_key_again) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    s.go(kNow + 14 * kDay);
    s.go(kNow + 28 * kDay);
    CHECK_EQ(outbox(s.alice, address), std::string("order done; add failed key"));
    // The other computer of alice's makes the group public again, with her in it.
    s.group.draft.rev = newestState(s.alice, address).rev;
    s.group.draft.number = newestState(s.alice, address).number + 1;
    s.alice.get(s.group.state(kNow + 28 * kDay + 10), kNow + 28 * kDay + 10);
    s.go(kNow + 28 * kDay + 10);
    CHECK(keyRows(s.alice, address).empty());
    s.switchTo(Kind::Private, kNow + 28 * kDay + 20);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    CHECK(keyRows(s.alice, address).at(0).state == GroupOut::State::Waits);
    const int before = requestsFor(s.alice, "carol");
    s.go(kNow + 28 * kDay + 20 + kHour);
    CHECK_EQ(requestsFor(s.alice, "carol"), before + 1);
}

// A row that a clock ten days ahead has made counts its 28 days from when the clock is right.
TEST(groups_kind_key_clock) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    // The clock was ten days ahead when the row was made. No state made then can be in the book:
    // the network takes none that far ahead.
    damage(s.alice, "UPDATE group_outbox SET time=" + std::to_string((kNow + 10 * kDay) * 1000) +
                        " WHERE body=X''");
    s.alice.restart();
    const int64_t right = kNow + 100;
    tick(s.alice, right);
    CHECK_EQ(keyRows(s.alice, address).at(0).time, right * 1000);
    CHECK(asking(s.alice).empty());
    tick(s.alice, right + kHour);
    CHECK_EQ(asking(s.alice).size(), size_t(1));
    s.go(right + 14 * kDay); // the state once more, so that it is not too old
    tick(s.alice, right + 28 * kDay);
    const auto rows = keyRows(s.alice, address);
    CHECK_EQ(rows.size(), size_t(1));
    CHECK(rows.at(0).state == GroupOut::State::Failed);
    CHECK(rows.at(0).why == GroupOut::Why::Key);
}

// Whom an undo puts back into a group that becomes private is looked up too.
TEST(groups_kind_key_undo) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    letterFrom(s.alice, "carol", kNow); // alice knows her key now
    s.alice.get(s.group.say("ben", said(Cmd::Remove, "carol"), kNow + 10), kNow + 10);
    s.go(kNow + 10);
    s.go(kNow + 10 + kDay); // the state without her
    CHECK(!newestState(s.alice, address).list.members.count(person("carol").address));
    auto wishes = kindOf(Kind::Private);
    wishes.undo = bmc::group::Undo{person("ben").address, kNow, {}};
    give(s.alice, s.group, std::move(wishes), kNow + 20 + kDay);
    s.go(kNow + 20 + kDay);
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    CHECK(keyRows(s.alice, address).empty());
}

// A clock that steps back by days does not hold a request back.
TEST(groups_kind_key_clock_back) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    tick(s.alice, kNow + 5 * kDay); // the next one is due a day after this one
    const size_t before = asking(s.alice).size();
    tick(s.alice, kNow + 2 * kDay);
    CHECK_EQ(asking(s.alice).size(), before + 1);
    // A clock a year behind changes nothing, and nothing is lost when it is right again.
    tick(s.alice, kNow - 365 * kDay);
    CHECK_EQ(asking(s.alice).size(), before + 1);
    CHECK_EQ(keyRows(s.alice, address).at(0).time, kNow * 1000);
    tick(s.alice, kNow + 4 * kDay);
    CHECK(keyRows(s.alice, address).at(0).state == GroupOut::State::Waits);
    CHECK_EQ(asking(s.alice).size(), before + 2);
}

// A mailbox that has lost the states of a group does not end the look.
TEST(groups_kind_key_no_state) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    damage(s.alice, "DELETE FROM group_states");
    s.alice.restart();
    tick(s.alice, kNow + kHour);
    // Without a state the order is not done, and nothing can be told of the row: it stays.
    CHECK_EQ(outbox(s.alice, address), std::string("order waits network; add waits key"));
}

// While the state that makes the group private is still on its way, nothing happens to a row: no
// request, and no add, although her key has come.
TEST(groups_kind_key_in_flight) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    give(s.alice, s.group, kindOf(Kind::Private), kNow);
    tick(s.alice, kNow);
    tick(s.alice, kNow + kHour);
    CHECK_EQ(outbox(s.alice, address), std::string("order works; state works; add waits key"));
    CHECK(asking(s.alice).empty());
    letterFrom(s.alice, "carol", kNow + kHour);
    readAndLook(s.alice, kNow + kHour + 1);
    CHECK_EQ(outbox(s.alice, address), std::string("order works; state works; add waits key"));
    s.go(kNow + kHour + 2);
    CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
}

// The owner's other computer has made a state with her banned, and no statement says so here.
TEST(groups_kind_key_banned_by_state) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    const auto &now = newestState(s.alice, address);
    s.group.draft.list = now.list;
    s.group.draft.list.banned.emplace();
    s.group.draft.list.banned->emplace(person("carol").address, person("alice").address);
    s.group.draft.rev = now.rev;
    s.group.draft.number = now.number;
    s.group.nextChan();
    s.alice.get(s.group.state(kNow + 10), kNow + 10);
    s.go(kNow + 10);
    CHECK(newestState(s.alice, address).list.banned->count(person("carol").address));
    CHECK(keyRows(s.alice, address).empty());
}
// One look with a clock weeks ahead: the newest state is too old then for any state to be made of
// it, and nothing happens to the rows either.
TEST(groups_kind_key_clock_ahead) {
    const EasyWork easy;
    for (const bool key : {false, true}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.switchTo(Kind::Private, kNow);
        if (key)
            letterFrom(s.alice, "carol", kNow);
        tick(s.alice, kNow + 40 * kDay);
        CHECK_EQ(outbox(s.alice, address), std::string("order done; add waits key"));
        CHECK(asking(s.alice).empty());
        tick(s.alice, kNow + 100);
        CHECK_EQ(outbox(s.alice, address),
                 std::string(key ? "order done; add waits" : "order done; add waits key"));
    }
}
// What ben says against her, and her own leave, written before either has heard of the switch and
// not handed over when they do: only alice's program knows that she waits, so it has to hear this,
// and she stays out when her key comes.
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
                writer.get(way > 1 ? before : broadcasts(s.alice), kNow + 31);
                goOn({&s.alice, &writer, &s.dave, &s.erin}, kNow + 31);
                CHECK(keyRows(s.alice, address).empty());
                s.alice.get(pubkeyOf("carol", kNow + 40), kNow + 40);
                goOn({&s.alice, &writer, &s.dave, &s.erin}, kNow + 40);
                CHECK(addRows(s.alice, address).empty());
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
        give(s.alice, s.group, kindOf(Kind::Private), kNow + 10);
        goOn({&s.alice, &s.dave, &s.erin}, kNow + 10);
        give(s.alice, s.group, kindOf(Kind::Public), kNow + 20);
        goOn({&s.alice, &s.dave, &s.erin}, kNow + 20);
        writer.get(broadcasts(s.alice), kNow + 30);
        readAndLook(writer, kNow + 30);
        handOut(writer, kNow + 30);
        CHECK_EQ(spooled(writer).size(), size_t(1));
        tick(writer, kNow + 31);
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
// alice's other computer has let her in, and ben, whose clock is ahead, has put her out again, and
// a state of that computer lists both. All of it reaches this one at once with her key: she is not
// added a second time, against ben's word.
TEST(groups_kind_key_let_in_since) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    Reader other{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(other, s.group, kNow));
    other.get(s.first, kCreated + kHour);
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    const auto rest = [&](int64_t now) { goOn({&other, &s.ben, &s.dave, &s.erin}, now); };
    other.get(broadcasts(s.alice), kNow + kHour);
    other.get(pubkeyOf("carol", kNow + kHour), kNow + kHour);
    rest(kNow + kHour);
    say(other, s.group, said(Cmd::Add, "carol"), (kNow + kHour) * 1000);
    rest(kNow + kHour);
    rest(kNow + 2 * kHour); // the state with her
    CHECK(newestState(s.ben, address).list.members.count(person("carol").address));
    say(s.ben, s.group, said(Cmd::Remove, "carol"), (kNow + 3 * kHour + kHour / 2) * 1000);
    rest(kNow + 2 * kHour);
    rest(kNow + 2 * kHour + 120); // and the one without her
    CHECK(!newestState(s.ben, address).list.members.count(person("carol").address));
    const int64_t then = kNow + 3 * kHour;
    s.alice.get(broadcasts(s.ben), then);
    s.alice.get(arrived(s.ben), then);
    s.alice.get(pubkeyOf("carol", then), then);
    s.go(then);
    CHECK(keyRows(s.alice, address).empty());
    CHECK(addRows(s.alice, address).empty());
    CHECK_EQ(addedBy(s.alice, address, "carol"), std::string("alice")); // the other computer's
    s.go(then + kDay);
    CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin"));

    // An add of before the switch does not count for that, and neither does a removal that a state
    // lists, which the owner may have refused: her row stays.
    Square t;
    t.start();
    auto addition = said(Cmd::Add, "carol"), removal = said(Cmd::Remove, "carol");
    addition.id = newId();
    removal.id = newId();
    const Tag added = bmc::group::tagOf(person("ben").address, addition.id);
    t.group.draft.list.applied = {added, bmc::group::tagOf(person("ben").address, removal.id)};
    const auto early = t.group.say("ben", std::move(addition), kNow - kHour);
    const auto ahead = t.group.say("ben", std::move(removal), kNow + kHour);
    const auto state = t.group.state(kNow - kHour / 2);
    for (Reader *one : {&t.alice, &t.ben, &t.dave, &t.erin})
        one->get(state, kNow - kHour / 2);
    t.switchTo(Kind::Private, kNow);
    CHECK_EQ(keyRows(t.alice, address).size(), size_t(1));
    const auto &applied = newestState(t.alice, address).list.applied;
    CHECK(std::count(applied.begin(), applied.end(), added) == 1);
    t.alice.get(early, kNow + 10);
    t.alice.get(ahead, kNow + 10);
    t.alice.get(pubkeyOf("carol", kNow + 10), kNow + 10);
    t.go(kNow + 10);
    CHECK_EQ(addedBy(t.alice, address, "carol"), std::string("ben alice"));
    CHECK_EQ(t.alice.members(address), std::string("alice ben carol dave erin"));
}
// The owner's `undo` counts for who waits as for anybody: whom it brings back waits on, and whom
// an admin had let in goes with that admin's words.
TEST(groups_kind_key_undone) {
    const EasyWork easy;
    for (const bool together : {false, true}) {
        Square s;
        s.start();
        const std::string address = s.address();
        s.alice.get(s.group.say("ben", said(Cmd::Remove, "carol"), kNow + 10), kNow + 10);
        s.go(kNow + 10);
        s.go(kNow + 10 + kDay); // the state without her
        CHECK(!newestState(s.alice, address).list.members.count(person("carol").address));
        bmc::group::Order undo;
        undo.undo = bmc::group::Undo{person("ben").address, kNow, {}};
        int64_t now = kNow + 20 + kDay;
        if (together)
            undo.kind = Kind::Private;
        give(s.alice, s.group, std::move(undo), now);
        s.go(now);
        if (!together)
            s.switchTo(Kind::Private, now += 10);
        s.go(now += 10); // another look
        CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
        s.alice.get(pubkeyOf("carol", now), now + 10);
        s.go(now + 10);
        CHECK_EQ(s.alice.members(address), std::string("alice ben carol dave erin"));
    }
    // ben had let her in, and alice takes back all that he has said.
    Square s;
    s.group.draft.list.members.at(person("carol").address).by = person("ben").address;
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    bmc::group::Order undo;
    undo.undo = bmc::group::Undo{person("ben").address, kCreated - kDay, {}};
    give(s.alice, s.group, std::move(undo), kNow + 10);
    s.go(kNow + 10);
    CHECK(keyRows(s.alice, address).empty());
    s.alice.get(pubkeyOf("carol", kNow + 20), kNow + 20);
    s.go(kNow + 20);
    CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin"));
}
// Somebody is left out a second time while her row still waits: one row. Here ben's old removal
// arrives, and alice takes it back in the order that makes the group private again.
TEST(groups_kind_key_once) {
    const EasyWork easy;
    Square s;
    s.start();
    const std::string address = s.address();
    say(s.ben, s.group, said(Cmd::Remove, "carol"), (kNow - 10) * 1000); // his program stops here
    give(s.alice, s.group, kindOf(Kind::Private), kNow);
    goOn({&s.alice, &s.dave, &s.erin}, kNow);
    give(s.alice, s.group, kindOf(Kind::Public), kNow + 10);
    goOn({&s.alice, &s.dave, &s.erin}, kNow + 10);
    s.ben.get(broadcasts(s.alice), kNow + 20);
    readAndLook(s.ben, kNow + 20);
    handOut(s.ben, kNow + 20);
    CHECK_EQ(pass({&s.ben, &s.alice}, kNow + 20), 1); // the removal, to alice's node
    auto wishes = kindOf(Kind::Private);
    wishes.undo = bmc::group::Undo{person("ben").address, kNow - kHour, {}};
    give(s.alice, s.group, std::move(wishes), kNow + 30);
    goOn({&s.alice, &s.dave, &s.erin}, kNow + 30);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
}
// Somebody with an address of version 3 is left out like anybody: their public key object has no
// tag, and is known by the keys that it shows.
TEST(groups_kind_key_old_address) {
    const EasyWork easy;
    makeOld("olga");
    Square s;
    s.group.letIn("olga", kDayMade);
    s.start();
    const std::string address = s.address();
    s.switchTo(Kind::Private, kNow);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(2)); // carol and olga
    s.go(kNow + kHour);
    CHECK_EQ(requestsFor(s.alice, "olga"), 1);
    s.alice.get(pubkeyOf("olga", kNow + kHour), kNow + 2 * kHour);
    s.go(kNow + 2 * kHour);
    CHECK_EQ(keyRows(s.alice, address).size(), size_t(1));
    CHECK_EQ(s.alice.members(address), std::string("alice ben dave erin olga"));
}
