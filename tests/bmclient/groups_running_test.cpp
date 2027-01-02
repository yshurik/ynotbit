// The owner's program runs a group (docs/groups.md, "The next state"): a new group and its first
// state, the states that follow from what is said, the owner's orders, and the state that is said
// again. A HandmadeGroup stands for the other computer of the owner, which made the states that all
// of them start from.
#include "group_world.h"
#include <algorithm>
#include <bmc/error.h>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using bmc::Bytes;
using bmc::Code;
using bmc::GroupOut;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Fate;
using bmc::group::Kind;
using bmc::group::Order;
using bmc::group::Tag;
using namespace fake;

namespace {
Order named(const std::string &name) {
    Order order;
    order.name = name;
    return order;
}
// These people, or these addresses, are the admins.
Order admins(std::vector<std::string> names) {
    Order order;
    order.admins.emplace();
    for (const auto &name : names)
        order.admins->push_back(name.starts_with("BM-") ? name : person(name).address);
    return order;
}
Order allowing(std::vector<Tag> tags) {
    Order order;
    order.allow = std::move(tags);
    return order;
}
Order undoing(const std::string &admin, int64_t since = kNow - kHour) {
    Order order;
    order.undo = bmc::group::Undo{person(admin).address, since, {}};
    return order;
}

// What send() refuses an order with.
Code refused(Reader &reader, const std::string &group, Order order) {
    return refusal(reader, group, ordered(std::move(order)));
}
// What create() refuses with; the code 0 when it takes it.
Code createRefusal(Reader &reader, const std::string &owner, const std::string &title,
                   Order wishes) {
    try {
        reader.client->groups().create(*reader.mailbox, *reader.vault, owner, title,
                                       std::move(wishes), kNow * 1000);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
std::string create(Reader &reader, const std::string &title, Order wishes = {},
                   int64_t now = kNow) {
    return reader.client->groups().create(*reader.mailbox, *reader.vault, reader.me, title,
                                          std::move(wishes), now * 1000);
}
// The tag of the statement or the order in a row.
Tag tagAt(Reader &reader, int64_t row) {
    const auto message = bmc::group::readMessage(rowAt(reader, row).body);
    CHECK(message);
    return bmc::group::tagOf(reader.me, message->id);
}
bool has(const std::vector<Tag> &tags, Tag tag) {
    return std::count(tags.begin(), tags.end(), tag) != 0;
}
// The lines of a group, the times in seconds after kNow.
std::string linesAt(Reader &reader, const std::string &group) {
    return told(GroupStore(*reader.mailbox).lines(group), kNow);
}
// The body of a state, as it came in an object to everybody.
std::string bodyOf(const Bytes &object, const std::string &address) {
    const auto read = bmc::Wire::decodeBroadcast(object, address);
    CHECK(read);
    return read->message.body;
}
int64_t expiryOf(const Bytes &object) {
    return bmc::Wire::header(object)->expires;
}
// The order row at this place of the outbox.
int64_t orderRow(Reader &reader, const std::string &group, size_t place = 0) {
    std::vector<int64_t> rows;
    for (const auto &row : rowsOf(reader, group))
        if (row.cmd == Cmd::Order)
            rows.push_back(row.row);
    CHECK(place < rows.size());
    return rows[place];
}
// The reader's node has the object no more.
void forgetObject(Reader &reader, const Bytes &object) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2((reader.folder + "/" NTB_OBJECT_DB_FILE).c_str(), &db,
                             SQLITE_OPEN_READWRITE, nullptr),
             SQLITE_OK);
    const auto sql =
        "DELETE FROM objects WHERE hash=x'" + bmc::Protocol::inventoryHash(object) + "'";
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    CHECK_EQ(sqlite3_changes(db), 1);
    sqlite3_close(db);
}
// An identity that a test puts into a vault, which other tests share, is taken out again however
// the test ends.
struct Gone {
    bmc::Vault &vault;
    std::string address;
    ~Gone() {
        vault.deleteIdentity(address);
    }
};
} // namespace

// A new group: its address is that of the coordinator's keys, nothing goes out before the network
// is there, and then one state with the wishes and the owner alone.
TEST(groups_create) {
    const EasyWork easy;
    Reader alice{bmc::test::tempDir(), "alice"}, carol{bmc::test::tempDir(), "carol"};
    Order wishes;
    wishes.kind = Kind::Public;
    wishes.name = "+yosemite";
    wishes.about = "walls and falls";
    wishes.requests = true;
    wishes.limits = bmc::group::Limits();
    wishes.limits->add = 7;
    const std::string address = create(alice, "Yosemite", wishes);
    CHECK_EQ(address, bmc::group::coordinatorOf(person("alice"), "Yosemite").address);
    CHECK_EQ(openGroup(alice, address).title, std::string("Yosemite"));
    CHECK(carol.client->groups().open(*carol.mailbox, address, "", kNow));
    for (int i = 0; i < 3; ++i)
        alice.client->step(kNow, true);
    CHECK_EQ(outbox(alice, address), std::string("order waits network"));
    CHECK(alice.mailbox->jobs().empty());
    CHECK(spooled(alice).empty());
    goOn({&alice, &carol}, kNow);
    CHECK_EQ(broadcasts(carol).size(), size_t(1));
    CHECK_EQ(expiryOf(broadcasts(carol)[0]), kNow + 28 * kDay);
    for (Reader *reader : {&alice, &carol}) {
        const auto &state = newestState(*reader, address);
        CHECK_EQ(state.rev, int64_t(1));
        CHECK_EQ(state.number, int64_t(1));
        CHECK_EQ(state.created, kNow);
        CHECK(state.list.kind == Kind::Public);
        CHECK_EQ(state.name, std::string("+yosemite"));
        CHECK_EQ(state.about, std::string("walls and falls"));
        CHECK(state.requests);
        CHECK(!state.closed);
        CHECK_EQ(state.list.limits.add, int64_t(7));
        CHECK_EQ(state.title, std::string("Yosemite"));
        CHECK_EQ(reader->members(address), std::string("alice"));
        CHECK_EQ(openGroup(*reader, address).title, std::string("Yosemite"));
    }
    CHECK_EQ(outbox(alice, address), std::string("order done"));
    CHECK(alice.mailbox->jobs().empty());

    // Nothing of a second time: it is there.
    CHECK(createRefusal(alice, alice.me, "Yosemite", {}) == Code::State);
    CHECK(createRefusal(alice, alice.me, "YOSEMITE", {}) == Code::State);
    CHECK(createRefusal(alice, alice.me, "  yosemite ", {}) == Code::State);

    // Without wishes the group is private and has no name; its history is off.
    const std::string plain = create(alice, "Lyell");
    Order open;
    open.history = true;
    const std::string history = create(alice, "Tenaya", open);
    goOn({&alice}, kNow);
    CHECK(newestState(alice, plain).list.kind == Kind::Private);
    CHECK(newestState(alice, plain).chan);
    CHECK(newestState(alice, plain).name.empty());
    CHECK(!newestState(alice, plain).list.history);
    CHECK(newestState(alice, history).list.history);

    // What create() does not take.
    CHECK(createRefusal(alice, alice.me, "", {}) == Code::Argument);
    CHECK(createRefusal(alice, alice.me, "Half\nDome", {}) == Code::Argument);
    CHECK(createRefusal(alice, person("bob").address, "Half Dome", {}) == Code::Argument);
    CHECK(createRefusal(alice, "nobody", "Half Dome", {}) == Code::Argument);
    {
        const std::string chan = alice.vault->addChannel("groups running", "");
        const Gone gone{*alice.vault, chan};
        CHECK(createRefusal(alice, chan, "Half Dome", {}) == Code::Argument);
    }
    std::vector<Order> wished{
        admins({"ben"}), closing(), allowing({1}), refusing({1}), undoing("ben"), {}, {}};
    wished[5].takeOver = Bytes(32, 1);
    wished[6].changeKey = true;
    for (const Order &order : wished)
        CHECK(createRefusal(alice, alice.me, "Half Dome", order) == Code::Argument);
    CHECK(createRefusal(alice, alice.me, "Half Dome", about(std::string(501, 'a'))) ==
          Code::Argument);
    CHECK_EQ(GroupStore(*alice.mailbox).groups().size(), size_t(3));
    // 500 code points are the most, however many bytes they take.
    std::string accented;
    for (int i = 0; i < 500; ++i)
        accented += "\xc3\xa9";
    CHECK(createRefusal(alice, alice.me, "Half Dome", about(accented)) == Code(0));
    // Nor where another identity of the vault has opened the group.
    const auto other = person("ben");
    alice.vault->addIdentity(other);
    const Gone added{*alice.vault, other.address};
    const std::string there = bmc::group::coordinatorOf(person("alice"), "Cathedral").address;
    CHECK(alice.client->groups().open(*alice.mailbox, there, other.address, kNow));
    CHECK(createRefusal(alice, alice.me, "Cathedral", {}) == Code::State);
}

// A group that is on the network already is the one that stays: with its title, and with what was
// sent to its coordinator.
TEST(groups_create_exists) {
    const EasyWork easy;
    {
        HandmadeGroup group{"alice", "Yosemite", Kind::Public, kCreated};
        admit(group, {"dave"});
        Reader alice{bmc::test::tempDir(), "alice"};
        alice.get(group.state(kCreated + kHour), kCreated + kHour);
        alice.get(group.tell("dave", said(Cmd::Leave), kNow), kNow);
        const std::string address = create(alice, "yosemite");
        CHECK_EQ(address, group.address());
        CHECK_EQ(openGroup(alice, address).title, std::string("yosemite"));
        const int64_t row = orderRow(alice, address);
        goOn({&alice}, kNow);
        CHECK_EQ(outbox(alice, address), std::string("order failed exists"));
        CHECK_EQ(openGroup(alice, address).title, std::string("Yosemite"));
        alice.restart(); // it is stored so
        CHECK_EQ(openGroup(alice, address).title, std::string("Yosemite"));
        CHECK(alice.mailbox->jobs().empty());
        CHECK(spooled(alice).empty());
        CHECK_EQ(broadcasts(alice).size(), size_t(1));
        // The leave counts here at once, and the next state takes it in, a day later.
        CHECK_EQ(alice.members(address), std::string("alice ben"));
        goOn({&alice}, kNow + kDay);
        CHECK_EQ(broadcasts(alice).size(), size_t(2));
        CHECK_EQ(alice.members(address), std::string("alice ben"));
        CHECK(!newestState(alice, address).list.members.count(person("dave").address));
        // It can be taken back, and the group is there still.
        CHECK(cancel(alice, row));
        CHECK_EQ(outbox(alice, address), std::string(""));
        CHECK(createRefusal(alice, alice.me, "Yosemite", {}) == Code::State);
    }
    for (const bool server : {false, true}) {
        // One of 40 days ago, and one that a server runs.
        const int64_t made = server ? kCreated : kNow - 41 * kDay;
        HandmadeGroup group{"alice", "Yosemite", Kind::Private, made};
        if (server)
            group.draft.server = Bytes(8, 1);
        Reader alice{bmc::test::tempDir(), "alice"};
        const int64_t published = server ? kCreated + kHour : kNow - 40 * kDay;
        alice.get(group.state(published), published);
        const std::string address = create(alice, "Yosemite");
        goOn({&alice}, kNow);
        // The one of 40 days ago is silent: its members are asked.
        CHECK_EQ(outbox(alice, address),
                 std::string(server ? "order failed exists" : "order failed exists; question out"));
        CHECK(alice.mailbox->jobs().empty());
        CHECK(spooled(alice).empty());
        CHECK_EQ(broadcasts(alice).size(), size_t(server ? 1 : 2));
        CHECK(openGroup(alice, address).state);
    }
    // So says one whose list is closed to this program; its title stays as it was typed.
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    group.draft.list.members.at(group.owner.address).key =
        bmc::group::publicKeys(person("carol")).encryption;
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.get(group.state(kCreated + kHour), kCreated + kHour);
    const std::string address = create(alice, "yosemite");
    goOn({&alice}, kNow);
    CHECK_EQ(outbox(alice, address), std::string("order failed exists"));
    CHECK(!openGroup(alice, address).state);
    CHECK_EQ(openGroup(alice, address).title, std::string("yosemite"));
    CHECK(alice.mailbox->jobs().empty());
}

// Taken back before the network was there: nothing goes out, the group goes with it, and it can be
// created again.
TEST(groups_create_back) {
    const EasyWork easy;
    Reader alice{bmc::test::tempDir(), "alice"};
    const std::string address = create(alice, "Yosemite");
    CHECK(createRefusal(alice, alice.me, "Yosemite", {}) == Code::State);
    alice.client->step(kNow, true);
    CHECK(cancel(alice, orderRow(alice, address)));
    CHECK_EQ(outbox(alice, address), std::string(""));
    CHECK(!alice.group(address));
    CHECK(GroupStore(*alice.mailbox).groups().empty());
    goOn({&alice}, kNow);
    CHECK(broadcasts(alice).empty());
    CHECK(spooled(alice).empty());
    CHECK(alice.mailbox->jobs().empty());
    // Also while its state is worked on: both go.
    CHECK_EQ(create(alice, "YOSEMITE"), address);
    CHECK_EQ(openGroup(alice, address).title, std::string("YOSEMITE"));
    tick(alice, kNow);
    CHECK_EQ(outbox(alice, address), std::string("order works; state works"));
    CHECK(cancel(alice, orderRow(alice, address)));
    CHECK_EQ(outbox(alice, address), std::string(""));
    CHECK(alice.mailbox->jobs().empty());
    CHECK(!alice.group(address));
    goOn({&alice}, kNow);
    CHECK(broadcasts(alice).empty());
    // One state once it stands, with the title as it was typed the last time.
    CHECK_EQ(create(alice, "Yosemite"), address);
    goOn({&alice}, kNow);
    CHECK_EQ(broadcasts(alice).size(), size_t(1));
    CHECK_EQ(newestState(alice, address).title, std::string("Yosemite"));
    CHECK_EQ(outbox(alice, address), std::string("order done"));
}

// Stopped after every single step of a creation: one group, and one first state.
TEST(groups_create_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) {
        Reader alice{bmc::test::tempDir(), "alice"};
        int64_t now = kNow;
        const auto stop = [&] {
            alice.restart();
            now += off;
        };
        const std::string address = create(alice, "Yosemite");
        stop(); // 0: asked
        readAndLook(alice, now);
        stop(); // 1: the object is made
        deliver(alice, now, false);
        stop(); // 2: its proof of work has started
        deliver(alice, now, false);
        deliver(alice, now, false);
        stop(); // 3: and ended
        readAndLook(alice, now);
        // As a delivery does, up to the line before it writes the file.
        if (const auto jobs = groupJobs(alice);
            !jobs.empty() && jobs[0].state == "ready" &&
            alice.client->groups().mayGo(*alice.mailbox, jobs[0], now))
            alice.client->groups().handedOver(*alice.mailbox, jobs[0], now);
        stop(); // 4: the row says that it is out, and there is no file
        readAndLook(alice, now);
        deliver(alice, now);
        stop(); // 5: the file is there
        pass({&alice}, now);
        stop(); // 6: the node has offered it
        readAndLook(alice, now);
        stop(); // 7: it has come back
        goOn({&alice}, now);
        CHECK_EQ(GroupStore(*alice.mailbox).groups().size(), size_t(1));
        CHECK_EQ(broadcasts(alice).size(), size_t(1));
        CHECK_EQ(newestState(alice, address).rev, int64_t(1));
        CHECK_EQ(outbox(alice, address), std::string("order done"));
        CHECK(groupJobs(alice).empty());
        CHECK(createRefusal(alice, alice.me, "Yosemite", {}) == Code::State);
    }
}

// A day of a group: what the admin says is in the next state, after a day, or at once after
// somebody is put out.
TEST(groups_run_day) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.history = true;
    Reader erin{bmc::test::tempDir(), "erin"};
    r.start();
    r.join(erin);
    goOn({&r.alice, &r.ben, &r.dave, &erin}, kNow);
    const auto go = [&](int64_t now) { goOn({&r.alice, &r.ben, &r.dave, &erin}, now); };
    const std::string address = r.address();

    const int64_t added = say(r.ben, r.group, said(Cmd::Add, "erin"), kNow * 1000);
    const Tag addTag = tagAt(r.ben, added);
    go(kNow);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave erin"));
    CHECK(openGroup(r.alice, address).due == std::optional<int64_t>(kNow + kDay));
    go(kNow + kDay - 1);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(1));
    go(kNow + kDay);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(r.alice, address).number, int64_t(2));
    CHECK(!has(newestState(r.alice, address).list.applied, addTag)); // the list says it
    CHECK(!openGroup(r.alice, address).due);
    CHECK(openGroup(erin, address).receives);
    CHECK_EQ(erin.members(address), std::string("alice ben dave erin"));

    const int64_t out = kNow + kDay + 100;
    say(r.ben, r.group, said(Cmd::Remove, "dave"), out * 1000);
    go(out);
    CHECK(openGroup(r.alice, address).due == std::optional<int64_t>(out + 60));
    go(out + 59);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    go(out + 60);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(3));
    CHECK_EQ(newestState(r.alice, address).number, int64_t(3));
    CHECK_EQ(r.alice.members(address), std::string("alice ben erin"));
    CHECK_EQ(erin.members(address), std::string("alice ben erin"));
    CHECK(!openGroup(r.dave, address).receives);
}

// An order is in a state at once; one that is given while that state is worked on starts it again,
// and one that is given while it is out waits for the next.
TEST(groups_run_order) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t first = give(r.alice, r.group, about("first"), kNow);
    const Tag one = tagAt(r.alice, first);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits"));
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(rowAt(r.alice, first).time, kNow * 1000);
    CHECK(openGroup(r.alice, address).due == std::optional<int64_t>(kNow));
    const std::string job = groupJobs(r.alice).at(0).id;
    const int64_t second = give(r.alice, r.group, named("+two"), kNow);
    const Tag two = tagAt(r.alice, second);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; order works; state works"));
    CHECK_EQ(groupJobs(r.alice).size(), size_t(1));
    CHECK(groupJobs(r.alice).at(0).id != job);
    // Statements that come in do not start the work again.
    const std::string same = groupJobs(r.alice).at(0).id;
    r.alice.get(r.group.say("ben", said(Cmd::Add, "erin"), kNow), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(groupJobs(r.alice).at(0).id, same);
    r.go(kNow);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(r.alice, address).about, std::string("first"));
    CHECK_EQ(newestState(r.alice, address).name, std::string("+two"));
    CHECK(has(newestState(r.alice, address).list.applied, one));
    CHECK(has(newestState(r.alice, address).list.applied, two));
    CHECK_EQ(outbox(r.alice, address), std::string("order done; order done"));
    CHECK_EQ(newestState(r.ben, address).name, std::string("+two"));

    // One that is given while a state is out waits for it to come back.
    give(r.alice, r.group, about("third"), kNow + 10);
    handOut(r.alice, kNow + 10);
    CHECK_EQ(outbox(r.alice, address), std::string("order done; order done; order out; state out"));
    give(r.alice, r.group, about("fourth"), kNow + 10);
    readAndLook(r.alice, kNow + 10);
    CHECK_EQ(outbox(r.alice, address),
             std::string("order done; order done; order out; state out; order waits"));
    r.go(kNow + 10);
    CHECK_EQ(newestState(r.alice, address).about, std::string("fourth"));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(4));
    CHECK_EQ(broadcasts(r.alice).size(), size_t(4));
    CHECK_EQ(outbox(r.alice, address),
             std::string("order done; order done; order done; order done"));
}

// Who may give an order, and what it may ask for.
TEST(groups_run_order_refused) {
    const EasyWork easy;
    Run r;
    const auto crowd = addCrowd(r.group, 0, 11);
    r.start();
    const std::string address = r.address();
    CHECK(refused(r.ben, address, about("x")) == Code::State);
    CHECK(refused(r.dave, address, about("x")) == Code::State);
    CHECK(refused(r.alice, person("bob").address, about("x")) == Code::State);
    CHECK(refused(r.alice, address, {}) == Code::Argument);
    CHECK(refused(r.alice, address, named("yosemite")) == Code::Argument);
    CHECK(refused(r.alice, address, admins({"erin"})) == Code::Argument);
    std::vector<std::string> ten(crowd.begin(), crowd.begin() + 10);
    std::vector<std::string> eleven(crowd.begin(), crowd.end());
    CHECK(refused(r.alice, address, admins(eleven)) == Code::Argument);
    CHECK(refused(r.alice, address, undoing("alice")) == Code::Argument);
    Order taking;
    taking.takeOver = Bytes(32, 1);
    taking.about = "x";
    CHECK(refused(r.alice, address, taking) == Code::Argument);
    CHECK(refused(r.alice, address, about(std::string(501, 'a'))) == Code::Argument);
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    // What is taken: ten admins, and the owner is none of them; 500 code points; an undo of an
    // admin; a new key for a private group.
    std::vector<std::string> withOwner = ten;
    withOwner.push_back(r.alice.me);
    CHECK(refused(r.alice, address, admins(withOwner)) == Code(0));
    std::string accented;
    for (int i = 0; i < 500; ++i)
        accented += "\xc3\xa9";
    CHECK(refused(r.alice, address, about(accented)) == Code(0));
    CHECK(refused(r.alice, address, undoing("ben")) == Code(0));
    Order key;
    key.changeKey = true;
    CHECK(refused(r.alice, address, key) == Code(0));
    Order over; // alone it is taken: it fails later, as the group is not silent
    over.takeOver = Bytes(32, 1);
    CHECK(refused(r.alice, address, over) == Code(0));

    // In a public group there is no key to change, and more than 200 cannot become private.
    HandmadeGroup big{"alice", "Big", Kind::Public, kCreated};
    addCrowd(big, 0, 200);
    CHECK(opensAt(r.alice, big, kNow));
    r.alice.get(big.state(kCreated + kHour), kCreated + kHour);
    r.alice.readAll(kNow);
    CHECK(refused(r.alice, big.address(), key) == Code::State);
    CHECK(refused(r.alice, big.address(), kindOf(Kind::Private)) == Code::State);
    big.draft.list.members.erase(newcomer(0).address); // 200 are left
    r.alice.get(big.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    r.alice.readAll(kNow);
    CHECK_EQ(openGroup(r.alice, big.address()).settled.list.members.size(), size_t(200));
    CHECK(refused(r.alice, big.address(), kindOf(Kind::Private)) == Code(0));

    // A server runs it (owner can send remote orders, closed group still refuses).
    HandmadeGroup served{"alice", "Served", Kind::Private, kCreated};
    served.draft.server = Bytes(8, 1);
    CHECK(opensAt(r.alice, served, kNow));
    r.alice.get(served.state(kCreated + kHour), kCreated + kHour);
    r.alice.readAll(kNow);
    CHECK(refused(r.alice, served.address(), about("x")) == Code(0));
    HandmadeGroup shut{"alice", "Shut", Kind::Private, kCreated};
    shut.draft.closed = true;
    CHECK(opensAt(r.alice, shut, kNow));
    r.alice.get(shut.state(kCreated + kHour), kCreated + kHour);
    r.alice.readAll(kNow);
    CHECK(refused(r.alice, shut.address(), about("x")) == Code::State);
    // Before the first state there is nothing to order.
    const std::string fresh = create(r.alice, "Fresh");
    CHECK(refused(r.alice, fresh, about("x")) == Code::State);
    // Without the identity nobody runs it.
    {
        Without without(r.alice, "alice");
        CHECK(refused(r.alice, address, about("x")) == Code::State);
    }
}

// What the owner allows and refuses counts in their program at once, with its lines, and in the
// others' with the next state.
TEST(groups_run_order_counts) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.limits.removeMin = 0;
    r.group.draft.list.limits.removePercent = 0;
    r.start();
    const std::string address = r.address();
    const int64_t removed = say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
    const Tag removal = tagAt(r.ben, removed);
    r.go(kNow);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    CHECK_EQ(r.ben.members(address), std::string("alice ben dave"));
    const std::string before = linesAt(r.alice, address);

    give(r.alice, r.group, allowing({removal}), kNow);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    CHECK_EQ(linesAt(r.alice, address),
             before + (before.empty() ? "" : "; ") + "removed dave by ben 0");
    CHECK_EQ(r.ben.members(address), std::string("alice ben dave"));
    CHECK(cancel(r.alice, orderRow(r.alice, address)));
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    CHECK_EQ(outbox(r.alice, address), std::string(""));

    give(r.alice, r.group, allowing({removal}), kNow);
    r.go(kNow);
    CHECK_EQ(r.ben.members(address), std::string("alice ben"));
    CHECK(!openGroup(r.dave, address).receives);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    // A state has it, so it is done, and the answer stays.
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));

    // A refusal takes back what counts, at once.
    const int64_t added = say(r.ben, r.group, said(Cmd::Add, "erin"), (kNow + 10) * 1000);
    const Tag addition = tagAt(r.ben, added);
    r.go(kNow + 10);
    CHECK_EQ(r.alice.members(address), std::string("alice ben erin"));
    const int64_t denied = give(r.alice, r.group, refusing({addition}), kNow + 10);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    CHECK(cancel(r.alice, denied));
    CHECK_EQ(r.alice.members(address), std::string("alice ben erin"));
}

// The owner's own word is judged with the owner's answers: what has been refused takes no place in
// a group that has none left.
TEST(groups_run_order_room) {
    const EasyWork easy;
    Run r;
    addCrowd(r.group, 0, 196); // with alice, ben and dave 199
    r.start();
    const std::string address = r.address();
    const int64_t added = say(r.ben, r.group, said(Cmd::Add, "erin"), kNow * 1000);
    const Tag addition = tagAt(r.ben, added);
    r.go(kNow);
    CHECK_EQ(openGroup(r.alice, address).settled.list.members.size(), size_t(200));
    give(r.alice, r.group, refusing({addition}), kNow);
    CHECK_EQ(openGroup(r.alice, address).settled.list.members.size(), size_t(199));
    say(r.alice, r.group, said(Cmd::Add, "frank"), kNow * 1000);
    CHECK_EQ(openGroup(r.alice, address).settled.list.members.size(), size_t(200));
    CHECK(openGroup(r.alice, address).settled.list.members.count(person("frank").address));
}

// What an order asked for is done once, also when its tag has left the states. A state of the other
// computer that was made at the same moment and has won brings it on top again.
TEST(groups_run_order_once) {
    const EasyWork easy;
    // The other computer makes a state on day 3. Without the two orders, both have failed then, and
    // the outbox says that they were lost. A real program's state has their tags.
    for (const bool carried : {false, true}) {
        Run r;
        r.group.draft.list.admins.clear();
        r.start();
        const std::string address = r.address();
        const int64_t first = give(r.alice, r.group, admins({"ben"}), kNow);
        r.go(kNow);
        CHECK_EQ(adminsOf(r.alice, address), std::string("ben"));
        const int64_t second = give(r.alice, r.group, admins({}), kNow + kHour);
        r.go(kNow + kHour);
        CHECK_EQ(adminsOf(r.alice, address), std::string(""));
        CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
        r.group.draft.rev = newestState(r.alice, address).rev;
        if (carried)
            r.group.draft.list.applied = newestState(r.alice, address).list.applied;
        const auto other = r.group.state(kNow + 3 * kDay);
        for (Reader *one : {&r.alice, &r.ben, &r.dave})
            one->get(other, kNow + 3 * kDay);
        r.go(kNow + 3 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(4));
        CHECK_EQ(adminsOf(r.alice, address), std::string(""));
        if (!carried) {
            CHECK_EQ(outbox(r.alice, address), std::string("order failed lost; order failed lost"));
            continue;
        }
        CHECK_EQ(outbox(r.alice, address), std::string("order done; order done"));
        // 40 days with a state now and then.
        for (const int day : {17, 31}) {
            r.go(kNow + day * kDay);
            CHECK_EQ(adminsOf(r.alice, address), std::string(""));
            CHECK_EQ(adminsOf(r.ben, address), std::string(""));
        }
        give(r.alice, r.group, about("day 35"), kNow + 35 * kDay);
        r.go(kNow + 35 * kDay);
        CHECK_EQ(adminsOf(r.alice, address), std::string(""));
        CHECK_EQ(outbox(r.alice, address), std::string("order done; order done; order done"));
        CHECK(GroupStore(*r.alice.mailbox).outAt(first));
        give(r.alice, r.group, about("day 36"), kNow + 36 * kDay);
        r.go(kNow + 36 * kDay);
        CHECK(GroupStore(*r.alice.mailbox).outAt(first)); // 36 days are not more than 36
        give(r.alice, r.group, about("day 37"), kNow + 37 * kDay);
        r.go(kNow + 37 * kDay);
        CHECK(!GroupStore(*r.alice.mailbox).outAt(first));
        CHECK(!GroupStore(*r.alice.mailbox).outAt(second));
        CHECK_EQ(outbox(r.alice, address), std::string("order done; order done; order done"));
        CHECK_EQ(adminsOf(r.alice, address), std::string(""));
        CHECK_EQ(adminsOf(r.ben, address), std::string(""));
    }

    // The other computer made a state without the order, and it has won. So it is while the first
    // P of that state is not more than two days after the order.
    for (const int64_t after : {int64_t(30), 2 * kDay, 2 * kDay + 1}) {
        Run s;
        s.group.draft.list.admins.clear();
        s.start();
        give(s.alice, s.group, admins({"ben"}), kNow);
        s.go(kNow);
        s.group.draft.rev = newestState(s.alice, s.address()).rev;
        const auto won = s.group.state(kNow + after);
        for (Reader *one : {&s.alice, &s.ben, &s.dave})
            one->get(won, kNow + after);
        s.go(kNow + after + 60);
        const bool again = after <= 2 * kDay;
        CHECK_EQ(broadcasts(s.alice).size(), size_t(again ? 4 : 3));
        CHECK_EQ(adminsOf(s.alice, s.address()), std::string(again ? "ben" : ""));
        CHECK_EQ(adminsOf(s.ben, s.address()), std::string(again ? "ben" : ""));
        CHECK_EQ(newestState(s.alice, s.address()).rev, int64_t(again ? 4 : 3));
        CHECK_EQ(outbox(s.alice, s.address()),
                 std::string(again ? "order done" : "order failed lost"));
    }
}

// An order that no state has carried out, while the other computer has made a new one more than 2
// days after it was given.
TEST(groups_run_order_old) {
    const EasyWork easy;
    for (const int64_t over : {int64_t(0), int64_t(1), kDay}) {
        Run r;
        r.start();
        give(r.alice, r.group, about("late"), kNow);
        r.alice.client->step(kNow, false);
        CHECK_EQ(outbox(r.alice, r.address()), std::string("order waits network"));
        // The network is back, and the other computer has made a state meanwhile.
        const int64_t published = kNow + 2 * kDay + over;
        r.alice.get(r.group.state(published), published);
        goOn({&r.alice}, published + 60);
        if (over) {
            CHECK_EQ(outbox(r.alice, r.address()), std::string("order failed old"));
            CHECK_EQ(broadcasts(r.alice).size(), size_t(2)); // the first, and that of the other
            CHECK(r.alice.mailbox->jobs().empty());
            CHECK(newestState(r.alice, r.address()).about.empty());
            // What has failed is removed, and the state in work for another order stays.
            give(r.alice, r.group, about("new"), published + 60);
            readAndLook(r.alice, published + 60);
            CHECK_EQ(outbox(r.alice, r.address()),
                     std::string("order failed old; order works; state works"));
            CHECK(cancel(r.alice, orderRow(r.alice, r.address())));
            CHECK_EQ(outbox(r.alice, r.address()), std::string("order works; state works"));
        } else {
            CHECK_EQ(outbox(r.alice, r.address()), std::string("order done"));
            CHECK_EQ(newestState(r.alice, r.address()).about, std::string("late"));
        }
    }
    // A state that is only said again is no newer word, however late it is said.
    Run s;
    s.start();
    give(s.alice, s.group, about("late"), kNow);
    s.alice.client->step(kNow, false);
    const int64_t late = kNow + 40 * kDay;
    s.alice.get(s.group.again(late), late);
    goOn({&s.alice}, late + 60);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order done"));
    CHECK_EQ(newestState(s.alice, s.address()).about, std::string("late"));
}

// The other computer has made a state while this one worked on its own.
TEST(groups_run_base) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, named("+mine"), kNow);
    readAndLook(r.alice, kNow);
    const std::string job = groupJobs(r.alice).at(0).id;
    r.group.draft.about = "theirs";
    const auto theirs = r.group.state(kNow);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        one->get(theirs, kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(groupJobs(r.alice).size(), size_t(1));
    CHECK(groupJobs(r.alice).at(0).id != job);
    r.go(kNow);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
    const auto &state = newestState(r.alice, address);
    CHECK_EQ(state.rev, int64_t(3));
    CHECK_EQ(state.about, std::string("theirs"));
    CHECK_EQ(state.name, std::string("+mine"));
}

// A state is handed to the node only while the group is caught up and nothing newer has come.
TEST(groups_run_may_go) {
    const EasyWork easy;
    Run r;
    r.start();
    give(r.alice, r.group, about("x"), kNow);
    makeReady(r.alice, kNow);
    // Not caught up.
    r.alice.client->groups().tick(r.alice.client->cache(), *r.alice.mailbox, *r.alice.vault, kNow,
                                  false);
    deliver(r.alice, kNow);
    CHECK(spooled(r.alice).empty());
    CHECK_EQ(groupJobs(r.alice).at(0).state, std::string("ready"));
    // A newer state has come, and no look has seen it.
    tick(r.alice, kNow);
    r.group.draft.about = "theirs";
    r.alice.get(r.group.state(kNow), kNow);
    r.alice.client->delivery().scan(r.alice.client->cache(), *r.alice.mailbox, *r.alice.vault, kNow,
                                    512, 150, &r.alice.client->groups());
    deliver(r.alice, kNow);
    CHECK(spooled(r.alice).empty());
    // The same while nothing is newer: it goes.
    tick(r.alice, kNow);
    makeReady(r.alice, kNow);
    deliver(r.alice, kNow);
    CHECK_EQ(spooled(r.alice).size(), size_t(1));

    // Not while something that the scan has passed is still looked through.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    makeReady(s.alice, kNow);
    GroupStore(*s.alice.mailbox).setPass(s.address(), {0, s.alice.mailbox->checkpoint()});
    s.alice.client->groups().forget();
    tick(s.alice, kNow);
    deliver(s.alice, kNow);
    CHECK(spooled(s.alice).empty());

    // The first state of a group goes while the mailbox has no state of it, and not once one has
    // come.
    for (const bool other : {false, true}) {
        Reader alice{bmc::test::tempDir(), "alice"};
        const std::string fresh = create(alice, "Fresh");
        makeReady(alice, kNow);
        if (other) {
            HandmadeGroup theirs{"alice", "Fresh", Kind::Private, kCreated};
            alice.get(theirs.state(kNow), kNow);
            alice.client->delivery().scan(alice.client->cache(), *alice.mailbox, *alice.vault, kNow,
                                          512, 150, &alice.client->groups());
        }
        deliver(alice, kNow);
        CHECK_EQ(spooled(alice).size(), size_t(other ? 0 : 1));
        tick(alice, kNow);
        CHECK_EQ(outbox(alice, fresh),
                 std::string(other ? "order failed exists" : "order out; state out"));
    }
}

// Nothing happens for 14 days: the same body goes out again, with a later end.
TEST(groups_run_repeat) {
    const EasyWork easy;
    {
        Run r;
        r.start();
        const std::string address = r.address();
        const int64_t published = kCreated + kHour;
        r.go(published + 13 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(1));
        r.go(published + 14 * kDay - 1);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(1));
        r.go(published + 14 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
        CHECK_EQ(bodyOf(broadcasts(r.alice)[1], address), bodyOf(r.first, address));
        CHECK_EQ(expiryOf(broadcasts(r.alice)[1]), published + 42 * kDay);
        const auto states = GroupStore(*r.ben.mailbox).states(address);
        CHECK_EQ(states.size(), size_t(1));
        CHECK_EQ(states[0].seen.first, published);
        CHECK_EQ(states[0].seen.last, published + 14 * kDay);
        CHECK_EQ(outbox(r.alice, address), std::string(""));
        CHECK_EQ(newestState(r.alice, address).rev, int64_t(1));
        // And again 14 days after that one.
        r.go(published + 28 * kDay - 1);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
        r.go(published + 28 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
    }
    // Said by the other computer while this one works on it: the row goes, and nothing goes out.
    Run r;
    r.start();
    const int64_t due = kCreated + kHour + 14 * kDay;
    readAndLook(r.alice, due);
    CHECK_EQ(outbox(r.alice, r.address()), std::string("state works"));
    r.alice.get(r.group.again(due - 60), due);
    readAndLook(r.alice, due);
    CHECK_EQ(outbox(r.alice, r.address()), std::string(""));
    CHECK(r.alice.mailbox->jobs().empty());
    goOn({&r.alice}, due);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2)); // the first, and that of the other computer

    // One that is out has not come back because the state before it has the same body.
    Run s;
    s.start();
    handOut(s.alice, due);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("state out"));
    tick(s.alice, due);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("state out"));
}

// With no key change of its own, a removal waits for the time of the next state, and that one is
// new.
TEST(groups_run_repeat_removes) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.limits.keyChanges = 0;
    r.start();
    const std::string address = r.address();
    const int64_t due = kCreated + kHour + 14 * kDay;
    say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
    r.go(kNow);
    CHECK(openGroup(r.alice, address).due == std::optional<int64_t>(due));
    r.go(due - 1);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(1));
    r.go(due);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    CHECK(bodyOf(broadcasts(r.alice)[1], address) != bodyOf(r.first, address));
    CHECK_EQ(newestState(r.alice, address).rev, int64_t(2));
    CHECK_EQ(newestState(r.alice, address).number, int64_t(3));
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    CHECK(!openGroup(r.dave, address).receives);
}

// What the node does not take, and what never comes back, is made again an hour later.
TEST(groups_run_rejected) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    handOut(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    CHECK_EQ(spooled(r.alice).size(), size_t(1));
    const auto job = groupJobs(r.alice).at(0);
    const auto object = spooled(r.alice)[0];
    reject(r.alice, job, object, kNow + 60);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits later; state waits later"));
    CHECK(r.alice.mailbox->jobs().empty());
    tick(r.alice, kNow + 60 + kHour - 1);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits later; state waits later"));
    tick(r.alice, kNow + 60 + kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(rowAt(r.alice, orderRow(r.alice, address)).next, int64_t(0)); // it waits for nothing
    // Handed to the node and never seen again.
    handOut(r.alice, kNow + 60 + kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    const std::string lost = groupJobs(r.alice).at(0).id;
    tick(r.alice, kNow + 60 + 2 * kHour - 1);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    // Not while the program has not caught up: it may still come.
    r.alice.client->step(kNow + 60 + 2 * kHour, true);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    tick(r.alice, kNow + 60 + 2 * kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(groupJobs(r.alice).size(), size_t(1));
    CHECK(groupJobs(r.alice).at(0).id != lost);
    CHECK(spooled(r.alice).empty());
    r.go(kNow + 60 + 2 * kHour);
    CHECK_EQ(newestState(r.alice, address).about, std::string("x"));
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));

    // An order that is given while a state waits for later waits with it.
    {
        Run t;
        t.start();
        give(t.alice, t.group, about("x"), kNow);
        handOut(t.alice, kNow);
        reject(t.alice, groupJobs(t.alice).at(0), spooled(t.alice).at(0), kNow);
        give(t.alice, t.group, named("+more"), kNow);
        tick(t.alice, kNow);
        CHECK_EQ(outbox(t.alice, t.address()),
                 std::string("order waits later; state waits later; order waits later"));
    }

    // Only time has to pass for that: nothing else happens.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    handOut(s.alice, kNow);
    tick(s.alice, kNow); // a look at the row that is out
    tick(s.alice, kNow + kHour);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order works; state works"));
}

// alice's word has not gone out when a state of hers has it, and the state that her other computer
// made at the same moment without it wins. Nobody has heard the word, so it goes out all the same.
TEST(groups_say_state_loses) {
    const EasyWork easy;
    Run r;
    // An add does not move the chan, so a state follows a day later.
    r.group.draft.list.history = true;
    r.start();
    const std::string address = r.address();
    const int64_t row = say(r.alice, r.group, said(Cmd::Add, "erin"), (kNow + 10) * 1000);
    const auto id = bmc::group::readMessage(rowAt(r.alice, row).body)->id;
    handOut(r.alice, kNow + 10);
    // Beside the add, the request for erin's public key waits for the node: for the key of the
    // state, which she is to get.
    const auto object = bmc::test::readFile(spoolOf(r.alice, jobOf(r.alice, row).id));
    reject(r.alice, jobOf(r.alice, row), object, kNow + 60);
    CHECK_EQ(outbox(r.alice, address), std::string("add waits later"));
    r.group.letIn("erin", kDayMade + 3);
    r.group.draft.list.applied = {bmc::group::tagOf(r.alice.me, id)};
    const auto with = r.group.state(kNow + 100);
    r.group.putOut("erin");
    r.group.draft.list.applied.clear();
    const auto without = r.group.state(kNow + 100); // with a higher `rev`
    r.alice.get(with, kNow + 100);
    readAndLook(r.alice, kNow + 100);
    CHECK(newestState(r.alice, address).list.members.count(person("erin").address));
    CHECK_EQ(outbox(r.alice, address), std::string("add waits later"));
    r.alice.get(without, kNow + 200);
    readAndLook(r.alice, kNow + 200);
    CHECK(!newestState(r.alice, address).list.members.count(person("erin").address));
    CHECK_EQ(outbox(r.alice, address), std::string("add waits later"));
    handOut(r.alice, kNow + 60 + kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("add out"));
    CHECK_EQ(spooled(r.alice).size(), size_t(2)); // the add, and the request for erin's key
    r.go(kNow + 60 + kHour);
    r.go(kNow + 60 + kHour + kDay); // the next state, a day after the add has arrived
    CHECK(newestState(r.ben, address).list.members.count(person("erin").address));
}

// A group whose newest state is 28 days old is silent: no state is made, the members are asked,
// and an order waits for them.
TEST(groups_run_old) {
    const EasyWork easy;
    const int64_t published = kCreated + kHour;
    {
        Run r;
        r.start();
        goOn({&r.alice}, published + 28 * kDay);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2)); // the first state, and the question
        CHECK(r.alice.mailbox->jobs().empty());
        give(r.alice, r.group, about("x"), published + 28 * kDay);
        goOn({&r.alice}, published + 28 * kDay);
        CHECK_EQ(outbox(r.alice, r.address()), std::string("question out; order waits members"));
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    }
    {
        Run r;
        r.start();
        give(r.alice, r.group, about("x"), published + 28 * kDay - 1);
        goOn({&r.alice}, published + 28 * kDay - 1);
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    }
    // What can not be made any more has no time to go out at.
    Run r;
    r.start();
    say(r.ben, r.group, said(Cmd::Add, "erin"), kNow * 1000);
    goOn({&r.alice, &r.ben}, kNow);
    CHECK(openGroup(r.alice, r.address()).due.has_value());
    goOn({&r.alice}, published + 28 * kDay);
    // The group goes on by itself a day after its members are asked, if nothing newer comes.
    CHECK(openGroup(r.alice, r.address()).due == published + 29 * kDay);
}

// A clock that is three hours behind the newest state is not trusted.
TEST(groups_run_clock) {
    const EasyWork easy;
    Run r;
    r.start();
    r.alice.get(r.group.state(kNow + 3 * kHour), kNow);
    give(r.alice, r.group, about("x"), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, r.address()), std::string("order waits network"));
    CHECK(r.alice.mailbox->jobs().empty());
    tick(r.alice, kNow + 1); // nothing has happened: the look had noted this moment
    CHECK_EQ(outbox(r.alice, r.address()), std::string("order works; state works"));
    Run s;
    s.start();
    s.alice.get(s.group.state(kNow + 2 * kHour), kNow);
    give(s.alice, s.group, about("x"), kNow);
    readAndLook(s.alice, kNow);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order works; state works"));
}

// A server runs the group: the owner's program says nothing.
TEST(groups_run_server) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    r.group.draft.server = Bytes(8, 1);
    const auto served = r.group.state(kNow);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        one->get(served, kNow);
    readAndLook(r.alice, kNow);
    // Owner's app drops local state broadcast and forwards pending order directly to the server.
    CHECK_EQ(outbox(r.alice, address), std::string("order works"));
    CHECK(refused(r.alice, address, about("y")) == Code(0));
    r.go(kNow + 15 * kDay);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    // What is out goes too.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    handOut(s.alice, kNow);
    s.group.draft.server = Bytes(8, 1);
    s.alice.get(s.group.state(kNow), kNow);
    readAndLook(s.alice, kNow);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order works"));
    // And one that waits.
    Run t;
    t.start();
    give(t.alice, t.group, about("x"), kNow);
    handOut(t.alice, kNow);
    reject(t.alice, groupJobs(t.alice).at(0), spooled(t.alice).at(0), kNow);
    t.group.draft.server = Bytes(8, 1);
    t.alice.get(t.group.state(kNow), kNow);
    readAndLook(t.alice, kNow);
    CHECK_EQ(outbox(t.alice, t.address()), std::string("order waits later"));
    tick(t.alice, kNow + kHour);
    CHECK_EQ(outbox(t.alice, t.address()), std::string("order works"));
}

// 2000 tags of others have no room for the tag of an order that was done: nothing new is said.
TEST(groups_run_full) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.limits.add = 100000;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    r.go(kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    // Ben adds somebody 2000 times and takes them out again: each add is in the next state.
    const auto x = newcomer(1000);
    std::vector<Tag> tags;
    {
        GroupStore store(*r.alice.mailbox);
        bmc::Mailbox::Batch batch(*r.alice.mailbox);
        const auto keep = [&](Cmd cmd, int64_t time) {
            auto message = said(cmd);
            message.address = x.address;
            message.keys = x.keys;
            message.id = newId();
            message.group = address;
            message.time = time * 1000;
            bmc::group::SeenStatement seen;
            seen.statement = *bmc::group::statementOf(message, person("ben").address, time);
            seen.expires = time + bmc::group::lifeOf(cmd);
            seen.chan = r.group.chanAddress();
            store.addStatement(address, message.id, seen);
            return seen.statement.tag;
        };
        for (int i = 0; i < 2000; ++i)
            tags.push_back(keep(Cmd::Add, kNow + 100 + i));
        keep(Cmd::Remove, kNow + 3000);
        batch.commit();
    }
    r.group.draft.about = "x";
    r.group.draft.list.applied = tags;
    r.group.draft.rev = newestState(r.alice, address).rev;
    const auto full = r.group.state(kNow + 4000);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        one->get(full, kNow + 4000);
    r.alice.restart();
    readAndLook(r.alice, kNow + 4000);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    CHECK(r.alice.mailbox->jobs().empty());
    CHECK(openGroup(r.alice, address).full);
    CHECK(!openGroup(r.alice, address).due);
    tick(r.alice, kNow + 4000);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
}

// A tag that the program knows nothing of stays in the states for 28 days.
TEST(groups_run_tags) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.applied = {12345};
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("day 14"), kNow + 14 * kDay);
    r.go(kNow + 14 * kDay);
    CHECK(has(newestState(r.alice, address).list.applied, 12345));
    give(r.alice, r.group, about("day 28"), kNow + 28 * kDay - 1);
    r.go(kNow + 28 * kDay - 1);
    CHECK(has(newestState(r.alice, address).list.applied, 12345));
    give(r.alice, r.group, about("after"), kNow + 28 * kDay);
    r.go(kNow + 28 * kDay);
    CHECK_EQ(newestState(r.alice, address).about, std::string("after"));
    CHECK(!has(newestState(r.alice, address).list.applied, 12345));
}

// What somebody said who was no admin then has no say when they are one.
TEST(groups_run_new_admin) {
    const EasyWork easy;
    Run r;
    r.group.letIn("eve", kDayMade);
    r.group.letIn("frank", kDayMade);
    r.group.nextChan();
    // The states have the tag of what frank is about to say, as after a time as an admin that the
    // other computer has made.
    auto removal = said(Cmd::Remove, "dave");
    removal.id = newId();
    const Tag franks = bmc::group::tagOf(person("frank").address, removal.id);
    r.group.draft.list.applied = {franks};
    Reader eve{bmc::test::tempDir(), "eve"};
    r.start();
    r.join(eve);
    goOn({&r.alice, &r.ben, &r.dave, &eve}, kNow);
    const std::string address = r.address();
    // And frank, who stays what they are.
    auto heard = said(Cmd::Remove, "dave");
    heard.id = newId();
    const Tag eves = bmc::group::tagOf(person("eve").address, heard.id);
    // Two more of eve's come first, of which the owner's program will not be able to read what it
    // has dropped: the node has one no more, and the row of the other leads to an object that no
    // chan opens, as only a damaged mailbox has it. They are about somebody who is no member.
    const auto gone = r.group.say("eve", said(Cmd::Remove, "zoe"), kNow);
    const auto elsewhere = r.group.say("eve", said(Cmd::Unban, "zoe"), kNow);
    const auto wrote = r.group.say("eve", std::move(heard), kNow);
    const auto too = r.group.say("frank", std::move(removal), kNow);
    for (Reader *one : {&r.alice, &r.ben, &r.dave, &eve})
        for (const auto &object : {gone, elsewhere, wrote, too})
            one->get(object, kNow);
    goOn({&r.alice, &r.ben, &r.dave, &eve}, kNow);
    CHECK_EQ(droppedIn(r.alice, address),
             list({"eve remove", "eve remove", "eve unban", "frank remove"}));
    forgetObject(r.alice, gone);
    damage(r.alice, "UPDATE group_dropped SET object='" + bmc::Protocol::inventoryHash(r.first) +
                        "' WHERE object='" + bmc::Protocol::inventoryHash(elsewhere) + "'");
    give(r.alice, r.group, admins({"ben", "eve"}), kNow + 10);
    for (const int64_t at : {kNow + 10, kNow + 100, kNow + 2 * kDay}) {
        goOn({&r.alice, &r.ben, &r.dave, &eve}, at);
        for (Reader *one : {&r.alice, &r.ben, &r.dave, &eve})
            CHECK_EQ(one->members(address), std::string("alice ben dave eve frank"));
    }
    CHECK_EQ(adminsOf(r.alice, address), std::string("ben eve"));
    // Nothing of frank's was read for the plan, so their tag is one the program knows nothing of.
    CHECK(has(newestState(r.alice, address).list.applied, franks));
    CHECK(has(newestState(r.alice, address).list.applied, eves)); // what could be read was heard
}

// The owner undoes what an admin has done: every program has the list of before.
TEST(groups_run_undo) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.history = true;
    Reader erin{bmc::test::tempDir(), "erin"};
    r.start();
    r.join(erin);
    const auto go = [&](int64_t now) { goOn({&r.alice, &r.ben, &r.dave, &erin}, now); };
    go(kNow);
    const std::string address = r.address();
    say(r.ben, r.group, said(Cmd::Add, "erin"), kNow * 1000);
    say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
    go(kNow);
    go(kNow + 60);
    CHECK_EQ(r.alice.members(address), std::string("alice ben erin"));
    CHECK_EQ(r.ben.members(address), std::string("alice ben erin"));
    give(r.alice, r.group, undoing("ben", kNow - 10), kNow + 100);
    go(kNow + 100);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        CHECK_EQ(one->members(address), std::string("alice ben dave"));
    CHECK(openGroup(r.dave, address).receives);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    go(kNow + 2 * kDay);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
}

// The limit of an admin's removals: what is over it waits for the owner.
TEST(groups_run_waits) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.members.erase(person("dave").address);
    const auto crowd = addCrowd(r.group, 0, 58);
    r.group.nextChan();
    r.start();
    const std::string address = r.address();
    for (int i = 0; i < 25; ++i) {
        auto removal = said(Cmd::Remove);
        removal.address = crowd[size_t(i)];
        say(r.ben, r.group, std::move(removal), (kNow * 1000) + i);
    }
    goOn({&r.alice, &r.ben}, kNow);
    CHECK_EQ(openGroup(r.alice, address).settled.list.members.size(), size_t(40));
    CHECK(openGroup(r.alice, address).due == std::optional<int64_t>(kNow + 60));
    goOn({&r.alice, &r.ben}, kNow + 60);
    CHECK_EQ(newestState(r.alice, address).list.members.size(), size_t(40));
    CHECK_EQ(newestState(r.alice, address).list.held.size(), size_t(5));
    CHECK(!openGroup(r.alice, address).due);
    const auto &shown = openGroup(r.alice, address);
    std::vector<Tag> waiting;
    for (size_t i = 0; i < shown.settled.fates.size(); ++i)
        if (shown.settled.fates[i] == Fate::Waits)
            waiting.push_back(shown.book.statements[i].statement.tag);
    CHECK_EQ(waiting.size(), size_t(5));
    give(r.alice, r.group, allowing(waiting), kNow + 100);
    CHECK_EQ(openGroup(r.alice, address).settled.list.members.size(), size_t(35));
    goOn({&r.alice, &r.ben}, kNow + 100);
    CHECK_EQ(newestState(r.alice, address).list.members.size(), size_t(35));
    CHECK_EQ(newestState(r.ben, address).list.members.size(), size_t(35));
    CHECK_EQ(openGroup(r.ben, address).settled.list.members.size(), size_t(35));
}

// The last state of a group.
TEST(groups_run_close) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    // What waits at ben's when the group closes.
    say(r.ben, r.group, chat("hi"), kNow * 1000);
    say(r.ben, r.group, said(Cmd::Add, "erin"), kNow * 1000);
    give(r.alice, r.group, closing(), kNow);
    goOn({&r.alice}, kNow);
    CHECK(newestState(r.alice, address).closed);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    CHECK(refused(r.alice, address, about("x")) == Code::State);
    r.ben.get(broadcasts(r.alice)[1], kNow);
    r.ben.read(kNow);
    tick(r.ben, kNow);
    CHECK_EQ(outbox(r.ben, address), std::string("chat failed closed; add failed closed"));
    // It is said again after 14 days, and nothing else is.
    r.alice.get(r.group.say("ben", said(Cmd::Add, "erin"), kNow + 100), kNow + 100);
    goOn({&r.alice}, kNow + 14 * kDay - 1);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    goOn({&r.alice}, kNow + 14 * kDay);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(3));
    CHECK_EQ(bodyOf(broadcasts(r.alice)[2], address), bodyOf(broadcasts(r.alice)[1], address));
    goOn({&r.alice}, kNow + 15 * kDay);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(3));

    // An order that came too late: the other computer has closed the group.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    s.group.draft.closed = true;
    s.alice.get(s.group.state(kNow), kNow);
    readAndLook(s.alice, kNow);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order failed closed"));
    CHECK(s.alice.mailbox->jobs().empty());
    CHECK(cancel(s.alice, orderRow(s.alice, s.address())));
    CHECK_EQ(outbox(s.alice, s.address()), std::string(""));

    // What such an order allows counts no more.
    Run t;
    t.group.draft.list.limits.removeMin = 0;
    t.group.draft.list.limits.removePercent = 0;
    t.start();
    const Tag removal = tagAt(t.ben, say(t.ben, t.group, said(Cmd::Remove, "dave"), kNow * 1000));
    t.go(kNow);
    give(t.alice, t.group, allowing({removal}), kNow);
    CHECK_EQ(t.alice.members(t.address()), std::string("alice ben"));
    t.group.draft.closed = true;
    t.alice.get(t.group.state(kNow + 100), kNow + 100);
    readAndLook(t.alice, kNow + 100);
    CHECK_EQ(outbox(t.alice, t.address()), std::string("order failed closed"));
    CHECK_EQ(t.alice.members(t.address()), std::string("alice ben dave"));
}

// Taking back what is in a state: while it is worked on the state is made without it, and once it
// is out nothing can be done.
TEST(groups_run_cancel) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t one = give(r.alice, r.group, named("+one"), kNow);
    const int64_t two = give(r.alice, r.group, about("two"), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; order works; state works"));
    CHECK(cancel(r.alice, one));
    CHECK_EQ(outbox(r.alice, address), std::string("order waits"));
    CHECK(r.alice.mailbox->jobs().empty());
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    r.go(kNow);
    CHECK(newestState(r.alice, address).name.empty());
    CHECK_EQ(newestState(r.alice, address).about, std::string("two"));
    CHECK(!cancel(r.alice, two)); // done

    // The only one: no state is due without it.
    const int64_t three = give(r.alice, r.group, about("three"), kNow + 10);
    readAndLook(r.alice, kNow + 10);
    CHECK(cancel(r.alice, three));
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    goOn({&r.alice}, kNow + 10);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));

    // Out: too late.
    const int64_t four = give(r.alice, r.group, about("four"), kNow + 20);
    handOut(r.alice, kNow + 20);
    CHECK(!cancel(r.alice, four));
    CHECK_EQ(outbox(r.alice, address), std::string("order done; order out; state out"));
    // Not while the vault is locked.
    r.go(kNow + 20);
    const int64_t five = give(r.alice, r.group, about("five"), kNow + 30);
    {
        Reopen reopen{r.alice};
        r.alice.vault->lock();
        CHECK(!cancel(r.alice, five));
    }
    CHECK(cancel(r.alice, five));
}

// The same for alice's own statement: the state may have it.
TEST(groups_run_cancel_said) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t removal = say(r.alice, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("remove works"));
    readAndLook(r.alice, kNow + 60);
    CHECK_EQ(outbox(r.alice, address), std::string("remove works; state works"));
    CHECK(cancel(r.alice, removal));
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    CHECK(r.alice.mailbox->jobs().empty());
    goOn({&r.alice}, kNow + 60);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(1));

    // A state that is out and was made after it was said: too late. It was made in the same second
    // here, with an order, and the statement's own object is not handed over.
    const int64_t at = kNow + 100;
    const int64_t again = say(r.alice, r.group, said(Cmd::Remove, "dave"), at * 1000);
    give(r.alice, r.group, about("x"), at);
    tick(r.alice, at);
    CHECK_EQ(outbox(r.alice, address), std::string("remove works; order works; state works"));
    r.alice.mailbox->removeJob(rowAt(r.alice, again).job);
    for (int i = 0; i < 10; ++i)
        deliver(r.alice, at);
    CHECK(rowAt(r.alice, again).state == GroupOut::State::Works);
    CHECK(!cancel(r.alice, again));
    CHECK_EQ(rowsOf(r.alice, address).size(), size_t(3));

    // A state that was made before it was said does not have it.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    handOut(s.alice, kNow);
    const int64_t later = say(s.alice, s.group, said(Cmd::Remove, "dave"), (kNow + 1) * 1000);
    CHECK(cancel(s.alice, later));
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order out; state out"));
}

// The computer sleeps for two days with a state that is ready: it is made anew.
TEST(groups_run_long_sleep) {
    const EasyWork easy;
    Run r;
    r.start();
    give(r.alice, r.group, about("x"), kNow);
    makeReady(r.alice, kNow);
    const std::string job = groupJobs(r.alice).at(0).id;
    tick(r.alice, kNow + kDay - 1);
    CHECK_EQ(groupJobs(r.alice).at(0).id, job);
    goOn({&r.alice}, kNow + 2 * kDay);
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    CHECK_EQ(expiryOf(broadcasts(r.alice)[1]), kNow + 30 * kDay);
    CHECK_EQ(newestState(r.alice, r.address()).about, std::string("x"));

    // A day old, and no more: one more second and it is made anew, and so when the clock has gone
    // back three hours.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    makeReady(s.alice, kNow);
    const std::string first = groupJobs(s.alice).at(0).id;
    tick(s.alice, kNow - 3 * kHour + 1);
    CHECK_EQ(groupJobs(s.alice).at(0).id, first);
    tick(s.alice, kNow - 3 * kHour);
    CHECK(groupJobs(s.alice).at(0).id != first);
    const std::string second = groupJobs(s.alice).at(0).id;
    tick(s.alice, kNow - 3 * kHour + kDay);
    CHECK(groupJobs(s.alice).at(0).id != second);
    // A job that has expired is made anew too.
    const std::string third = groupJobs(s.alice).at(0).id;
    s.alice.mailbox->removeJob(third);
    s.alice.restart();
    tick(s.alice, kNow - 3 * kHour + kDay);
    CHECK_EQ(groupJobs(s.alice).size(), size_t(1));

    // Another look in between, as after a restart: the row stays, `due` is the time that has
    // passed, and only time has to pass until the row is a day old.
    Run t;
    t.start();
    give(t.alice, t.group, about("x"), kNow);
    makeReady(t.alice, kNow);
    const std::string young = groupJobs(t.alice).at(0).id;
    t.alice.client->groups().forget();
    tick(t.alice, kNow + kHour);
    CHECK_EQ(groupJobs(t.alice).at(0).id, young);
    CHECK(openGroup(t.alice, t.address()).due == std::optional<int64_t>(kNow));
    tick(t.alice, kNow + kDay);
    CHECK(groupJobs(t.alice).at(0).id != young);
}

// The largest group: a state goes out all the same.
TEST(groups_run_big) {
    const EasyWork easy;
    Reader alice{bmc::test::tempDir(), "alice"};
    HandmadeGroup group{"alice", "Everybody", Kind::Public, kCreated};
    const auto crowd = addCrowd(group, 0, 999);
    group.draft.list.admins.assign(crowd.begin(), crowd.begin() + 10);
    for (int i = 0; i < 500; ++i)
        group.draft.list.banned->emplace(newcomer(2000 + i).address, group.owner.address);
    for (Tag tag = 1; tag <= 2000; ++tag)
        group.draft.list.applied.push_back(tag);
    for (Tag tag = 1; tag <= 1000; ++tag)
        group.draft.list.held.push_back(100000 + tag);
    CHECK(opensAt(alice, group, kNow));
    alice.get(group.state(kCreated + kHour), kCreated + kHour);
    goOn({&alice}, kNow);
    give(alice, group, about("x"), kNow);
    readAndLook(alice, kNow);
    CHECK(openGroup(alice, group.address()).full); // one of the 2000 gives way
    goOn({&alice}, kNow);
    const auto &state = newestState(alice, group.address());
    CHECK_EQ(state.about, std::string("x"));
    CHECK_EQ(state.list.members.size(), size_t(1000));
    CHECK_EQ(state.list.applied.size(), size_t(2000));
    CHECK_EQ(state.list.held.size(), size_t(1000));
    CHECK_EQ(state.list.banned->size(), size_t(500));
    CHECK_EQ(outbox(alice, group.address()), std::string("order done"));
}

// An order that no program can read, as only a damaged mailbox has it.
TEST(groups_run_damaged) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t broken = give(r.alice, r.group, about("broken"), kNow);
    auto row = rowAt(r.alice, broken);
    row.body = "junk";
    setRow(r.alice, row);
    give(r.alice, r.group, about("fine"), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order failed gone; order works; state works"));
    r.go(kNow);
    CHECK_EQ(newestState(r.alice, address).about, std::string("fine"));
    CHECK_EQ(outbox(r.alice, address), std::string("order failed gone; order done"));
    CHECK(cancel(r.alice, broken));
}

// A state that cannot be made, as only a damaged mailbox gives it, waits an hour and stops nothing
// else.
TEST(groups_run_unmakeable) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    // Somebody whom ben has added with a key that is none.
    const auto x = newcomer(1000);
    Tag bad = 0;
    {
        auto message = said(Cmd::Add);
        message.address = x.address;
        message.keys = x.keys;
        message.id = newId();
        message.group = address;
        message.time = (kNow - 100) * 1000;
        bmc::group::SeenStatement seen;
        seen.statement = *bmc::group::statementOf(message, person("ben").address, kNow - 100);
        seen.statement.key = Bytes(5, 1);
        seen.expires = kNow - 100 + bmc::group::lifeOf(Cmd::Add);
        seen.chan = r.group.chanAddress();
        bad = seen.statement.tag;
        GroupStore(*r.alice.mailbox).addStatement(address, message.id, seen);
    }
    r.alice.restart();
    // Another group of alice's in the same mailbox has its state all the same.
    const std::string other = create(r.alice, "Other");
    give(r.alice, r.group, about("x"), kNow);
    goOn({&r.alice}, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits later; state waits later"));
    CHECK_EQ(rowsOf(r.alice, address).back().next, kNow + kHour);
    CHECK_EQ(newestState(r.alice, other).rev, int64_t(1));
    CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
    tick(r.alice, kNow + kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits later; state waits later"));
    CHECK_EQ(rowsOf(r.alice, address).back().next, kNow + 2 * kHour);
    CHECK_EQ(rowsOf(r.alice, address).front().next, kNow + 2 * kHour); // the order's too
    // The owner refuses the word, and the state can be made.
    give(r.alice, r.group, refusing({bad}), kNow + 2 * kHour);
    goOn({&r.alice}, kNow + 2 * kHour);
    CHECK_EQ(newestState(r.alice, address).about, std::string("x"));
    CHECK(!newestState(r.alice, address).list.members.count(x.address));
}

// Without the identity there are no keys of the coordinator: the state that was worked on goes, and
// comes back with it.
TEST(groups_run_without_identity) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    readAndLook(r.alice, kNow);
    {
        Without without(r.alice, "alice");
        tick(r.alice, kNow);
        CHECK_EQ(outbox(r.alice, address), std::string("order waits network"));
        CHECK(r.alice.mailbox->jobs().empty());
        CHECK(!openGroup(r.alice, address).due);
    }
    tick(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    r.go(kNow);
    CHECK_EQ(newestState(r.alice, address).about, std::string("x"));
    // One that is out goes too, and its job with it, and one that waits.
    for (const bool waits : {false, true}) {
        Run s;
        s.start();
        give(s.alice, s.group, about("x"), kNow);
        handOut(s.alice, kNow);
        if (waits)
            reject(s.alice, groupJobs(s.alice).at(0), spooled(s.alice).at(0), kNow);
        Without without(s.alice, "alice");
        tick(s.alice, kNow);
        CHECK_EQ(outbox(s.alice, s.address()), std::string("order waits network"));
        CHECK(s.alice.mailbox->jobs().empty());
    }

    // The time of what is still to come goes with the keys, also where nothing waits here.
    {
        Run u;
        u.start();
        say(u.ben, u.group, said(Cmd::Add, "erin"), kNow * 1000);
        goOn({&u.alice, &u.ben}, kNow);
        CHECK(openGroup(u.alice, u.address()).due.has_value());
        Without without(u.alice, "alice");
        tick(u.alice, kNow);
        CHECK(!openGroup(u.alice, u.address()).due);
    }
}

// A state is one of the ten objects that a tick makes.
TEST(groups_run_budget) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    for (int i = 0; i < 10; ++i)
        say(r.alice, r.group, chat("m" + std::to_string(i)), (kNow * 1000) + i);
    give(r.alice, r.group, about("x"), kNow);
    r.alice.client->step(kNow, false);
    CHECK(outbox(r.alice, address).ends_with("order waits network"));
    tick(r.alice, kNow);
    CHECK_EQ(groupJobs(r.alice).size(), size_t(10));
    CHECK(outbox(r.alice, address).ends_with("order waits"));
    tick(r.alice, kNow);
    CHECK_EQ(groupJobs(r.alice).size(), size_t(11));
    CHECK(outbox(r.alice, address).ends_with("order works; state works"));
}

// A call that cannot write all that belongs together writes none of it, and memory follows.
TEST(groups_run_batches) {
    const EasyWork easy;
    const std::string order = std::to_string(int(Cmd::Order));
    const std::string removal = std::to_string(int(Cmd::Remove));
    const auto failOn = [](Reader &reader, const std::string &when) {
        damage(reader,
               "CREATE TRIGGER full BEFORE " + when + " BEGIN SELECT RAISE(ABORT, 'full'); END");
    };
    const auto mend = [](Reader &reader) { damage(reader, "DROP TRIGGER full"); };
    // create(): the group and the order that asks for its first state.
    {
        Reader alice{bmc::test::tempDir(), "alice"};
        failOn(alice, "INSERT ON group_outbox");
        CHECK_THROWS(create(alice, "Yosemite"));
        CHECK(GroupStore(*alice.mailbox).groups().empty());
        mend(alice);
        const std::string address = create(alice, "Yosemite");
        CHECK_EQ(outbox(alice, address), std::string("order waits"));
    }
    Run r;
    r.group.draft.list.limits.removeMin = 0;
    r.group.draft.list.limits.removePercent = 0;
    r.start();
    const std::string address = r.address();
    const Tag waits = tagAt(r.ben, say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000));
    r.go(kNow);
    // send(): an answer and its lines.
    failOn(r.alice, "INSERT ON group_lines");
    CHECK_THROWS(give(r.alice, r.group, allowing({waits}), kNow));
    CHECK_EQ(outbox(r.alice, address), std::string(""));
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    mend(r.alice);
    const int64_t row = give(r.alice, r.group, allowing({waits}), kNow);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    // cancel() of it: the order, the state with it and the lines.
    tick(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    failOn(r.alice, "INSERT ON group_lines");
    CHECK_THROWS(cancel(r.alice, row));
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(groupJobs(r.alice).size(), size_t(1));
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    mend(r.alice);
    // handedOver(): the state and the orders with it.
    failOn(r.alice, "UPDATE ON group_outbox WHEN NEW.cmd=" + order);
    CHECK_THROWS(handOut(r.alice, kNow));
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    mend(r.alice);
    handOut(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    // cancel() of a statement: it, and the state that may have it.
    r.go(kNow);
    const int64_t at = kNow + 100;
    const int64_t mine = say(r.alice, r.group, said(Cmd::Remove, "ben"), at * 1000);
    give(r.alice, r.group, about("x"), at);
    tick(r.alice, at);
    const std::string held = outbox(r.alice, address);
    const size_t jobs = groupJobs(r.alice).size();
    failOn(r.alice, "DELETE ON group_outbox WHEN OLD.cmd=" + removal);
    CHECK_THROWS(cancel(r.alice, mine));
    CHECK_EQ(outbox(r.alice, address), held);
    CHECK_EQ(groupJobs(r.alice).size(), jobs);
    mend(r.alice);
    CHECK(cancel(r.alice, mine));
}

// A state that cannot be said again is not one that says something new.
TEST(groups_run_repeat_unmakeable) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t again = kCreated + kHour + 14 * kDay;
    damage(r.alice, "UPDATE group_states SET object=X'00'");
    tick(r.alice, again);
    CHECK_EQ(outbox(r.alice, address), std::string("state waits later"));
    tick(r.alice, again - 1); // the clock has gone back: another look
    CHECK_EQ(outbox(r.alice, address), std::string("state waits later"));
    CHECK(!openGroup(r.alice, address).due);
}

// Only a damaged mailbox has two rows of states: all but the first go, with their jobs.
TEST(groups_run_two_states) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    readAndLook(r.alice, kNow);
    auto second = rowsOf(r.alice, address).at(1);
    CHECK(!second.cmd);
    second.job.clear();
    GroupStore(*r.alice.mailbox).addOut(second);
    r.alice.client->groups().forget();
    tick(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
    CHECK_EQ(groupJobs(r.alice).size(), size_t(1));
}

// A clock that has gone back more than three hours since a state went out: the state is lost, and
// made anew.
TEST(groups_run_out_ahead) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    handOut(r.alice, kNow);
    tick(r.alice, kNow - 3 * kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    tick(r.alice, kNow - 3 * kHour - 1);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; state works"));
}

// An order to make a public group private is not carried out when more than 200 would be in it.
TEST(groups_run_crowd) {
    const EasyWork easy;
    HandmadeGroup big{"alice", "Big", Kind::Public, kCreated};
    addCrowd(big, 0, 199);
    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(alice, big, kNow));
    alice.get(big.state(kCreated + kHour), kCreated + kHour);
    alice.readAll(kNow);
    // 200 are in it, and they count whether their keys are known or not.
    give(alice, big, kindOf(Kind::Private), kNow);
    // The other computer has let one more in meanwhile.
    big.letIn("erin", kDayMade);
    alice.get(big.state(kNow), kNow);
    readAndLook(alice, kNow);
    CHECK_EQ(outbox(alice, big.address()), std::string("order failed crowd"));
    CHECK(alice.mailbox->jobs().empty());
    // It stays failed when there is room again.
    big.draft.list.members.erase(newcomer(0).address);
    alice.get(big.state(kNow + 1), kNow + 1);
    readAndLook(alice, kNow + 1);
    CHECK_EQ(outbox(alice, big.address()), std::string("order failed crowd"));
    CHECK(alice.mailbox->jobs().empty());

    // Another order that waits with it is carried out all the same.
    HandmadeGroup more{"alice", "Bigger", Kind::Public, kCreated};
    addCrowd(more, 0, 199);
    Reader again{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(again, more, kNow));
    again.get(more.state(kCreated + kHour), kCreated + kHour);
    again.readAll(kNow);
    give(again, more, kindOf(Kind::Private), kNow);
    give(again, more, about("x"), kNow);
    more.letIn("erin", kDayMade);
    again.get(more.state(kNow), kNow);
    readAndLook(again, kNow);
    CHECK_EQ(outbox(again, more.address()),
             std::string("order failed crowd; order works; state works"));
}

// What an order that does not fit allows counts no more either.
TEST(groups_run_crowd_answers) {
    const EasyWork easy;
    HandmadeGroup big{"alice", "Big", Kind::Public, kCreated};
    const auto crowd = addCrowd(big, 0, 198);
    big.letIn("ben", kDayMade);
    big.draft.list.admins = {person("ben").address};
    big.draft.list.limits.removeMin = 0;
    big.draft.list.limits.removePercent = 0;
    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opensAt(alice, big, kNow));
    alice.get(big.state(kCreated + kHour), kCreated + kHour);
    auto removal = said(Cmd::Remove);
    removal.address = crowd[1];
    removal.id = newId();
    const Tag tag = bmc::group::tagOf(person("ben").address, removal.id);
    alice.get(big.say("ben", std::move(removal), kNow - 100), kNow - 100);
    alice.readAll(kNow);
    GroupStore store(*alice.mailbox);
    for (int i = 0; i < 198; ++i)
        store.setKey(big.address(), newcomer(i).address, newcomer(i).keys.encryption);
    for (const char *name : {"ben", "erin", "frank"})
        store.setKey(big.address(), person(name).address,
                     bmc::group::publicKeys(person(name)).encryption);
    const auto members = [&] {
        return openGroup(alice, big.address()).settled.list.members.size();
    };
    CHECK_EQ(members(), size_t(200)); // the removal waits for the owner's word
    auto wishes = kindOf(Kind::Private);
    wishes.allow = {tag};
    give(alice, big, wishes, kNow);
    CHECK_EQ(members(), size_t(199));
    big.letIn("erin", kDayMade);
    big.letIn("frank", kDayMade);
    alice.get(big.state(kNow), kNow);
    readAndLook(alice, kNow);
    CHECK_EQ(outbox(alice, big.address()), std::string("order failed crowd"));
    CHECK_EQ(members(), size_t(202));
}

// A newer state that this program cannot open: nothing is made on top of the one before it.
TEST(groups_run_unlisted) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    give(r.alice, r.group, about("x"), kNow);
    r.group.draft.list.members.at(r.alice.me).key =
        bmc::group::publicKeys(person("carol")).encryption;
    r.alice.get(r.group.state(kNow), kNow);
    readAndLook(r.alice, kNow);
    CHECK(!openGroup(r.alice, address).receives);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits network"));
    CHECK(r.alice.mailbox->jobs().empty());
}

// The time of an order is the P of the state that was made with it last, also where the order works
// already when that state is made: after another order, after a state of the other computer, when
// the job is gone, and after a day of sleep.
TEST(groups_run_order_time) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string address = r.address();
    const int64_t row = give(r.alice, r.group, about("x"), kNow);
    const auto time = [&] { return rowAt(r.alice, row).time; };
    readAndLook(r.alice, kNow);
    CHECK_EQ(time(), kNow * 1000);
    give(r.alice, r.group, named("+two"), kNow + 10);
    readAndLook(r.alice, kNow + 10);
    CHECK_EQ(time(), (kNow + 10) * 1000);
    r.group.draft.about = "theirs";
    r.alice.get(r.group.state(kNow + 20), kNow + 20);
    readAndLook(r.alice, kNow + 20);
    CHECK_EQ(time(), (kNow + 20) * 1000);
    r.alice.mailbox->removeJob(groupJobs(r.alice).at(0).id);
    r.alice.restart();
    tick(r.alice, kNow + 30);
    CHECK_EQ(time(), (kNow + 30) * 1000);
    tick(r.alice, kNow + 30 + kDay);
    CHECK_EQ(time(), (kNow + 30 + kDay) * 1000);
    CHECK_EQ(outbox(r.alice, address), std::string("order works; order works; state works"));
}

// The two days count from when the order was given, also for a done one that another state has not
// taken up: one that was given three days before the state that carried it out is lost at once to a
// state of the other computer that was made at the same time, and the outbox says so. One that was
// given a day before that is carried out on top.
TEST(groups_run_order_lost) {
    const EasyWork easy;
    for (const int64_t before : {3 * kDay, kDay}) {
        Run r;
        r.group.draft.list.admins.clear();
        r.start();
        const std::string address = r.address();
        const int64_t made = kNow + 3 * kDay;
        give(r.alice, r.group, admins({"ben"}), made - before);
        readAndLook(r.alice, made - before); // a state is worked on, and then the computer sleeps
        r.go(made);
        CHECK_EQ(adminsOf(r.alice, address), std::string("ben"));
        r.group.draft.rev = newestState(r.alice, address).rev;
        const auto won = r.group.state(made + 30);
        for (Reader *one : {&r.alice, &r.ben, &r.dave})
            one->get(won, made + 30);
        r.go(made + 60);
        const bool again = before == kDay;
        CHECK_EQ(adminsOf(r.alice, address), std::string(again ? "ben" : ""));
        CHECK_EQ(adminsOf(r.ben, address), std::string(again ? "ben" : ""));
        CHECK_EQ(outbox(r.alice, address), std::string(again ? "order done" : "order failed lost"));
    }
}

// An undo reaches to the time of the state that carried it out: a removal that the admin has made
// before that state, and that arrives only after it, is undone too.
TEST(groups_run_order_undo_late) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.history = true;
    r.group.letIn("erin", kDayMade);
    r.group.nextChan();
    r.start();
    const std::string address = r.address();
    say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000);
    r.go(kNow);
    r.go(kNow + 60);
    CHECK_EQ(r.alice.members(address), std::string("alice ben erin"));
    give(r.alice, r.group, undoing("ben", kNow - 10), kNow + 100);
    readAndLook(r.alice, kNow + 100); // a state is worked on, and then the computer sleeps
    const int64_t made = kNow + 3 * kDay;
    r.go(made);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave erin"));
    // Ben had removed erin a day after the order, offline, and it goes out only now.
    const auto late = r.group.say("ben", said(Cmd::Remove, "erin"), kNow + kDay);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        one->get(late, made + 100);
    r.go(made + 200);
    r.go(made + 2 * kDay);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave erin"));
    CHECK_EQ(r.dave.members(address), std::string("alice ben dave erin"));
}

// While the newest P lies three hours ahead or more, one of two clocks is wrong, and no order is
// old by it: it waits like everything else.
TEST(groups_run_order_old_ahead) {
    const EasyWork easy;
    Run r;
    r.start();
    r.alice.get(r.group.state(kNow + 40 * kDay), kNow);
    readAndLook(r.alice, kNow);
    give(r.alice, r.group, about("x"), kNow);
    readAndLook(r.alice, kNow);
    CHECK_EQ(outbox(r.alice, r.address()), std::string("order waits network"));
    // The same three hours ahead, and a second less, with an order of two days ago.
    Run s;
    s.start();
    give(s.alice, s.group, about("x"), kNow);
    s.alice.client->step(kNow, false);
    const int64_t later = kNow + 2 * kDay;
    s.alice.get(s.group.state(later + 3 * kHour), later);
    readAndLook(s.alice, later);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order waits network"));
    tick(s.alice, later + 1);
    CHECK_EQ(outbox(s.alice, s.address()), std::string("order failed old"));
}

// Stopped after every single step of an order's way: every order is carried out once.
TEST(groups_run_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) {
        Run r;
        r.start();
        const std::string address = r.address();
        int64_t now = kNow;
        const auto stop = [&] {
            r.alice.restart();
            now += off;
        };
        const int64_t first = give(r.alice, r.group, about("first"), now);
        const Tag one = tagAt(r.alice, first);
        stop(); // 0: given
        readAndLook(r.alice, now);
        stop(); // 1: the object is made
        const int64_t second = give(r.alice, r.group, named("+two"), now);
        const Tag two = tagAt(r.alice, second);
        readAndLook(r.alice, now);
        stop(); // 2: made anew with both
        deliver(r.alice, now, false);
        deliver(r.alice, now, false);
        deliver(r.alice, now, false);
        stop(); // 3: its proof of work has ended
        readAndLook(r.alice, now);
        if (const auto jobs = groupJobs(r.alice);
            !jobs.empty() && jobs[0].state == "ready" &&
            r.alice.client->groups().mayGo(*r.alice.mailbox, jobs[0], now))
            r.alice.client->groups().handedOver(*r.alice.mailbox, jobs[0], now);
        stop(); // 4: the rows say that it is out, and there is no file
        readAndLook(r.alice, now);
        deliver(r.alice, now);
        stop(); // 5: the file is there
        pass({&r.alice, &r.ben, &r.dave}, now);
        stop(); // 6: the node has offered it
        readAndLook(r.alice, now);
        stop(); // 7: it has come back
        r.go(now);
        CHECK_EQ(outbox(r.alice, address), std::string("order done; order done"));
        CHECK_EQ(broadcasts(r.alice).size(), size_t(2));
        const auto &state = newestState(r.alice, address);
        CHECK_EQ(state.rev, int64_t(2));
        CHECK_EQ(state.about, std::string("first"));
        CHECK_EQ(state.name, std::string("+two"));
        CHECK(has(state.list.applied, one));
        CHECK(has(state.list.applied, two));
        CHECK_EQ(newestState(r.ben, address).name, std::string("+two"));
    }
}

// --- an admin who picks the times and the ids, and the owner's answers
// ------------------------------

namespace {
// A removal of this address, made at `timeMs` where that is not 0, and with this id where it has
// one.
bmc::group::Message removing(const std::string &address, int64_t timeMs = 0, const Bytes &id = {}) {
    auto message = said(Cmd::Remove);
    message.address = address;
    message.time = timeMs;
    message.id = id;
    return message;
}
// alice, ben as an admin and a crowd, in a private group that alice's program runs.
struct Crowd {
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    std::vector<std::string> crowd;
    explicit Crowd(int count) {
        group.letIn("ben", kDayMade);
        group.draft.list.admins = {person("ben").address};
        crowd = addCrowd(group, 0, count);
        group.nextChan();
        CHECK(opensAt(alice, group, kNow));
        alice.get(group.state(kCreated + kHour), kCreated + kHour);
        goOn({&alice}, kNow);
    }
    // The keys of the chan that the newest state of alice's program has made.
    bmc::Identity chanNow() {
        const auto &state = newestState(alice, group.address());
        std::vector<std::string> members;
        for (const auto &[person, member] : state.list.members)
            members.push_back(person);
        return bmc::group::privateChan(group.coordinator, state.created, state.number, members);
    }
    size_t inState() {
        return newestState(alice, group.address()).list.members.size();
    }
};
} // namespace

// Words that are dated back give an admin no more room: what a state has taken in keeps its place
// in the limits of the day on which it came, however old it has grown, and is remembered while that
// day lasts. Nine rounds of 20 within 18 minutes, each a few seconds inside the 28 days before the
// P that is the newest then; the limit is 20 a day. The second time, that P is ten days old when
// the first words come, so that the next P makes them 38 days older than itself.
TEST(groups_run_limit_dated_back) {
    const EasyWork easy;
    for (const int64_t start : {kNow + 10, kCreated + kHour + 10 * kDay}) {
        Crowd c(190);
        int64_t now = start;
        for (int round = 0; round < 9; ++round, now += 120) {
            const auto chan = c.chanNow();
            const int64_t p =
                bmc::group::currentOf(openGroup(c.alice, c.group.address()).book).last;
            std::vector<Bytes> objects;
            for (int i = 0; i < 20; ++i)
                objects.push_back(c.group.send(
                    person("ben"), chan,
                    removing(c.crowd[size_t(round * 20 + i)], (p - 28 * kDay + 5) * 1000 + i),
                    now));
            c.alice.get(objects, now);
            goOn({&c.alice}, now);
            goOn({&c.alice}, now + 60);
        }
        CHECK_EQ(openGroup(c.alice, c.group.address()).settled.list.members.size(), size_t(172));
    }
}

// An undo still finds a removal that was dated back 24 days, twenty days after it came: it is
// remembered for 35 days from its arrival, whatever its time says.
TEST(groups_run_undo_dated_back) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.history = true;
    r.start();
    const std::string address = r.address();
    for (int day = 1; day <= 5; ++day)
        r.go(kNow + day * kDay);
    const int64_t today = kNow + 5 * kDay;
    const Bytes object =
        r.group.say("ben", removing(person("dave").address, (today - 24 * kDay) * 1000), today);
    for (Reader *one : {&r.alice, &r.ben, &r.dave})
        one->get(object, today);
    r.go(today);
    r.go(today + 60);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    for (int day = 1; day <= 20; ++day)
        r.go(today + day * kDay);
    const int64_t then = today + 20 * kDay + 100;
    give(r.alice, r.group, undoing("ben", then - 60 * kDay), then);
    r.go(then);
    r.go(then + kDay);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
}

// Words that have waited until they were too old give no room: they arrived before what a state has
// taken in since, and with their places one more could go out. The limits are 2 in and 2 out a day,
// and everything arrives on one day.
TEST(groups_run_limit_waited) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.history = true;
    r.group.draft.list.limits.add = 2;
    r.group.draft.list.limits.removeMin = 2;
    r.group.draft.list.limits.removePercent = 0;
    for (const char *name : {"erin", "frank"})
        r.group.letIn(name, kDayMade);
    r.group.nextChan();
    r.start();
    const std::string address = r.address();
    const Bytes id = bmc::bytesOf("SAME-ID!");
    const auto heard = [&](bmc::group::Message message, int64_t now) {
        r.alice.get(r.group.say("ben", std::move(message), now), now);
        goOn({&r.alice}, now);
    };
    // Three strangers with one id: one of them waits, and the next state holds the id.
    int part = 0;
    for (const char *name : {"gina", "henry", "ivan"}) {
        auto add = said(Cmd::Add, name);
        add.id = id;
        add.time = (kNow + 100) * 1000 + part++;
        heard(std::move(add), kNow + 100);
    }
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave erin frank gina henry"));
    give(r.alice, r.group, about("x"), kNow + 110);
    goOn({&r.alice}, kNow + 110);
    CHECK(
        has(newestState(r.alice, address).list.held, bmc::group::tagOf(person("ben").address, id)));
    // dave, with that id and a time a few seconds inside the 28 days before the P of that state: it
    // waits, as the state holds the id.
    heard(removing(person("dave").address, (kNow + 110 - 28 * kDay + 5) * 1000, id), kNow + 120);
    // erin and frank, with ids of their own, go: a state follows that makes the word about dave too
    // old.
    heard(removing(person("erin").address), kNow + 130);
    heard(removing(person("frank").address), kNow + 130);
    goOn({&r.alice}, kNow + 190);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave gina henry"));
    // And dave, with the time of now: the two places of the day are taken by those that have gone.
    heard(removing(person("dave").address), kNow + 200);
    goOn({&r.alice}, kNow + 260);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave gina henry"));
}

// An `allow` is for what had arrived when it was given. One of ben's removals goes over the limit,
// and alice allows it. Then ben says its id again about 30 others, on the same day and twenty days
// later.
TEST(groups_run_allow_same_id) {
    const EasyWork easy;
    Crowd c(58);
    const Bytes id = bmc::bytesOf("SAME-ID!");
    std::vector<Bytes> objects;
    for (int i = 0; i < 20; ++i)
        objects.push_back(c.group.say("ben", removing(c.crowd[size_t(i)]), kNow));
    objects.push_back(c.group.say("ben", removing(c.crowd[20], 0, id), kNow + 1));
    c.alice.get(objects, kNow + 1);
    goOn({&c.alice}, kNow + 1);
    goOn({&c.alice}, kNow + 61);
    CHECK_EQ(c.inState(), size_t(40));
    give(c.alice, c.group, allowing({bmc::group::tagOf(person("ben").address, id)}), kNow + 100);
    goOn({&c.alice}, kNow + 100);
    CHECK_EQ(c.inState(), size_t(39));
    const auto about30 = [&](int from, int64_t now) {
        const auto chan = c.chanNow();
        objects.clear();
        for (int i = from; i < from + 30; ++i)
            objects.push_back(
                c.group.send(person("ben"), chan, removing(c.crowd[size_t(i)], 0, id), now));
        c.alice.get(objects, now);
        goOn({&c.alice}, now);
        goOn({&c.alice}, now + 60);
    };
    about30(21, kNow + 200);
    CHECK_EQ(c.inState(), size_t(39));
    // Twenty days later, on a day of its own, the day's limit lets 20 through and no more.
    about30(28, kNow + 20 * kDay);
    CHECK_EQ(c.inState(), size_t(19));
}

// --- an order that another computer has overtaken ------------------------------------------------

namespace {
struct Overtaken {
    bmc::group::List list;     // of the newest state at the end
    std::string about, outbox; // and what the first computer's outbox says
};
// The owner's two computers: `order` waits on the first, which is off, while the second carries out
// `other`, `wait` later. Then the first is back and hears that before anything else.
Overtaken overtaken(const Order &order, const Order &other, int64_t wait) {
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, laptop{bmc::test::tempDir(), "alice"};
    group.letIn("carol", kDayMade);
    admit(group, {});
    const Bytes first = group.state(kCreated + kHour);
    for (Reader *one : {&alice, &laptop}) {
        CHECK(opensAt(*one, group, kNow));
        one->get(first, kCreated + kHour);
    }
    goOn({&alice, &laptop}, kNow);
    give(alice, group, order, kNow + 10);
    give(laptop, group, other, kNow + wait);
    goOn({&laptop}, kNow + wait);
    alice.get(broadcasts(laptop), kNow + wait + kDay);
    goOn({&alice, &laptop}, kNow + wait + kDay);
    const auto &state = newestState(laptop, group.address());
    return {state.list, state.about, outbox(alice, group.address())};
}
} // namespace

// An order that has waited while the owner decided otherwise on the other computer takes nothing
// back: an admin who was dismissed there stays dismissed.
TEST(groups_run_order_overtaken) {
    const EasyWork easy;
    const auto end = overtaken(admins({"ben", "carol"}), admins({}), 5 * kDay);
    CHECK(end.list.admins.empty());
    CHECK_EQ(end.outbox, std::string("order failed old"));
}

// Nothing of the private time goes into a public state. An order that was written while the group
// was private, and names no kind, fails when the group is public now.
TEST(groups_run_order_public) {
    const EasyWork easy;
    const auto text = overtaken(about("we meet at 12 Elm Street"), kindOf(Kind::Public), kDay);
    CHECK(text.list.kind == Kind::Public);
    CHECK_EQ(text.about, std::string(""));
    CHECK_EQ(text.outbox, std::string("order failed public"));
    const auto name = overtaken(named("+elm"), kindOf(Kind::Public), kDay);
    CHECK_EQ(name.outbox, std::string("order failed public"));
    // One that makes the group public itself says what is for everybody.
    Order both = about("walls and falls");
    both.kind = Kind::Public;
    const auto meant = overtaken(both, kindOf(Kind::Public), kDay);
    CHECK_EQ(meant.about, std::string("walls and falls"));
    CHECK_EQ(meant.outbox, std::string("order done"));
    Order fewer;
    fewer.limits = bmc::group::Limits();
    fewer.limits->add = 3;
    const auto other = overtaken(fewer, kindOf(Kind::Public), kDay);
    CHECK_EQ(other.list.limits.add, int64_t(3));
    CHECK_EQ(other.outbox, std::string("order done"));
}

// An answer counts at home at once. When its order fails as old, whoever it had put out is on the
// list again in the same look, and a line says so.
TEST(groups_run_order_allow_old) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.limits.removeMin = 0;
    r.group.draft.list.limits.removePercent = 0;
    r.start();
    const std::string address = r.address();
    const Tag removal = tagAt(r.ben, say(r.ben, r.group, said(Cmd::Remove, "dave"), kNow * 1000));
    r.go(kNow);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    give(r.alice, r.group, allowing({removal}), kNow);
    r.alice.client->step(kNow, false);
    CHECK_EQ(r.alice.members(address), std::string("alice ben"));
    const std::string before = linesAt(r.alice, address);
    const int64_t published = kNow + 2 * kDay + 1;
    r.alice.get(r.group.state(published), published);
    readAndLook(r.alice, published);
    CHECK_EQ(outbox(r.alice, address), std::string("order failed old; state works"));
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    CHECK_EQ(linesAt(r.alice, address), before + "; added dave by alice 172801");
}

// An answer is for what had arrived when it was given, also once a state has taken it up, which can
// be a while later.
TEST(groups_run_allow_carried_later) {
    const EasyWork easy;
    Crowd c(58);
    const Bytes id = bmc::bytesOf("SAME-ID!");
    std::vector<Bytes> objects;
    for (int i = 0; i < 20; ++i)
        objects.push_back(c.group.say("ben", removing(c.crowd[size_t(i)]), kNow));
    objects.push_back(c.group.say("ben", removing(c.crowd[20], 0, id), kNow + 1));
    c.alice.get(objects, kNow + 1);
    goOn({&c.alice}, kNow + 1);
    goOn({&c.alice}, kNow + 61);
    CHECK_EQ(c.inState(), size_t(40));
    give(c.alice, c.group, allowing({bmc::group::tagOf(person("ben").address, id)}), kNow + 100);
    // ben says 30 more with that id, and they are here before a state carries the answer out.
    const auto chan = c.chanNow();
    objects.clear();
    for (int i = 21; i < 51; ++i)
        objects.push_back(
            c.group.send(person("ben"), chan, removing(c.crowd[size_t(i)], 0, id), kNow + 200));
    c.alice.get(objects, kNow + 200);
    for (const int64_t at : {kNow + 200, kNow + 260, kNow + 320}) {
        goOn({&c.alice}, at);
        CHECK_EQ(c.inState(), size_t(39));
    }
}

namespace {

// ben is over his limit with one id, and his clock is almost 3 hours ahead: alice's answer to a
// statement of ben is dated after it, and so is all that alice says next. At kNow + 300 she allows
// the id, and no state has that order yet.
void allowDatedAhead(Crowd &c, const Bytes &id) {
    std::vector<Bytes> objects;
    for (int i = 0; i < 20; ++i)
        objects.push_back(c.group.say("ben", removing(c.crowd[size_t(i)]), kNow));
    objects.push_back(c.group.say("ben", removing(c.crowd[20], 0, id), kNow + 1));
    auto add = said(Cmd::Add, "gina");
    add.time = (kNow + 100 + 170 * 60) * 1000;
    objects.push_back(c.group.say("ben", std::move(add), kNow + 100));
    c.alice.get(objects, kNow + 100);
    goOn({&c.alice}, kNow + 100);
    goOn({&c.alice}, kNow + 161);
    CHECK_EQ(c.inState(), size_t(41));
    say(c.alice, c.group, said(Cmd::Ban, "gina"), (kNow + 200) * 1000);
    goOn({&c.alice}, kNow + 200);
    goOn({&c.alice}, kNow + 260);
    CHECK_EQ(c.inState(), size_t(40));
    const int64_t row = give(c.alice, c.group,
                             allowing({bmc::group::tagOf(person("ben").address, id)}), kNow + 300);
    CHECK(bmc::group::readMessage(rowAt(c.alice, row).body)->time > (kNow + 2 * kHour) * 1000);
}

// ben says 30 more with that id, and they are with alice at `now`.
void sayMore(Crowd &c, const Bytes &id, int64_t now) {
    const auto chan = c.chanNow();
    std::vector<Bytes> objects;
    for (int i = 21; i < 51; ++i)
        objects.push_back(
            c.group.send(person("ben"), chan, removing(c.crowd[size_t(i)], 0, id), now));
    c.alice.get(objects, now);
}

} // namespace

// An allow is for what had arrived when it was given, also when the order had to be dated ahead.
TEST(groups_run_allow_not_ahead) {
    const EasyWork easy;
    // Whether a state has carried the order out when ben says more, and whether alice's program has
    // started again by then.
    for (const auto &[carried, restart] : {std::pair(true, false), std::pair(true, true),
                                           std::pair(false, false), std::pair(false, true)}) {
        Crowd c(58);
        const Bytes id = bmc::bytesOf("SAME-ID!");
        allowDatedAhead(c, id);
        if (carried) {
            goOn({&c.alice}, kNow + 300);
            goOn({&c.alice}, kNow + 360);
            CHECK_EQ(c.inState(), size_t(39));
        }
        if (restart)
            c.alice.restart();
        sayMore(c, id, kNow + 3800);
        c.alice.read(kNow + 3800);
        CHECK_EQ(openGroup(c.alice, c.group.address()).settled.list.members.size(), size_t(39));
        // Also after the state that carries the order out.
        for (const int64_t at : {kNow + 3800, kNow + 3860, kNow + 3920}) {
            goOn({&c.alice}, at);
            CHECK_EQ(c.inState(), size_t(39));
        }
    }
}

// The node did not take the first state with the order, so a second one is made an hour later. The
// order still goes by the moment when it was given.
TEST(groups_run_allow_made_again) {
    const EasyWork easy;
    Crowd c(58);
    const Bytes id = bmc::bytesOf("SAME-ID!");
    allowDatedAhead(c, id);
    sayMore(c, id, kNow + 3800);
    handOut(c.alice, kNow + 3800);
    CHECK_EQ(outbox(c.alice, c.group.address()), std::string("ban done; order out; state out"));
    reject(c.alice, groupJobs(c.alice).at(0), spooled(c.alice).at(0), kNow + 3860);
    CHECK_EQ(outbox(c.alice, c.group.address()),
             std::string("ban done; order waits later; state waits later"));
    const int64_t later = kNow + 3860 + kHour;
    for (const int64_t at : {later, later + 60, later + 120}) {
        goOn({&c.alice}, at);
        CHECK_EQ(c.inState(), size_t(39));
    }
}

// The clock of alice's computer steps back by ten minutes between an allow and the state with it,
// and the node refuses that state. The order still goes by the moment when it was given.
TEST(groups_run_allow_clock_back) {
    const EasyWork easy;
    Run r;
    r.group.draft.list.limits.removeMin = 0;
    r.group.draft.list.limits.removePercent = 0;
    r.start();
    const std::string address = r.address();
    const int64_t removed = say(r.ben, r.group, said(Cmd::Remove, "dave"), (kNow + 100) * 1000);
    const Tag removal = tagAt(r.ben, removed);
    r.go(kNow + 100);
    CHECK_EQ(r.alice.members(address), std::string("alice ben dave"));
    const int64_t given = kNow + 200, back = given - 600;
    const int64_t row = give(r.alice, r.group, allowing({removal}), given);
    handOut(r.alice, back);
    CHECK_EQ(outbox(r.alice, address), std::string("order out; state out"));
    // The row of the order takes no time before that moment.
    CHECK_EQ(rowAt(r.alice, row).time, given * 1000);
    reject(r.alice, groupJobs(r.alice).at(0), spooled(r.alice).at(0), back + 10);
    CHECK_EQ(outbox(r.alice, address), std::string("order waits later; state waits later"));
    goOn({&r.alice}, back + 10 + kHour);
    CHECK_EQ(outbox(r.alice, address), std::string("order done"));
    CHECK(!newestState(r.alice, address).list.members.count(person("dave").address));
}
