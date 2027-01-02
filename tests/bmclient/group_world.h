// The people of the tests of groups, a group whose coordinator's program is the test itself, a
// program that reads it, and how it writes to the group. The objects of the coordinator and of the
// others are made as the network would bring them, without proof of work, which the scan does not
// check.
#pragma once
#include "fake_node.h"
#include "pow_guards.h"
#include <algorithm>
#include <bmc/client.h>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/group_lines.h>
#include <bmc/group_message.h>
#include <bmc/group_seal.h>
#include <bmc/group_state.h>
#include <bmc/group_store.h>
#include <bmc/groups.h>
#include <bmc/hash.h>
#include <bmc/identity.h>
#include <bmc/mailbox.h>
#include <bmc/test.h>
#include <bmc/vault.h>
#include <bmc/wire.h>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <ntb-object-db.h>
#include <sqlcipher/sqlite3.h>
#include <string>
#include <utility>
#include <vector>

namespace fake {
constexpr int64_t kHour = 3600, kDay = 86400;

// Everybody that person() has made, by name.
inline std::map<std::string, bmc::Identity> &people() {
    static std::map<std::string, bmc::Identity> made;
    return made;
}

// Somebody with an address and keys of their own, always the same for a name. Any fixed way to make
// keys would do. This one is there: the search for the chan of a public group.
inline bmc::Identity person(const std::string &name) {
    auto it = people().find(name);
    if (it == people().end()) {
        auto made = bmc::group::publicChan("person " + name, 1, 1);
        made.label = name;
        made.chan = false;
        it = people().emplace(name, std::move(made)).first;
    }
    bmc::Identity copy;
    copy.label = it->second.label;
    copy.address = it->second.address;
    std::memcpy(copy.keys.data(), it->second.keys.data(), copy.keys.size());
    return copy;
}
// The name of an address that person() made; the address itself for any other.
inline std::string nameOf(const std::string &address) {
    for (const auto &[name, identity] : people())
        if (identity.address == address)
            return name;
    return address;
}
// The private encryption key of an identity.
inline bmc::ByteView encryptionKey(const bmc::Identity &identity) {
    return {identity.keys.data() + 32, 32};
}

// Lines about a group in one string, "added dave by ben 600; limits by alice 700", so that a failed
// check shows all of them. The times are in seconds after `base`, with the milliseconds if there
// are any.
inline std::string told(const std::vector<bmc::group::Line> &lines, int64_t base = 0) {
    static const char *const changes[] = {"added",    "removed",   "left",      "banned",
                                          "unbanned", "appointed", "dismissed", "limits",
                                          "public",   "private",   "closed"};
    std::string all;
    for (const auto &line : lines) {
        all += (all.empty() ? "" : "; ") + std::string(changes[int(line.change)]);
        if (!line.person.empty())
            all += " " + nameOf(line.person);
        all += " by " + (line.by.empty() ? std::string("nobody") : nameOf(line.by));
        all += " " + std::to_string(line.time / 1000 - base);
        if (line.time % 1000)
            all += "." + std::to_string(1000 + line.time % 1000).substr(1);
    }
    return all;
}

// A message of a group as a test says it. HandmadeGroup fills in the group, the time and the id.
inline bmc::group::Message said(bmc::group::Cmd cmd, const std::string &about = "") {
    bmc::group::Message message;
    message.cmd = cmd;
    if (!about.empty()) {
        const auto who = person(about);
        message.address = who.address;
        message.keys = bmc::group::publicKeys(who);
    }
    return message;
}
inline bmc::group::Message chat(const std::string &body) {
    auto message = said(bmc::group::Cmd::Chat);
    message.body = body;
    return message;
}
inline bmc::group::Message post(const std::string &subject, const std::string &body) {
    auto message = said(bmc::group::Cmd::Post);
    message.subject = subject;
    message.body = body;
    return message;
}
// An order of the owner.
inline bmc::group::Message ordered(bmc::group::Order order) {
    auto message = said(bmc::group::Cmd::Order);
    message.order = std::move(order);
    return message;
}
// The `add` of somebody of a crowd. Their keys are made in no time, where person() makes a search.
inline bmc::group::Message newcomer(int number) {
    const auto made = bmc::hash(bmc::Digest::Sha512, bmc::view("crowd " + std::to_string(number)));
    auto message = said(bmc::group::Cmd::Add);
    message.keys = bmc::group::publicKeys(bmc::IdentityRef("", false, made.data()));
    message.address = bmc::group::addressOf(message.keys);
    return message;
}
// Another `id` for each message.
inline bmc::Bytes newId() {
    static uint64_t made = 0;
    bmc::Bytes id;
    bmc::putBE(id, ++made, 8);
    return id;
}

// A group whose coordinator's program is the test itself: it makes the objects that the network
// would bring, without proof of work.
struct HandmadeGroup {
    bmc::Identity owner, coordinator;
    bmc::group::State draft; // what the next state says; its list has the owner alone at first

    HandmadeGroup(const std::string &ownerName, const std::string &title, bmc::group::Kind kind,
                  int64_t created)
        : owner(person(ownerName)), coordinator(bmc::group::coordinatorOf(owner, title)) {
        draft.created = created;
        draft.number = 1;
        draft.title = title;
        draft.owner = bmc::group::signOwner(owner, coordinator.address, created);
        draft.list.kind = kind;
        draft.list.owner = owner.address;
        draft.list.members[owner.address] = {int(created / kDay), owner.address,
                                             bmc::group::publicKeys(owner).encryption};
        draft.list.banned.emplace();
        makeChan();
    }
    std::string address() const { // of the coordinator
        return coordinator.address;
    }
    void letIn(const std::string &name, int64_t day) { // into the draft, by the owner
        const auto who = person(name);
        draft.list.members[who.address] = {int(day), owner.address,
                                           bmc::group::publicKeys(who).encryption};
    }
    void putOut(const std::string &name) { // of the draft
        const auto who = person(name).address;
        draft.list.members.erase(who);
        std::erase(draft.list.admins, who);
    }
    // The draft gets a new number. The key of a private chan comes from the members at this moment
    // and stays while others come in.
    void nextChan() {
        ++draft.number;
        makeChan();
    }
    bmc::Bytes state(int64_t published) { // the draft as the next `rev`
        ++draft.rev;
        body_ = bmc::group::writeState(draft, coordinator, bmc::group::Seal::draw());
        return again(published);
    }
    bmc::Bytes again(int64_t published) const { // the last one, byte for byte
        return bmc::Wire::encodeBroadcast(coordinator, "", body_,
                                          published + bmc::group::kStateLife);
    }
    // The coordinator's question for a state newer than this one, `0, 0` for any, published `now`.
    bmc::Bytes question(int64_t created, int64_t rev, int64_t now) const {
        return bmc::Wire::encodeBroadcast(coordinator, "", bmc::group::writeRecover({created, rev}),
                                          now + bmc::group::kStateLife);
    }
    // A message of the group from `who`, made at `time` (seconds) and living as long as its
    // command: into the chan of the draft, into an earlier one, or to the coordinator. The group,
    // the time and the id are filled in where the message has none.
    bmc::Bytes say(const std::string &who, bmc::group::Message message, int64_t time) {
        return sayIn(draft.number, who, std::move(message), time);
    }
    bmc::Bytes sayIn(int64_t number, const std::string &who, bmc::group::Message message,
                     int64_t time) {
        return send(person(who), chan(number), std::move(message), time);
    }
    bmc::Bytes tell(const std::string &who, bmc::group::Message message, int64_t time) {
        return send(person(who), coordinator, std::move(message), time);
    }
    bmc::Bytes send(bmc::IdentityRef from, bmc::IdentityRef to, bmc::group::Message message,
                    int64_t time) const {
        using bmc::group::Cmd;
        if (message.group.empty())
            message.group = coordinator.address;
        if (!message.time)
            message.time = time * 1000;
        const bool numbered =
            message.cmd == Cmd::Order || (message.cmd >= Cmd::Add && message.cmd <= Cmd::Unhide);
        if (numbered && message.id.empty())
            message.id = newId();
        return bmc::Wire::encodeMessage(from, bmc::Wire::publicIdentity(to), "",
                                        bmc::group::writeMessage(message),
                                        time + bmc::group::lifeOf(message.cmd));
    }
    // The same message as another object, as it is when it is sent again: another nonce.
    static bmc::Bytes copy(const bmc::Bytes &object) {
        bmc::Bytes other = object;
        other.at(7) ^= 1;
        return other;
    }
    // The chan with this number, as nextChan() has left it.
    const bmc::Identity &chan(int64_t number) {
        const std::pair<int64_t, int64_t> key{draft.created, number};
        auto found = chans_.find(key);
        if (found == chans_.end()) {
            CHECK(draft.list.kind == bmc::group::Kind::Public); // it follows from the number
            found = chans_
                        .emplace(key,
                                 bmc::group::publicChan(coordinator.address, draft.created, number))
                        .first;
        }
        return found->second;
    }
    // The address of the chan that the draft of a private group names.
    std::string chanAddress() const {
        const auto &chan = draft.chan.value();
        return bmc::group::addressOf(
            {chan.signing, bmc::group::publicKey({chan.key.data(), chan.key.size()})});
    }

  private:
    std::string body_;
    std::map<std::pair<int64_t, int64_t>, bmc::Identity> chans_; // by `created` and number
    void makeChan() {
        if (draft.list.kind != bmc::group::Kind::Private)
            return;
        std::vector<std::string> members;
        for (const auto &[address, member] : draft.list.members)
            members.push_back(address);
        auto made = bmc::group::privateChan(coordinator, draft.created, draft.number, members);
        bmc::group::ChanKeys keys;
        std::memcpy(keys.key.data(), made.keys.data() + 32, 32);
        keys.signing = bmc::group::publicKeys(made).signing;
        draft.chan = std::move(keys);
        chans_.insert_or_assign({draft.created, draft.number}, std::move(made));
    }
};

// The vault of a person is made once for all tests, with one mailbox key: a vault costs 150 ms. So
// is an empty mailbox with that key, for each Reader to start from a copy of: to make one takes
// more than most tests do with it.
struct Home {
    std::shared_ptr<bmc::Vault> vault = std::make_shared<bmc::Vault>();
    std::string path, password, mailboxKey, emptyMailbox;
};
inline Home &homeOf(const std::string &name) {
    static std::map<std::string, Home> homes;
    Home &home = homes[name];
    if (home.path.empty()) {
        home.path = bmc::test::tempDir() + "/" + name + ".bmvault";
        home.password = "groups-" + name;
        home.vault->create(home.path, home.password);
        home.vault->addIdentity(person(name));
        home.mailboxKey = home.vault->addMailboxKey();
        home.emptyMailbox = bmc::test::tempDir() + "/empty.bmmail";
        bmc::Mailbox().create(home.emptyMailbox, home.mailboxKey,
                              home.vault->mailboxKey(home.mailboxKey));
    }
    return home;
}

// A program with one identity, its vault, its mailbox and the store of its node.
struct Reader {
    std::string folder;                // of its mailbox and of its node's store
    std::shared_ptr<bmc::Vault> vault; // shared by every Reader of the person
    std::string vaultPath, password, mailPath, mailboxKey;
    std::string me; // the address of its identity
    std::shared_ptr<bmc::Mailbox> mailbox = std::make_shared<bmc::Mailbox>();
    std::unique_ptr<bmc::Client> client;

    // A headless server program: fresh vault with zero user identities and a fresh mailbox.
    explicit Reader(const std::string &folder)
        : folder(folder), vault(std::make_shared<bmc::Vault>()), vaultPath(folder + "/v.bmvault"),
          password("server-test"), mailPath(folder + "/m.bmmail") {
        vault->create(vaultPath, password);
        mailboxKey = vault->addMailboxKey();
        mailbox->create(mailPath, mailboxKey, vault->mailboxKey(mailboxKey));
        start();
    }
    Reader(const std::string &folder, const std::string &name)
        : folder(folder), mailPath(folder + "/m.bmmail"), me(person(name).address) {
        const Home &home = homeOf(name);
        vault = home.vault;
        vaultPath = home.path;
        password = home.password;
        mailboxKey = home.mailboxKey;
        std::filesystem::copy_file(bmc::path(home.emptyMailbox), bmc::path(mailPath));
        mailbox->open(mailPath, vault->mailboxKey(mailboxKey));
        start();
    }
    // A program with a copy of the mailbox of `other` as it is now, and a node that has nothing
    // yet: as after the mailbox was carried to another computer.
    Reader(const std::string &folder, const Reader &other)
        : folder(folder), vault(other.vault), vaultPath(other.vaultPath), password(other.password),
          mailPath(folder + "/m.bmmail"), mailboxKey(other.mailboxKey), me(other.me),
          shows_(other.shows_) {
        std::filesystem::copy_file(bmc::path(other.mailPath), bmc::path(mailPath));
        mailbox->open(mailPath, vault->mailboxKey(mailboxKey));
        start();
    }
    void get(const bmc::Bytes &object, int64_t received) { // into the store of its node
        cacheObject(folder, object, received);
    }
    // Many at once: the store is opened once.
    void get(const std::vector<bmc::Bytes> &objects, int64_t received) {
        std::filesystem::create_directories(bmc::path(folder));
        ntb_object_db *db = ntb_object_db_open(folder.c_str());
        CHECK(db);
        for (const auto &object : objects) {
            const auto hash = bmc::unhex(bmc::Protocol::inventoryHash(object));
            CHECK(ntb_object_db_save(db, hash.data(), object.data(), object.size(), received));
        }
        ntb_object_db_close(db);
    }
    void read(int64_t now, int times = 3) { // bmc::Client::step()
        for (int i = 0; i < times; ++i)
            client->step(now, false);
    }
    void readAll(int64_t now) { // until nothing is left to read
        for (int i = 0; i < 100; ++i)
            if (client->step(now, false).upToDate)
                return;
        CHECK(!"the reading does not end");
    }
    // It shows groups from now on, so that what is about one is no mail; also after restart().
    void takeLetters() {
        shows_ = true;
        client->groups().takeLetters(true);
    }
    void restart() { // closes the mailbox, and all of it anew
        client.reset();
        mailbox->close();
        mailbox = std::make_shared<bmc::Mailbox>();
        mailbox->open(mailPath, vault->mailboxKey(mailboxKey));
        start();
    }
    const bmc::Groups::Group *group(const std::string &address) {
        return client->groups().find(*mailbox, *vault, address);
    }
    std::string members(const std::string &address) { // of the settled list, "alice ben carol"
        const auto *found = group(address);
        CHECK(found);
        std::vector<std::string> names;
        for (const auto &[member, row] : found->settled.list.members)
            names.push_back(nameOf(member));
        std::sort(names.begin(), names.end());
        std::string all;
        for (const auto &name : names)
            all += (all.empty() ? "" : " ") + name;
        return all;
    }

  private:
    bool shows_ = false; // groups
    void start() {
        client = std::make_unique<bmc::Client>(vault, mailbox, folder);
        client->bindMailboxToCache();
        client->groups().takeLetters(shows_);
    }
};

constexpr int64_t kCreated = 1797552000; // when the groups of these tests were made
constexpr int64_t kDayMade = kCreated / kDay;
constexpr int64_t kNow = kCreated + 3 * kDay;

inline bool opens(Reader &reader, const HandmadeGroup &of, bool takesPart = false) {
    return reader.client->groups().open(*reader.mailbox, of.address(), takesPart ? reader.me : "",
                                        kNow);
}
// As opens() for one that takes part, at `when`: what arrives from then on is unread.
inline bool opensAt(Reader &reader, const HandmadeGroup &of, int64_t when) {
    return reader.client->groups().open(*reader.mailbox, of.address(), reader.me, when);
}
// Members of a crowd (newcomer()), put into the draft by the owner: their addresses.
inline std::vector<std::string> addCrowd(HandmadeGroup &group, int from, int count) {
    std::vector<std::string> made;
    for (int i = from; i < from + count; ++i) {
        const auto add = newcomer(i);
        group.draft.list.members[add.address] = {int(group.draft.created / kDay),
                                                 group.owner.address, add.keys.encryption};
        made.push_back(add.address);
    }
    return made;
}
// The reader takes part in the group, which was opened then, and has read its next state.
inline void join(Reader &reader, HandmadeGroup &group, int64_t opened = kNow) {
    CHECK(opensAt(reader, group, opened));
    reader.get(group.state(kCreated + kHour), kCreated + kHour);
    reader.read(kNow);
}
// What the scan has not passed is given to one Reading, up to 100 objects, all of them of groups,
// and settle() is asked once. What it counts.
inline int settleOnce(Reader &reader) {
    bmc::Groups::Reading reading(reader.client->groups(), reader.client->cache(), *reader.mailbox,
                                 *reader.vault, kNow);
    bmc::Mailbox::Batch batch(*reader.mailbox);
    for (const auto &object : reader.client->cache().after(reader.mailbox->checkpoint(), 100)) {
        const auto header = *bmc::Wire::header(object.payload);
        CHECK(header.type == 3 ? reading.broadcast(object, header)
                               : reading.message(object, header));
        reader.mailbox->advance(object.sequence);
    }
    const int stored = reading.settle();
    batch.commit();
    return stored;
}
// A group that has to be open, or to have a state: a failed check says so, where a null pointer
// would end the whole run.
inline const bmc::Groups::Group &openGroup(Reader &reader, const std::string &address) {
    const auto *found = reader.group(address);
    CHECK(found);
    return *found;
}
// The newest state that the reader has of a group.
inline const bmc::group::State &newestState(Reader &reader, const std::string &address) {
    const auto &shown = openGroup(reader, address);
    CHECK(shown.state);
    return *shown.state;
}
// The admins of the settled list, "ben carol".
inline std::string adminsOf(Reader &reader, const std::string &address) {
    std::vector<std::string> names;
    for (const auto &admin : openGroup(reader, address).settled.list.admins)
        names.push_back(nameOf(admin));
    std::sort(names.begin(), names.end());
    std::string all;
    for (const auto &name : names)
        all += (all.empty() ? "" : " ") + name;
    return all;
}
// The messages of the chat or the posts that were taken, in their order.
inline std::vector<bmc::GroupMessage> messagesOf(Reader &reader, const std::string &group,
                                                 bool posts = false) {
    return bmc::GroupStore(*reader.mailbox).messages(group, posts);
}
// The same as "ben hello", and "ben News: hello" for a post.
inline std::vector<std::string> shown(Reader &reader, const std::string &group,
                                      bool posts = false) {
    std::vector<std::string> found;
    for (const auto &message : messagesOf(reader, group, posts))
        found.push_back(nameOf(message.author) + " " + (posts ? message.subject + ": " : "") +
                        message.body);
    return found;
}
inline std::vector<bmc::group::SeenStatement> statementsOf(Reader &reader,
                                                           const std::string &address) {
    return bmc::GroupStore(*reader.mailbox).statements(address);
}
// What was dropped, each as "sender command", in order of the text.
inline std::vector<std::string> droppedIn(Reader &reader, const std::string &address) {
    static const char *const commands[] = {"chat",  "post", "add",    "remove", "ban",    "unban",
                                           "leave", "hide", "unhide", "asks",   "request"};
    std::vector<std::string> found;
    for (const auto &dropped : bmc::GroupStore(*reader.mailbox).dropped(address))
        found.push_back(nameOf(dropped.sender) + " " + commands[int(dropped.cmd)]);
    std::sort(found.begin(), found.end());
    return found;
}
inline std::vector<std::string> list(std::initializer_list<const char *> entries) {
    return {entries.begin(), entries.end()};
}
// ben as an admin and these as members, in a chan of their own.
inline void admit(HandmadeGroup &group, std::initializer_list<const char *> others) {
    group.letIn("ben", kDayMade);
    group.draft.list.admins = {person("ben").address};
    for (const char *name : others)
        group.letIn(name, kDayMade);
    group.nextChan();
}
// The node empties its store in place and gives it a new id, as it does with one it cannot read.
inline void makeAnew(const std::string &folder) {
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
inline void damage(Reader &reader, const std::string &sql) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    CHECK_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
}
// The objects that wait for the node to take them.
inline std::vector<bmc::Bytes> spooled(Reader &reader) {
    std::vector<bmc::Bytes> found;
    const auto folder = bmc::path(reader.folder + "/publish");
    if (std::filesystem::is_directory(folder))
        for (const auto &entry : std::filesystem::directory_iterator(folder))
            found.push_back(bmc::test::readFile(entry.path().string()));
    return found;
}
// The relay of the nodes: every object that one of these has in its folder `publish` goes into the
// stores of all of them, with `now` as its arrival, and the receipt says that it was offered. The
// clock of `skewed` is `skew` seconds ahead of `now`, or behind. How many there were.
inline int pass(std::initializer_list<Reader *> all, int64_t now, const Reader *skewed = nullptr,
                int64_t skew = 0) {
    const auto clock = [&](const Reader *one) { return one == skewed ? now + skew : now; };
    int count = 0;
    for (Reader *from : all) {
        for (const auto &object : spooled(*from))
            for (Reader *to : all)
                to->get(object, clock(to));
        count += relay(from->folder, {}, clock(from), clock(from));
    }
    return count;
}
// What a reader has in hand: how far it has read, its jobs and the rows of its outboxes.
inline std::string standing(Reader &reader) {
    std::string all = std::to_string(reader.mailbox->checkpoint());
    for (const auto &job : reader.mailbox->jobs())
        all += " " + job.id + " " + job.state;
    bmc::GroupStore store(*reader.mailbox);
    for (const auto &group : store.groups())
        for (const auto &row : store.outs(group.address))
            all += " " + std::to_string(row.row) + " " + std::to_string(int(row.state)) + " " +
                   row.job;
    return all;
}
// One turn of a program that has caught up; whether it did anything.
inline bool turn(Reader &reader, int64_t now) {
    const auto before = standing(reader);
    const auto report = reader.client->step(now, true, true);
    return !report.upToDate || report.working || standing(reader) != before;
}
// Turns all of them, each caught up, with the relay between them, until nothing moves any more.
// `skewed` and `skew` as for pass().
inline void goOn(std::initializer_list<Reader *> all, int64_t now, const Reader *skewed = nullptr,
                 int64_t skew = 0) {
    for (int round = 0; round < 1000; ++round) {
        bool moved = false;
        for (Reader *reader : all)
            moved = turn(*reader, reader == skewed ? now + skew : now) || moved;
        if (!pass(all, now, skewed, skew) && !moved)
            return;
    }
    CHECK(!"the programs do not come to rest");
}
// The rows of the outbox of a group in one string, "chat waits network; post works; remove failed
// gone; state out".
inline std::string outbox(Reader &reader, const std::string &group) {
    static const char *const commands[] = {
        "chat",   "post", "add",     "remove", "ban", "unban", "leave", "hide",
        "unhide", "asks", "request", "accept", "key", "owner", "state", "order"};
    static const char *const states[] = {"waits", "works", "out", "done", "failed"};
    static const char *const reasons[] = {"",      "network", "room",     "later",  "public",
                                          "gone",  "closed",  "long",     "old",    "lost",
                                          "crowd", "exists",  "noanswer", "members"};
    std::string all;
    for (const auto &row : bmc::GroupStore(*reader.mailbox).outs(group)) {
        // Without a command it is a state, or with a body the question about a newer one.
        all += (all.empty() ? "" : "; ") + std::string(row.cmd            ? commands[int(*row.cmd)]
                                                       : row.body.empty() ? "state"
                                                                          : "question");
        all += std::string(" ") + states[int(row.state)];
        if (row.why != bmc::GroupOut::Why::None)
            all += std::string(" ") + reasons[int(row.why)];
    }
    return all;
}
// The vault that a test locks is shared with the others, so it is opened again however it ends.
struct Reopen {
    Reader &reader;
    ~Reopen() {
        if (!reader.vault->unlocked())
            reader.vault->unlock(reader.vaultPath, reader.password);
    }
};
// The identity of a reader is taken out of its vault, which other tests share, and put back
// however the test ends.
struct Without {
    Reader &reader;
    const std::string name;
    Without(Reader &reader, const std::string &name) : reader(reader), name(name) {
        reader.vault->deleteIdentity(reader.me);
    }
    ~Without() {
        reader.vault->addIdentity(person(name));
    }
};

// What goes out to a group, as the tests of it do it and look at it.

// The reader says it to the group, at `nowMs`; the row.
inline int64_t say(Reader &reader, const HandmadeGroup &group, bmc::group::Message message,
                   int64_t nowMs) {
    return reader.client->groups().send(*reader.mailbox, *reader.vault, group.address(),
                                        std::move(message), nowMs);
}
inline bool cancel(Reader &reader, int64_t row) {
    return reader.client->groups().cancel(*reader.mailbox, *reader.vault, row);
}
// What send() refuses with; the code 0 when it takes the message.
inline bmc::Code refusal(Reader &reader, const std::string &group, bmc::group::Message message) {
    try {
        reader.client->groups().send(*reader.mailbox, *reader.vault, group, std::move(message),
                                     kNow * 1000);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return bmc::Code(0);
}
// The groups' turn alone, told that the program has caught up.
inline void tick(Reader &reader, int64_t now) {
    reader.client->groups().tick(reader.client->cache(), *reader.mailbox, *reader.vault, now, true);
}
// The delivery's turn alone, with the groups or without them.
inline void deliver(Reader &reader, int64_t now, bool online = true, bool withGroups = true) {
    reader.client->delivery().tick(*reader.mailbox, *reader.vault, online, now,
                                   withGroups ? &reader.client->groups() : nullptr);
}
// The scan and the groups' turn, as a step begins.
inline void readAndLook(Reader &reader, int64_t now) {
    reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault, now, 512,
                                   150, &reader.client->groups());
    tick(reader, now);
}
// The jobs of the rows of an outbox.
inline std::vector<bmc::NetworkJob> groupJobs(Reader &reader) {
    std::vector<bmc::NetworkJob> found;
    for (auto &job : reader.mailbox->jobs())
        if (job.kind == "group")
            found.push_back(std::move(job));
    return found;
}
// The broadcasts that have come to a reader's node, the states among them.
inline std::vector<bmc::Bytes> broadcasts(Reader &reader) {
    std::vector<bmc::Bytes> found;
    for (auto &object : reader.client->cache().after(0, 2000))
        if (bmc::Wire::header(object.payload)->type == 3)
            found.push_back(std::move(object.payload));
    return found;
}
// The messages that have come to a reader's node, chats and posts among them.
inline std::vector<bmc::Bytes> arrived(Reader &reader) {
    std::vector<bmc::Bytes> found;
    for (auto &object : reader.client->cache().after(0, 2000))
        if (bmc::Wire::header(object.payload)->type == 2)
            found.push_back(std::move(object.payload));
    return found;
}

// Several programs of one group, and what they know of it.

// A program with a copy of the mailbox of `reader` as it is now, for another day.
inline Reader copyOf(const Reader &reader) {
    return Reader(bmc::test::tempDir(), reader);
}
// The node of somebody who was off or cut off gets what another node has and what has not run out
// yet, all of it arriving now.
inline void late(Reader &reader, Reader &from, int64_t now) {
    std::vector<bmc::Bytes> objects;
    for (auto &object : from.client->cache().after(0, 100000))
        if (bmc::Wire::header(object.payload)->expires > now)
            objects.push_back(std::move(object.payload));
    reader.get(objects, now);
}
// The nodes of these forget what has run out by `now`, as the network does, so that nothing of it
// is read later.
inline void lost(std::initializer_list<Reader *> all, int64_t now) {
    for (Reader *one : all) {
        sqlite3 *db = nullptr;
        // A node that has got nothing yet has no file.
        if (sqlite3_open_v2((one->folder + "/objects.sqlite").c_str(), &db, SQLITE_OPEN_READWRITE,
                            nullptr) == SQLITE_OK)
            CHECK_EQ(sqlite3_exec(
                         db, ("DELETE FROM objects WHERE expires<=" + std::to_string(now)).c_str(),
                         nullptr, nullptr, nullptr),
                     SQLITE_OK);
        sqlite3_close(db);
    }
}
// The objects with a state of the group that the reader's node has.
inline std::vector<bmc::Bytes> states(Reader &reader, const std::string &group) {
    std::vector<bmc::Bytes> found;
    for (auto &object : broadcasts(reader))
        if (bmc::Wire::decodeBroadcast(object, group))
            found.push_back(std::move(object));
    return found;
}
// What a plain member of a public group can know of the list. Who is banned and who let whom in is
// in the box, which is for the owner and the admins (docs/groups.md, "The wraps and the box").
inline bmc::group::List inTheClear(bmc::group::List list) {
    list.banned.reset();
    for (auto &[address, member] : list.members) {
        member.by.clear();
        member.key.clear();
    }
    return list;
}
// All of these have the same newest state, number, members, admins and settled list, as far as each
// can know the list.
inline void same(std::initializer_list<Reader *> all, const std::string &group) {
    Reader &first = **all.begin();
    const bmc::Bytes body = newestState(first, group).sha256;
    const int64_t number = newestState(first, group).number;
    const std::string members = first.members(group), admins = adminsOf(first, group);
    const bmc::group::List list = openGroup(first, group).settled.list;
    for (Reader *one : all) {
        CHECK(newestState(*one, group).sha256 == body);
        CHECK_EQ(newestState(*one, group).number, number);
        CHECK_EQ(one->members(group), members);
        CHECK_EQ(adminsOf(*one, group), admins);
        const bool boxOpen = list.kind == bmc::group::Kind::Private || one->me == list.owner ||
                             std::count(list.admins.begin(), list.admins.end(), one->me) > 0;
        CHECK(openGroup(*one, group).settled.list == (boxOpen ? list : inTheClear(list)));
    }
}
// Whether this identity opens the message in the object.
inline bool opensWith(const bmc::Identity &identity, const bmc::Bytes &object) {
    return bmc::Wire::decodeMessage(object, identity).has_value();
}
// The message in an object that this identity opens: a chan's, or the coordinator's.
inline bmc::group::Message opened(const bmc::Identity &with, const bmc::Bytes &object) {
    const auto read = bmc::Wire::decodeMessage(object, with);
    CHECK(read);
    auto message = bmc::group::readMessage(read->message.body);
    CHECK(message);
    return std::move(*message);
}
inline std::vector<bmc::GroupOut> rowsOf(Reader &reader, const std::string &group) {
    return bmc::GroupStore(*reader.mailbox).outs(group);
}
// A row of an outbox, with its body.
inline bmc::GroupOut rowAt(Reader &reader, int64_t row) {
    const auto found = bmc::GroupStore(*reader.mailbox).outAt(row);
    CHECK(found);
    return *found;
}
inline void setRow(Reader &reader, const bmc::GroupOut &row) {
    bmc::GroupStore(*reader.mailbox).setOut(row);
}
inline bmc::NetworkJob jobOf(Reader &reader, int64_t row) {
    for (auto &job : groupJobs(reader))
        if (job.address == std::to_string(row))
            return job;
    CHECK(!"the row has a job");
    return {};
}
// What waits is made and mined, and none of it is handed over: this delivery has no groups.
inline void makeReady(Reader &reader, int64_t now) {
    tick(reader, now);
    for (size_t i = 0, turns = groupJobs(reader).size() + 10; i < turns; ++i)
        deliver(reader, now, true, false);
    for (const auto &job : groupJobs(reader))
        CHECK_EQ(job.state, std::string("ready"));
}
// What waits is made, mined and handed to the node, and nothing comes back.
inline void handOut(Reader &reader, int64_t now) {
    tick(reader, now);
    for (size_t i = 0, turns = groupJobs(reader).size() + 10; i < turns; ++i)
        deliver(reader, now);
}

// The receipt of a node that has refused the object of a job, and a step.
inline void reject(Reader &reader, const bmc::NetworkJob &job, const bmc::Bytes &object,
                   int64_t now) {
    std::filesystem::create_directories(bmc::path(reader.folder + "/receipts"));
    const auto text =
        "{\"state\":\"rejected\",\"hash\":\"" + bmc::Protocol::inventoryHash(object) + "\"}";
    bmc::test::writeFile(reader.folder + "/receipts/" + job.id + ".json", bmc::view(text));
    reader.client->step(now, true, true);
    tick(reader, now); // the look after that step
}

// Letters about a group and other mail, as the tests send them and look at them.

// The reader has the public key of this person. `behaviors` 0: they send no acknowledgments.
inline void knows(Reader &reader, const std::string &name, uint32_t behaviors = 1) {
    const auto key = bmc::Wire::publicIdentity(person(name));
    reader.mailbox->savePublicKey(
        {key.address, key.signingKey, key.encryptionKey, 1000, 1000, behaviors, kNow + 28 * kDay});
}
// The state of the delivery of a letter.
inline std::string letterState(Reader &reader, const std::string &id) {
    return reader.mailbox->outgoing(id).state;
}
inline std::vector<bmc::NetworkJob> jobsOf(Reader &reader, const std::string &owner) {
    std::vector<bmc::NetworkJob> found;
    for (auto &job : reader.mailbox->jobs())
        if (job.owner == owner)
            found.push_back(std::move(job));
    return found;
}
// The one job of a letter.
inline bmc::NetworkJob jobFor(Reader &reader, const std::string &id) {
    auto found = jobsOf(reader, id);
    CHECK_EQ(found.size(), size_t(1));
    return std::move(found[0]);
}
inline std::string spoolOf(Reader &reader, const std::string &job) {
    return reader.folder + "/publish/" + job + ".object";
}
inline bool waitsForNode(Reader &reader, const std::string &job) {
    return std::filesystem::exists(bmc::path(spoolOf(reader, job)));
}
// Delivery takes its turns until the node has the object of the letter.
inline bmc::Bytes given(Reader &reader, const std::string &id, int64_t now) {
    for (int turn = 0; turn < 20; ++turn) {
        for (const auto &job : jobsOf(reader, id))
            if (job.kind == "message" && waitsForNode(reader, job.id))
                return bmc::test::readFile(spoolOf(reader, job.id));
        deliver(reader, now);
    }
    CHECK(!"the node is not given the object of the letter");
    return {};
}
// The scan alone, to the end of what the node has; how many letters it counts.
inline int scanned(Reader &reader, int64_t now) {
    return reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault,
                                          now, 512, 0, &reader.client->groups());
}
inline int lettersIn(Reader &reader, const std::string &folder, bool unreadOnly = false) {
    return reader.mailbox->messageCount(folder, "", "", unreadOnly);
}
// A msg as the program of `from` makes it, which asks for an acknowledgment.
inline bmc::Bytes mail(const bmc::PublicIdentity &to, const std::string &subject,
                       const std::string &body, int64_t expires = kNow + kDay,
                       const std::string &from = "alice") {
    static int made = 0;
    const auto token =
        bmc::hash(bmc::Digest::Sha256, bmc::view("letter " + std::to_string(++made)));
    return bmc::Wire::encodeMessage(person(from), to, subject, body, expires,
                                    bmc::Wire::acknowledgment(token, expires));
}

// The orders of the owner that more than one file of tests gives.
inline bmc::group::Order about(const std::string &text) {
    bmc::group::Order order;
    order.about = text;
    return order;
}
inline bmc::group::Order kindOf(bmc::group::Kind kind) {
    bmc::group::Order order;
    order.kind = kind;
    return order;
}
inline bmc::group::Order refusing(std::vector<bmc::group::Tag> tags) {
    bmc::group::Order order;
    order.refuse = std::move(tags);
    return order;
}
inline bmc::group::Order closing() {
    bmc::group::Order order;
    order.close = true;
    return order;
}
// The owner's word to go on from the state whose body has this SHA-256 (*Go on*).
inline bmc::group::Order takingOver(const bmc::Bytes &sha256) {
    bmc::group::Order order;
    order.takeOver = sha256;
    return order;
}
// What a member's program gives back to the coordinator: the broadcast of a state that it has, in a
// `state` message.
inline bmc::group::Message givingBack(const bmc::Bytes &object) {
    auto message = said(bmc::group::Cmd::State);
    message.object = object;
    return message;
}
// The order of the owner, given at `now` in the owner's program; its row.
inline int64_t give(Reader &owner, const HandmadeGroup &group, bmc::group::Order order,
                    int64_t now) {
    return say(owner, group, ordered(std::move(order)), now * 1000);
}

// A group of alice's that this program runs, as another computer of alice's has made it: ben an
// admin and dave a member. start() gives the first state to all three, who are caught up then.
struct Run {
    HandmadeGroup group{"alice", "Yosemite", bmc::group::Kind::Private, kCreated};
    Reader alice{bmc::test::tempDir(), "alice"}, ben{bmc::test::tempDir(), "ben"},
        dave{bmc::test::tempDir(), "dave"};
    bmc::Bytes first;
    Run() {
        admit(group, {"dave"});
    }
    std::string address() const {
        return group.address();
    }
    // The reader takes part and has the first state.
    void join(Reader &reader) {
        CHECK(opensAt(reader, group, kNow));
        reader.get(first, kCreated + kHour);
    }
    void start() {
        first = group.state(kCreated + kHour);
        for (Reader *one : {&alice, &ben, &dave})
            join(*one);
        go(kNow);
    }
    void go(int64_t now) {
        goOn({&alice, &ben, &dave}, now);
    }
};
} // namespace fake
