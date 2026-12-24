// The groups of a mailbox, read (docs/groups.md): the states that a program finds, stores and keeps
// the keys of the chans of. The coordinator of every group here is the test itself.
#include "group_world.h"
#include <algorithm>
#include <array>
#include <bmc/cache.h>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/error.h>
#include <bmc/group_message.h>
#include <bmc/group_store.h>
#include <bmc/hash.h>
#include <bmc/path.h>
#include <bmc/pow.h>
#include <bmc/protocol.h>
#include <bmc/reading_note.h>
#include <cstring>
#include <filesystem>
#include <functional>
#include <ntb-object-db.h>
#include <numeric>
#include <random>
#include <set>
#include <sqlcipher/sqlite3.h>
#include <thread>
extern "C" {
#include "config.h"
#include "ntb-address.h"
}

using bmc::group::Cmd;
using bmc::group::Kind;
using fake::admit;
using fake::chat;
using fake::droppedIn;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::list;
using fake::makeAnew;
using fake::openGroup;
using fake::opens;
using fake::Reopen;
using fake::said;
using fake::statementsOf;

namespace {
std::vector<bmc::GroupStore::Chan> chansOf(fake::Reader &reader, const std::string &address) {
    return bmc::GroupStore(*reader.mailbox).chans(address);
}
std::vector<bmc::GroupStore::StateRow> statesOf(fake::Reader &reader, const std::string &address) {
    return bmc::GroupStore(*reader.mailbox).states(address);
}
std::string hexOf(const bmc::Secret &key) {
    return bmc::hex(bmc::ByteView(key.data(), key.size()));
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
// The chat, the number of statements and what was set aside of a group, in one line.
std::string holds(fake::Reader &reader, const std::string &group) {
    std::string all = "chat:";
    for (const auto &message : bmc::GroupStore(*reader.mailbox).messages(group, false))
        all += " " + message.body;
    all += "; statements: " + std::to_string(statementsOf(reader, group).size()) + "; dropped:";
    for (const auto &one : droppedIn(reader, group))
        all += " " + one;
    return all;
}
// An object for nobody, which only moves the scan on.
bmc::Bytes junk(int number) {
    return bmc::Wire::getPubkey(fake::person("zoe").address, kCreated + number);
}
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
// The node's store says another time for when it got what it has, as one that was made anew may.
void receivedAt(fake::Reader &reader, int64_t time) {
    sqlite3 *db = nullptr;
    const std::string file = reader.folder + "/" NTB_OBJECT_DB_FILE;
    CHECK_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
    const std::string sql = "UPDATE objects SET received=" + std::to_string(time);
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
}
// The public encryption key that the mailbox has for somebody of a group, in hex; empty for none.
std::string keyOf(fake::Reader &reader, const std::string &group, const std::string &name) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    const std::string sql = "SELECT lower(hex(encryption)) FROM group_people WHERE "
                            "group_address='" +
                            group + "' AND person='" + fake::person(name).address + "'";
    std::string found;
    const auto keep = [](void *out, int, char **values, char **) {
        *static_cast<std::string *>(out) = values[0] ? values[0] : "";
        return 0;
    };
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), keep, &found, nullptr), SQLITE_OK);
    sqlite3_close(db);
    return found;
}
// The jobs that publish an acknowledgment.
std::vector<bmc::NetworkJob> acknowledgments(fake::Reader &reader) {
    std::vector<bmc::NetworkJob> found;
    for (auto &job : reader.mailbox->jobs())
        if (job.kind == "incoming-ack")
            found.push_back(std::move(job));
    return found;
}
// An acknowledgment that the network would take: its proof of work is done.
bmc::Bytes acknowledgment(uint8_t mark, int64_t expires) {
    bmc::ProofOfWork pow;
    pow.start(bmc::Wire::acknowledgment(bmc::Bytes(32, mark), expires));
    while (!pow.done())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return pow.take();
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

// Anybody who has the key of a chan can name it as the chan of a private group of their own, and
// the chan of a public group is open to all. A message goes to the group that it names, whichever
// of the two is asked first. The groups are asked in the order of their addresses.
TEST(groups_one_chan_two_groups) {
    const auto keysOf = [](const bmc::Identity &chan) {
        bmc::group::ChanKeys keys;
        std::memcpy(keys.key.data(), chan.keys.data() + 32, 32);
        keys.signing = bmc::group::publicKeys(chan).signing;
        return keys;
    };
    for (const Kind kind : {Kind::Private, Kind::Public}) {
        fake::HandmadeGroup friends("alice", "Friends", kind, kCreated);
        admit(friends, {"mallory"});
        for (const bool ahead : {true, false}) {
            std::unique_ptr<fake::HandmadeGroup> other;
            for (int i = 0; !other || (other->address() < friends.address()) != ahead; ++i)
                other = std::make_unique<fake::HandmadeGroup>(
                    "mallory", "Other " + std::to_string(i), Kind::Private, kCreated);
            other->letIn("ben", kDayMade);
            const bmc::Identity &chan = friends.chan(friends.draft.number);
            other->draft.chan = keysOf(chan);

            fake::Reader ben(bmc::test::tempDir(), "ben");
            CHECK(opens(ben, friends, true));
            CHECK(opens(ben, *other, true));
            ben.get(friends.state(kCreated + kHour), kCreated + kHour);
            ben.get(other->state(kCreated + kHour), kCreated + kHour);
            ben.read(kNow);
            CHECK_EQ(chansOf(ben, other->address()).at(0).address,
                     chansOf(ben, friends.address()).at(0).address);

            const int64_t at = kCreated + 2 * kHour;
            ben.get(friends.say("alice", chat("to the friends"), at), at);
            ben.get(friends.say("alice", said(Cmd::Add, "dave"), at), at);
            ben.get(other->send(fake::person("mallory"), chan, chat("to the others"), at), at);
            ben.read(kNow);
            CHECK_EQ(holds(ben, friends.address()),
                     std::string("chat: to the friends; statements: 1; dropped:"));
            CHECK_EQ(holds(ben, other->address()),
                     std::string("chat: to the others; statements: 0; dropped:"));
            CHECK_EQ(ben.members(friends.address()), std::string("alice ben dave mallory"));
            CHECK_EQ(ben.members(other->address()), std::string("ben mallory"));
            // mallory has written to the other group alone, so no key of theirs is learnt here. The
            // state of a private group brings the keys of its members: only a public one can tell.
            const auto mallory = bmc::group::publicKeys(fake::person("mallory")).encryption;
            CHECK_EQ(keyOf(ben, friends.address(), "mallory"),
                     kind == Kind::Private ? bmc::hex(mallory) : std::string());
        }
    }
}

// Two computers of the owner act at the same moment, each from the same state: one puts carol out,
// the other opens the group to all. Both honestly give the new chan the number 2. Both states reach
// everybody, and the public one, which is the newer, has to get its own chan, in whichever order
// they come.
TEST(groups_one_number_two_kinds) {
    fake::HandmadeGroup closed("alice", "Twins", Kind::Private, kCreated);
    fake::HandmadeGroup open("alice", "Twins", Kind::Public, kCreated); // the same coordinator
    CHECK_EQ(closed.address(), open.address());
    for (const char *name : {"ben", "carol"}) {
        closed.letIn(name, kDayMade);
        open.letIn(name, kDayMade);
    }
    const auto first = closed.state(kCreated + kHour); // rev 1, chan 1, private
    const auto firstChan = closed.chanAddress();
    closed.putOut("carol");
    closed.nextChan();
    const auto removal = closed.state(kCreated + 2 * kHour); // rev 2, chan 2, private
    open.draft.number = 2;
    const auto shaOf = [&](const bmc::Bytes &object) {
        return bmc::hash(bmc::Digest::Sha256, bmc::view(bodyOf(object, closed.address())));
    };
    bmc::Bytes opened; // rev 2, chan 2, public
    do {
        open.draft.rev = 1;
        opened = open.state(kCreated + 2 * kHour);
    } while (!(shaOf(opened) < shaOf(removal))); // the lower of two states of one rev is the newer
    const std::vector<std::string> allChans = [&] {
        std::vector<std::string> chans{firstChan, closed.chanAddress(), open.chan(2).address};
        std::sort(chans.begin(), chans.end());
        return chans;
    }();
    open.putOut("carol"); // in the next state, where the number stays
    const auto after = open.state(kCreated + 5 * kHour);
    const auto hello = open.say("alice", chat("hello"), kCreated + 6 * kHour);
    const auto later = open.say("alice", chat("later"), kCreated + 7 * kHour);
    for (const bool privateFirst : {true, false}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, closed, true));
        ben.get(first, kCreated + kHour);
        ben.read(kNow);
        if (privateFirst) {
            ben.get(removal, kCreated + 2 * kHour);
            ben.read(kNow);
        }
        ben.get(opened, kCreated + 2 * kHour + 60);
        ben.read(kNow);
        if (!privateFirst) {
            ben.get(removal, kCreated + 2 * kHour + 120);
            ben.read(kNow);
        }
        CHECK(openGroup(ben, closed.address()).settled.list.kind == Kind::Public);
        ben.get(after, kCreated + 5 * kHour);
        ben.get(hello, kCreated + 6 * kHour);
        ben.readAll(kNow);
        CHECK_EQ(holds(ben, closed.address()), std::string("chat: hello; statements: 0; dropped:"));
        std::vector<std::string> chans;
        for (const auto &chan : chansOf(ben, closed.address()))
            chans.push_back(chan.address);
        std::sort(chans.begin(), chans.end());
        CHECK(chans == allChans);
        // The chan that follows from the numbers is marked, so it is worked out only once.
        for (const auto &chan : chansOf(ben, closed.address()))
            CHECK_EQ(chan.open, chan.address == open.chan(2).address);

        ben.restart();
        ben.get(later, kCreated + 7 * kHour);
        ben.readAll(kNow);
        CHECK_EQ(holds(ben, closed.address()),
                 std::string("chat: hello later; statements: 0; dropped:"));
    }
}

// ynotbit 0.9.0 and older scan on without any group and move the checkpoint. When this version has
// the mailbox again it reads what they have passed, and takes nothing twice.
TEST(groups_scan_without_groups) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "dave"});
    const auto first = friends.state(kCreated + kHour);
    const auto one = friends.say("alice", chat("one"), kCreated + kHour);
    const auto two = friends.say("alice", chat("two"), kCreated + 2 * kHour); // the same chan
    friends.putOut("carol");
    friends.nextChan();
    const auto second = friends.state(kCreated + 2 * kHour);
    const auto three = friends.say("alice", chat("three"), kCreated + 3 * kHour); // the new chan
    const auto leaves = friends.tell("dave", said(Cmd::Leave), kCreated + 3 * kHour);
    for (const char *name : {"alice", "ben"}) {
        const bool owner = std::string(name) == "alice"; // who reads what is sent to coordinator
        fake::Reader reader(bmc::test::tempDir(), name);
        CHECK(opens(reader, friends, true));
        reader.get(first, kCreated + kHour);
        reader.get(one, kCreated + kHour);
        reader.readAll(kNow);
        reader.get(two, kCreated + 2 * kHour);
        reader.get(second, kCreated + 2 * kHour);
        reader.get(three, kCreated + 3 * kHour);
        reader.get(leaves, kCreated + 3 * kHour);
        // The older version.
        reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault, kNow,
                                       512, 150);
        CHECK_EQ(reader.mailbox->checkpoint(), reader.client->cache().after(0).back().sequence);
        CHECK_EQ(holds(reader, friends.address()),
                 std::string("chat: one; statements: 0; dropped:"));
        const auto all =
            std::string("chat: one two three; statements: ") + (owner ? "1" : "0") + "; dropped:";
        const std::string members = owner ? "alice ben" : "alice ben dave";
        reader.restart();
        reader.readAll(kNow);
        CHECK_EQ(holds(reader, friends.address()), all);
        CHECK_EQ(reader.members(friends.address()), members);
        CHECK_EQ(chansOf(reader, friends.address()).size(), size_t(2));
        const auto lines =
            fake::told(bmc::GroupStore(*reader.mailbox).lines(friends.address()), kCreated);
        reader.restart();
        reader.readAll(kNow);
        CHECK_EQ(holds(reader, friends.address()), all);
        CHECK_EQ(fake::told(bmc::GroupStore(*reader.mailbox).lines(friends.address()), kCreated),
                 lines);
    }
}

// The checkpoint goes back to the start for another identity, and read_to goes back with it. What
// an older version passes afterwards is then read, also what is behind the old read_to.
TEST(groups_read_to_follows_back) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.get(friends.say("alice", chat("one"), kCreated + kHour), kCreated + kHour);
    ben.readAll(kNow);
    const auto last = ben.mailbox->checkpoint();
    ben.mailbox->bindIdentities("another set of identities");
    ben.client->delivery().scan(ben.client->cache(), *ben.mailbox, *ben.vault, kNow, 1, 0,
                                &ben.client->groups());
    const auto first = ben.mailbox->checkpoint();
    CHECK(first < last);
    ben.client->delivery().scan(ben.client->cache(), *ben.mailbox, *ben.vault, kNow, 512, 150);
    CHECK_EQ(ben.mailbox->checkpoint(), last);
    ben.restart(); // bindCache() sees what was passed since
    const auto row = bmc::GroupStore(*ben.mailbox).groups().at(0);
    CHECK_EQ(row.pass.from, first);
    CHECK_EQ(row.pass.to, last);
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
    // A chan whose key is damaged opens nothing, and the reading of it ends all the same.
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(state, kCreated + kHour);
    ben.read(kNow);
    damage(ben, "UPDATE group_chans SET key=x'00',pass_from=0,pass_to=1");
    ben.restart();
    ben.readAll(kNow);
    CHECK(openGroup(ben, friends.address()).state);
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

// What the owner, the admins and those who leave say in the chan changes the list at once.

TEST(groups_add_at_once) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(friends.state(kCreated + kHour), kCreated + kHour);
    carol.read(kNow);

    const int64_t at = kCreated + 2 * kHour; // when ben lets dave in
    carol.get(friends.say("ben", said(Cmd::Add, "dave"), at), at + 5);
    carol.read(kNow);
    const auto dave = fake::person("dave");
    const auto once = [&] {
        CHECK_EQ(carol.members(friends.address()), std::string("alice ben carol dave"));
        const auto entry =
            openGroup(carol, friends.address()).settled.list.members.at(dave.address);
        CHECK_EQ(fake::nameOf(entry.by), std::string("ben"));
        CHECK_EQ(entry.day, int(at / kDay));
        CHECK_EQ(statementsOf(carol, friends.address()).size(), size_t(1));
    };
    once();
    const auto kept = statementsOf(carol, friends.address()).at(0);
    CHECK_EQ(kept.statement.arrived, at + 5); // when the node got it
    CHECK_EQ(kept.statement.time, at * 1000);
    CHECK_EQ(kept.expires, at + 28 * kDay);
    CHECK_EQ(kept.chan, friends.chanAddress());
    // The key of whoever was let in is kept, although no state has had them.
    CHECK_EQ(keyOf(carol, friends.address(), "dave"),
             bmc::hex(bmc::group::publicKeys(dave).encryption));
    CHECK_EQ(openGroup(carol, friends.address()).book.once.count(dave.address), size_t(0));
    carol.restart(); // the statements are read from the rows
    once();

    // The next state has dave and nothing in `applied`: they are on the list still once.
    friends.draft.list.members[dave.address] = {int(at / kDay), fake::person("ben").address,
                                                bmc::group::publicKeys(dave).encryption};
    carol.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    carol.read(kNow);
    CHECK(stateOf(carol, friends.address()).list.applied.empty());
    once();
    CHECK(openGroup(carol, friends.address()).settled.fates.at(0) == bmc::group::Fate::Done);
}

TEST(groups_statement_ahead) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const auto member = friends.state(kCreated + kHour);
    friends.draft.list.admins = {fake::person("carol").address};
    const auto admin = friends.state(kCreated + 3 * kHour);
    const auto add = friends.say("carol", said(Cmd::Add, "dave"), kCreated + 2 * kHour);

    // The statement comes while carol is a member, and the state that makes them an admin later.
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(member, kCreated + kHour);
    ben.read(kNow);
    ben.get(add, kCreated + 2 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol"));
    CHECK(droppedIn(ben, friends.address()) == list({"carol add"}));
    CHECK(statementsOf(ben, friends.address()).empty());
    ben.get(admin, kCreated + 3 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
    CHECK(droppedIn(ben, friends.address()).empty());
    CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(1));

    // In one scan, whichever of the two comes first.
    for (const bool stateFirst : {true, false}) {
        fake::Reader reader(bmc::test::tempDir(), "ben");
        CHECK(opens(reader, friends, true));
        reader.get(member, kCreated + kHour);
        reader.read(kNow);
        reader.get(stateFirst ? admin : add, kCreated + 2 * kHour);
        reader.get(stateFirst ? add : admin, kCreated + 3 * kHour);
        reader.read(kNow, 1);
        CHECK_EQ(reader.members(friends.address()), std::string("alice ben carol dave"));
        CHECK(droppedIn(reader, friends.address()).empty());
    }
}

TEST(groups_leave_ahead) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    // ben lets dave in and dave leaves after that, but the leave is read first.
    const auto leave = friends.say("dave", said(Cmd::Leave), kCreated + 3 * kHour);
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), kCreated + 2 * kHour);
    for (const bool oneScan : {false, true}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        ben.get(leave, kCreated + 3 * kHour);
        if (!oneScan) {
            ben.read(kNow);
            CHECK(droppedIn(ben, friends.address()) == list({"dave leave"}));
        }
        ben.get(add, kCreated + 4 * kHour);
        ben.read(kNow);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
        CHECK(droppedIn(ben, friends.address()).empty());
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(2));
    }
}

// Statements in a chan come before the state that gives its key.
TEST(groups_message_ahead) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const auto first = friends.state(kCreated + kHour);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const auto second = friends.state(kCreated + 3 * kHour);
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), kCreated + 2 * kHour);
    const auto start = [&](fake::Reader &reader) {
        CHECK(opens(reader, friends, true));
        reader.get(first, kCreated + kHour);
        reader.read(kNow);
    };
    // In an earlier scan than the key.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        start(ben);
        ben.get(add, kCreated + 2 * kHour);
        ben.read(kNow);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
        CHECK(statementsOf(ben, friends.address()).empty());
        CHECK(droppedIn(ben, friends.address()).empty()); // not even opened
        ben.get(second, kCreated + 3 * kHour);
        ben.read(kNow);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
    }
    // In the same scan.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        start(ben);
        ben.get(add, kCreated + 2 * kHour);
        ben.get(second, kCreated + 3 * kHour);
        ben.read(kNow, 1);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
    }
    // The pass of the chan ends at the last object that was offered before its key came.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        start(ben);
        ben.get(second, kCreated + 3 * kHour);
        ben.get(add, kCreated + 2 * kHour);
        const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
        CHECK_EQ(objects.size(), size_t(2));
        bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                     *ben.vault, kNow);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        CHECK(reading.broadcast(objects[0], *bmc::Wire::header(objects[0].payload)));
        CHECK(!reading.message(objects[1], *bmc::Wire::header(objects[1].payload)));
        reading.settle();
        const auto chans = chansOf(ben, friends.address());
        CHECK_EQ(chans.at(0).address, friends.chanAddress());
        CHECK_EQ(chans.at(0).pass.to, objects[1].sequence);
        CHECK(openGroup(ben, friends.address()).catchingUp);
        reading.catchUp();
        batch.commit();
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
        CHECK(!openGroup(ben, friends.address()).catchingUp);
    }
}

// A chan that the group has left is read for what expires up to 35 days after it was left.
TEST(groups_earlier_chan) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const int64_t earlier = friends.draft.number;
    const auto first = friends.state(kCreated + kHour);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const int64_t left = kCreated + 2 * kHour; // the P of the state that leaves the first chan
    const auto second = friends.state(left);
    // One statement that lives to the last second of the 35 days, and one that lives longer.
    const auto in = friends.sayIn(earlier, "ben", said(Cmd::Add, "dave"), left + 7 * kDay);
    const auto late = friends.sayIn(earlier, "ben", said(Cmd::Add, "erin"), left + 7 * kDay + 1);
    // 0: the two states, then what was said in the first chan. 1: it comes before the program knows
    // that the group has left. 2: the first state comes last, and its chan's own pass reads it.
    for (int order = 0; order < 3; ++order) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(order == 2 ? second : first, kCreated + kHour);
        ben.read(kNow);
        if (order == 0) {
            ben.get(second, left);
            ben.read(kNow);
        }
        ben.get(in, left + 7 * kDay);
        ben.get(late, left + 7 * kDay + 1);
        if (order == 1)
            ben.get(second, left);
        if (order == 2)
            ben.get(first, left);
        ben.read(kNow);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
        // What expires later is not opened, where the program knows by then that the group left.
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(order == 1 ? 2 : 1));
    }
}

// A leave of a public group goes to the coordinator, and only the owner's program can read it.
TEST(groups_leave_public) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    const auto state = friends.state(kCreated + kHour);
    const auto leave = friends.tell("ben", said(Cmd::Leave), kCreated + 2 * kHour);
    // After the state, and after a restart, when the key is worked out again.
    {
        fake::Reader alice(bmc::test::tempDir(), "alice");
        CHECK(opens(alice, friends, true));
        alice.get(state, kCreated + kHour);
        alice.read(kNow);
        alice.restart();
        alice.get(leave, kCreated + 2 * kHour);
        alice.read(kNow);
        CHECK_EQ(alice.members(friends.address()), std::string("alice carol"));
        CHECK(droppedIn(alice, friends.address()).empty());
        const auto kept = statementsOf(alice, friends.address());
        CHECK_EQ(kept.size(), size_t(1));
        CHECK(kept[0].chan.empty()); // it came from no chan
    }
    // The letter came before the group was opened, and before any state.
    {
        fake::Reader alice(bmc::test::tempDir(), "alice");
        alice.get(leave, kCreated + 2 * kHour);
        alice.read(kNow);
        CHECK(opens(alice, friends, true));
        alice.read(kNow);
        alice.get(state, kCreated + 3 * kHour);
        alice.read(kNow);
        CHECK_EQ(alice.members(friends.address()), std::string("alice carol"));
        const auto row = bmc::GroupStore(*alice.mailbox).groups().at(0);
        CHECK_EQ(row.letters.to, int64_t(0)); // looked through
    }
    // A member's program does not see it.
    {
        fake::Reader carol(bmc::test::tempDir(), "carol");
        carol.get(leave, kCreated + 2 * kHour);
        carol.read(kNow);
        CHECK(opens(carol, friends, true));
        carol.get(state, kCreated + 3 * kHour);
        carol.read(kNow);
        carol.get(friends.tell("carol", said(Cmd::Leave), kCreated + 4 * kHour),
                  kCreated + 4 * kHour);
        carol.read(kNow);
        CHECK_EQ(carol.members(friends.address()), std::string("alice ben carol"));
        CHECK(statementsOf(carol, friends.address()).empty());
        CHECK(droppedIn(carol, friends.address()).empty());
    }
}

TEST(groups_strangers) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    ben.get(friends.say("zoe", said(Cmd::Remove, "ben"), at), at);
    ben.get(friends.say("zoe", said(Cmd::Leave), at), at);
    ben.get(friends.say("zoe", chat("hello"), at), at);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
    CHECK(statementsOf(ben, friends.address()).empty());
    CHECK(droppedIn(ben, friends.address()) == list({"zoe chat", "zoe leave", "zoe remove"}));
    CHECK(ben.mailbox->messages().empty()); // none is a letter
    CHECK(acknowledgments(ben).empty());
}

// Who may say what (docs/groups.md, "What a program takes from the chan").
TEST(groups_who_may_say) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"}); // erin is a member in the first state only
    const auto first = friends.state(kCreated + kHour);
    friends.putOut("erin");
    friends.nextChan();
    const auto second = friends.state(kCreated + 2 * kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends, true));
    alice.get(first, kCreated + kHour);
    alice.get(second, kCreated + 2 * kHour);
    alice.read(kNow);

    int64_t at = kCreated + 3 * kHour;
    const auto say = [&](const char *who, bmc::group::Message message) {
        ++at;
        alice.get(friends.say(who, std::move(message), at), at);
    };
    const auto hide = [](Cmd cmd) {
        auto message = said(cmd);
        message.messages = {bmc::Bytes(32, 7)};
        return message;
    };
    const auto post = [] {
        auto message = said(Cmd::Post);
        message.subject = "News";
        message.body = "none";
        return message;
    };
    say("ben", said(Cmd::Add, "dave"));    // an admin
    say("carol", said(Cmd::Add, "frank")); // a member
    say("erin", said(Cmd::Leave));         // who was a member
    say("zoe", said(Cmd::Leave));          // who never was
    say("ben", hide(Cmd::Hide));
    say("carol", hide(Cmd::Hide));
    say("dave", hide(Cmd::Unhide)); // a member by the statement, and no admin
    say("carol", chat("hi"));
    say("dave", chat("hi"));
    say("erin", chat("hi")); // on no list any more
    say("zoe", post());
    // What is nobody's in the chan is passed over, from anybody.
    auto request = said(Cmd::Request);
    request.words = "let me in";
    say("zoe", std::move(request));
    auto accept = said(Cmd::Accept);
    accept.token = bmc::Bytes(16, 1);
    say("carol", std::move(accept));
    // Nobody writes anonymously, and what the chan's own address says is not even kept.
    const auto &chan = friends.chan(friends.draft.number);
    alice.get(friends.send(chan, chan, said(Cmd::Remove, "carol"), at), at);
    alice.get(friends.send(chan, chan, chat("hi"), at), at);
    // Of what is sent to the coordinator only a leave is taken, and in a private group a request
    // to get in.
    alice.get(friends.tell("ben", said(Cmd::Add, "gina"), at), at);
    alice.get(friends.tell("zoe", said(Cmd::Remove, "carol"), at), at);
    alice.get(friends.tell("zoe", chat("hi"), at), at);
    alice.read(kNow);

    CHECK_EQ(alice.members(friends.address()), std::string("alice ben carol dave"));
    CHECK(droppedIn(alice, friends.address()) ==
          list({"carol add", "carol hide", "dave unhide", "erin chat", "zoe leave", "zoe post"}));
    std::vector<std::string> kept;
    for (const auto &seen : statementsOf(alice, friends.address()))
        kept.push_back(fake::nameOf(seen.statement.author) + " " +
                       fake::nameOf(seen.statement.address));
    CHECK(kept == list({"ben dave", "erin erin"}));
    // A key is kept of every member who writes, whatever they write.
    CHECK_EQ(keyOf(alice, friends.address(), "carol"),
             bmc::hex(bmc::group::publicKeys(fake::person("carol")).encryption));
    CHECK(keyOf(alice, friends.address(), "zoe").empty());

    // An admin whom a statement has put out: they are an admin of the newest state still, so their
    // statements are kept, but they are no admin on the list, whose hides are not taken.
    say("alice", said(Cmd::Remove, "ben"));
    alice.read(kNow);
    say("ben", hide(Cmd::Hide));
    say("ben", said(Cmd::Add, "gina"));
    alice.read(kNow);
    // With them, what they had said as an admin is no more.
    CHECK_EQ(alice.members(friends.address()), std::string("alice carol"));
    CHECK(droppedIn(alice, friends.address()) ==
          list({"ben hide", "carol add", "carol hide", "dave unhide", "erin chat", "zoe leave",
                "zoe post"}));
    CHECK_EQ(statementsOf(alice, friends.address()).size(), size_t(4));
}

// Nobody writes anonymously: not even where a state names the address of the chan.
TEST(groups_chan_says_nothing) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    const auto &chan = friends.chan(1);
    friends.draft.list.members[chan.address] = {int(kDayMade), friends.owner.address,
                                                bmc::group::publicKeys(chan).encryption};
    friends.draft.list.admins = {chan.address};
    fake::Reader zoe(bmc::test::tempDir(), "zoe");
    CHECK(opens(zoe, friends));
    zoe.get(friends.state(kCreated + kHour), kCreated + kHour);
    zoe.read(kNow);
    zoe.get(friends.send(chan, chan, said(Cmd::Remove, "ben"), kCreated + 2 * kHour),
            kCreated + 2 * kHour);
    zoe.read(kNow);
    CHECK_EQ(
        openGroup(zoe, friends.address()).settled.list.members.count(fake::person("ben").address),
        size_t(1));
    CHECK(statementsOf(zoe, friends.address()).empty());
    CHECK(droppedIn(zoe, friends.address()).empty());
}

TEST(groups_copy) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), at);
    const auto again = fake::HandmadeGroup::copy(add); // sent again, a day later
    CHECK(add != again);
    const auto once = [&](fake::Reader &reader) {
        const auto kept = statementsOf(reader, friends.address());
        CHECK_EQ(kept.size(), size_t(1));
        CHECK_EQ(kept[0].statement.arrived, at);
    };
    // The one that came first, and then the copy.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        ben.get(add, at);
        ben.read(kNow);
        ben.get(again, at + kDay);
        ben.read(kNow);
        once(ben);
        CHECK(droppedIn(ben, friends.address()).empty());
    }
    // The pass of the chan finds the first one after the scan has read the copy.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        std::vector<bmc::Bytes> junks;
        for (int i = 0; i < 300; ++i)
            junks.push_back(junk(i));
        ben.get(junks, kCreated);
        ben.get(add, at);
        ben.read(kNow);
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        {
            bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                         *ben.vault, kNow);
            bmc::Mailbox::Batch batch(*ben.mailbox);
            const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
            CHECK(reading.broadcast(objects.at(0), *bmc::Wire::header(objects.at(0).payload)));
            reading.settle();
            reading.catchUp(0); // one step, of the broadcasts
            batch.commit();
        }
        CHECK(statementsOf(ben, friends.address()).empty());
        ben.get(again, at + kDay);
        ben.read(kNow);
        once(ben);
    }
}

TEST(groups_arrival) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.add = 3;
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    const int64_t day = (kDayMade + 1) * kDay; // the next one, from its start
    std::vector<bmc::Bytes> adds;
    for (const char *name : {"dave", "erin", "frank", "gina"})
        adds.push_back(friends.say("ben", said(Cmd::Add, name), day + adds.size()));
    // Four on one day, read two days later: three count, those that came first.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        for (size_t i = 0; i < adds.size(); ++i)
            ben.get(adds[i], day + 100 - 10 * int64_t(i)); // the last one first
        ben.read(day + 2 * kDay);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben erin frank gina"));
        const auto kept = statementsOf(ben, friends.address());
        CHECK_EQ(kept.size(), size_t(4));
        for (const auto &seen : kept)
            CHECK(seen.statement.arrived >= day + 70 && seen.statement.arrived <= day + 100);
    }
    // Two on each of two days: all count, however late they are read.
    {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        for (size_t i = 0; i < adds.size(); ++i)
            ben.get(adds[i], day + (i < 2 ? 0 : kDay) + int64_t(i));
        ben.read(day + 3 * kDay);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben dave erin frank gina"));
    }
}

TEST(groups_wrong_group) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    admit(friends, {"carol"});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    auto elsewhere = said(Cmd::Remove, "carol");
    elsewhere.group = fake::person("zoe").address;
    auto removal = said(Cmd::Remove, "carol");
    removal.group = friends.address();
    removal.id = fake::newId();
    removal.time = at * 1000;
    const auto chan = bmc::Wire::publicIdentity(friends.chan(friends.draft.number));
    const std::vector<bmc::Bytes> objects{
        friends.say("ben", std::move(elsewhere), at),
        bmc::Wire::encodeMessage(fake::person("ben"), chan, "With a subject",
                                 bmc::group::writeMessage(removal), at + 28 * kDay),
        bmc::Wire::encodeMessage(fake::person("ben"), chan, "", "no JSON at all", at + 28 * kDay)};
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(state, kCreated + kHour);
    carol.read(kNow);
    for (const auto &object : objects)
        carol.get(object, at);
    carol.read(kNow);
    CHECK_EQ(carol.members(friends.address()), std::string("alice ben carol"));
    CHECK(statementsOf(carol, friends.address()).empty());
    CHECK(droppedIn(carol, friends.address()).empty());
    CHECK(carol.mailbox->messages().empty());

    // The group takes them all the same, so that nobody else reads them.
    bmc::Groups::Reading reading(carol.client->groups(), carol.client->cache(), *carol.mailbox,
                                 *carol.vault, kNow);
    bmc::Mailbox::Batch batch(*carol.mailbox);
    int taken = 0;
    for (const auto &object : carol.client->cache().after(0))
        if (const auto header = bmc::Wire::header(object.payload); header->type == 2) {
            CHECK(reading.message(object, *header));
            ++taken;
        }
    CHECK_EQ(taken, 3);
}

// A message that ended the program once is skipped, as a state is.
TEST(groups_message_crashed) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), kCreated + 2 * kHour);
    const auto hash = bmc::Protocol::inventoryHash(add);
    bmc::ReadingNote(noteOf(ben)).begin(hash);
    ben.restart();
    ben.get(add, kCreated + 2 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
    CHECK(statementsOf(ben, friends.address()).empty());
    CHECK(!ben.mailbox->setting("group-skip:" + hash).empty());
    bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                 *ben.vault, kNow);
    bmc::Mailbox::Batch batch(*ben.mailbox);
    const auto object = ben.client->cache().object(hash);
    CHECK(object && reading.message(*object, *bmc::Wire::header(object->payload)));
}

// The same objects, in any order and in any number of steps, give one list.
TEST(groups_any_order) {
    const std::vector<std::string> names{"ben", "carol", "dave", "erin", "frank", "gina"};
    const std::vector<std::string> authors{"alice", "ben",  "ben",  "carol",
                                           "carol", "dave", "erin", "zoe"};
    std::mt19937 random(11);
    const auto below = [&](size_t n) { return size_t(random() % n); };
    // By hand: std::shuffle draws other numbers in other standard libraries, and a failure on one
    // platform could not be repeated on another.
    const auto shuffle = [&](std::vector<size_t> &all) {
        for (size_t i = all.size(); i > 1; --i)
            std::swap(all[i - 1], all[below(i)]);
    };
    int changed = 0; // groups whose list is not that of their last state
    for (int group = 0; group < 10; ++group) {
        fake::HandmadeGroup friends("alice", "Order " + std::to_string(group),
                                    group % 2 ? Kind::Public : Kind::Private, kCreated);
        for (const char *name : {"ben", "carol", "dave", "erin"})
            friends.letIn(name, kDayMade);
        friends.draft.list.admins = {fake::person("ben").address, fake::person("carol").address};
        friends.nextChan();

        std::vector<std::pair<bmc::Bytes, int64_t>> objects; // each with when the node got it
        std::vector<int64_t> numbers;                        // of the chans the group has had
        const size_t dismissed = 1 + below(2); // the state that has carol as an admin no more
        for (size_t i = 0; i < 3; ++i) {
            if (i) { // the owner puts people in and out, and bans one now and then
                const auto name = names[2 + below(4)];
                const auto address = fake::person(name).address;
                if (below(2)) {
                    friends.draft.list.banned->erase(address);
                    friends.letIn(name, kDayMade);
                } else {
                    friends.putOut(name);
                    if (below(2))
                        (*friends.draft.list.banned)[address] = friends.owner.address;
                }
                if (i == dismissed)
                    std::erase(friends.draft.list.admins, fake::person("carol").address);
                if (below(2))
                    friends.nextChan();
            }
            numbers.push_back(friends.draft.number);
            const int64_t published = kCreated + (1 + 9 * int64_t(i)) * kHour;
            objects.emplace_back(friends.state(published), published);
        }
        for (int i = 0; i < 12; ++i) {
            const auto author = authors[below(authors.size())];
            const auto about = names[below(names.size())];
            const int64_t at = kCreated + (2 + int64_t(below(28))) * kHour;
            bmc::group::Message message;
            switch (below(10)) {
            case 0:
            case 1:
            case 2:
                message = said(Cmd::Add, about);
                break;
            case 3:
                message = said(Cmd::Remove, about);
                break;
            case 4:
                message = said(Cmd::Ban, about);
                break;
            case 5:
                message = said(Cmd::Unban, about);
                break;
            case 6:
            case 7:
            case 8:
                message = said(Cmd::Leave);
                break;
            default:
                message = chat("hello " + std::to_string(i));
            }
            // Into any chan the group has had; a leave of a public group also to the coordinator.
            const int64_t number = numbers[below(numbers.size())];
            const bool told = message.cmd == Cmd::Leave && group % 2 && below(2);
            objects.emplace_back(told ? friends.tell(author, std::move(message), at)
                                      : friends.sayIn(number, author, std::move(message), at),
                                 at + int64_t(below(3000)));
        }

        std::vector<size_t> order(objects.size());
        std::iota(order.begin(), order.end(), size_t(0));
        std::optional<bmc::group::List> one;
        bmc::group::Version version;
        // All at once, twice; one by one; and in a few steps with the program closed in between.
        for (int way = 0; way < 4; ++way) {
            shuffle(order);
            fake::Reader alice(bmc::test::tempDir(), "alice");
            CHECK(opens(alice, friends, true));
            for (size_t i = 0; i < order.size(); ++i) {
                alice.get(objects[order[i]].first, objects[order[i]].second);
                if (way == 2)
                    alice.read(kNow, 1);
                if (way == 3 && i % 4 == 3) {
                    alice.read(kNow, 1);
                    alice.restart();
                }
            }
            alice.readAll(kNow);
            const auto &shown = openGroup(alice, friends.address());
            CHECK(shown.state);
            if (!one) {
                one = shown.settled.list;
                version = bmc::group::versionOf(*shown.state);
                changed += !(shown.settled.list == shown.state->list);
            } else {
                CHECK(shown.settled.list == *one);
                CHECK(bmc::group::versionOf(*shown.state) == version);
            }
        }
    }
    CHECK(changed >= 5); // the statements take part
}

// A batch that fails leaves what was dropped where it was, and the next step has it.
TEST(groups_failed_statements) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const auto member = friends.state(kCreated + kHour);
    friends.draft.list.admins = {fake::person("carol").address};
    const auto admin = friends.state(kCreated + 3 * kHour);
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(member, kCreated + kHour);
    ben.read(kNow);
    ben.get(friends.say("carol", said(Cmd::Add, "dave"), kCreated + 2 * kHour),
            kCreated + 2 * kHour);
    ben.read(kNow);
    CHECK(droppedIn(ben, friends.address()) == list({"carol add"}));
    ben.get(admin, kCreated + 3 * kHour);
    const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
    CHECK_EQ(objects.size(), size_t(1));
    struct Fails {};
    try {
        bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                     *ben.vault, kNow);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        CHECK(reading.broadcast(objects[0], *bmc::Wire::header(objects[0].payload)));
        reading.settle();
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(1));
        CHECK(droppedIn(ben, friends.address()).empty());
        throw Fails{};
    } catch (const Fails &) {
    }
    CHECK(statementsOf(ben, friends.address()).empty()); // rolled back
    CHECK(droppedIn(ben, friends.address()) == list({"carol add"}));
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol"));
    ben.read(kNow, 1);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
    CHECK(droppedIn(ben, friends.address()).empty());
}

// What was dropped is read back 256 objects at a time, and the next call goes on, also in a program
// that was closed meanwhile.
TEST(groups_dropped_slices) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    friends.nextChan();
    const auto member = friends.state(kCreated + kHour);
    friends.draft.list.admins = {fake::person("carol").address};
    const auto admin = friends.state(kCreated + 3 * kHour);
    std::vector<bmc::Bytes> adds;
    for (int i = 0; i < 300; ++i)
        adds.push_back(friends.say("carol", fake::newcomer(i), kCreated + 2 * kHour));
    for (const bool restarts : {false, true}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(member, kCreated + kHour);
        ben.read(kNow);
        ben.get(adds, kCreated + 2 * kHour);
        ben.readAll(kNow);
        const bmc::GroupStore store(*ben.mailbox);
        CHECK_EQ(store.dropped(friends.address()).size(), size_t(300));
        ben.get(admin, kCreated + 3 * kHour);
        {
            bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                         *ben.vault, kNow);
            bmc::Mailbox::Batch batch(*ben.mailbox);
            const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
            CHECK(reading.broadcast(objects.at(0), *bmc::Wire::header(objects.at(0).payload)));
            reading.settle();
            ben.mailbox->advance(objects.at(0).sequence);
            batch.commit();
        }
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(256));
        CHECK_EQ(store.dropped(friends.address()).size(), size_t(44));
        CHECK(openGroup(ben, friends.address()).catchingUp);
        if (restarts)
            ben.restart();
        CHECK(openGroup(ben, friends.address()).catchingUp);
        ben.readAll(kNow);
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(300));
        CHECK(bmc::GroupStore(*ben.mailbox).dropped(friends.address()).empty());
        CHECK_EQ(openGroup(ben, friends.address()).settled.list.members.size(), size_t(53));
    }

    // Chats that may be said now are read again in slices too, though none of them is a statement.
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(member, kCreated + kHour);
    ben.read(kNow);
    std::vector<bmc::Bytes> chats;
    for (int i = 0; i < 300; ++i)
        chats.push_back(friends.say("zoe", chat("hi " + std::to_string(i)), kCreated + 2 * kHour));
    ben.get(chats, kCreated + 2 * kHour);
    ben.readAll(kNow);
    friends.letIn("zoe", kDayMade);
    ben.get(friends.state(kCreated + 4 * kHour), kCreated + 4 * kHour);
    {
        bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                     *ben.vault, kNow);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
        CHECK(reading.broadcast(objects.at(0), *bmc::Wire::header(objects.at(0).payload)));
        reading.settle();
        ben.mailbox->advance(objects.at(0).sequence);
        batch.commit();
    }
    CHECK_EQ(bmc::GroupStore(*ben.mailbox).dropped(friends.address()).size(), size_t(44));
    CHECK(openGroup(ben, friends.address()).catchingUp);
    ben.readAll(kNow);
    CHECK(bmc::GroupStore(*ben.mailbox).dropped(friends.address()).empty());
}

// Somebody with the key of the chan, and an admin who adds without end: all is read, and the limit
// for a day holds.
TEST(groups_flood) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    std::vector<bmc::Bytes> objects;
    for (int i = 0; i < 700; ++i) {
        objects.push_back(friends.say("ben", fake::newcomer(i), at));
        objects.push_back(friends.say("zoe", chat("buy " + std::to_string(i)), at));
    }
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(state, kCreated + kHour);
    ben.read(kNow);
    { // as many rows as are kept of what was dropped, all older than what comes now
        bmc::GroupStore store(*ben.mailbox);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        for (int i = 0; i < 20000; ++i)
            store.drop(friends.address(), {std::to_string(i), "BM-nobody", Cmd::Chat, "BM-x", 0});
        batch.commit();
    }
    ben.get(objects, at);
    ben.readAll(kNow);
    CHECK_EQ(openGroup(ben, friends.address()).settled.list.members.size(), size_t(52));
    CHECK(!openGroup(ben, friends.address()).catchingUp);
    CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(700));
    const auto dropped = bmc::GroupStore(*ben.mailbox).dropped(friends.address());
    CHECK_EQ(dropped.size(), size_t(20000));
    CHECK_EQ(
        std::count_if(dropped.begin(), dropped.end(),
                      [](const auto &row) { return row.sender == fake::person("zoe").address; }),
        std::ptrdiff_t(700));
    CHECK_EQ(ben.mailbox->checkpoint(), ben.client->cache().after(0, 10000).back().sequence);
}

// The 20,000 hold also when nothing comes but what a stranger says in the chat.
TEST(groups_strangers_are_trimmed) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const int64_t at = kCreated + 2 * kHour;
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    {
        bmc::GroupStore store(*ben.mailbox);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        for (int i = 0; i < 20000; ++i)
            store.drop(friends.address(),
                       {std::to_string(i), "BM-nobody", Cmd::Chat, "BM-x", i + 1});
        batch.commit();
    }
    ben.get(friends.say("zoe", chat("buy"), at), at);
    ben.readAll(kNow);
    const auto dropped = bmc::GroupStore(*ben.mailbox).dropped(friends.address());
    CHECK_EQ(dropped.size(), size_t(20000));
    CHECK_EQ(std::count_if(dropped.begin(), dropped.end(),
                           [](const auto &row) { return row.object == "0"; }),
             std::ptrdiff_t(0)); // the oldest
    CHECK_EQ(
        std::count_if(dropped.begin(), dropped.end(),
                      [](const auto &row) { return row.sender == fake::person("zoe").address; }),
        std::ptrdiff_t(1));
}

// When more than 4 MB of messages wait, they are taken before settle() is asked.
TEST(groups_many_messages_at_once) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    ben.get(friends.say("ben", said(Cmd::Add, "dave"), at), at);
    const std::string large(200000, 'x');
    for (int i = 0; i < 24; ++i)
        ben.get(friends.say("ben", chat(large), at + i), at);
    bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                 *ben.vault, kNow);
    bmc::Mailbox::Batch batch(*ben.mailbox);
    for (const auto &object : ben.client->cache().after(ben.mailbox->checkpoint()))
        CHECK(reading.message(object, *bmc::Wire::header(object.payload)));
    CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(1));
}

// Statements from long before the newest state are forgotten. The list stays, also after the
// node's store is read anew, as it is for another identity.
TEST(groups_old_statements) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"ola"});
    const auto first = friends.state(kCreated + kHour);
    const int64_t next = kCreated + 40 * kDay; // the P of the next state
    const int64_t gone = next - 36 * kDay, kept = next - 30 * kDay;
    const auto old = friends.say("ben", said(Cmd::Add, "dave"), gone);
    const auto recent = friends.say("ben", said(Cmd::Add, "erin"), kept);
    friends.letIn("dave", gone / kDay); // the owner's program has taken both in
    friends.letIn("erin", kept / kDay);
    const auto second = friends.state(next);
    fake::Reader ola(bmc::test::tempDir(), "ola");
    CHECK(opens(ola, friends, true));
    ola.get(first, kCreated + kHour);
    ola.get(old, gone);
    ola.get(recent, kept);
    ola.read(kept);
    CHECK_EQ(statementsOf(ola, friends.address()).size(), size_t(2));
    ola.get(second, next);
    ola.read(next);
    const auto erins = [&] {
        const auto left = statementsOf(ola, friends.address());
        CHECK_EQ(left.size(), size_t(1));
        CHECK_EQ(fake::nameOf(left.at(0).statement.address), std::string("erin"));
    };
    erins();
    const auto before = openGroup(ola, friends.address()).settled.list;
    CHECK_EQ(before.members.size(), size_t(5));

    damage(ola, "DELETE FROM group_statements"); // so that reading anew shows
    ola.restart();
    ola.vault->addIdentity("a second identity");
    ola.readAll(next + kHour);
    erins();
    CHECK(openGroup(ola, friends.address()).settled.list == before);
}

// Only a state moves the day from which statements are old. One that comes after it, as old as
// that, stays until the next state.
TEST(groups_old_statement_after_the_state) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"ola"});
    fake::Reader ola(bmc::test::tempDir(), "ola");
    fake::join(ola, friends);
    const int64_t later = kCreated + 40 * kDay;
    ola.get(friends.state(later), later);
    ola.read(later);
    ola.get(friends.say("ben", said(Cmd::Add, "dave"), kCreated + 2 * kHour), later);
    ola.read(later);
    CHECK_EQ(statementsOf(ola, friends.address()).size(), size_t(1));
    ola.get(friends.state(later + 1), later + 1);
    ola.read(later + 1);
    CHECK(statementsOf(ola, friends.address()).empty());
}

// Whoever was a member once can say `leave` for ever, so of one person only the 100 latest are
// kept: by time, and at the same time by the tag, byte by byte. It does not matter in which order
// they came. What else they said stays, and so does what others said.
TEST(groups_many_leaves) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    admit(friends, {"carol", "dave"});
    const auto dave = fake::person("dave").address;
    friends.draft.list.admins.push_back(dave);
    const auto first = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    const std::vector<bmc::Bytes> before{first, friends.say("dave", said(Cmd::Add, "erin"), at),
                                         friends.say("carol", said(Cmd::Leave), at + 1),
                                         friends.say("carol", said(Cmd::Leave), at + 2)};
    friends.putOut("dave");
    const auto second = friends.state(kCreated + 3 * kHour);
    // 70 at one time and 60 later, so the boundary of the 100 cuts the 70 apart by their tags.
    std::vector<bmc::Bytes> leaves;
    std::vector<bmc::group::Statement> all;
    for (int i = 0; i < 130; ++i) {
        auto leave = said(Cmd::Leave);
        leave.id = fake::newId();
        const int64_t time = i < 70 ? at + 100 : at + 101 + i;
        all.push_back({Cmd::Leave, dave, dave, bmc::group::tagOf(dave, leave.id), time * 1000});
        leaves.push_back(i % 2 ? friends.say("dave", std::move(leave), time)
                               : friends.tell("dave", std::move(leave), time));
    }
    std::sort(all.begin(), all.end(),
              [](const auto &a, const auto &b) { return bmc::group::later(a, b); });
    using Kept = std::multiset<std::pair<int64_t, bmc::group::Tag>>;
    Kept latest;
    for (size_t i = 0; i < 100; ++i)
        latest.insert({all[i].time, all[i].tag});
    const auto davesLeaves = [&dave](const std::vector<bmc::group::SeenStatement> &statements) {
        Kept found;
        for (const auto &seen : statements)
            if (seen.statement.act == Cmd::Leave && seen.statement.author == dave)
                found.insert({seen.statement.time, seen.statement.tag});
        return found;
    };
    // The rows and the book say the same: the 100, the two of carol and what dave added.
    const auto check = [&](fake::Reader &reader) {
        const auto rows = statementsOf(reader, friends.address());
        CHECK_EQ(davesLeaves(rows).size(), size_t(100));
        CHECK(davesLeaves(rows) == latest);
        CHECK_EQ(rows.size(), size_t(103));
        const auto &book = openGroup(reader, friends.address()).book.statements;
        CHECK_EQ(book.size(), size_t(103));
        CHECK(davesLeaves(book) == latest);
    };

    const auto owner = [&](fake::Reader &reader) {
        CHECK(opens(reader, friends, true));
        reader.get(before, kCreated + kHour);
        reader.readAll(kNow);
        reader.get(second, kCreated + 3 * kHour);
        reader.readAll(kNow);
    };
    fake::Reader inOrder(bmc::test::tempDir(), "alice");
    owner(inOrder);
    inOrder.get(leaves, at + 300);
    inOrder.readAll(kNow);
    check(inOrder);
    fake::Reader backwards(bmc::test::tempDir(), "alice");
    owner(backwards);
    std::reverse(leaves.begin(), leaves.end());
    for (size_t i = 0; i < leaves.size(); i += 17) {
        const std::vector<bmc::Bytes> portion(leaves.begin() + i,
                                              leaves.begin() + std::min(i + 17, leaves.size()));
        backwards.get(portion, at + 300);
        backwards.readAll(kNow);
    }
    check(backwards);
    backwards.restart();
    check(backwards);

    // A later add by the owner lets dave in, whatever is left of the leaves.
    CHECK_EQ(backwards.members(friends.address()), std::string("alice ben"));
    backwards.get(friends.say("alice", said(Cmd::Add, "dave"), kCreated + 5 * kHour),
                  kCreated + 5 * kHour);
    backwards.readAll(kNow);
    CHECK_EQ(backwards.members(friends.address()), std::string("alice ben dave"));
}

// With all read, a step asks for no row of a group: with the tables gone it goes on as before. The
// passes and whether something is to be read again are in memory.
TEST(groups_idle_step) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const int64_t at = kCreated + 2 * kHour, later = kCreated + 40 * kDay;
    fake::Reader alice(bmc::test::tempDir(), "alice");
    fake::join(alice, friends);
    alice.get({friends.say("ben", chat("hi"), at), friends.say("zoe", chat("hi"), at),
               friends.say("ben", said(Cmd::Add, "dave"), at)},
              at);
    alice.readAll(kNow);
    CHECK(droppedIn(alice, friends.address()) == list({"zoe chat"}));
    // Forgetting old statements lets nobody say more, so nothing is read again for it.
    alice.get(friends.state(later), later);
    fake::settleOnce(alice);
    CHECK(statementsOf(alice, friends.address()).empty());
    CHECK(!openGroup(alice, friends.address()).catchingUp);
    alice.restart();
    CHECK(!openGroup(alice, friends.address()).catchingUp); // as the rows say
    alice.readAll(kNow);
    damage(alice, "DROP TABLE group_states; DROP TABLE group_people; DROP TABLE group_chans;"
                  "DROP TABLE group_statements; DROP TABLE group_messages;"
                  "DROP TABLE group_hides; DROP TABLE group_lines; DROP TABLE group_requests;"
                  "DROP TABLE group_dropped; DROP TABLE group_outbox; DROP TABLE group_tags;"
                  "DROP TABLE group_list");
    for (int i = 0; i < 3; ++i)
        CHECK(alice.client->step(kNow, false).upToDate);
    CHECK(!openGroup(alice, friends.address()).catchingUp);
}

// A pass over what was sent to the coordinator keeps the reading going, also when it is the only
// one left.
TEST(groups_letters_pass_goes_on) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    fake::Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends, true));
    // ben's leave comes before the state, whose title gives the keys that open it.
    alice.get(friends.tell("ben", said(Cmd::Leave), kCreated + 2 * kHour), kCreated + 2 * kHour);
    alice.get(friends.state(kCreated + kHour), kCreated + kHour);
    // What the scan has not passed goes to one Reading. Then it catches up as long as `budget`
    // says, and not at all for a budget below 0.
    const auto step = [&](int budget) {
        bmc::Groups::Reading reading(alice.client->groups(), alice.client->cache(), *alice.mailbox,
                                     *alice.vault, kNow);
        bmc::Mailbox::Batch batch(*alice.mailbox);
        for (const auto &object : alice.client->cache().after(alice.mailbox->checkpoint(), 100)) {
            const auto header = *bmc::Wire::header(object.payload);
            header.type == 3 ? reading.broadcast(object, header) : reading.message(object, header);
            alice.mailbox->advance(object.sequence);
        }
        budget < 0 ? reading.settle() : reading.catchUp(budget);
        batch.commit();
    };
    step(-1);
    step(0); // one step of a pass: that of the chan
    CHECK(openGroup(alice, friends.address()).catchingUp);
    CHECK_EQ(alice.members(friends.address()), std::string("alice ben"));
    alice.readAll(kNow);
    CHECK_EQ(alice.members(friends.address()), std::string("alice"));
}

// What was set aside is passed over when its sender may say it, if it is gone from the node's
// store, or is one that is skipped, as what has ended the program before.
TEST(groups_dropped_and_gone) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const int64_t at = kCreated + 2 * kHour;
    fake::Reader ben(bmc::test::tempDir(), "ben");
    fake::join(ben, friends);
    const auto hello = friends.say("zoe", chat("hello"), at);
    const auto skipped = friends.say("zoe", chat("skipped"), at);
    ben.get({hello, skipped}, at);
    ben.readAll(kNow);
    CHECK(droppedIn(ben, friends.address()) == list({"zoe chat", "zoe chat"}));
    ben.mailbox->setSetting("group-skip:" + bmc::Protocol::inventoryHash(skipped), "1");
    ben.restart();
    sqlite3 *db = nullptr;
    const std::string file = ben.folder + "/" NTB_OBJECT_DB_FILE;
    CHECK_EQ(sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
    const std::string sql =
        "DELETE FROM objects WHERE hash=x'" + bmc::Protocol::inventoryHash(hello) + "'";
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    CHECK_EQ(sqlite3_changes(db), 1);
    sqlite3_close(db);
    friends.letIn("zoe", kDayMade);
    friends.nextChan();
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    ben.readAll(kNow);
    CHECK(droppedIn(ben, friends.address()).empty());
    CHECK_EQ(holds(ben, friends.address()), std::string("chat:; statements: 0; dropped:"));
}

// The pass over what was sent to the coordinator is opened with the first title, and no later state
// opens it again.
TEST(groups_letters_pass_opens_once) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    fake::Reader alice(bmc::test::tempDir(), "alice");
    fake::join(alice, friends);
    alice.readAll(kNow);
    const auto letters = [&] { return bmc::GroupStore(*alice.mailbox).groups().at(0).letters; };
    CHECK(!letters().isOpen());
    friends.letIn("carol", kDayMade);
    alice.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    fake::settleOnce(alice);
    CHECK_EQ(alice.members(friends.address()), std::string("alice ben carol"));
    CHECK(!letters().isOpen());
}

// Letters and chats come in as before beside a group, and only the letter is acknowledged.
TEST(groups_letters_as_before) {
    const int64_t now = bmc::now(); // a chat that has expired is refused
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, now - 3 * kDay);
    admit(friends, {"vera"});
    fake::Reader vera(bmc::test::tempDir(), "vera");
    const auto chan = vera.vault->addChannel("the chan of the letters test beside a group", "");
    bmc::PublicIdentity toChan;
    for (const auto &identity : vera.vault->identities())
        if (identity.address == chan)
            toChan = bmc::Wire::publicIdentity(identity);
    CHECK(opens(vera, friends, true));
    vera.get(friends.state(now - kHour), now - kHour);
    vera.read(now);

    const auto letter = acknowledgment(1, now + kDay);
    const auto zoe = fake::person("zoe");
    const auto toVera = bmc::Wire::publicIdentity(fake::person("vera"));
    vera.get(bmc::Wire::encodeMessage(zoe, toVera, "A letter", "Hello", now + kDay, letter), now);
    vera.get(bmc::Wire::encodeMessage(zoe, toVera, "", bmc::chatMessageBody(1, "Hi"), now + kDay),
             now);
    vera.get(bmc::Wire::encodeMessage(zoe, toChan, "To the chan", "Hello all", now + kDay,
                                      acknowledgment(2, now + kDay)),
             now);
    auto add = said(Cmd::Add, "dave");
    add.group = friends.address();
    add.id = fake::newId();
    add.time = now * 1000;
    vera.get(bmc::Wire::encodeMessage(
                 fake::person("ben"), bmc::Wire::publicIdentity(friends.chan(friends.draft.number)),
                 "", bmc::group::writeMessage(add), now + 28 * kDay, acknowledgment(3, now + kDay)),
             now);
    vera.read(now);
    CHECK(subjects(vera, "Inbox") == list({"A letter"}));
    CHECK(subjects(vera, "Channels") == list({"To the chan"}));
    CHECK_EQ(vera.mailbox->messages().size(), size_t(2));
    CHECK_EQ(vera.mailbox->chatMessages(vera.me, zoe.address).size(), size_t(1));
    CHECK_EQ(vera.members(friends.address()), std::string("alice ben dave vera"));
    const auto acks = acknowledgments(vera);
    CHECK_EQ(acks.size(), size_t(1));
    CHECK(acks.at(0).payload == letter);
}

// A copy that the node got earlier, of a statement of a group whose state can be read no more:
// it is taken, and nothing stops the rest of the mail.
TEST(groups_copy_without_state) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), at);
    ben.get(add, at + 10);
    ben.read(kNow);
    damage(ben, "UPDATE group_states SET object=x'00'");
    ben.restart();
    ben.get(fake::HandmadeGroup::copy(add), at);
    ben.read(kNow);
    CHECK(!openGroup(ben, friends.address()).state);
    CHECK_EQ(statementsOf(ben, friends.address()).at(0).statement.arrived, at);
    CHECK_EQ(ben.mailbox->checkpoint(), ben.client->cache().after(0).back().sequence);
}

// Somebody whom a statement let in and another took out again, before a state had them, may still
// say that they leave.
TEST(groups_leave_of_the_removed) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    ben.get(friends.say("ben", said(Cmd::Add, "dave"), at), at);
    ben.get(friends.say("ben", said(Cmd::Remove, "dave"), at + 1), at + 1);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
    ben.get(friends.say("dave", said(Cmd::Leave), at + 2), at + 2);
    ben.read(kNow);
    CHECK(droppedIn(ben, friends.address()).empty());
    CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(3));
}

// Who was let in and put out by statements alone has left when they say so, also after a restart:
// the owner may dismiss the admin who put them out, and then nothing but the leave keeps them out.
// The leave of somebody whose add only waits is kept as well.
TEST(groups_leave_after_a_restart) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.add = 1; // the first that ben adds counts, the next waits
    admit(friends, {"carol"});
    friends.draft.list.admins.push_back(fake::person("carol").address);
    const auto first = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    const std::vector<bmc::Bytes> spoken{friends.say("ben", said(Cmd::Add, "erin"), at),
                                         friends.say("ben", said(Cmd::Add, "dave"), at + 1),
                                         friends.say("carol", said(Cmd::Remove, "erin"), at + 2)};
    const std::vector<bmc::Bytes> leaves{friends.say("erin", said(Cmd::Leave), at + 3),
                                         friends.say("dave", said(Cmd::Leave), at + 4)};
    friends.draft.list.admins = {fake::person("ben").address};
    const auto dismissed = friends.state(kCreated + 3 * kHour);
    for (const bool left : {true, false}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(first, kCreated + kHour);
        ben.get(spoken, at + 2);
        ben.readAll(kNow);
        CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol"));
        ben.restart();
        if (left)
            ben.get(leaves, at + 4);
        ben.readAll(kNow);
        CHECK(droppedIn(ben, friends.address()).empty());
        CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(left ? 5 : 3));
        ben.get(dismissed, kCreated + 3 * kHour);
        ben.readAll(kNow);
        CHECK_EQ(ben.members(friends.address()),
                 std::string(left ? "alice ben carol" : "alice ben carol erin"));
    }
}

// What is read again lets somebody else say what was set aside, and that is read in the same
// call: the add of ben once ben is an admin, and then the leave of whom it let in.
TEST(groups_read_again_in_one_call) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(friends.state(kCreated + kHour), kCreated + kHour);
    ben.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    ben.get(friends.say("ben", said(Cmd::Add, "dave"), at), at);
    ben.get(friends.say("dave", said(Cmd::Leave), at + 1), at + 1);
    ben.read(kNow);
    CHECK(droppedIn(ben, friends.address()) == list({"ben add", "dave leave"}));
    friends.draft.list.admins = {fake::person("ben").address};
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    {
        bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                     *ben.vault, kNow);
        bmc::Mailbox::Batch batch(*ben.mailbox);
        const auto objects = ben.client->cache().after(ben.mailbox->checkpoint());
        CHECK(reading.broadcast(objects.at(0), *bmc::Wire::header(objects.at(0).payload)));
        reading.settle(); // one call
        ben.mailbox->advance(objects.at(0).sequence);
        batch.commit();
    }
    CHECK(droppedIn(ben, friends.address()).empty());
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
}

// A `time` more than 3 hours after the expiry less 28 days counts in no program at any time, so
// such a statement is not kept: not among the statements, and not among what was set aside.
TEST(groups_statement_of_a_time_to_come) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"erin"});
    const auto first = friends.state(kCreated + kHour);
    const int64_t earlier = friends.draft.number;
    friends.putOut("erin");
    friends.nextChan();
    const auto second = friends.state(kCreated + 2 * kHour);
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(first, kCreated + kHour);
    ben.get(second, kCreated + 2 * kHour);
    ben.read(kNow);

    const int64_t at = kCreated + 3 * kHour;
    const auto dated = [](bmc::group::Message message, int64_t time) {
        message.time = time * 1000;
        return message;
    };
    // Each expires 28 days after `at`, so its time may be 3 hours after `at` and no more.
    ben.get(friends.say("ben", dated(said(Cmd::Add, "dave"), at + 3 * kHour), at), at);
    ben.get(friends.say("ben", dated(said(Cmd::Add, "frank"), at + 3 * kHour + 1), at), at);
    // erin was a member once, zoe never was one.
    ben.get(friends.sayIn(earlier, "erin", dated(said(Cmd::Leave), at + 400 * kDay), at), at);
    ben.get(friends.sayIn(earlier, "erin", said(Cmd::Leave), at), at);
    ben.get(friends.say("zoe", dated(said(Cmd::Remove, "ben"), at + 400 * kDay), at), at);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben dave"));
    std::vector<std::string> kept;
    for (const auto &seen : statementsOf(ben, friends.address()))
        kept.push_back(fake::nameOf(seen.statement.author) + " " +
                       fake::nameOf(seen.statement.address));
    CHECK(kept == list({"ben dave", "erin erin"}));
    CHECK(droppedIn(ben, friends.address()).empty());
}

// A statement that is read again arrived when the node got it first, also when the node's store
// has another time for it by then.
TEST(groups_read_again_arrival) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.nextChan();
    const auto first = friends.state(kCreated + kHour);
    friends.draft.list.admins = {fake::person("ben").address};
    const auto second = friends.state(kCreated + 3 * kHour);
    const int64_t at = kCreated + 2 * kHour, later = at + kDay;
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), at);
    // The earlier of the two times counts: that of the row of what was set aside, or the store's.
    for (const auto &[then, now] : {std::pair{at, later}, std::pair{later, at}}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(first, kCreated + kHour);
        ben.read(kNow);
        ben.get(add, then);
        ben.read(kNow);
        CHECK(droppedIn(ben, friends.address()) == list({"ben add"}));
        receivedAt(ben, now);
        ben.get(second, kCreated + 3 * kHour);
        ben.read(kNow);
        CHECK(droppedIn(ben, friends.address()).empty());
        CHECK_EQ(statementsOf(ben, friends.address()).at(0).statement.arrived, at);
    }
}

// What was sent to the coordinator is read again too: dave's leave, which is read before anybody
// has let dave in.
TEST(groups_leave_ahead_public) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends, true));
    alice.get(friends.state(kCreated + kHour), kCreated + kHour);
    alice.read(kNow);
    const int64_t at = kCreated + 2 * kHour;
    alice.get(friends.tell("dave", said(Cmd::Leave), at + 1), at + 1);
    alice.read(kNow);
    CHECK(droppedIn(alice, friends.address()) == list({"dave leave"}));
    alice.get(friends.say("ben", said(Cmd::Add, "dave"), at), at + 2);
    alice.read(kNow);
    CHECK_EQ(alice.members(friends.address()), std::string("alice ben"));
    CHECK(droppedIn(alice, friends.address()).empty());
}

// A key is kept of a member who writes, and of nobody else. Only a public group shows that: the
// state of a private one brings the keys of all.
TEST(groups_key_of_a_writer) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("carol", kDayMade);
    fake::Reader alice(bmc::test::tempDir(), "alice");
    fake::join(alice, friends);
    CHECK(keyOf(alice, friends.address(), "carol").empty());
    const int64_t at = kCreated + 2 * kHour;
    alice.get({friends.say("carol", chat("hi"), at), friends.say("zoe", chat("hi"), at)}, at);
    alice.read(kNow);
    CHECK_EQ(keyOf(alice, friends.address(), "carol"),
             bmc::hex(bmc::group::publicKeys(fake::person("carol")).encryption));
    CHECK(keyOf(alice, friends.address(), "zoe").empty());
}

// What a state says of its members is kept: the day each joined, who let them in and their key.
TEST(groups_people_of_a_state) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    fake::join(carol, friends);
    CHECK(bmc::GroupStore(*carol.mailbox).people(friends.address()) == friends.draft.list.members);
}
