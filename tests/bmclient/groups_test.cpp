// The groups of a mailbox, read (docs/groups.md): the states that a program finds, stores and keeps
// the keys of the chans of. The coordinator of every group here is the test itself.
#include "group_world.h"
#include <algorithm>
#include <array>
#include <bmc/cache.h>
#include <bmc/error.h>
#include <bmc/group_message.h>
#include <bmc/group_store.h>
#include <bmc/hash.h>
#include <bmc/path.h>
#include <bmc/protocol.h>
#include <bmc/reading_note.h>
#include <cstring>
#include <filesystem>
#include <functional>
#include <ntb-object-db.h>
#include <numeric>
#include <sqlcipher/sqlite3.h>
extern "C" {
#include "config.h"
#include "ntb-address.h"
}

using bmc::group::Kind;
using fake::kDay;
using fake::kHour;

namespace {
constexpr int64_t kCreated = 1797552000; // when the groups of these tests were made
constexpr int64_t kDayMade = kCreated / kDay;
constexpr int64_t kNow = kCreated + 3 * kDay;

bool opens(fake::Reader &reader, const fake::HandmadeGroup &of, bool takesPart = false) {
    return reader.client->groups().open(*reader.mailbox, of.address(), takesPart ? reader.me : "",
                                        kNow);
}
std::vector<bmc::GroupStore::Chan> chansOf(fake::Reader &reader, const std::string &address) {
    return bmc::GroupStore(*reader.mailbox).chans(address);
}
std::vector<bmc::GroupStore::StateRow> statesOf(fake::Reader &reader, const std::string &address) {
    return bmc::GroupStore(*reader.mailbox).states(address);
}
std::string hexOf(const bmc::Secret &key) {
    return bmc::hex(bmc::ByteView(key.data(), key.size()));
}
// A group that has to be open, or to have a state: a failed check says so, where a null pointer
// would end the whole run.
const bmc::Groups::Group &openGroup(fake::Reader &reader, const std::string &address) {
    const auto *found = reader.group(address);
    CHECK(found);
    return *found;
}
const bmc::group::State &stateOf(fake::Reader &reader, const std::string &address) {
    const auto &found = openGroup(reader, address);
    CHECK(found.state);
    return *found.state;
}
// The subjects of the letters in a folder, in order.
std::vector<std::string> subjects(fake::Reader &reader, const std::string &folder) {
    std::vector<std::string> found;
    for (const auto &message : reader.mailbox->messages())
        if (message.folder == folder)
            found.push_back(message.subject);
    std::sort(found.begin(), found.end());
    return found;
}
// The text of a broadcast of the coordinator.
std::string bodyOf(const bmc::Bytes &object, const std::string &address) {
    const auto read = bmc::Wire::decodeBroadcast(object, address);
    CHECK(read);
    return read->message.body;
}
std::filesystem::path noteOf(fake::Reader &reader) {
    return bmc::path(reader.folder + "/reading-" + reader.mailbox->keyId());
}
std::string textOf(const std::filesystem::path &file) {
    return bmc::stringOf(bmc::test::readFile(file.string()));
}
// An object for nobody, which only moves the scan on.
bmc::Bytes junk(int number) {
    return bmc::Wire::getPubkey(fake::person("zoe").address, kCreated + number);
}
// The vault that a test locks is shared with the others, so it is opened again however it ends.
struct Reopen {
    fake::Reader &reader;
    ~Reopen() {
        if (!reader.vault->unlocked())
            reader.vault->unlock(reader.vaultPath, reader.password);
    }
};
// What the caller of the core sees as an Error, or the code 0 when nothing is thrown.
bmc::Code codeOf(const std::function<void()> &call) {
    try {
        call();
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return bmc::Code(0);
}
// Some address of another version than a coordinator's.
std::string addressOfVersion(int version) {
    ntb_address address{};
    address.version = uint8_t(version);
    address.stream = 1;
    std::memset(address.ripe + 1, 0x55, sizeof(address.ripe) - 1);
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&address, text);
    return text;
}
// The node empties its store in place and gives it a new id, as it does with one it cannot read.
void makeAnew(const std::string &folder) {
    sqlite3 *db = nullptr;
    CHECK_EQ(
        sqlite3_open_v2((folder + "/objects.sqlite").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr),
        SQLITE_OK);
    CHECK_EQ(sqlite3_exec(db, "PRAGMA user_version=0", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
    ntb_object_db *store = ntb_object_db_open(folder.c_str());
    CHECK(store);
    ntb_object_db_close(store);
}
// Changes the file of a mailbox behind its back.
void damage(fake::Reader &reader, const std::string &sql) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
}
} // namespace

// Two states are kept by the node before anybody opens the group.
TEST(groups_follow_public) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    friends.draft.about = "for the first days";
    const auto first = friends.state(kCreated + kHour);
    friends.letIn("carol", kDayMade + 1);
    friends.draft.list.admins = {fake::person("carol").address};
    friends.draft.about = "for everybody";
    const auto second = friends.state(kCreated + 2 * kHour);

    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    zoe.get(first, kCreated + kHour);
    zoe.get(second, kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK(!zoe.group(friends.address())); // not opened yet
    CHECK(opens(zoe, friends));
    const auto *found = zoe.group(friends.address());
    CHECK(found && !found->state && found->catchingUp && found->title.empty());

    zoe.read(kNow);
    found = zoe.group(friends.address());
    CHECK(found && found->state);
    CHECK_EQ(found->address, friends.address());
    CHECK(found->me.empty());
    CHECK_EQ(found->title, std::string("Friends"));
    CHECK(found->receives);
    CHECK(!found->catchingUp);
    CHECK_EQ(zoe.members(friends.address()), std::string("alice ben carol"));
    CHECK(found->settled.list.admins == std::vector<std::string>{fake::person("carol").address});
    CHECK_EQ(found->state->about, std::string("for everybody"));
    CHECK_EQ(found->state->rev, int64_t(2));
    CHECK(!found->settled.list.banned);
    CHECK_EQ(found->book.coordinator, friends.address());
    CHECK_EQ(found->book.states.size(), size_t(2));

    const auto chans = chansOf(zoe, friends.address());
    CHECK_EQ(chans.size(), size_t(1));
    const auto expected = bmc::group::publicChan(friends.address(), kCreated, 1);
    CHECK_EQ(chans[0].address, expected.address);
    CHECK_EQ(chans[0].created, kCreated);
    CHECK_EQ(chans[0].number, int64_t(1));
    CHECK_EQ(hexOf(chans[0].key), bmc::hex(fake::encryptionKey(expected)));
    CHECK(chans[0].signing == bmc::group::publicKeys(expected).signing);
    // What is a group's is nobody else's.
    CHECK(zoe.mailbox->messages().empty());
}

TEST(groups_live_state) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto first = friends.state(kCreated + kHour);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.read(kNow);
    CHECK(!openGroup(zoe, friends.address()).state);

    zoe.get(first, kCreated + kHour);
    zoe.read(kNow, 1);
    const auto *found = zoe.group(friends.address());
    CHECK(found && found->state);
    CHECK_EQ(found->state->rev, int64_t(1));
    CHECK(!found->catchingUp);
    CHECK_EQ(zoe.members(friends.address()), std::string("alice"));
    CHECK_EQ(chansOf(zoe, friends.address()).size(), size_t(1));

    friends.letIn("ben", kDayMade);
    zoe.get(friends.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    zoe.read(kNow, 1);
    CHECK_EQ(stateOf(zoe, friends.address()).rev, int64_t(2));
    CHECK_EQ(zoe.members(friends.address()), std::string("alice ben"));
    CHECK_EQ(chansOf(zoe, friends.address()).size(), size_t(1));

    friends.putOut("ben");
    friends.draft.closed = true;
    zoe.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    zoe.read(kNow, 1);
    found = zoe.group(friends.address());
    CHECK(found && found->settled.closed);
    // The book names for each the newest state that had them.
    const auto had = [&](const char *who) {
        return found->book.states.at(found->book.once.at(fake::person(who).address)).version.rev;
    };
    CHECK_EQ(had("alice"), int64_t(3));
    CHECK_EQ(had("ben"), int64_t(2));
}

TEST(groups_open_refuses) {
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    const auto coordinator = fake::person("alice").address; // any address of version 4
    const auto open = [&](const std::string &address, const std::string &me) {
        return zoe.client->groups().open(*zoe.mailbox, address, me, kNow);
    };
    CHECK_EQ(codeOf([&] { open("", ""); }), bmc::Code::Argument);
    CHECK_EQ(codeOf([&] { open("BM-nothing", ""); }), bmc::Code::Argument);
    CHECK_EQ(codeOf([&] { open(addressOfVersion(3), ""); }), bmc::Code::Argument);
    CHECK_EQ(codeOf([&] { open(coordinator, "BM-nothing"); }), bmc::Code::Argument);
    CHECK(bmc::GroupStore(*zoe.mailbox).groups().empty());

    CHECK(open(coordinator, ""));
    CHECK(!open(coordinator, zoe.me)); // open already, and stays as it is
    CHECK(zoe.group(coordinator) && zoe.group(coordinator)->me.empty());
    CHECK(!zoe.group(zoe.me));

    zoe.mailbox->close();
    CHECK_EQ(codeOf([&] { open(coordinator, ""); }), bmc::Code::State);
    CHECK(!zoe.group(coordinator));
}

TEST(groups_private_member) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan(); // the chan of alice and ben
    const auto object = friends.state(kCreated + kHour);

    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(object, kCreated + kHour);
    ben.read(kNow);
    const auto *found = ben.group(friends.address());
    CHECK(found && found->state && found->state->opened);
    CHECK(found->receives);
    CHECK_EQ(found->me, ben.me);
    CHECK_EQ(found->title, std::string("Friends")); // from the box: the group has no name
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));

    const auto expected = bmc::group::privateChan(friends.coordinator, kCreated, 2,
                                                  {fake::person("alice").address, ben.me});
    CHECK(found->state->chan);
    CHECK_EQ(hexOf(found->state->chan->key), bmc::hex(fake::encryptionKey(expected)));
    const auto chans = chansOf(ben, friends.address());
    CHECK_EQ(chans.size(), size_t(1));
    CHECK_EQ(chans[0].address, expected.address);
    CHECK_EQ(chans[0].number, int64_t(2));
    CHECK_EQ(hexOf(chans[0].key), bmc::hex(fake::encryptionKey(expected)));
    CHECK(chans[0].signing == bmc::group::publicKeys(expected).signing);
    CHECK_EQ(bmc::GroupStore(*ben.mailbox).groups().at(0).title, std::string("Friends"));
    CHECK_EQ(statesOf(ben, friends.address()).at(0).content.size(), size_t(32));
    CHECK_EQ(statesOf(ben, friends.address()).at(0).seen.number, int64_t(2));
}

TEST(groups_private_stranger) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends, true));
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    zoe.read(kNow);
    const auto *found = zoe.group(friends.address());
    CHECK(found && !found->state && !found->receives && !found->catchingUp);
    CHECK(found->title.empty()); // a group without a name has its title in the box
    CHECK(found->book.states.empty() && found->settled.list.members.empty());
    CHECK(chansOf(zoe, friends.address()).empty());
    const auto states = statesOf(zoe, friends.address());
    CHECK_EQ(states.size(), size_t(1));
    CHECK(!states[0].seen.listed && states[0].seen.chan.empty() && !states[0].content.size());
    CHECK(zoe.mailbox->messages().empty());
}

TEST(groups_put_out) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const auto first = friends.state(kCreated + kHour);
    friends.putOut("carol");
    friends.nextChan();
    friends.draft.requests = true;
    const auto second = friends.state(kCreated + 2 * kHour);

    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(first, kCreated + kHour);
    carol.read(kNow);
    CHECK(openGroup(carol, friends.address()).receives);
    carol.get(second, kCreated + 2 * kHour);
    carol.read(kNow);
    const auto *found = carol.group(friends.address());
    CHECK(found && found->state);
    CHECK_EQ(found->state->rev, int64_t(1)); // the last one that carol could read
    CHECK(!found->receives);
    CHECK_EQ(carol.members(friends.address()), std::string("alice ben carol"));
    CHECK(!found->state->requests);
    CHECK(found->book.requests); // as the newest state says
    CHECK_EQ(found->book.states.size(), size_t(2));
    CHECK_EQ(found->book.once.size(), size_t(3));
    CHECK_EQ(chansOf(carol, friends.address()).size(), size_t(1));
}

TEST(groups_newer_wins) {
    // The higher rev, in whatever order they come.
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.draft.about = "one";
    const auto one = friends.state(kCreated + kHour);
    friends.draft.about = "two";
    const auto two = friends.state(kCreated + 2 * kHour);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.get(two, kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK_EQ(stateOf(zoe, friends.address()).about, std::string("two"));
    zoe.get(one, kCreated + kHour);
    zoe.read(kNow);
    CHECK_EQ(stateOf(zoe, friends.address()).about, std::string("two"));
    CHECK_EQ(stateOf(zoe, friends.address()).rev, int64_t(2));

    // Two states with one rev: the one whose body has the lower SHA-256.
    fake::HandmadeGroup twins("alice", "Friends", Kind::Public, kCreated);
    twins.draft.about = "left";
    const auto left = twins.state(kCreated + kHour);
    --twins.draft.rev;
    twins.draft.about = "right";
    const auto right = twins.state(kCreated + kHour);
    const auto sha = [&](const bmc::Bytes &object) {
        return bmc::hash(bmc::Digest::Sha256, bmc::view(bodyOf(object, twins.address())));
    };
    const bool leftWins = sha(left) < sha(right);
    const auto &winner = leftWins ? left : right, &loser = leftWins ? right : left;
    for (const bool winnerFirst : {true, false}) {
        fake::Reader reader(bmc::test::tempDir(), "zoe");
        CHECK(opens(reader, twins));
        reader.get(winnerFirst ? winner : loser, kCreated + kHour);
        reader.read(kNow);
        reader.get(winnerFirst ? loser : winner, kCreated + kHour);
        reader.read(kNow);
        CHECK_EQ(stateOf(reader, twins.address()).about, std::string(leftWins ? "left" : "right"));
    }

    // A higher `created` counts for more than a higher rev.
    fake::HandmadeGroup again("alice", "Friends", Kind::Public, kCreated);
    again.draft.rev = 8;
    const auto before = again.state(kCreated + kHour);
    again.draft.created += kDay;
    again.draft.owner = bmc::group::signOwner(again.owner, again.address(), again.draft.created);
    again.draft.rev = 0;
    again.draft.about = "made again";
    const auto after = again.state(kCreated + kDay + kHour);
    for (const bool afterFirst : {true, false}) {
        fake::Reader reader(bmc::test::tempDir(), "zoe");
        CHECK(opens(reader, again));
        reader.get(afterFirst ? after : before, kCreated + kHour);
        reader.read(kNow);
        reader.get(afterFirst ? before : after, kCreated + kHour);
        reader.read(kNow);
        CHECK_EQ(stateOf(reader, again.address()).about, std::string("made again"));
        CHECK_EQ(stateOf(reader, again.address()).rev, int64_t(1));
    }
}

// A coordinator says a state again every 14 days: the same body in another object.
TEST(groups_said_again) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const std::array<std::pair<bmc::Bytes, int64_t>, 3> copies{
        {{friends.state(kCreated + kHour), kCreated + kHour},
         {friends.again(kCreated + 15 * kDay), kCreated + 15 * kDay},
         {friends.again(kCreated + 29 * kDay), kCreated + 29 * kDay}}};
    for (const auto &order :
         {std::array<int, 3>{0, 1, 2}, std::array<int, 3>{2, 1, 0}, std::array<int, 3>{1, 2, 0}}) {
        for (const bool oneByOne : {true, false}) {
            fake::Reader zoe(bmc::test::tempDir(), "zoe");
            CHECK(opens(zoe, friends));
            for (const int copy : order) {
                zoe.get(copies[size_t(copy)].first, copies[size_t(copy)].second);
                if (oneByOne)
                    zoe.read(kNow, 1);
            }
            zoe.read(kNow);
            const auto rows = statesOf(zoe, friends.address());
            CHECK_EQ(rows.size(), size_t(1));
            CHECK_EQ(rows[0].seen.first, kCreated + kHour);
            CHECK_EQ(rows[0].seen.last, kCreated + 29 * kDay);
            const auto *found = zoe.group(friends.address());
            CHECK_EQ(found->book.states.size(), size_t(1));
            CHECK_EQ(found->book.states[0].first, kCreated + kHour);
            CHECK_EQ(found->book.states[0].last, kCreated + 29 * kDay);
        }
    }
}

TEST(groups_admin_of_public) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    (*friends.draft.list.banned)[fake::person("carol").address] = friends.owner.address;
    const auto first = friends.state(kCreated + kHour);
    friends.draft.list.admins = {fake::person("ben").address};
    const auto second = friends.state(kCreated + 2 * kHour);

    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(first, kCreated + kHour);
    ben.read(kNow);
    const auto *found = ben.group(friends.address());
    CHECK(found && found->state && !found->state->opened);
    CHECK(!found->settled.list.banned);
    CHECK(found->settled.list.members.at(ben.me).by.empty());

    ben.get(second, kCreated + 2 * kHour);
    ben.read(kNow);
    const auto knows = [&] {
        const auto *now = ben.group(friends.address());
        CHECK(now && now->state && now->state->opened);
        CHECK(now->settled.list.banned);
        CHECK_EQ(now->settled.list.banned->at(fake::person("carol").address),
                 friends.owner.address);
        CHECK_EQ(now->settled.list.members.at(ben.me).by, friends.owner.address);
    };
    knows();
    ben.restart(); // the key of the box is kept with the state
    knows();
}

TEST(groups_every_number) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade); // there from the first state on
    std::vector<std::string> chans{friends.chanAddress()};
    std::vector<bmc::Bytes> states;
    states.push_back(friends.state(kCreated + kHour)); // rev 1, number 1
    friends.letIn("carol", kDayMade);
    states.push_back(friends.state(kCreated + 2 * kHour)); // rev 2: who comes in keeps the chan
    friends.putOut("carol");
    friends.nextChan();
    chans.push_back(friends.chanAddress());
    states.push_back(friends.state(kCreated + 3 * kHour)); // rev 3, number 2
    friends.letIn("carol", kDayMade + 1);
    friends.nextChan();
    chans.push_back(friends.chanAddress());
    states.push_back(friends.state(kCreated + 4 * kHour)); // rev 4, number 3
    friends.nextChan();
    chans.push_back(friends.chanAddress());
    states.push_back(friends.state(kCreated + 5 * kHour)); // rev 5, number 4

    fake::Reader ben(bmc::test::tempDir(), "ben");
    for (const auto &state : states)
        ben.get(state, kCreated + kHour);
    ben.get(junk(1), kCreated + kHour); // the scan goes past the last state
    ben.read(kNow);
    CHECK(opens(ben, friends, true));
    CHECK(openGroup(ben, friends.address()).catchingUp);

    // The pass reads the states, and what it has found is still to be looked through.
    auto report = ben.client->step(kNow, false);
    CHECK(!report.upToDate);
    CHECK(openGroup(ben, friends.address()).catchingUp);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol"));
    auto found = chansOf(ben, friends.address());
    CHECK_EQ(found.size(), size_t(4));
    for (size_t i = 0; i < found.size(); ++i) {
        CHECK_EQ(found[i].address, chans[3 - i]); // the newest number first
        // A new chan is looked through from the start to where the scan has come.
        CHECK_EQ(found[i].pass.from, int64_t(0));
        CHECK_EQ(found[i].pass.to, report.checkpoint);
    }

    report = ben.client->step(kNow, false);
    CHECK(report.upToDate);
    CHECK(!openGroup(ben, friends.address()).catchingUp);
    for (const auto &chan : chansOf(ben, friends.address()))
        CHECK_EQ(chan.pass.to, int64_t(0));

    // Two states of a private group with one number may name two chans: each brings its own.
    friends.nextChan();
    friends.draft.number = 4;
    chans.push_back(friends.chanAddress());
    ben.get(friends.state(kCreated + 6 * kHour), kCreated + 6 * kHour);
    ben.read(kNow);
    found = chansOf(ben, friends.address());
    CHECK_EQ(found.size(), size_t(5));
    CHECK_EQ(found[0].address, chans.back()); // of one number the one added later is first

    // The chan of a public group follows from `created` and `number`, from both of them.
    fake::HandmadeGroup everybody("alice", "Everybody", Kind::Public, kCreated);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, everybody));
    zoe.get(everybody.state(kCreated + kHour), kCreated + kHour);
    everybody.nextChan();
    zoe.get(everybody.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    everybody.draft.created += kDay; // the group is made again, and counts from 1
    everybody.draft.owner =
        bmc::group::signOwner(everybody.owner, everybody.address(), everybody.draft.created);
    everybody.draft.rev = 0;
    everybody.draft.number = 1;
    zoe.get(everybody.state(kCreated + kDay + kHour), kCreated + kDay + kHour);
    zoe.read(kNow);
    found = chansOf(zoe, everybody.address());
    CHECK_EQ(found.size(), size_t(3));
    const std::array<std::pair<int64_t, int64_t>, 3> expected{
        {{kCreated + kDay, 1}, {kCreated, 2}, {kCreated, 1}}};
    for (size_t i = 0; i < expected.size(); ++i)
        CHECK_EQ(found[i].address,
                 bmc::group::publicChan(everybody.address(), expected[i].first, expected[i].second)
                     .address);
}

// A pass goes on in steps of 256 objects, for as long as it is given.
TEST(groups_pass_goes_beyond_one_step) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    for (int i = 0; i < 300; ++i)
        zoe.get(junk(i), kCreated);
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    zoe.read(kNow);
    CHECK(opens(zoe, friends));
    {
        bmc::Groups::Reading reading(zoe.client->groups(), zoe.client->cache(), *zoe.mailbox,
                                     *zoe.vault, kNow);
        bmc::Mailbox::Batch batch(*zoe.mailbox);
        CHECK_EQ(reading.catchUp(0), 0); // no time: one step
        batch.commit();
    }
    CHECK(openGroup(zoe, friends.address()).catchingUp);
    CHECK(!openGroup(zoe, friends.address()).state);
    CHECK_EQ(bmc::GroupStore(*zoe.mailbox).groups().at(0).pass.from, int64_t(256));
    zoe.read(kNow);
    CHECK(openGroup(zoe, friends.address()).state);
    CHECK(!openGroup(zoe, friends.address()).catchingUp);
}

TEST(groups_no_post) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto expires = kCreated + 28 * kDay;
    const auto state = friends.state(kCreated + kHour);
    friends.draft.about = "with a subject, so no state";
    const auto titled = bmc::Wire::encodeBroadcast(
        friends.coordinator, "x", bodyOf(friends.state(kCreated + 2 * kHour), friends.address()),
        expires);
    const auto recover =
        bmc::Wire::encodeBroadcast(friends.coordinator, "", bmc::group::writeRecover({}), expires);
    const auto post =
        bmc::Wire::encodeBroadcast(friends.coordinator, "News", "an ordinary post", expires);
    const auto note =
        bmc::Wire::encodeBroadcast(friends.coordinator, "", "no JSON at all", expires);

    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    zoe.mailbox->subscribe(friends.address(), "Friends");
    CHECK(opens(zoe, friends));
    for (const auto &object : {state, recover, post, note, titled})
        zoe.get(object, kCreated + kHour);
    zoe.read(kNow);
    CHECK(subjects(zoe, "Broadcasts") == (std::vector<std::string>{"", "News", "x"}));
    CHECK_EQ(stateOf(zoe, friends.address()).rev, int64_t(1));

    // A subscription that comes later reads the kept broadcasts again, and the states stay out.
    fake::Reader late(bmc::test::tempDir(), "zoe");
    late.get(state, kCreated + kHour);
    late.get(post, kCreated + kHour);
    late.read(kNow);
    CHECK(opens(late, friends));
    late.read(kNow);
    late.mailbox->subscribe(friends.address(), "Friends");
    late.read(kNow);
    CHECK(subjects(late, "Broadcasts") == std::vector<std::string>{"News"});
}

TEST(groups_restart) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const auto members = ben.members(friends.address());
    const auto chan = hexOf(stateOf(ben, friends.address()).chan->key);

    ben.restart();
    const auto *found = ben.group(friends.address()); // no step: only what the mailbox has
    CHECK(found && found->state && found->receives);
    CHECK_EQ(found->title, std::string("Friends"));
    CHECK_EQ(ben.members(friends.address()), members);
    CHECK_EQ(hexOf(stateOf(ben, friends.address()).chan->key), chan);

    const Reopen reopen{ben};
    // A locked vault drops what was loaded, its keys with it: when asked for a group,
    std::weak_ptr<const bmc::group::State> kept = openGroup(ben, friends.address()).state;
    ben.vault->lock();
    CHECK(!ben.group(friends.address()));
    CHECK(kept.expired());
    ben.vault->unlock(ben.vaultPath, ben.password);
    CHECK_EQ(ben.members(friends.address()), members);
    // and at the next step.
    kept = openGroup(ben, friends.address()).state;
    ben.vault->lock();
    ben.client->step(kNow, false);
    CHECK(kept.expired());
    CHECK(!ben.group(friends.address()));
    ben.vault->unlock(ben.vaultPath, ben.password);
    CHECK_EQ(ben.members(friends.address()), members);
}

TEST(groups_other_mailbox) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    zoe.read(kNow);
    CHECK(openGroup(zoe, friends.address()).state);

    const auto other = zoe.vault->addMailboxKey();
    zoe.mailbox->close();
    zoe.mailbox->create(zoe.folder + "/other.bmmail", other, zoe.vault->mailboxKey(other));
    CHECK(!zoe.group(friends.address())); // before any step
    zoe.client->bindMailboxToCache();
    zoe.read(kNow);
    CHECK(!zoe.group(friends.address()));
    CHECK(bmc::GroupStore(*zoe.mailbox).groups().empty());

    zoe.mailbox->close();
    zoe.mailbox->open(zoe.mailPath, zoe.vault->mailboxKey(zoe.mailboxKey));
    CHECK(openGroup(zoe, friends.address()).state);

    // A closed mailbox has none, and the next step keeps nothing of it in memory.
    std::weak_ptr<const bmc::group::State> kept = openGroup(zoe, friends.address()).state;
    zoe.mailbox->close();
    zoe.client->step(kNow, false);
    CHECK(kept.expired());
    CHECK(!zoe.group(friends.address()));
}

// Two groups in one mailbox, their states mixed in the store: each is read on its own.
TEST(groups_two_groups) {
    fake::HandmadeGroup club("alice", "Club", Kind::Private, kCreated);
    club.letIn("ben", kDayMade);
    club.nextChan(); // the chan of alice and ben
    const auto clubChan = club.chanAddress();
    fake::HandmadeGroup square("carol", "Square", Kind::Public, kCreated);

    fake::Reader ben(bmc::test::tempDir(), "ben");
    ben.get(club.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    CHECK(opens(ben, square)); // before its states came
    ben.get(square.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    club.letIn("zoe", kDayMade + 1);
    ben.get(club.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    square.letIn("ben", kDayMade + 1);
    ben.get(square.state(kCreated + 4 * kHour), kCreated + 4 * kHour);
    CHECK(opens(ben, club, true)); // after its states came
    ben.read(kNow);

    for (const auto &row : bmc::GroupStore(*ben.mailbox).groups())
        CHECK_EQ(row.pass.to, int64_t(0)); // both passes came to their end
    CHECK(ben.client->step(kNow, false).upToDate);
    CHECK_EQ(openGroup(ben, club.address()).title, std::string("Club"));
    CHECK_EQ(openGroup(ben, square.address()).title, std::string("Square"));
    CHECK_EQ(ben.members(club.address()), std::string("alice ben zoe"));
    CHECK_EQ(ben.members(square.address()), std::string("ben carol"));
    CHECK_EQ(chansOf(ben, club.address()).size(), size_t(1));
    CHECK_EQ(chansOf(ben, club.address())[0].address, clubChan);
    CHECK_EQ(chansOf(ben, square.address()).size(), size_t(1));
    CHECK_EQ(chansOf(ben, square.address())[0].address,
             bmc::group::publicChan(square.address(), kCreated, 1).address);

    // A state of one changes nothing in the other.
    club.putOut("zoe");
    club.nextChan();
    ben.get(club.state(kCreated + 5 * kHour), kCreated + 5 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(club.address()), std::string("alice ben"));
    CHECK_EQ(chansOf(ben, club.address()).size(), size_t(2));
    CHECK_EQ(stateOf(ben, square.address()).rev, int64_t(2));
    CHECK_EQ(statesOf(ben, square.address()).size(), size_t(2));
    CHECK_EQ(ben.members(square.address()), std::string("ben carol"));
    CHECK_EQ(chansOf(ben, square.address()).size(), size_t(1));

    square.putOut("ben");
    ben.get(square.state(kCreated + 6 * kHour), kCreated + 6 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(square.address()), std::string("carol"));
    CHECK_EQ(stateOf(ben, club.address()).rev, int64_t(3));
    CHECK_EQ(statesOf(ben, club.address()).size(), size_t(3));
    CHECK_EQ(ben.members(club.address()), std::string("alice ben"));
    CHECK_EQ(chansOf(ben, club.address()).size(), size_t(2));

    // A new state of each in one step: both show theirs.
    ben.get(club.state(kCreated + 7 * kHour), kCreated + 7 * kHour);
    ben.get(square.state(kCreated + 7 * kHour), kCreated + 7 * kHour);
    ben.read(kNow);
    CHECK_EQ(stateOf(ben, club.address()).rev, int64_t(4));
    CHECK_EQ(stateOf(ben, square.address()).rev, int64_t(4));
}

TEST(groups_failed_batch) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    const auto objects = zoe.client->cache().after(0);
    CHECK_EQ(objects.size(), size_t(1));
    struct Fails {};
    try {
        bmc::Groups::Reading reading(zoe.client->groups(), zoe.client->cache(), *zoe.mailbox,
                                     *zoe.vault, kNow);
        bmc::Mailbox::Batch batch(*zoe.mailbox);
        CHECK(reading.broadcast(objects[0], *bmc::Wire::header(objects[0].payload)));
        CHECK_EQ(reading.settle(), 0);
        CHECK(openGroup(zoe, friends.address()).state);
        // The checkpoint has not moved yet: a new chan is looked through up to what was given.
        CHECK_EQ(chansOf(zoe, friends.address()).at(0).pass.to, objects[0].sequence);
        throw Fails{};
    } catch (const Fails &) {
    }
    CHECK(statesOf(zoe, friends.address()).empty()); // rolled back,
    const auto *found = zoe.group(friends.address());
    CHECK(found && !found->state && found->title.empty()); // and what was in memory with it

    zoe.read(kNow);
    CHECK_EQ(zoe.members(friends.address()), std::string("alice"));
    zoe.restart();
    CHECK_EQ(openGroup(zoe, friends.address()).title, std::string("Friends"));
}

TEST(groups_store_made_anew) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto first = friends.state(kCreated + kHour);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    zoe.get(junk(1), kCreated); // something that a new group has to look through
    zoe.read(kNow);
    CHECK(opens(zoe, friends));
    CHECK(openGroup(zoe, friends.address()).catchingUp);
    makeAnew(zoe.folder);
    zoe.client->bindMailboxToCache();
    CHECK(!openGroup(zoe, friends.address()).catchingUp); // the pass went with the old store

    zoe.get(first, kCreated + kHour);
    zoe.read(kNow);
    CHECK_EQ(zoe.members(friends.address()), std::string("alice"));
    makeAnew(zoe.folder);
    zoe.read(kNow);
    CHECK_EQ(stateOf(zoe, friends.address()).rev, int64_t(1)); // the group stays as it was
    CHECK_EQ(statesOf(zoe, friends.address()).size(), size_t(1));

    friends.letIn("ben", kDayMade);
    zoe.get(friends.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK_EQ(stateOf(zoe, friends.address()).rev, int64_t(2));
    CHECK_EQ(zoe.members(friends.address()), std::string("alice ben"));
}

TEST(groups_what_crashed) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto first = friends.state(kCreated + kHour);
    friends.letIn("ben", kDayMade);
    const auto second = friends.state(kCreated + 2 * kHour);
    const auto hash = bmc::Protocol::inventoryHash(first);
    const auto crashed = [&](fake::Reader &reader) {
        // The program ended while it read the object, whose hash stayed in the note.
        bmc::ReadingNote(noteOf(reader)).begin(hash);
        reader.restart();
    };

    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    zoe.mailbox->subscribe(friends.address(), "Friends"); // what a group skips is nobody else's
    CHECK(opens(zoe, friends));
    zoe.get(first, kCreated + kHour);
    crashed(zoe);
    zoe.read(kNow);
    CHECK(!openGroup(zoe, friends.address()).state);
    CHECK(statesOf(zoe, friends.address()).empty());
    CHECK(!zoe.mailbox->setting("group-skip:" + hash).empty());
    CHECK(zoe.mailbox->messages().empty());
    CHECK_EQ(textOf(noteOf(zoe)), std::string(64, ' '));
    // It is skipped for good, also when the scan goes over it once more.
    zoe.restart();
    zoe.mailbox->advance(0);
    zoe.read(kNow);
    CHECK(!openGroup(zoe, friends.address()).state);
    zoe.get(second, kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK_EQ(zoe.members(friends.address()), std::string("alice ben"));

    // The setting is written before the batch of the scan, so a scan that fails keeps it.
    fake::Reader other(bmc::test::tempDir(), "zoe");
    CHECK(opens(other, friends));
    other.get(first, kCreated + kHour);
    crashed(other);
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2((other.folder + "/objects.sqlite").c_str(), &db, SQLITE_OPEN_READWRITE,
                             nullptr),
             SQLITE_OK);
    CHECK_EQ(sqlite3_exec(db, "ALTER TABLE objects RENAME TO hidden", nullptr, nullptr, nullptr),
             SQLITE_OK);
    sqlite3_close(db);
    CHECK_THROWS(other.client->delivery().scan(other.client->cache(), *other.mailbox, *other.vault,
                                               kNow, 512, 150, &other.client->groups()));
    CHECK(!other.mailbox->setting("group-skip:" + hash).empty());
    CHECK_EQ(textOf(noteOf(other)), std::string(64, ' '));
}

TEST(groups_note_is_used) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.read(kNow);
    CHECK(!std::filesystem::exists(noteOf(zoe))); // made when the first body of a group is read
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    zoe.read(kNow);
    CHECK_EQ(textOf(noteOf(zoe)), std::string(64, ' '));
}

// The title is the first one that this program has stored. No state that is read later changes it.
TEST(groups_title_stays) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto first = friends.state(kCreated + kHour);
    friends.draft.title = "FRIENDS"; // the same title to the keys, another one to look at
    const auto second = friends.state(kCreated + 2 * kHour);
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.get(first, kCreated + kHour);
    zoe.read(kNow);
    zoe.get(second, kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK_EQ(openGroup(zoe, friends.address()).title, std::string("Friends"));
    CHECK_EQ(stateOf(zoe, friends.address()).title, std::string("FRIENDS"));
    zoe.restart();
    CHECK_EQ(openGroup(zoe, friends.address()).title, std::string("Friends"));

    // Read the other way round, the title of the second state is the first one.
    fake::Reader late(bmc::test::tempDir(), "zoe");
    CHECK(opens(late, friends));
    late.get(second, kCreated + 2 * kHour);
    late.read(kNow);
    late.get(first, kCreated + kHour);
    late.read(kNow);
    CHECK_EQ(openGroup(late, friends.address()).title, std::string("FRIENDS"));
    CHECK_EQ(stateOf(late, friends.address()).rev, int64_t(2));

    // A state whose box stays closed has none, so the next one gives it.
    fake::HandmadeGroup mine("alice", "Mine", Kind::Private, kCreated);
    const auto without = mine.state(kCreated + kHour); // ben is not in it
    mine.letIn("ben", kDayMade);
    mine.nextChan();
    const auto with = mine.state(kCreated + 2 * kHour);
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, mine, true));
    ben.get(without, kCreated + kHour);
    ben.read(kNow);
    CHECK(openGroup(ben, mine.address()).title.empty());
    ben.get(with, kCreated + 2 * kHour);
    ben.read(kNow);
    CHECK_EQ(openGroup(ben, mine.address()).title, std::string("Mine"));
}

TEST(groups_no_group_no_change) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    const auto expires = kCreated + 28 * kDay;
    const std::vector<bmc::Bytes> objects{
        bmc::Wire::encodeMessage(fake::person("alice"),
                                 bmc::Wire::publicIdentity(fake::person("zoe")), "Hello",
                                 "From alice", expires),
        friends.state(kCreated + kHour),
        bmc::Wire::encodeBroadcast(friends.coordinator, "News", "a post", expires), junk(1)};
    fake::Reader through(bmc::test::tempDir(), "zoe"), without(bmc::test::tempDir(), "zoe");
    for (auto *reader : {&through, &without}) {
        reader->mailbox->subscribe(friends.address(), "Friends"); // then the state is a letter
        for (const auto &object : objects)
            reader->get(object, kCreated + kHour);
    }
    through.read(kNow);
    for (int i = 0; i < 3; ++i) // as the scan was before there were groups
        without.client->delivery().scan(without.client->cache(), *without.mailbox, *without.vault,
                                        kNow, 512, 150);
    CHECK(through.mailbox->settings("") == without.mailbox->settings(""));
    CHECK_EQ(through.mailbox->checkpoint(), without.mailbox->checkpoint());
    CHECK(subjects(through, "Inbox") == subjects(without, "Inbox"));
    CHECK(subjects(through, "Broadcasts") == subjects(without, "Broadcasts"));
    CHECK_EQ(subjects(through, "Broadcasts").size(), size_t(2));
    CHECK(bmc::GroupStore(*through.mailbox).groups().empty());
    CHECK(!std::filesystem::exists(noteOf(through)));
}

TEST(groups_damaged_row) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    const auto state = friends.state(kCreated + kHour);
    for (const char *sql :
         {"UPDATE group_states SET object=x'00'", "UPDATE group_states SET content=randomblob(32)",
          "UPDATE group_states SET content=x''"}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        CHECK(openGroup(ben, friends.address()).state);
        damage(ben, sql);
        ben.restart();
        const auto *found = ben.group(friends.address()); // as if no state had come
        CHECK(found && !found->state && !found->receives);
        CHECK(found->book.states.empty() && found->settled.list.members.empty());
        CHECK_EQ(found->title, std::string("Friends"));
        ben.read(kNow);
        CHECK(!openGroup(ben, friends.address()).state);
    }
}

TEST(groups_damaged_person) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    // The person who comes first names a state that is not there.
    const auto alice = fake::person("alice").address, other = ben.me;
    const auto &damaged = std::min(alice, other), &kept = std::max(alice, other);
    damage(ben, "UPDATE group_people SET state=999 WHERE person='" + damaged + "'");

    ben.restart(); // find() loads the group
    const auto &found = openGroup(ben, friends.address());
    CHECK_EQ(found.book.once.count(damaged), size_t(0));
    CHECK_EQ(found.book.once.count(kept), size_t(1));
    CHECK_EQ(found.book.states.at(found.book.once.at(kept)).version.rev, int64_t(1));
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));

    ben.restart(); // step() loads it, and mail still arrives
    ben.get(bmc::Wire::encodeMessage(fake::person("alice"),
                                     bmc::Wire::publicIdentity(fake::person("ben")), "Hello",
                                     "From alice", kCreated + 28 * kDay),
            kCreated + kHour);
    ben.read(kNow);
    CHECK(subjects(ben, "Inbox") == std::vector<std::string>{"Hello"});
}

// What waits for settle() is bounded: more than 4 MB of objects are taken in at once.
TEST(groups_broadcast_settles_by_itself) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    // A state as large as a writer may make one: `held` is bounded by the size of the body alone.
    friends.draft.list.held.resize(17000);
    std::iota(friends.draft.list.held.begin(), friends.draft.list.held.end(), 1);
    friends.state(kCreated + kHour); // its body goes into every copy below
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    bmc::Groups::Reading reading(zoe.client->groups(), zoe.client->cache(), *zoe.mailbox,
                                 *zoe.vault, kNow);
    bmc::Mailbox::Batch batch(*zoe.mailbox);
    size_t bytes = 0;
    for (int i = 0; i < 24; ++i) {
        const auto payload = friends.again(kCreated + kHour + i);
        const bmc::CachedObject object{i + 1, bmc::Protocol::inventoryHash(payload), payload, kNow};
        CHECK(reading.broadcast(object, *bmc::Wire::header(payload)));
        bytes += payload.size();
        CHECK_EQ(!statesOf(zoe, friends.address()).empty(), bytes > 4 * 1024 * 1024);
    }
    CHECK(bytes > 4 * 1024 * 1024);
    CHECK_EQ(reading.settle(), 0);
    batch.commit();
    CHECK_EQ(statesOf(zoe, friends.address()).size(), size_t(1));
}
