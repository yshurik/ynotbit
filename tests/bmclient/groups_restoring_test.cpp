// The owner's other computer (docs/groups.md, "Messages": `owner`). A group comes to it by itself,
// from the `owner` message of the coordinator, or by its title, and can be removed from a mailbox.
#include "group_world.h"
#include <bmc/identity.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

using bmc::Bytes;
using bmc::Code;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using namespace fake;

namespace {
// The `owner` message of a group, as its coordinator's program says it.
bmc::group::Message owning(const std::string &title) {
    auto message = said(Cmd::Owner);
    message.title = title;
    return message;
}
// The object of one for alice, from this group's coordinator, made at `time`.
Bytes ownerOf(const HandmadeGroup &group, const std::string &title, int64_t time) {
    return group.send(group.coordinator, person("alice"), owning(title), time);
}
// The `owner` messages for alice that the reader's node has.
std::vector<Bytes> owners(Reader &reader) {
    std::vector<Bytes> found;
    for (auto &object : arrived(reader))
        if (const auto read = bmc::Wire::decodeMessage(object, person("alice")))
            if (const auto message = bmc::group::readMessage(read->message.body);
                message && message->cmd == Cmd::Owner)
                found.push_back(std::move(object));
    return found;
}
// A computer that comes to the network gets from the node of `from` what has not run out yet.
void carry(Reader &from, Reader &to, int64_t now) {
    std::vector<Bytes> objects;
    for (auto &object : from.client->cache().after(0, 100000))
        if (bmc::Wire::header(object.payload)->expires > now)
            objects.push_back(std::move(object.payload));
    to.get(objects, now);
}

std::string create(Reader &reader, const std::string &title) {
    return reader.client->groups().create(*reader.mailbox, *reader.vault, reader.me, title, {},
                                          kNow * 1000);
}
Code createRefusal(Reader &reader, const std::string &title) {
    try {
        create(reader, title);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
// The row of the order that asks for the first state.
int64_t creationOrder(Reader &reader, const std::string &group) {
    for (const auto &row : rowsOf(reader, group))
        if (row.cmd == Cmd::Order && !row.kind)
            return row.row;
    CHECK(!"there is an order that asks for the group");
    return 0;
}
std::string restore(Reader &reader, const std::string &title, int64_t now = kNow) {
    return reader.client->groups().restore(*reader.mailbox, *reader.vault, reader.me, title, now);
}
Code restoreRefusal(Reader &reader, const std::string &owner, const std::string &title) {
    try {
        reader.client->groups().restore(*reader.mailbox, *reader.vault, owner, title, kNow);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
void removes(Reader &reader, const std::string &group) {
    reader.client->groups().remove(*reader.mailbox, group);
}
size_t groupsOf(Reader &reader) {
    return GroupStore(*reader.mailbox).groups().size();
}
// The P of the newest `owner` message of the group that the mailbox has heard.
int64_t heard(Reader &reader, const std::string &group) {
    return GroupStore(*reader.mailbox).ownerHeard(group);
}

// An identity or a chan that is in alice's vault, which other tests share, only for as long as
// this one.
struct Added {
    bmc::Vault &vault;
    const std::string address;
    ~Added() {
        vault.deleteIdentity(address);
    }
};
// The chan of the tests in alice's vault, and its keys there.
const bmc::Identity &chanIn(bmc::Vault &vault, const std::string &address) {
    for (const auto &identity : vault.identities())
        if (identity.address == address)
            return identity;
    CHECK(!"the vault has the chan");
    return vault.identities().front();
}

// The letter with which ben invites this identity of alice's into a group of hers.
Bytes invite(const HandmadeGroup &group, const std::string &to) {
    bmc::group::Invite line;
    line.group = group.address();
    line.title = group.draft.title;
    line.kind = group.draft.list.kind;
    line.token = Bytes(16, 5);
    return mail(bmc::Wire::publicIdentity(person(to)), "Friends",
                "Come along.\n" + bmc::group::writeInvite(line), kNow + 4 * kDay, "ben");
}
// alice's second identity joins the group on this computer, and then its state comes, which has
// that identity on the list. It writes a chat that stays here.
void joinsAsSecond(Reader &reader, HandmadeGroup &group, const Bytes &state) {
    reader.takeLetters();
    reader.get(invite(group, "alice2"), kNow);
    scanned(reader, kNow);
    const auto invitations = reader.client->groups().invitations(*reader.mailbox, *reader.vault);
    CHECK_EQ(invitations.size(), size_t(1));
    reader.client->groups().join(*reader.mailbox, *reader.vault, invitations[0], kNow * 1000);
    reader.get(state, kCreated + kHour);
    reader.readAll(kNow);
    CHECK_EQ(openGroup(reader, group.address()).me, person("alice2").address);
    say(reader, group, chat("from the second"), kNow * 1000);
}

// How many rows each table of groups has of a group. All tables with its address are looked at, so
// that a new one is found here too.
std::map<std::string, int> tablesOf(Reader &reader, const std::string &group) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    const auto ask = [db](const std::string &sql) {
        std::vector<std::string> found;
        const auto keep = [](void *out, int, char **values, char **) {
            static_cast<std::vector<std::string> *>(out)->push_back(values[0] ? values[0] : "");
            return 0;
        };
        CHECK_EQ(sqlite3_exec(db, sql.c_str(), keep, &found, nullptr), SQLITE_OK);
        return found;
    };
    std::map<std::string, int> rows;
    for (const auto &table : ask("SELECT name FROM sqlite_master WHERE type='table' AND name LIKE "
                                 "'group\\_%' ESCAPE '\\'")) {
        const bool list = table == "group_list";
        if (!list &&
            ask("SELECT 1 FROM pragma_table_info('" + table + "') WHERE name='group_address'")
                .empty())
            continue;
        rows[table] = std::stoi(ask("SELECT count(*) FROM " + table + " WHERE " +
                                    (list ? "address" : "group_address") + "='" + group + "'")
                                    .at(0));
    }
    sqlite3_close(db);
    return rows;
}
// The tables with no row, or with rows: "group_hides group_tags".
std::string tablesWith(const std::map<std::string, int> &rows, bool some) {
    std::string names;
    for (const auto &[table, count] : rows)
        if ((count > 0) == some)
            names += (names.empty() ? "" : " ") + table;
    return names;
}
} // namespace

// alice's second computer has her vault and an empty mailbox. Ten days later the group is there by
// itself, with its title, its list and what the node still had, and it runs the group.
TEST(groups_restoring_itself) {
    const EasyWork easy;
    Run r;
    r.alice.takeLetters();
    r.start();
    say(r.dave, r.group, post("News", "an old trail"), kNow * 1000);
    say(r.ben, r.group, chat("early"), kNow * 1000);
    r.go(kNow);
    say(r.ben, r.group, chat("late"), (kNow + 5 * kDay) * 1000);
    r.go(kNow + 5 * kDay);
    const int64_t later = kNow + 10 * kDay;

    Reader laptop{bmc::test::tempDir(), "alice"};
    laptop.takeLetters();
    carry(r.alice, laptop, later);
    goOn({&laptop}, later);
    const std::string address = r.address();
    CHECK_EQ(openGroup(laptop, address).title, std::string("Yosemite"));
    CHECK_EQ(openGroup(laptop, address).me, laptop.me);
    CHECK(openGroup(laptop, address).receives);
    CHECK_EQ(laptop.members(address), std::string("alice ben dave"));
    CHECK_EQ(adminsOf(laptop, address), std::string("ben"));
    CHECK(shown(laptop, address) == list({"ben late"}));
    CHECK(shown(laptop, address, true) == list({"dave News: an old trail"}));
    CHECK(laptop.mailbox->messages().empty()); // the message that told of it is no letter

    // It runs the group: an order given here is in the next state, which the others take.
    give(laptop, r.group, about("from the laptop"), later);
    goOn({&laptop}, later);
    CHECK_EQ(newestState(laptop, address).rev, int64_t(2));
    CHECK_EQ(newestState(laptop, address).about, std::string("from the laptop"));
    carry(laptop, r.ben, later);
    goOn({&r.ben}, later);
    CHECK_EQ(newestState(r.ben, address).about, std::string("from the laptop"));
}

// The program that runs a group tells the owner's other computers of it: after the first state,
// then every 14 days, and no more often with two of them. It is nobody's letter.
TEST(groups_restoring_owner) {
    const EasyWork easy;
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    const std::string address = create(alice, "Yosemite");
    goOn({&alice}, kNow);
    const auto first = owners(alice);
    CHECK_EQ(first.size(), size_t(1));
    const auto read = bmc::Wire::decodeMessage(first[0], person("alice"));
    CHECK(read);
    CHECK_EQ(read->message.from, address); // signed by the coordinator
    CHECK(read->acknowledgment.empty());
    CHECK_EQ(opened(person("alice"), first[0]).group, address);
    CHECK_EQ(opened(person("alice"), first[0]).title, std::string("Yosemite"));
    CHECK_EQ(bmc::Wire::header(first[0])->expires, kNow + 28 * kDay);
    CHECK(alice.mailbox->messages().empty());
    CHECK_EQ(outbox(alice, address), std::string("order done"));
    CHECK(alice.client->groups().outgoing(*alice.mailbox, address).empty());
    CHECK_EQ(heard(alice, address), kNow);

    // Not before 14 days are over.
    goOn({&alice}, kNow + 14 * kDay - 1);
    CHECK_EQ(owners(alice).size(), size_t(1));
    goOn({&alice}, kNow + 14 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(2));

    // A second computer gets the group by it, and says none while it hears the others.
    Reader laptop{bmc::test::tempDir(), "alice"};
    laptop.takeLetters();
    carry(alice, laptop, kNow + 14 * kDay);
    goOn({&laptop}, kNow + 14 * kDay);
    CHECK_EQ(openGroup(laptop, address).me, laptop.me);
    CHECK(openGroup(laptop, address).state);
    CHECK_EQ(heard(laptop, address), kNow + 14 * kDay);
    goOn({&alice}, kNow + 28 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(3));
    carry(alice, laptop, kNow + 28 * kDay);
    goOn({&laptop}, kNow + 28 * kDay);
    CHECK_EQ(heard(laptop, address), kNow + 28 * kDay);
    carry(laptop, alice, kNow + 28 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(3));
    // And the other way round.
    goOn({&laptop}, kNow + 42 * kDay);
    carry(laptop, alice, kNow + 42 * kDay);
    goOn({&alice}, kNow + 42 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(4));
    CHECK_EQ(heard(alice, address), kNow + 42 * kDay);

    // Not for a closed group.
    alice.client->groups().send(*alice.mailbox, *alice.vault, address, ordered(closing()),
                                (kNow + 42 * kDay) * 1000);
    goOn({&alice}, kNow + 42 * kDay);
    CHECK(openGroup(alice, address).settled.closed);
    goOn({&alice}, kNow + 56 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(4));

    // Not without takeLetters(): it would stand in alice's own Inbox. With it, at once.
    Reader quiet{bmc::test::tempDir(), "alice"};
    const std::string other = create(quiet, "Lyell");
    goOn({&quiet}, kNow);
    CHECK_EQ(broadcasts(quiet).size(), size_t(1));
    CHECK_EQ(outbox(quiet, other), std::string("order done")); // not even made
    CHECK(owners(quiet).empty());
    CHECK(quiet.mailbox->messages().empty());
    quiet.takeLetters();
    goOn({&quiet}, kNow);
    CHECK_EQ(owners(quiet).size(), size_t(1));
    CHECK_EQ(heard(quiet, other), kNow);

    // Not for a group of others: ben's, of which alice is a member, and alice's as ben reads it.
    HandmadeGroup friends{"ben", "Friends", Kind::Private, kCreated};
    friends.letIn("alice", kDayMade);
    friends.nextChan();
    Reader member{bmc::test::tempDir(), "alice"};
    member.takeLetters();
    join(member, friends);
    goOn({&member}, kNow);
    CHECK(owners(member).empty());
    CHECK_EQ(outbox(member, friends.address()), std::string(""));
    HandmadeGroup trail{"alice", "Trail", Kind::Private, kCreated};
    admit(trail, {"dave"});
    Reader ben{bmc::test::tempDir(), "ben"};
    ben.takeLetters();
    join(ben, trail);
    goOn({&ben}, kNow);
    CHECK_EQ(outbox(ben, trail.address()), std::string(""));
    CHECK(groupJobs(ben).empty());

    // Not while others have dropped the state: its last P is 30 days old.
    HandmadeGroup old{"alice", "Tenaya", Kind::Private, kNow - 40 * kDay};
    Reader idle{bmc::test::tempDir(), "alice"};
    idle.takeLetters();
    CHECK(opensAt(idle, old, kNow));
    idle.get(old.state(kNow - 30 * kDay), kNow - 30 * kDay);
    idle.read(kNow);
    goOn({&idle}, kNow);
    CHECK(openGroup(idle, old.address()).state);
    CHECK(owners(idle).empty());

    // What a clock far ahead has left counts as now, so that it is said again 14 days later.
    HandmadeGroup ahead{"alice", "Cathedral", Kind::Private, kCreated};
    Reader clock{bmc::test::tempDir(), "alice"};
    clock.takeLetters();
    join(clock, ahead);
    clock.get(ownerOf(ahead, "Cathedral", kNow + 40 * kDay), kNow);
    scanned(clock, kNow + 40 * kDay);
    CHECK_EQ(heard(clock, ahead.address()), kNow + 40 * kDay);
    tick(clock, kNow);
    CHECK_EQ(outbox(clock, ahead.address()), std::string(""));
    CHECK_EQ(heard(clock, ahead.address()), kNow);
    goOn({&clock}, kNow + 14 * kDay);
    CHECK_EQ(heard(clock, ahead.address()), kNow + 14 * kDay);
}

// The message of the owner's other computer comes days after the newest state: this program says
// its own 14 days after that message, when nothing else is due.
TEST(groups_restoring_again) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    join(alice, group);
    const int64_t said = kNow + 2 * kDay; // 5 days after the state
    alice.get(ownerOf(group, "Yosemite", said), said);
    // It runs all the time, and says the newest state once more on the way.
    for (int day = 0; day < 14; ++day)
        goOn({&alice}, said + day * kDay);
    CHECK_EQ(heard(alice, group.address()), said);
    goOn({&alice}, said + 14 * kDay - 1);
    CHECK_EQ(owners(alice).size(), size_t(1)); // that of the other computer
    goOn({&alice}, said + 14 * kDay);
    CHECK_EQ(owners(alice).size(), size_t(2));
}

// The node had it and it never came back: another one, an hour later.
TEST(groups_restoring_lost) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    join(alice, group);
    const std::string address = group.address();
    const auto unsure = [&](int64_t now) { // a look before the program has caught up
        alice.client->groups().tick(alice.client->cache(), *alice.mailbox, *alice.vault, now,
                                    false);
    };
    unsure(kNow);
    CHECK_EQ(outbox(alice, address), std::string("")); // it waits for the network
    handOut(alice, kNow);
    CHECK_EQ(outbox(alice, address), std::string("owner out"));
    const auto first = spooled(alice);
    CHECK_EQ(first.size(), size_t(1));
    handOut(alice, kNow + kHour - 1);
    CHECK_EQ(outbox(alice, address), std::string("owner out"));
    CHECK(spooled(alice) == first);
    unsure(kNow + kHour);
    CHECK_EQ(outbox(alice, address), std::string("owner out"));
    CHECK(spooled(alice) == first);
    handOut(alice, kNow + kHour);
    CHECK_EQ(outbox(alice, address), std::string("owner out"));
    const auto second = spooled(alice);
    CHECK_EQ(second.size(), size_t(1)); // the first one is not sent any more
    CHECK(second != first);
    goOn({&alice}, kNow + kHour);
    CHECK_EQ(outbox(alice, address), std::string(""));
    CHECK_EQ(owners(alice).size(), size_t(1));
    CHECK_EQ(heard(alice, address), kNow + kHour);
}

// Only the coordinator of the identity that it is sent to, and of the title that it names, can say
// it. Nothing else opens a group, moves what was heard or changes who takes part, and none of it is
// mail.
TEST(groups_restoring_forged) {
    const EasyWork easy;
    HandmadeGroup mine{"alice", "Yosemite", Kind::Private, kCreated};
    HandmadeGroup bens{"ben", "Yosemite", Kind::Private, kCreated};
    const auto forged = [&](int64_t time) {
        return std::vector<Bytes>{
            // by somebody else, with another title, and about a group of ben's
            mine.send(person("mallory"), person("alice"), owning("Yosemite"), time),
            mine.send(mine.coordinator, person("alice"), owning("Half Dome"), time),
            bens.send(bens.coordinator, person("alice"), owning("Yosemite"), time)};
    };
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    alice.get(forged(kNow), kNow);
    scanned(alice, kNow);
    alice.readAll(kNow);
    CHECK_EQ(groupsOf(alice), size_t(0));
    CHECK(alice.mailbox->messages().empty());

    // To a chan of the vault, from its coordinator: a chan owns no group. The scan gives the
    // reading no message of a chan, and it takes none when it is given one.
    const Added added{*alice.vault, alice.vault->addChannel("a chan of the tests", "")};
    const bmc::Identity &chan = chanIn(*alice.vault, added.address);
    CHECK(chan.chan);
    const auto theirs = bmc::group::coordinatorOf(chan, "Yosemite");
    auto message = owning("Yosemite");
    message.group = theirs.address;
    const Bytes toChan = mine.send(theirs, chan, std::move(message), kNow);
    alice.get(toChan, kNow);
    scanned(alice, kNow);
    CHECK_EQ(groupsOf(alice), size_t(0));
    CHECK_EQ(lettersIn(alice, "Inbox"), 0); // it is what somebody has written into the chan
    {
        bmc::Groups::Reading reading(alice.client->groups(), alice.client->cache(), *alice.mailbox,
                                     *alice.vault, kNow);
        bmc::Mailbox::Batch batch(*alice.mailbox);
        const auto read = bmc::Wire::decodeMessage(toChan, chan);
        CHECK(read);
        CHECK(reading.letter(*read, {0, bmc::Protocol::inventoryHash(toChan), toChan, kNow},
                             *bmc::Wire::header(toChan), "to the chan"));
        reading.catchUp();
        batch.commit();
    }
    CHECK_EQ(groupsOf(alice), size_t(0));

    // A group of one's own that is here: none of them moves what was heard.
    Reader second{bmc::test::tempDir(), "alice"};
    second.takeLetters();
    join(second, mine);
    second.get(ownerOf(mine, "Yosemite", kNow - kDay), kNow);
    scanned(second, kNow);
    CHECK_EQ(heard(second, mine.address()), kNow - kDay);
    second.get(forged(kNow), kNow);
    scanned(second, kNow);
    CHECK_EQ(heard(second, mine.address()), kNow - kDay);
    CHECK_EQ(groupsOf(second), size_t(1));

    // A group of ben's that alice only reads: she takes no part in it by what he says.
    HandmadeGroup friends{"ben", "Friends", Kind::Public, kCreated};
    CHECK(opens(second, friends));
    second.get(friends.send(friends.coordinator, person("alice"), owning("Friends"), kNow), kNow);
    scanned(second, kNow);
    CHECK_EQ(openGroup(second, friends.address()).me, std::string(""));
    CHECK(openGroup(second, friends.address()).title.empty());
}

// The state is on the network and the `owner` message is not: restore() with the title gives the
// address, and the group opens.
TEST(groups_restoring_title) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    alice.get(group.state(kCreated + kHour), kCreated + kHour);
    alice.readAll(kNow); // passed before the group is known
    const std::string address = restore(alice, "YOSEMITE");
    CHECK_EQ(address, group.address());
    alice.readAll(kNow);
    CHECK_EQ(openGroup(alice, address).title, std::string("YOSEMITE"));
    CHECK_EQ(openGroup(alice, address).me, alice.me);
    CHECK(openGroup(alice, address).receives);
    CHECK_EQ(alice.members(address), std::string("alice ben dave"));
    CHECK_EQ(restore(alice, "Yosemite"), address); // twice
    CHECK_EQ(openGroup(alice, address).title, std::string("YOSEMITE"));
    alice.readAll(kNow);
    CHECK_EQ(alice.members(address), std::string("alice ben dave"));

    CHECK(restoreRefusal(alice, alice.me, "") == Code::Argument);
    CHECK(restoreRefusal(alice, alice.me, "Half\nDome") == Code::Argument);
    CHECK(restoreRefusal(alice, person("bob").address, "Yosemite") == Code::Argument);
    CHECK(restoreRefusal(alice, "nobody", "Yosemite") == Code::Argument);
    {
        const Added chan{*alice.vault, alice.vault->addChannel("a chan of the tests", "")};
        CHECK(restoreRefusal(alice, chan.address, "Yosemite") == Code::Argument);
    }
    CHECK_EQ(groupsOf(alice), size_t(1));

    // One that was opened by its address gets the title, and alice takes part in it.
    HandmadeGroup lyell{"alice", "Lyell", Kind::Private, kCreated};
    Reader second{bmc::test::tempDir(), "alice"};
    CHECK(opens(second, lyell));
    CHECK_EQ(restore(second, "lyell"), lyell.address());
    CHECK_EQ(openGroup(second, lyell.address()).title, std::string("lyell"));
    CHECK_EQ(openGroup(second, lyell.address()).me, second.me);
    second.get(lyell.state(kCreated + kHour), kCreated + kHour);
    second.readAll(kNow);
    CHECK_EQ(second.members(lyell.address()), std::string("alice"));
}

// Another identity of the vault has joined the group on this computer. The owner takes over, by the
// message or by restore(), and runs it.
TEST(groups_restoring_other) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    group.letIn("alice2", kDayMade);
    group.nextChan();
    const Bytes state = group.state(kCreated + kHour);
    Reader told{bmc::test::tempDir(), "alice"};
    const Added added{*told.vault, told.vault->addIdentity(person("alice2"))};
    joinsAsSecond(told, group, state);
    told.get(ownerOf(group, "Yosemite", kNow), kNow);
    scanned(told, kNow);
    Reader restored{bmc::test::tempDir(), "alice"};
    joinsAsSecond(restored, group, state);
    CHECK_EQ(restore(restored, "Yosemite"), group.address());
    for (Reader *one : {&told, &restored}) {
        one->readAll(kNow);
        CHECK_EQ(openGroup(*one, group.address()).me, one->me);
        // What the second one has written is not sent in the owner's name.
        CHECK_EQ(outbox(*one, group.address()), std::string("chat failed gone"));
        give(*one, group, about("mine"), kNow);
        goOn({one}, kNow);
        CHECK_EQ(newestState(*one, group.address()).rev, int64_t(2));
        CHECK_EQ(newestState(*one, group.address()).about, std::string("mine"));
    }
}

// Several messages in one scan, of two groups, some ahead of the state and some behind it.
TEST(groups_restoring_scan) {
    const EasyWork easy;
    HandmadeGroup first{"alice", "Yosemite", Kind::Private, kCreated};
    admit(first, {"dave"});
    HandmadeGroup second{"alice", "Lyell", Kind::Private, kCreated};
    second.letIn("carol", kDayMade);
    second.nextChan();
    Reader laptop{bmc::test::tempDir(), "alice"};
    laptop.takeLetters();
    const Bytes early = ownerOf(first, "Yosemite", kNow);
    laptop.get({first.state(kCreated + kHour), early, ownerOf(second, "Lyell", kNow),
                second.state(kCreated + kHour), HandmadeGroup::copy(early),
                ownerOf(first, "Yosemite", kNow + kHour)},
               kNow + 2 * kHour);
    scanned(laptop, kNow + 2 * kHour);
    CHECK_EQ(groupsOf(laptop), size_t(2));
    laptop.readAll(kNow + 2 * kHour);
    CHECK_EQ(openGroup(laptop, first.address()).title, std::string("Yosemite"));
    CHECK_EQ(openGroup(laptop, second.address()).title, std::string("Lyell"));
    CHECK_EQ(laptop.members(first.address()), std::string("alice ben dave"));
    CHECK_EQ(laptop.members(second.address()), std::string("alice carol"));
    CHECK_EQ(heard(laptop, first.address()), kNow + kHour);
    CHECK_EQ(heard(laptop, second.address()), kNow);
    CHECK(laptop.mailbox->messages().empty());

    // An older one that comes later does not take the place of a newer one, and none counts as
    // said after now.
    laptop.get(
        {ownerOf(first, "Yosemite", kNow - kHour), ownerOf(second, "Lyell", kNow + 40 * kDay)},
        kNow + 3 * kHour);
    scanned(laptop, kNow + 3 * kHour);
    CHECK_EQ(heard(laptop, first.address()), kNow + kHour);
    CHECK_EQ(heard(laptop, second.address()), kNow + 3 * kHour);
}

// A mailbox that a build of main has made has no column for what was heard: it gets it.
TEST(groups_restoring_old_mailbox) {
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"};
    CHECK(opens(alice, group));
    damage(alice, "ALTER TABLE group_list DROP COLUMN owner_heard; DROP TABLE group_removed");
    alice.restart();
    CHECK_EQ(heard(alice, group.address()), int64_t(0));
    removes(alice, group.address());
    CHECK_EQ(groupsOf(alice), size_t(0));
}

// A group with rows in every table, a chat that is mined and an invite on its way: after the user
// has removed it nothing of it is left or goes out, and the other group is as it was.
TEST(groups_removing) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    HandmadeGroup other{"alice", "Lyell", Kind::Private, kCreated};
    admit(other, {"dave"});
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    for (HandmadeGroup *one : {&group, &other})
        join(alice, *one);
    alice.get({group.say("dave", chat("hello"), kNow),
               group.say("ben", said(Cmd::Ban, "erin"), kNow),
               group.say("mallory", chat("spam"), kNow), other.say("dave", chat("hi"), kNow)},
              kNow);
    alice.readAll(kNow);
    const std::string address = group.address();
    auto hide = said(Cmd::Hide);
    hide.messages = {messagesOf(alice, address).at(0).id};
    alice.get(group.say("ben", std::move(hide), kNow), kNow);
    group.letIn("carol", kDayMade); // lines are written about who comes
    group.nextChan();
    alice.get(group.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    alice.readAll(kNow);
    knows(alice, "frank");
    const auto before = [&] {
        const HeldWork held;
        say(alice, group, chat("on its way"), kNow * 1000);
        alice.client->groups().invite(*alice.mailbox, *alice.vault, address,
                                      person("frank").address, "Friends", "Come along.",
                                      kNow * 1000);
        tick(alice, kNow);
        deliver(alice, kNow);
        {
            // What a long life leaves in the other tables.
            GroupStore store(*alice.mailbox);
            store.noteTags(address, {42}, kNow);
            store.await(address, person("erin").address, kNow + kDay);
            store.await(address, person("carol").address, kNow + kDay);
            store.await(other.address(), person("carol").address, kNow + kDay);
            for (const char *asked : {"erin", "carol"}) {
                bmc::NetworkJob job;
                job.kind = "getpubkey";
                job.address = person(asked).address;
                job.expires = kNow + kDay;
                job.payload = bmc::Wire::getPubkey(job.address, job.expires);
                alice.mailbox->addJob(std::move(job));
            }
            store.addRequest(address, {person("erin").address, std::string(64, 'a'), kNow + kDay});
            store.hearAsks(address, person("erin").address, kNow + kDay);
            store.countAsks(address, kNow / kDay);
            store.addKey(address, {person("ben").address, alice.me, Bytes(32, 1), bmc::Secret(32)});
            store.putAside(address, {1001,
                                     true,
                                     {kCreated, 1, Bytes(32, 2)},
                                     kNow,
                                     person("carol").address,
                                     GroupStore::Aside::Answer::None,
                                     Bytes(10, 3)});
            GroupStore::Invitation waits;
            waits.me = person("bob").address;
            waits.group = address;
            waits.inviter = person("ben").address;
            waits.token = Bytes(16, 7);
            waits.title = "Yosemite";
            waits.until = kNow + kDay;
            store.addInvitation(waits);
            GroupStore::Invitation joined = waits;
            joined.token = Bytes(16, 8);
            store.addInvitation(joined);
            GroupStore::Letter accept;
            accept.group = address;
            accept.from = joined.me;
            accept.to = joined.inviter;
            accept.what = GroupStore::Letter::What::Accept;
            accept.body = "{}";
            int64_t row = 0;
            for (const auto &one : store.invitations())
                if (one.token == joined.token)
                    row = one.row;
            store.joinInvitation(row, store.addLetter(accept, kNow));
        }
        auto found = tablesOf(alice, address);
        CHECK(found.size() >= size_t(19));
        CHECK_EQ(tablesWith(found, false), std::string("")); // a new table has a row to lose too
        return tablesOf(alice, other.address());
    }();

    // What goes to the group, and what it would still bring: jobs and files.
    std::vector<std::string> gone, kept;
    for (const auto &job : alice.mailbox->jobs()) {
        const bool carols = job.kind == "getpubkey" && job.address == person("carol").address;
        const bool others =
            job.kind == "group" &&
            GroupStore(*alice.mailbox).outAt(std::stoll(job.address))->group == other.address();
        (carols || others ? kept : gone).push_back(job.id);
    }
    CHECK(gone.size() >= 3); // the chat, the invite, the key of erin
    const auto ofGroup = [&] {
        int count = 0;
        for (const auto &object : arrived(alice))
            count += opensWith(group.chan(1), object) || opensWith(group.chan(2), object) ||
                     opensWith(person("frank"), object);
        for (const auto &object : broadcasts(alice))
            count += bmc::Wire::decodeBroadcast(object, address).has_value();
        for (const auto &object : owners(alice))
            count += opened(person("alice"), object).group == address;
        return count;
    };
    const int was = ofGroup();

    removes(alice, address);
    CHECK(!alice.group(address));
    CHECK_EQ(tablesWith(tablesOf(alice, address), true), std::string("group_invitations"));
    CHECK(tablesOf(alice, other.address()) == before);
    std::vector<std::string> left;
    for (const auto &job : alice.mailbox->jobs())
        left.push_back(job.id);
    CHECK(left == kept);
    for (const auto &id : gone)
        CHECK(!waitsForNode(alice, id));
    // What was joined is over, and what waits stays.
    const auto invitations = alice.client->groups().invitations(*alice.mailbox, *alice.vault);
    CHECK_EQ(invitations.size(), size_t(1));
    CHECK(invitations[0].state == bmc::GroupInvitation::State::Waits);
    goOn({&alice}, kNow);
    CHECK_EQ(ofGroup(), was);
    CHECK(tablesOf(alice, other.address()).at("group_list") == 1);

    // Neither the message of the other computer nor a restart brings it back. restore() does.
    alice.get(ownerOf(group, "Yosemite", kNow + kHour), kNow + kHour);
    alice.readAll(kNow + kHour);
    alice.restart();
    alice.readAll(kNow + kHour);
    CHECK(!alice.group(address));
    CHECK_EQ(restore(alice, "Yosemite", kNow + kHour), address);
    alice.readAll(kNow + kHour);
    CHECK(openGroup(alice, address).state);
    CHECK(shown(alice, address) == list({"dave hello"}));
    CHECK_EQ(alice.members(address), std::string("alice ben carol dave"));
}

// A creation that is taken back takes the group with it, and can be made again. A group without a
// state and without the order that asks for one comes back by restore() only.
TEST(groups_removing_creation) {
    const EasyWork easy;
    Reader alice{bmc::test::tempDir(), "alice"};
    alice.takeLetters();
    const std::string address = create(alice, "Yosemite");
    tick(alice, kNow);
    CHECK_EQ(outbox(alice, address), std::string("order works; state works"));
    CHECK(cancel(alice, creationOrder(alice, address)));
    CHECK(!alice.group(address));
    CHECK_EQ(groupsOf(alice), size_t(0));
    CHECK(alice.mailbox->jobs().empty());
    goOn({&alice}, kNow);
    CHECK(broadcasts(alice).empty());
    CHECK(spooled(alice).empty());
    CHECK_EQ(create(alice, "YOSEMITE"), address);
    goOn({&alice}, kNow);
    CHECK_EQ(broadcasts(alice).size(), size_t(1));
    CHECK_EQ(newestState(alice, address).title, std::string("YOSEMITE"));
    CHECK_EQ(newestState(alice, address).rev, int64_t(1));

    // It leaves no note: the message of the other computer brings the group.
    const std::string lyell = create(alice, "Lyell");
    CHECK(cancel(alice, creationOrder(alice, lyell)));
    CHECK(!alice.group(lyell));
    const HandmadeGroup elsewhere{"alice", "Lyell", Kind::Private, kCreated};
    alice.get(ownerOf(elsewhere, "Lyell", kNow), kNow);
    alice.readAll(kNow);
    CHECK_EQ(openGroup(alice, lyell).title, std::string("Lyell"));

    // Every group that is here keeps create() from making it: the one above, and one that restore()
    // has opened, which has no state.
    CHECK(createRefusal(alice, "Lyell") == Code::State);
    restore(alice, "Tenaya");
    CHECK(createRefusal(alice, "Tenaya") == Code::State);
    CHECK(createRefusal(alice, "tenaya") == Code::State);
}

// Stopped after every step, the group still comes, once. What fails in the middle changes nothing.
TEST(groups_restoring_stopped) {
    const EasyWork easy;
    HandmadeGroup group{"alice", "Yosemite", Kind::Private, kCreated};
    admit(group, {"dave"});
    const std::string address = group.address();
    Reader laptop{bmc::test::tempDir(), "alice"};
    laptop.takeLetters();
    const Bytes state = group.state(kCreated + kHour);
    laptop.get({state, group.say("dave", chat("hello"), kNow), ownerOf(group, "Yosemite", kNow)},
               kNow);
    const auto trigger = [&](const std::string &when) {
        damage(laptop,
               "CREATE TRIGGER full BEFORE " + when + " BEGIN SELECT RAISE(ABORT, 'full'); END");
    };
    const auto mend = [&] { damage(laptop, "DROP TRIGGER full"); };

    // The commit of the scan fails: nothing of it is kept, and it is read again.
    trigger("INSERT ON group_list");
    CHECK_THROWS(scanned(laptop, kNow));
    CHECK_EQ(groupsOf(laptop), size_t(0));
    CHECK(laptop.mailbox->messages().empty());
    CHECK_THROWS(restore(laptop, "Yosemite"));
    CHECK_EQ(groupsOf(laptop), size_t(0));
    mend();

    const auto stop = [&] { laptop.restart(); };
    scanned(laptop, kNow);
    stop(); // 0: it has come in, nothing of it is read yet
    scanned(laptop, kNow);
    stop(); // 1: what the node has is read
    tick(laptop, kNow);
    stop(); // 2: looked at
    deliver(laptop, kNow);
    stop(); // 3
    for (int round = 0; round < 5; ++round) {
        turn(laptop, kNow);
        pass({&laptop}, kNow);
        stop();
    }
    goOn({&laptop}, kNow);
    CHECK_EQ(groupsOf(laptop), size_t(1));
    CHECK_EQ(openGroup(laptop, address).title, std::string("Yosemite"));
    CHECK_EQ(openGroup(laptop, address).me, laptop.me);
    CHECK_EQ(laptop.members(address), std::string("alice ben dave"));
    CHECK(shown(laptop, address) == list({"dave hello"}));
    CHECK_EQ(owners(laptop).size(), size_t(1)); // it says none: it has heard one
    CHECK_EQ(heard(laptop, address), kNow);
    CHECK_EQ(outbox(laptop, address), std::string(""));

    // A removal that fails in the middle leaves all of it as it was.
    {
        const HeldWork held;
        say(laptop, group, chat("mine"), kNow * 1000);
        tick(laptop, kNow);
        const size_t jobs = laptop.mailbox->jobs().size();
        CHECK(jobs > 0);
        for (const char *write : {"INSERT ON group_removed", "DELETE ON group_list"}) {
            trigger(write);
            CHECK_THROWS(removes(laptop, address));
            CHECK(laptop.group(address));
            CHECK_EQ(outbox(laptop, address), std::string("chat works"));
            CHECK_EQ(laptop.mailbox->jobs().size(), jobs);
            mend();
        }
        removes(laptop, address);
    }
    stop();
    CHECK(!laptop.group(address));
    CHECK_EQ(groupsOf(laptop), size_t(0));
    CHECK(laptop.mailbox->jobs().empty());
    laptop.get(ownerOf(group, "Yosemite", kNow + kHour), kNow + kHour);
    scanned(laptop, kNow + kHour);
    stop();
    goOn({&laptop}, kNow + kHour);
    CHECK_EQ(groupsOf(laptop), size_t(0));
    CHECK(spooled(laptop).empty());
}
