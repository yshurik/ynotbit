// The rows the mailbox keeps of groups (bmc/group_store.h). The one rule of a group that is looked
// at here is which of two states is newer.
#include <algorithm>
#include <bmc/group_message.h>
#include <bmc/group_store.h>
#include <bmc/mailbox.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <sqlcipher/sqlite3.h>
#include <string>
#include <vector>

using bmc::Bytes;
using bmc::GroupStore;
using bmc::Mailbox;

namespace {
bmc::Secret filled(uint8_t fill) {
    bmc::Secret key(32);
    for (size_t i = 0; i < key.size(); ++i)
        key.data()[i] = fill;
    return key;
}

// A mailbox of its own, in a directory of its own.
struct Box {
    const std::string path = bmc::test::tempDir() + "/m.bmmail";
    Mailbox mailbox;
    Box() {
        mailbox.create(path, "key-1", filled(1));
    }
    void reopen() {
        mailbox.close();
        mailbox.open(path, filled(1));
    }
};

// SQL on the file itself, which has to be closed: for what the store has no way to do. The values
// of what it answers, each with a space after it.
std::string sqlOn(const std::string &path, const char *sql) {
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
        bmc::test::fail(__FILE__, __LINE__, "cannot open the mailbox file");
    std::string answer;
    const auto key = filled(1);
    const auto keep = [](void *out, int columns, char **values, char **) {
        for (int i = 0; i < columns; ++i)
            *static_cast<std::string *>(out) += std::string(values[i] ? values[i] : "") + " ";
        return 0;
    };
    const bool ran = sqlite3_key(db, key.data(), 32) == SQLITE_OK &&
                     sqlite3_exec(db, sql, keep, &answer, nullptr) == SQLITE_OK;
    const std::string why = ran ? std::string() : sqlite3_errmsg(db);
    sqlite3_close(db);
    if (!ran)
        bmc::test::fail(__FILE__, __LINE__, why);
    return answer;
}

std::string show(bmc::GroupPass pass) {
    return std::to_string(pass.from) + "-" + std::to_string(pass.to);
}
std::string show(const bmc::Secret &key) {
    return bmc::hex({key.data(), key.size()});
}

// Every group the mailbox has, a line each.
std::string groupsIn(Mailbox &mailbox) {
    std::string out;
    for (const auto &row : GroupStore(mailbox).groups())
        out += row.address + " me=" + row.me + " title=" + row.title +
               " added=" + std::to_string(row.added) + " pass=" + show(row.pass) +
               " letters=" + show(row.letters) + "\n";
    return out;
}

// A state of a group. `mark` fills its SHA-256 and the content key of its box. One that stayed
// closed (`listed` false) has no chan and no key.
GroupStore::StateRow aState(int64_t created, int64_t rev, uint8_t mark, int64_t published,
                            bool listed = true) {
    GroupStore::StateRow row;
    row.seen.version = {created, rev, Bytes(32, mark)};
    row.seen.number = rev;
    row.seen.listed = listed;
    row.seen.first = row.seen.last = published;
    if (listed) {
        row.seen.chan = "BM-chan-" + std::to_string(mark);
        row.content = filled(mark);
    }
    return row;
}
std::string show(const GroupStore::StateRow &row) {
    const auto &seen = row.seen;
    return std::to_string(seen.version.created) + "." + std::to_string(seen.version.rev) +
           " sha=" + bmc::hex(seen.version.sha256) + " number=" + std::to_string(seen.number) +
           " chan=" + seen.chan + " listed=" + std::to_string(seen.listed) +
           " closed=" + std::to_string(seen.closed) + " first=" + std::to_string(seen.first) +
           " last=" + std::to_string(seen.last) + " requests=" + std::to_string(row.requests) +
           " content=" + show(row.content);
}

// What each state of the group still keeps, in the order of the rows: its object, and whether it
// has its content key.
std::string keeps(GroupStore &store, const std::string &group) {
    std::string out;
    for (const auto &row : store.states(group))
        out += "[" + bmc::stringOf(store.stateObject(row.id)) + (row.content.size() ? " key" : "") +
               "]";
    return out;
}

// once() as text: each person with the rev of the state that it names.
std::string onceIn(GroupStore &store, const std::string &group) {
    std::map<int64_t, std::string> revs;
    for (const auto &row : store.states(group))
        revs[row.id] = std::to_string(row.seen.version.rev);
    std::string out;
    for (const auto &[person, id] : store.once(group))
        out += person + ":" + revs.at(id) + " ";
    return out;
}

// A chan whose key, signing key and pass come from `mark`.
GroupStore::Chan aChan(const std::string &address, int64_t created, int64_t number, uint8_t mark) {
    GroupStore::Chan chan;
    chan.address = address;
    chan.created = created;
    chan.number = number;
    chan.key = filled(mark);
    chan.signing = Bytes(33, mark);
    chan.pass = {mark, mark + 100};
    return chan;
}
std::string show(const GroupStore::Chan &chan) {
    return chan.address + " " + std::to_string(chan.created) + "." + std::to_string(chan.number) +
           " key=" + show(chan.key) + " signing=" + bmc::hex(chan.signing) +
           " pass=" + show(chan.pass) + (chan.open ? " open" : "") + "\n";
}
bmc::group::SeenStatement aStatement(const std::string &author, int64_t time, int64_t arrived) {
    bmc::group::SeenStatement said;
    said.statement.author = author;
    said.statement.address = "BM-dave";
    said.statement.time = time;
    said.statement.arrived = arrived;
    return said;
}
std::string show(const bmc::group::SeenStatement &seen) {
    const auto &said = seen.statement;
    return std::to_string(int(said.act)) + " " + said.author + " " + said.address + " " +
           std::to_string(said.tag) + " " + std::to_string(said.time) + " " +
           std::to_string(said.arrived) + " " + std::to_string(seen.expires) + " " + seen.chan +
           " " + bmc::hex(said.key) + "\n";
}
std::string statementsIn(GroupStore &store, const std::string &group) {
    std::string out;
    for (const auto &seen : store.statements(group))
        out += show(seen);
    return out;
}
GroupStore::Dropped aDropped(const std::string &object, const std::string &sender, int64_t arrived,
                             bmc::group::Cmd cmd = bmc::group::Cmd::Chat) {
    return {object, sender, cmd, "BM-chan", arrived};
}
std::string show(const GroupStore::Dropped &dropped) {
    return dropped.object + " " + dropped.sender + " " + std::to_string(int(dropped.cmd)) + " " +
           dropped.chan + " " + std::to_string(dropped.arrived) + "\n";
}
std::string rows(const std::vector<GroupStore::Dropped> &dropped) {
    std::string out;
    for (const auto &one : dropped)
        out += show(one);
    return out;
}

std::string chansIn(GroupStore &store, const std::string &group) {
    std::string out;
    for (const auto &chan : store.chans(group))
        out += show(chan);
    return out;
}
} // namespace

TEST(group_store_groups) {
    Box box;
    const std::string first = "BM-group me=BM-me title=The title added=1000 pass=5-9 letters=2-7\n";
    const std::string both =
        "BM-group me=BM-me title=Second title added=1000 pass=11-12 letters=13-14\n"
        "BM-read me= title= added=1001 pass=0-0 letters=0-0\n";
    {
        GroupStore store(box.mailbox);
        CHECK(store.groups().empty());
        CHECK(store.add({"BM-group", "BM-me", "The title", 1000, {5, 9}, {2, 7}}));
        // A group that is there is not opened again, and keeps what it has.
        CHECK(!store.add({"BM-group", "BM-other", "Another", 2000, {1, 2}, {3, 4}}));
        CHECK_EQ(groupsIn(box.mailbox), first);
        // Writing to a group that is not there makes none.
        store.setTitle("BM-nobody", "A title");
        store.setPass("BM-nobody", {1, 2});
        store.setLetters("BM-nobody", {3, 4});
        CHECK_EQ(groupsIn(box.mailbox), first);
        store.setTitle("BM-group", "Second title");
        store.setPass("BM-group", {11, 12});
        store.setLetters("BM-group", {13, 14});
        // Somebody who only reads takes no part, and no title has come yet.
        CHECK(store.add({"BM-read", "", "", 1001, {}, {}}));
        CHECK_EQ(groupsIn(box.mailbox), both);
    }
    box.reopen();
    CHECK_EQ(groupsIn(box.mailbox), both);
    // A store lasts as long as the mailbox is open.
    box.mailbox.close();
    try {
        GroupStore closed(box.mailbox);
        bmc::test::fail(__FILE__, __LINE__, "a store of a closed mailbox was made");
    } catch (const bmc::Error &e) {
        CHECK_EQ(int(e.code()), int(bmc::Code::State));
    }
}

TEST(group_store_states) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
    CHECK(store.states("BM-group").empty());
    // The newest has a later `created`, which goes before a higher rev, and its box stayed closed:
    // the newest listed one is another.
    auto newest = aState(200, 1, 0xcc, 3000, false);
    newest.seen.number = 8;
    newest.requests = true;
    auto listed = aState(100, 6, 0xbb, 1000);
    listed.seen.number = 7;
    listed.seen.closed = true;
    listed.seen.last = 2000;
    auto older = aState(100, 5, 0xaa, 10);
    older.seen.number = 6;
    older.seen.last = 20;
    older.requests = true;
    const Bytes closedObject{0, 'c', 0, 0xff}; // an object is bytes, not text
    CHECK(store.addState("BM-group", newest, {}, closedObject));
    CHECK(store.addState("BM-group", listed, {"alice"}, bmc::view("listed")));
    CHECK(store.addState("BM-group", older, {"alice"}, bmc::view("older")));
    const auto states = store.states("BM-group");
    CHECK_EQ(states.size(), size_t(3));
    CHECK(states[0].id < states[1].id && states[1].id < states[2].id);
    CHECK_EQ(show(states[0]), show(newest));
    CHECK_EQ(show(states[1]), show(listed));
    older.content = bmc::Secret(); // it went with the object
    CHECK_EQ(show(states[2]), show(older));
    CHECK(store.stateObject(states[0].id) == closedObject);
    CHECK_EQ(bmc::stringOf(store.stateObject(states[1].id)), std::string("listed"));
    CHECK(store.stateObject(states[2].id).empty());
    CHECK(store.stateObject(states[2].id + 1).empty());

    // The other way round: each gives up its object when a newer one takes its place.
    CHECK(store.add({"BM-up", "BM-me", "", 1, {}, {}}));
    CHECK(store.addState("BM-up", aState(1, 1, 1, 100), {}, bmc::view("one")));
    CHECK_EQ(keeps(store, "BM-up"), std::string("[one key]"));
    CHECK(store.addState("BM-up", aState(1, 2, 2, 200), {}, bmc::view("two")));
    CHECK_EQ(keeps(store, "BM-up"), std::string("[][two key]"));
    // A newer one whose box stayed closed leaves the listed one its object.
    CHECK(store.addState("BM-up", aState(1, 3, 3, 300, false), {}, bmc::view("three")));
    CHECK_EQ(keeps(store, "BM-up"), std::string("[][two key][three]"));
    CHECK(store.addState("BM-up", aState(1, 4, 4, 400), {}, bmc::view("four")));
    CHECK_EQ(keeps(store, "BM-up"), std::string("[][][][four key]"));
    // A state of a group that is not there is refused.
    CHECK_THROWS(store.addState("BM-nobody", aState(1, 1, 1, 100), {"alice"}, bmc::view("one")));
    CHECK(store.states("BM-nobody").empty());

    // What the scan writes is part of its batch.
    {
        Mailbox::Batch batch(box.mailbox);
        CHECK(store.add({"BM-batch", "BM-me", "", 1, {}, {}}));
        CHECK(store.addState("BM-batch", aState(1, 1, 1, 100), {"alice"}, bmc::view("one")));
        store.addChan("BM-batch", aChan("BM-chan", 1, 1, 1));
    } // no commit
    CHECK(store.states("BM-batch").empty());
    CHECK(store.once("BM-batch").empty());
    CHECK(store.chans("BM-batch").empty());
    CHECK_EQ(store.groups().size(), size_t(2));
}

TEST(group_store_said_again) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
    // The object is that of the latest copy, whatever order they come in.
    CHECK(store.addState("BM-group", aState(1, 1, 1, 300), {"alice"}, bmc::view("at 300")));
    CHECK(store.addState("BM-group", aState(1, 1, 1, 100), {"alice"}, bmc::view("at 100")));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[at 300 key]"));
    CHECK(store.addState("BM-group", aState(1, 1, 1, 500), {"alice"}, bmc::view("at 500")));
    CHECK(!store.addState("BM-group", aState(1, 1, 1, 200), {"alice"}, bmc::view("at 200")));
    // A copy that is no later, as a scan that starts over finds it, changes nothing.
    CHECK(!store.addState("BM-group", aState(1, 1, 1, 500), {"alice"}, bmc::view("other")));
    auto states = store.states("BM-group");
    CHECK_EQ(states.size(), size_t(1));
    CHECK_EQ(states[0].seen.first, int64_t(100));
    CHECK_EQ(states[0].seen.last, int64_t(500));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[at 500 key]"));
    // A state that has given up its object takes none back, however late its copy is.
    CHECK(store.addState("BM-group", aState(1, 2, 2, 600), {"alice"}, bmc::view("rev 2")));
    CHECK(store.addState("BM-group", aState(1, 1, 1, 900), {"alice"}, bmc::view("at 900")));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[][rev 2 key]"));
    states = store.states("BM-group");
    CHECK_EQ(states[0].seen.first, int64_t(100));
    CHECK_EQ(states[0].seen.last, int64_t(900));
    CHECK_EQ(onceIn(store, "BM-group"), std::string("alice:2 "));
}

TEST(group_store_opened_later) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
    // Both boxes stay closed, so rev 2 leaves rev 1 without its object.
    CHECK(store.addState("BM-group", aState(1, 1, 1, 100, false), {}, bmc::view("rev 1")));
    CHECK(store.addState("BM-group", aState(1, 2, 2, 200, false), {}, bmc::view("rev 2")));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[][rev 2]"));
    // Rev 1 is read again and opens now, at the same P: that is a change all the same.
    auto opened = aState(1, 1, 1, 100);
    opened.requests = true;
    CHECK(store.addState("BM-group", opened, {"alice", "bob"}, bmc::view("rev 1 again")));
    CHECK_EQ(store.states("BM-group").size(), size_t(2));
    CHECK_EQ(show(store.states("BM-group")[0]), show(opened));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[rev 1 again key][rev 2]"));
    CHECK_EQ(onceIn(store, "BM-group"), std::string("alice:1 bob:1 "));
    // A reading that cannot open the box takes nothing back.
    CHECK(!store.addState("BM-group", aState(1, 1, 1, 100, false), {}, bmc::view("closed")));
    CHECK_EQ(show(store.states("BM-group")[0]), show(opened));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[rev 1 again key][rev 2]"));
    CHECK_EQ(onceIn(store, "BM-group"), std::string("alice:1 bob:1 "));

    // One that still has its object takes that of the copy which opens it only when it is later.
    for (const int published : {200, 400}) {
        const auto group = "BM-" + std::to_string(published);
        CHECK(store.add({group, "BM-me", "", 1, {}, {}}));
        CHECK(store.addState(group, aState(1, 1, 1, 300, false), {}, bmc::view("at 300")));
        CHECK(store.addState(group, aState(1, 1, 1, published), {"alice"}, bmc::view("copy")));
        CHECK_EQ(keeps(store, group), std::string(published > 300 ? "[copy key]" : "[at 300 key]"));
        CHECK_EQ(store.states(group)[0].seen.first, int64_t(std::min(published, 300)));
        CHECK_EQ(store.states(group)[0].seen.last, int64_t(std::max(published, 300)));
    }

    // Behind a newer listed state it gives up its object and key again, as a new row does. Its
    // people are in once() all the same.
    CHECK(store.add({"BM-behind", "BM-me", "", 1, {}, {}}));
    CHECK(store.addState("BM-behind", aState(1, 1, 1, 100, false), {}, bmc::view("rev 1")));
    CHECK(store.addState("BM-behind", aState(1, 2, 2, 200), {"bob"}, bmc::view("rev 2")));
    CHECK(store.addState("BM-behind", aState(1, 1, 1, 100), {"alice"}, bmc::view("rev 1")));
    CHECK(store.states("BM-behind")[0].seen.listed);
    CHECK_EQ(keeps(store, "BM-behind"), std::string("[][rev 2 key]"));
    CHECK_EQ(onceIn(store, "BM-behind"), std::string("alice:1 bob:2 "));
}

// A public group shows its list in the clear, so its states are listed also when the box stayed
// closed. They have no key then.
TEST(group_store_key_later) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
    auto first = aState(1, 1, 1, 100), second = aState(1, 2, 2, 200);
    first.content = bmc::Secret();
    second.content = bmc::Secret();
    CHECK(store.addState("BM-group", first, {"alice"}, bmc::view("rev 1")));
    CHECK(store.addState("BM-group", second, {"alice"}, bmc::view("rev 2")));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[][rev 2]"));
    // The box of the newest opens, at the same P: its key comes, and that is a change.
    const auto opened = aState(1, 2, 2, 200);
    CHECK(store.addState("BM-group", opened, {"alice"}, bmc::view("rev 2")));
    CHECK_EQ(show(store.states("BM-group")[1]), show(opened));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[][rev 2 key]"));
    // A reading that could not open the box takes nothing away.
    CHECK(!store.addState("BM-group", second, {"alice"}, bmc::view("rev 2")));
    CHECK_EQ(show(store.states("BM-group")[1]), show(opened));
    // The older one has given up its object, so its key does not come back.
    CHECK(!store.addState("BM-group", aState(1, 1, 1, 100), {"alice"}, bmc::view("rev 1")));
    CHECK_EQ(show(store.states("BM-group")[0]), show(first));
    CHECK_EQ(keeps(store, "BM-group"), std::string("[][rev 2 key]"));
}

TEST(group_store_one_rev) {
    Box box;
    GroupStore store(box.mailbox);
    // Of two states of one `created` and `rev` the one with the lower SHA-256 is the newer,
    // whichever came first.
    for (const std::string group : {"BM-low-first", "BM-high-first"}) {
        const bool lowFirst = group == "BM-low-first";
        const uint8_t first = lowFirst ? 0x10 : 0x20, second = lowFirst ? 0x20 : 0x10;
        CHECK(store.add({group, "BM-me", "", 1, {}, {}}));
        CHECK(store.addState(group, aState(1, 4, first, 100), {"alice"}, bmc::view("first")));
        CHECK(store.addState(group, aState(1, 4, second, 100), {"alice"}, bmc::view("second")));
        const auto states = store.states(group);
        CHECK_EQ(states.size(), size_t(2));
        CHECK_EQ(keeps(store, group), std::string(lowFirst ? "[first key][]" : "[][second key]"));
        const auto &lower = states[lowFirst ? 0 : 1];
        CHECK_EQ(int(lower.seen.version.sha256[0]), 0x10);
        CHECK_EQ(store.once(group).at("alice"), lower.id);
    }
}

TEST(group_store_once) {
    Box box;
    // dave is in rev 1 and 3, not in 2 and 4; carol only in 2; alice in all of them.
    const std::vector<std::string> members[] = {
        {"alice", "dave"}, {"alice", "carol"}, {"alice", "dave"}, {"alice"}};
    // As they were made, backwards, and with rev 3 before rev 1.
    const int orders[][4] = {{1, 2, 3, 4}, {4, 3, 2, 1}, {3, 1, 4, 2}};
    {
        GroupStore store(box.mailbox);
        for (const auto &order : orders) {
            const auto group = "BM-" + std::to_string(order[0]);
            CHECK(store.add({group, "BM-me", "", 1, {}, {}}));
            for (const int rev : order)
                CHECK(store.addState(group, aState(1, rev, uint8_t(rev), 100 * rev),
                                     members[rev - 1], bmc::view("object")));
            CHECK_EQ(onceIn(store, group), std::string("alice:4 carol:2 dave:3 "));
        }
        CHECK(store.add({"BM-half", "BM-me", "", 1, {}, {}}));
    }
    // A state and its people are written together: what fails half way leaves nothing behind, so
    // the state is new when it comes again.
    box.mailbox.close();
    sqlOn(box.path, "CREATE TRIGGER no_people BEFORE INSERT ON group_people BEGIN SELECT "
                    "RAISE(ABORT,'no'); END");
    box.reopen();
    GroupStore store(box.mailbox);
    CHECK_THROWS(store.addState("BM-half", aState(1, 1, 1, 100), {"alice"}, bmc::view("object")));
    CHECK(store.states("BM-half").empty());
}

TEST(group_store_chans) {
    Box box;
    const auto two = show(aChan("BM-two", 100, 2, 2));
    auto one = aChan("BM-one", 100, 2, 1);
    one.pass = {40, 50};
    auto later = aChan("BM-later", 200, 1, 5);
    later.open = true; // the chan of a public group
    const std::string all = show(later) + show(aChan("BM-four", 100, 4, 4)) +
                            show(aChan("BM-three", 100, 3, 3)) + two + show(one);
    {
        GroupStore store(box.mailbox);
        CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
        CHECK(store.chans("BM-group").empty());
        // Two chans with one number and two addresses: the one added later is in front.
        store.addChan("BM-group", aChan("BM-one", 100, 2, 1));
        store.addChan("BM-group", aChan("BM-two", 100, 2, 2));
        store.setPass("BM-group", "BM-one", {40, 50});
        // Adding one again changes nothing, its pass least of all.
        store.addChan("BM-group", aChan("BM-one", 300, 9, 7));
        CHECK_EQ(chansIn(store, "BM-group"), two + show(one));
        // The newest number is first, and a later `created` goes before any number.
        store.addChan("BM-group", aChan("BM-four", 100, 4, 4));
        store.addChan("BM-group", aChan("BM-three", 100, 3, 3));
        store.addChan("BM-group", later);
        CHECK_EQ(chansIn(store, "BM-group"), all);
        // A chan that is not there gets no pass, and a group that is not there no chan.
        store.setPass("BM-group", "BM-nowhere", {1, 2});
        CHECK_EQ(chansIn(store, "BM-group"), all);
        CHECK_THROWS(store.addChan("BM-nobody", aChan("BM-one", 100, 2, 1)));
        CHECK(store.chans("BM-nobody").empty());
    }
    box.reopen();
    GroupStore store(box.mailbox);
    CHECK_EQ(chansIn(store, "BM-group"), all);
}

TEST(group_store_statements) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    CHECK(store.add({"BM-b", "BM-me", "B", 2, {}, {}}));
    bmc::group::SeenStatement said = aStatement("BM-ben", 1000123, 50);
    said.statement.tag = 0xfedcba9876543210u; // a number that no signed one holds
    said.statement.key = Bytes(33, 3);
    said.expires = 900;
    said.chan = "BM-chan";
    const auto id = Bytes(32, 1);
    CHECK(!store.known(id));
    CHECK(store.addStatement("BM-a", id, said));
    CHECK(store.known(id));
    CHECK_EQ(statementsIn(store, "BM-a"), show(said));
    // A later arrival of the same message is nothing new, an earlier one is kept.
    said.statement.arrived = 60;
    CHECK(!store.addStatement("BM-a", id, said));
    CHECK_EQ(store.statements("BM-a").at(0).statement.arrived, int64_t(50));
    said.statement.arrived = 40;
    CHECK(store.addStatement("BM-a", id, said));
    CHECK_EQ(statementsIn(store, "BM-a"), show(said));
    // Another message is another row; a leave has no key, and no chan when it was sent to the
    // coordinator.
    bmc::group::SeenStatement leave = aStatement("BM-ben", 2000000, 70);
    leave.statement.act = bmc::group::Cmd::Leave;
    leave.statement.address = "BM-ben";
    leave.expires = 901;
    CHECK(store.addStatement("BM-a", Bytes(32, 2), leave));
    CHECK_EQ(statementsIn(store, "BM-a"), show(said) + show(leave)); // as they came
    CHECK(statementsIn(store, "BM-b").empty());
    CHECK(store.addStatement("BM-b", id, said)); // each group has its own
    // By their time, in milliseconds.
    store.forgetStatements("BM-a", 1000123);
    CHECK_EQ(statementsIn(store, "BM-a"), show(said) + show(leave));
    store.forgetStatements("BM-a", 1000124);
    CHECK_EQ(statementsIn(store, "BM-a"), show(leave));
    CHECK_EQ(statementsIn(store, "BM-b"), show(said));
}

TEST(group_store_keys) {
    Box box;
    {
        GroupStore store(box.mailbox);
        CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
        // A key of somebody whom no state had yet: kept, and they are not among those of a state.
        store.setKey("BM-a", "alice", Bytes(33, 2));
        CHECK(store.once("BM-a").empty());
        CHECK(store.addState("BM-a", aState(1, 1, 1, 100), {"alice"}, bmc::view("object")));
        CHECK_EQ(onceIn(store, "BM-a"), std::string("alice:1 "));
        store.setKey("BM-a", "bob", Bytes(33, 3));
        CHECK_EQ(onceIn(store, "BM-a"), std::string("alice:1 "));
    }
    box.mailbox.close();
    const char *keys = "SELECT person, state<>0, lower(hex(encryption)) FROM group_people "
                       "ORDER BY person";
    CHECK_EQ(sqlOn(box.path, keys),
             "alice 1 " + bmc::hex(Bytes(33, 2)) + " bob 0 " + bmc::hex(Bytes(33, 3)) + " ");
    // The same key is not written again, another one is.
    sqlOn(box.path, "CREATE TABLE writes(n); CREATE TRIGGER written AFTER UPDATE ON group_people "
                    "BEGIN INSERT INTO writes VALUES(1); END");
    box.reopen();
    {
        GroupStore store(box.mailbox);
        store.setKey("BM-a", "alice", Bytes(33, 2));
        store.setKey("BM-a", "alice", Bytes(33, 4));
    }
    box.mailbox.close();
    CHECK_EQ(sqlOn(box.path, "SELECT count(*) FROM writes"), std::string("1 "));
    CHECK_EQ(sqlOn(box.path, keys),
             "alice 1 " + bmc::hex(Bytes(33, 4)) + " bob 0 " + bmc::hex(Bytes(33, 3)) + " ");
}

TEST(group_store_dropped) {
    using bmc::group::Cmd;
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    CHECK(store.add({"BM-b", "BM-me", "B", 2, {}, {}}));
    // One object stands once, as it was dropped first.
    store.drop("BM-a", aDropped("o1", "zoe", 10));
    store.drop("BM-a", aDropped("o1", "zoe", 20));
    CHECK_EQ(rows(store.dropped("BM-a")), show(aDropped("o1", "zoe", 10)));
    store.drop("BM-a", aDropped("o2", "zoe", 30, Cmd::Add));
    store.drop("BM-a", aDropped("o3", "ben", 40, Cmd::Add));
    store.drop("BM-a", aDropped("o4", "zoe", 5, Cmd::Add));
    store.drop("BM-b", aDropped("o2", "zoe", 30, Cmd::Add));
    const std::set<std::pair<std::string, Cmd>> who{
        {"ben", Cmd::Add}, {"zoe", Cmd::Add}, {"zoe", Cmd::Chat}};
    CHECK(store.droppedOf("BM-a") == who);
    // The oldest of a sender and a command, and they are removed.
    CHECK_EQ(rows(store.takeDropped("BM-a", "zoe", Cmd::Add, 1)),
             show(aDropped("o4", "zoe", 5, Cmd::Add)));
    CHECK_EQ(rows(store.takeDropped("BM-a", "zoe", Cmd::Add, 10)),
             show(aDropped("o2", "zoe", 30, Cmd::Add)));
    CHECK(store.takeDropped("BM-a", "zoe", Cmd::Add, 10).empty());
    CHECK_EQ(rows(store.dropped("BM-a")),
             show(aDropped("o1", "zoe", 10)) + show(aDropped("o3", "ben", 40, Cmd::Add)));
    CHECK_EQ(store.dropped("BM-b").size(), size_t(1));

    // The oldest go, and those of another group stay.
    Box trimmed;
    GroupStore few(trimmed.mailbox);
    CHECK(few.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    CHECK(few.add({"BM-b", "BM-me", "B", 2, {}, {}}));
    for (int i = 1; i <= 5; ++i) { // in one group the later the dropped, the older
        few.drop("BM-a", aDropped("p" + std::to_string(i), "zoe", 6 - i));
        few.drop("BM-b", aDropped("p" + std::to_string(i), "zoe", i));
    }
    few.trimDropped("BM-a", 3);
    CHECK_EQ(rows(few.dropped("BM-a")), show(aDropped("p1", "zoe", 5)) +
                                            show(aDropped("p2", "zoe", 4)) +
                                            show(aDropped("p3", "zoe", 3)));
    CHECK_EQ(few.dropped("BM-b").size(), size_t(5));
    few.trimDropped("BM-b");
    CHECK_EQ(few.dropped("BM-b").size(), size_t(5)); // 20000 stay
}

// A message of the very first millisecond of an hour or of a day counts in that one, not in the one
// before.
TEST(group_store_taken_at_the_turn) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    constexpr int64_t kHour = 3600, kDay = 86400;
    const int64_t day = 20000 * kDay, hour = day + 5 * kHour; // in seconds
    const auto add = [&](int64_t moment, uint8_t id) {
        bmc::GroupMessage message;
        message.author = "BM-zoe";
        message.time = moment * 1000;
        message.id = Bytes(32, id);
        store.addMessage("BM-a", message);
    };
    add(hour, 1);       // of the hour and the day that begin with it
    add(day + kDay, 2); // of the next day
    const auto taken = [&](int64_t moment) {
        const auto count = store.taken("BM-a", "BM-zoe", false, moment);
        return std::to_string(count.hour) + " of " + std::to_string(count.day);
    };
    CHECK_EQ(taken(hour - 1), std::string("0 of 1"));
    CHECK_EQ(taken(hour), std::string("1 of 1"));
    CHECK_EQ(taken(day + kDay - 1), std::string("0 of 1")); // the next day is not this one
    CHECK_EQ(taken(day + kDay), std::string("1 of 1"));
}

TEST(group_store_requests) {
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    CHECK(store.add({"BM-b", "BM-me", "B", 2, {}, {}}));
    const auto show = [](const GroupStore::RequestRow &row) {
        return row.person + " " + row.object + " " + std::to_string(row.until) +
               (row.refused ? " refused" : "");
    };
    const auto rows = [&](const char *group) {
        std::string out;
        for (const auto &row : store.requests(group))
            out += show(row) + "; ";
        return out;
    };
    CHECK(store.addRequest("BM-a", {"zoe", "o1", 100}));
    CHECK(store.addRequest("BM-a", {"yan", "o2", 50}));
    CHECK(store.addRequest("BM-b", {"zoe", "o1", 100}));
    // The ones that run out first are in front.
    CHECK_EQ(rows("BM-a"), std::string("yan o2 50; zoe o1 100; "));
    CHECK_EQ(show(*store.request("BM-a", "zoe")), std::string("zoe o1 100"));
    CHECK(!store.request("BM-a", "xin"));
    // The same or an earlier `until` changes nothing, also of a refused one.
    CHECK(!store.addRequest("BM-a", {"zoe", "o3", 100}));
    CHECK(!store.addRequest("BM-a", {"zoe", "o3", 99}));
    store.refuseRequest("BM-a", "zoe");
    store.refuseRequest("BM-a", "xin"); // there is nothing to refuse
    CHECK(!store.addRequest("BM-a", {"zoe", "o3", 100}));
    CHECK_EQ(rows("BM-a"), std::string("yan o2 50; zoe o1 100 refused; "));
    // A later one takes the place, and is not refused.
    CHECK(store.addRequest("BM-a", {"zoe", "o4", 101}));
    CHECK_EQ(rows("BM-a"), std::string("yan o2 50; zoe o4 101; "));
    store.refuseRequests("BM-a");
    CHECK_EQ(rows("BM-a"), std::string("yan o2 50 refused; zoe o4 101 refused; "));
    CHECK_EQ(rows("BM-b"), std::string("zoe o1 100; "));
    // Those whose time is over go, at its last second already.
    store.forgetRequests("BM-a", 50);
    CHECK_EQ(rows("BM-a"), std::string("zoe o4 101 refused; "));
    CHECK_EQ(rows("BM-b"), std::string("zoe o1 100; "));
    box.reopen();
    GroupStore after(box.mailbox);
    CHECK_EQ(after.requests("BM-a").size(), size_t(1));
    CHECK(after.requests("BM-a").at(0).refused);
}

TEST(group_store_dropped_senders) {
    using bmc::group::Cmd;
    Box box;
    GroupStore store(box.mailbox);
    CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
    CHECK(store.add({"BM-b", "BM-me", "B", 2, {}, {}}));
    store.drop("BM-a", {"o1", "zoe", Cmd::Chat, "BM-chan", 10});
    store.drop("BM-a", {"o2", "zoe", Cmd::Add, "BM-chan", 30});
    store.drop("BM-a", {"o3", "yan", Cmd::Chat, "BM-chan", 20});
    store.drop("BM-a", {"o4", "xin", Cmd::Chat, "BM-chan", 21});  // too late
    store.drop("BM-a", {"o5", "uma", Cmd::Chat, "BM-other", 10}); // another chan
    store.drop("BM-a", {"o6", "vic", Cmd::Leave, "", 10});        // to the coordinator
    store.drop("BM-b", {"o7", "ben", Cmd::Chat, "BM-chan", 10});  // another group
    CHECK(store.droppedSenders("BM-a", "BM-chan", 20) == (std::set<std::string>{"yan", "zoe"}));
    CHECK(store.droppedSenders("BM-a", "BM-chan", 9).empty());
}

TEST(group_store_two_groups) {
    Box box;
    {
        GroupStore store(box.mailbox);
        CHECK(store.add({"BM-a", "BM-me", "A", 1, {}, {}}));
        CHECK(store.add({"BM-b", "BM-me", "B", 2, {}, {}}));
        // One state and one chan stand in both: each group has its own.
        CHECK(store.addState("BM-a", aState(1, 1, 1, 100), {"alice"}, bmc::view("a's")));
        CHECK(store.addState("BM-b", aState(1, 1, 1, 200), {"alice"}, bmc::view("b's")));
        store.addChan("BM-a", aChan("BM-chan", 1, 1, 1));
        store.addChan("BM-b", aChan("BM-chan", 1, 1, 2));
        CHECK(store.addStatement("BM-a", bmc::view("m"), aStatement("alice", 1, 1)));
        CHECK(store.addStatement("BM-b", bmc::view("m"), aStatement("alice", 1, 1)));
        store.drop("BM-a", aDropped("o1", "zoe", 1));
        store.drop("BM-b", aDropped("o1", "zoe", 1));
        // What a newer state, a copy or a setting does to one group leaves the other alone.
        CHECK(store.addState("BM-b", aState(1, 2, 2, 300), {"bob"}, bmc::view("b's second")));
        CHECK(!store.addState("BM-a", aState(1, 1, 1, 100), {"alice"}, bmc::view("a's")));
        store.setTitle("BM-a", "A again");
        store.setPass("BM-a", {5, 6});
        store.setLetters("BM-a", {7, 8});
        store.setPass("BM-a", "BM-chan", {9, 10});
        CHECK_EQ(groupsIn(box.mailbox),
                 std::string("BM-a me=BM-me title=A again added=1 pass=5-6 letters=7-8\n"
                             "BM-b me=BM-me title=B added=2 pass=0-0 letters=0-0\n"));
        CHECK_EQ(keeps(store, "BM-a"), std::string("[a's key]"));
        CHECK_EQ(keeps(store, "BM-b"), std::string("[][b's second key]"));
        CHECK_EQ(store.states("BM-a")[0].seen.last, int64_t(100));
        CHECK_EQ(onceIn(store, "BM-a"), std::string("alice:1 "));
        CHECK_EQ(onceIn(store, "BM-b"), std::string("alice:1 bob:2 "));
        auto mine = aChan("BM-chan", 1, 1, 1);
        mine.pass = {9, 10};
        CHECK_EQ(chansIn(store, "BM-a"), show(mine));
        CHECK_EQ(chansIn(store, "BM-b"), show(aChan("BM-chan", 1, 1, 2)));
    }
    // Every table hangs on the list of groups: what a group has goes when it does.
    box.mailbox.close();
    sqlOn(box.path, "PRAGMA foreign_keys=ON; DELETE FROM group_list WHERE address='BM-a'");
    box.reopen();
    GroupStore store(box.mailbox);
    CHECK(store.states("BM-a").empty());
    CHECK(store.once("BM-a").empty());
    CHECK(store.chans("BM-a").empty());
    CHECK(store.statements("BM-a").empty());
    CHECK(store.dropped("BM-a").empty());
    CHECK_EQ(store.statements("BM-b").size(), size_t(1));
    CHECK_EQ(store.dropped("BM-b").size(), size_t(1));
    CHECK_EQ(store.states("BM-b").size(), size_t(2));
    CHECK_EQ(store.once("BM-b").size(), size_t(2));
    CHECK_EQ(store.chans("BM-b").size(), size_t(1));
}

TEST(group_store_new_cache) {
    Box box;
    box.mailbox.bindCache("cache-1");
    box.mailbox.advance(42); // the groups below come when the scan is here
    {
        GroupStore store(box.mailbox);
        CHECK(store.add({"BM-a", "BM-me", "A", 1, {1, 2}, {3, 4}}));
        CHECK(store.add({"BM-b", "BM-me", "B", 2, {5, 6}, {7, 8}}));
        store.addChan("BM-a", aChan("BM-chan-a", 1, 1, 1));
        store.addChan("BM-b", aChan("BM-chan-b", 1, 1, 2));
    }
    const auto everything = [&] {
        GroupStore store(box.mailbox);
        return groupsIn(box.mailbox) + chansIn(store, "BM-a") + chansIn(store, "BM-b");
    };
    const auto before = everything();
    // The store of the node is the same, and read as far as the mailbox says: every pass stays.
    box.mailbox.bindCache("cache-1");
    CHECK_EQ(everything(), before);
    CHECK_EQ(box.mailbox.checkpoint(), int64_t(42));
    // It is another one: the scan starts over with every key, so nothing is left to pass.
    box.mailbox.bindCache("cache-2");
    CHECK_EQ(box.mailbox.checkpoint(), int64_t(0));
    auto a = aChan("BM-chan-a", 1, 1, 1), b = aChan("BM-chan-b", 1, 1, 2);
    a.pass = b.pass = {};
    CHECK_EQ(everything(), "BM-a me=BM-me title=A added=1 pass=0-0 letters=0-0\n"
                           "BM-b me=BM-me title=B added=2 pass=0-0 letters=0-0\n" +
                               show(a) + show(b));

    // With the same store and nothing behind no row of a group is written, and with another one
    // the checkpoint and the passes change together or not at all. A trigger makes each write to a
    // group fail.
    {
        GroupStore store(box.mailbox);
        store.setPass("BM-a", {1, 2});
        store.setPass("BM-a", "BM-chan-a", {3, 4});
    }
    box.mailbox.advance(7);
    box.mailbox.bindCache("cache-2"); // the groups are read up to 7 now
    box.mailbox.close();
    sqlOn(box.path, "CREATE TRIGGER no_list BEFORE UPDATE ON group_list BEGIN SELECT "
                    "RAISE(ABORT,'no'); END; CREATE TRIGGER no_chans BEFORE UPDATE ON group_chans "
                    "BEGIN SELECT RAISE(ABORT,'no'); END");
    box.reopen();
    box.mailbox.bindCache("cache-2");
    CHECK_THROWS(box.mailbox.bindCache("cache-3"));
    CHECK_EQ(box.mailbox.checkpoint(), int64_t(7));
    box.mailbox.close();
    sqlOn(box.path, "DROP TRIGGER no_list; DROP TRIGGER no_chans");
    box.reopen();
    // The one that failed left nothing behind: the id is still the second one.
    box.mailbox.bindCache("cache-3");
    CHECK_EQ(box.mailbox.checkpoint(), int64_t(0));
}

// What a group has not been read with is read when the mailbox meets the store again: an older
// version of the app scans on without any group. Each row of the rule of GroupStore once.
TEST(group_store_missed_passes) {
    Box box;
    box.mailbox.bindCache("cache-1");
    box.mailbox.advance(50);
    const auto chan = [](const char *address, int64_t number, bmc::GroupPass pass) {
        auto made = aChan(address, 1, number, uint8_t(number));
        made.pass = pass;
        return made;
    };
    {
        GroupStore store(box.mailbox);
        // Open passes that begin before and after what has been read, and passes with nothing left.
        CHECK(store.add({"BM-a", "BM-me", "A", 1, {20, 30}, {60, 70}}));
        CHECK(store.add({"BM-b", "BM-me", "B", 2, {30, 30}, {20, 30}}));
        store.addChan("BM-a", chan("BM-before", 1, {20, 30}));
        store.addChan("BM-a", chan("BM-after", 2, {60, 70}));
        store.addChan("BM-b", chan("BM-done", 3, {30, 30}));
    }
    // The passes of everything, the states and the letters of each group and then its chans.
    const auto passes = [&] {
        GroupStore store(box.mailbox);
        std::string all;
        for (const auto &row : store.groups())
            all += row.address + " " + show(row.pass) + " " + show(row.letters) + "; ";
        for (const auto &row : store.groups())
            for (const auto &one : store.chans(row.address))
                all += one.address + " " + show(one.pass) + "; ";
        return all;
    };
    // The store of each group and how far it was read with the group in it.
    const auto read = [&] {
        box.mailbox.close();
        const auto rows =
            sqlOn(box.path, "SELECT address,store,read_to FROM group_list ORDER BY address");
        box.reopen();
        return rows;
    };
    // The same store, read as far as the mailbox says: nothing changes.
    const std::string before = passes();
    CHECK_EQ(before, std::string("BM-a 20-30 60-70; BM-b 30-30 20-30; BM-after 60-70; BM-before "
                                 "20-30; BM-done 30-30; "));
    box.mailbox.bindCache("cache-1");
    CHECK_EQ(passes(), before);
    // The same store, read further by a scan without groups: what is left of a pass stays in it.
    box.mailbox.advance(80);
    box.mailbox.bindCache("cache-1");
    CHECK_EQ(passes(), std::string("BM-a 20-80 50-80; BM-b 50-80 20-80; BM-after 50-80; "
                                   "BM-before 20-80; BM-done 50-80; "));
    CHECK_EQ(read(), std::string("BM-a cache-1 80 BM-b cache-1 80 "));
    // The checkpoint has gone back, as for another identity: nothing to read, read_to follows.
    box.mailbox.advance(10);
    const std::string open = passes();
    box.mailbox.bindCache("cache-1");
    CHECK_EQ(passes(), open);
    CHECK_EQ(read(), std::string("BM-a cache-1 10 BM-b cache-1 10 "));
    // Another store that the mailbox has met already, as an older version leaves it: nothing of it
    // has been read with a group.
    GroupStore(box.mailbox).setPass("BM-b", {5, 5});
    box.mailbox.close();
    sqlOn(box.path, "UPDATE meta SET cache_id='cache-2',checkpoint=40");
    box.reopen();
    box.mailbox.bindCache("cache-2");
    CHECK_EQ(passes(), std::string("BM-a 0-40 0-40; BM-b 0-40 0-40; BM-after 0-40; BM-before "
                                   "0-40; BM-done 0-40; "));
    CHECK_EQ(read(), std::string("BM-a cache-2 40 BM-b cache-2 40 "));
    // A store that is new to the mailbox too: the scan starts over, so no pass is left.
    box.mailbox.bindCache("cache-3");
    CHECK_EQ(box.mailbox.checkpoint(), int64_t(0));
    CHECK_EQ(passes(), std::string("BM-a 0-0 0-0; BM-b 0-0 0-0; BM-after 0-0; BM-before 0-0; "
                                   "BM-done 0-0; "));
    CHECK_EQ(read(), std::string("BM-a cache-3 0 BM-b cache-3 0 "));
}

TEST(group_store_older_mailbox) {
    Box box;
    box.mailbox.close();
    // A mailbox from before there were groups: none of their tables.
    sqlOn(box.path, "DROP TABLE group_people; DROP TABLE group_states; DROP TABLE group_chans; "
                    "DROP TABLE group_statements; DROP TABLE group_dropped; DROP TABLE group_list");
    box.reopen();
    {
        GroupStore store(box.mailbox);
        CHECK(store.groups().empty());
        CHECK(store.add({"BM-group", "BM-me", "", 1, {}, {}}));
        CHECK(store.addState("BM-group", aState(1, 1, 1, 100), {"alice"}, bmc::view("object")));
        store.addChan("BM-group", aChan("BM-chan", 1, 1, 1));
        CHECK_EQ(onceIn(store, "BM-group"), std::string("alice:1 "));
        CHECK_EQ(chansIn(store, "BM-group"), show(aChan("BM-chan", 1, 1, 1)));
        CHECK(store.addStatement("BM-group", bmc::view("m"), aStatement("alice", 1, 1)));
        store.drop("BM-group", aDropped("o1", "zoe", 1));
        CHECK_EQ(store.statements("BM-group").size(), size_t(1));
        CHECK_EQ(store.dropped("BM-group").size(), size_t(1));
    }
    box.mailbox.close();
    // An app from before leaves tables alone that it does not know, so the format stays this one.
    CHECK_EQ(sqlOn(box.path, "PRAGMA user_version"), std::string("2 "));
}
