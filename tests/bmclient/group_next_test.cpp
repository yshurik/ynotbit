// What the coordinator's program makes of all that it knows (bmc/group_next.h): what the next state
// of a group says, and when it is due. The books are built by hand, with people called by their
// names. All times are in seconds, but the `time` of a statement and of an order.
#include <algorithm>
#include <bmc/bytes.h>
#include <bmc/group_keys.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace bmc;
using namespace bmc::group;

namespace {
constexpr int64_t kHour = 3600, kDay = 86400;
constexpr int64_t kP = 1800000000; // the P of the first state, at 08:00 of its day
constexpr int kToday = int(kP / kDay);

Bytes keyOf(const std::string &name) {
    return bytesOf("key of " + name);
}

// A group of alice's, of which ben and carl are the admins. The `others` belong to it too. Its
// first state has rev 1 and the P `published`. What it has beside the book is what the store would
// keep.
struct World {
    State current; // the newest listed state
    Book book;
    Known known;
    std::vector<Given> orders;
    Tag tags = 0; // of the statements

    explicit World(std::vector<std::string> others = {}, Kind kind = Kind::Private,
                   int64_t published = kP) {
        current.created = 1;
        current.rev = 1;
        current.number = 1;
        current.title = "Friends";
        current.owner.address = "alice";
        current.owner.keys.encryption = keyOf("alice");
        List &list = current.list;
        list.kind = kind;
        list.history = true; // so that somebody new moves no chan
        list.owner = "alice";
        list.admins = {"ben", "carl"};
        list.banned.emplace();
        others.insert(others.end(), {"alice", "ben", "carl"});
        for (const auto &name : others)
            list.members[name] = {100, "alice", kind == Kind::Private ? keyOf(name) : Bytes()};
        book.coordinator = "coordinator";
        publish(published);
    }
    // A State holds secrets and cannot be copied. These worlds have none in theirs.
    World(const World &other)
        : book(other.book), known(other.known), orders(other.orders), tags(other.tags) {
        const State &from = other.current;
        current.created = from.created;
        current.rev = from.rev;
        current.number = from.number;
        current.closed = from.closed;
        current.requests = from.requests;
        current.name = from.name;
        current.title = from.title;
        current.about = from.about;
        current.owner = from.owner;
        current.list = from.list;
    }
    World(World &&) = default;
    std::string chan() const {
        return "chan" + std::to_string(current.number);
    }
    // The book takes `current` as its newest state, with this P, and the store remembers its
    // members.
    void publish(int64_t published) {
        book.state = current.list;
        book.requests = current.requests;
        book.states.push_back({versionOf(current), current.number, chan(), true, current.closed,
                               published, published});
        for (const auto &[name, member] : current.list.members) {
            book.once[name] = book.states.size() - 1;
            Member &had = known.people[name];
            had.day = member.day;
            had.by = member.by;
            if (!member.key.empty())
                had.key = member.key;
        }
    }
    // The first state over again, for what a test changes in `current` after the start.
    void restart() {
        const int64_t published = book.states.front().first;
        book.states.clear();
        book.once.clear();
        known.people.clear();
        publish(published);
    }
    // The book takes what a test has changed in the list, without a new state.
    void update() {
        book.state = current.list;
    }
    // The next state with the list as it is, and a chan with this number.
    void next(int64_t published, int64_t number) {
        ++current.rev;
        current.number = number;
        publish(published);
    }
    // A statement from the chan of the state that the group is in, made at `time`, which arrived at
    // `arrived`, or at `time`. Its tag.
    Tag say(Cmd act, const std::string &author, const std::string &about, int64_t time,
            int64_t arrived = 0) {
        Statement statement{act, author, about, ++tags, time * 1000, arrived ? arrived : time, {}};
        if (act == Cmd::Add)
            statement.key = keyOf(about);
        book.statements.push_back({statement, time + lifeOf(act), chan()});
        return statement.tag;
    }
    Tag leaves(const std::string &name, int64_t time, int64_t arrived = 0) {
        return say(Cmd::Leave, name, name, time, arrived);
    }
    // An order of the owner, given at kP. Its tag is 1000 and its place.
    void give(const Order &order) {
        orders.push_back({{kP * 1000, Tag(1000 + orders.size())}, order, false});
    }
    Planned plan(int64_t now) const {
        return planNext(current, book, orders, known, now);
    }
    // The state of a plan, made at `now`, as the owner's program takes it into its book. What it
    // carries out is done and has that time. What it has no room for has failed, or waits on.
    void advance(const Planned &planned, int64_t now, bool failCrowded = true) {
        ++current.rev;
        current.number += planned.moves;
        current.list = planned.list;
        current.name = planned.name;
        current.about = planned.about;
        current.requests = planned.requests;
        current.closed = planned.closed;
        publish(now);
        std::vector<Given> left;
        for (size_t i = 0; i < orders.size(); ++i) {
            const bool crowded = std::count(planned.crowded.begin(), planned.crowded.end(), i) != 0;
            if (crowded && failCrowded)
                continue;
            left.push_back(orders[i]);
            if (!left.back().done && !crowded)
                left.back() = {{now * 1000, orders[i].made.tag}, orders[i].order, true};
        }
        orders = std::move(left);
    }
};

// --- orders --------------------------------------------------------------------------------------

Order undoing(const std::string &admin, int64_t since, std::vector<std::string> except = {}) {
    Order order;
    order.undo = Undo{admin, since, std::move(except)};
    return order;
}
Order appointing(std::vector<std::string> admins) {
    Order order;
    order.admins = std::move(admins);
    return order;
}
Order describing(const std::string &about) {
    Order order;
    order.about = about;
    return order;
}
Order becoming(Kind kind) {
    Order order;
    order.kind = kind;
    return order;
}

// --- what a plan says ----------------------------------------------------------------------------

std::string joined(const std::vector<std::string> &all) {
    std::string out;
    for (const auto &one : all)
        out += (out.empty() ? "" : " ") + one;
    return out;
}
std::string names(const std::map<std::string, Member> &members) {
    std::vector<std::string> all;
    for (const auto &[name, member] : members)
        all.push_back(name);
    return joined(all);
}
std::string bans(const List &list) {
    if (!list.banned)
        return "closed";
    std::vector<std::string> all;
    for (const auto &[name, who] : *list.banned)
        all.push_back(name + ":" + who);
    return joined(all);
}
std::string tagText(const std::vector<Tag> &tags) {
    std::vector<std::string> all;
    for (const Tag tag : tags)
        all.push_back(std::to_string(tag));
    return joined(all);
}
std::string person(const Member &member) {
    return std::to_string(member.day) + " by " + member.by + ", " +
           std::string(member.key.begin(), member.key.end());
}
int64_t at(const Planned &planned) {
    return planned.at.value_or(-1);
}
// All of a plan in one text, so that a test sees what else has changed.
std::string describe(const Planned &planned) {
    const List &list = planned.list;
    std::ostringstream out;
    out << (list.kind == Kind::Private ? "private" : "public") << (list.history ? " history" : "")
        << "\nlimits";
    for (const auto &part : {list.limits.chat, list.limits.post})
        out << " " << part.hour << " " << part.day << " " << part.first << " " << part.bytes;
    out << " " << list.limits.add << " " << list.limits.removePercent << " "
        << list.limits.removeMin << " " << list.limits.keyChanges << "\nmembers";
    for (const auto &[name, member] : list.members)
        out << " " << name << " (" << person(member) << ")";
    std::vector<std::string> crowded;
    for (const size_t place : planned.crowded)
        crowded.push_back(std::to_string(place));
    out << "\nadmins " << joined(list.admins) << "\nbanned " << bans(list) << "\napplied "
        << tagText(list.applied) << "\nheld " << tagText(list.held) << "\nname " << planned.name
        << "\nabout " << planned.about << "\nrequests " << planned.requests << " closed "
        << planned.closed << " moves " << planned.moves << " full " << planned.full << "\nat "
        << at(planned) << "\ncrowded " << joined(crowded) << "\nkeyless "
        << joined(planned.keyless);
    return out.str();
}

// --- groups for the undo -------------------------------------------------------------------------

constexpr int64_t kSince = kP + kDay; // 08:00 of the day after the first state

// alice's group with carol, dave and frank. carol has been in it since day 50.
World story(std::vector<std::string> more = {}, Kind kind = Kind::Private, int64_t published = kP) {
    std::vector<std::string> others{"carol", "dave", "frank"};
    others.insert(others.end(), more.begin(), more.end());
    World w(others, kind, published);
    w.current.list.members["carol"].day = 50;
    w.restart();
    return w;
}
// After the story's first state dave has left, and since kSince ben has let erin in and removed
// carol and dave.
World troubled(std::vector<std::string> more = {}, Kind kind = Kind::Private) {
    World w = story(std::move(more), kind);
    w.leaves("dave", kP + 100);
    w.say(Cmd::Add, "ben", "erin", kSince + 10);
    w.say(Cmd::Remove, "ben", "carol", kSince + 20);
    w.say(Cmd::Remove, "ben", "dave", kSince + 30);
    return w;
}
// The plan of an undo of ben since kSince, an hour after it.
Planned undone(World w, std::vector<std::string> except = {}) {
    w.give(undoing("ben", kSince, std::move(except)));
    return w.plan(kSince + kHour);
}
// What the app shows before the owner gives the order.
Undone preview(const World &w, const Undo &undo, int64_t now = kSince + kHour) {
    const Settled settled = settle(w.book, answersOf(w.orders));
    return undoneBy(undo, w.orders, settled.list, w.book, w.known, now);
}

// --- random groups -------------------------------------------------------------------------------

const std::vector<std::string> kPeople{"alice", "ben",   "carl", "dave",
                                       "erin",  "frank", "gina", "hal"};
// The distributions of the library differ between platforms, so the engine is used as it is.
using Random = std::mt19937_64;
size_t below(Random &random, size_t n) {
    return size_t(random() % n);
}
bool oneIn(Random &random, size_t n) {
    return below(random, n) == 0;
}
template <class T> void shuffle(Random &random, std::vector<T> &all) {
    for (size_t i = all.size(); i > 1; --i)
        std::swap(all[i - 1], all[below(random, i)]);
}
const std::string &someone(Random &random) {
    return kPeople[below(random, kPeople.size())];
}
const std::string &aBoss(Random &random) {
    return kPeople[below(random, 3)];
}

// A list of the group: alice and the admins always belong to it, the others now and then.
void randomList(Random &random, World &w) {
    List &list = w.current.list;
    list.members.clear();
    list.banned.emplace();
    list.admins = {"ben", "carl"};
    if (oneIn(random, 6))
        list.admins.push_back("dave");
    for (const std::string &name : kPeople) {
        const bool boss =
            name == "alice" || std::count(list.admins.begin(), list.admins.end(), name);
        if (boss || below(random, 5) < 3)
            list.members[name] = {kToday - int(below(random, 3)), aBoss(random),
                                  list.kind == Kind::Private ? keyOf(name) : Bytes()};
        else if (oneIn(random, 5))
            (*list.banned)[name] = aBoss(random);
    }
}
// The limits are small, so that statements wait, and the chan may have had enough new numbers.
void randomLimits(Random &random, Limits &limits) {
    constexpr int64_t few[] = {0, 1, 2, 50};
    limits.add = few[below(random, 4)];
    limits.removeMin = few[1 + below(random, 3)];
    limits.removePercent = oneIn(random, 2) ? 0 : 20;
    limits.keyChanges = few[below(random, 4)];
}
Order randomOrder(Random &random, const World &w) {
    constexpr int64_t since[] = {-3 * kDay, -kDay, -100, kHour};
    Order order;
    if (oneIn(random, 5))
        order.admins = std::vector<std::string>{someone(random), someone(random)};
    if (oneIn(random, 8))
        order.name = oneIn(random, 2) ? "+friends" : "";
    if (oneIn(random, 8))
        order.about = "about " + std::to_string(below(random, 3));
    if (oneIn(random, 8))
        order.requests = oneIn(random, 2);
    if (oneIn(random, 8))
        order.history = oneIn(random, 2);
    if (oneIn(random, 8)) {
        order.limits.emplace();
        randomLimits(random, *order.limits);
    }
    if (oneIn(random, 4))
        order.kind = oneIn(random, 2) ? Kind::Private : Kind::Public;
    if (!w.book.statements.empty()) {
        const auto tag = [&] {
            return w.book.statements[below(random, w.book.statements.size())].statement.tag;
        };
        if (oneIn(random, 6))
            order.allow = {tag()};
        if (oneIn(random, 6))
            order.refuse = {tag()};
    }
    if (oneIn(random, 3)) {
        order.undo = Undo{kPeople[1 + below(random, 3)], kP + since[below(random, 4)], {}};
        if (oneIn(random, 5))
            order.undo->except = {someone(random)};
    }
    order.changeKey = oneIn(random, 10);
    order.close = oneIn(random, 30);
    return order;
}
// Some states, the last one with P kP, what has been said, and what the owner has ordered.
World randomWorld(Random &random) {
    constexpr int64_t offsets[] = {-20 * kDay, -5 * kDay, -kDay, -kHour, -5, 5, kHour, kDay};
    constexpr int64_t delays[] = {-60, 3, kHour, kDay};
    // Adds and removals are said more often.
    constexpr Cmd acts[] = {Cmd::Add, Cmd::Add,   Cmd::Remove, Cmd::Remove,
                            Cmd::Ban, Cmd::Unban, Cmd::Leave};
    const Kind kind = oneIn(random, 3) ? Kind::Public : Kind::Private;
    World w({"dave", "erin", "frank"}, kind, kP - 5 * kDay);
    // The states before the last one: some of them with another number, some of them today.
    for (size_t i = below(random, 4); i; --i) {
        randomList(random, w);
        w.next(oneIn(random, 2) ? kP - 100 : kP - 2 * kDay,
               w.current.number + (oneIn(random, 4) ? 0 : 1));
    }
    randomList(random, w);
    w.current.list.history = oneIn(random, 2);
    randomLimits(random, w.current.list.limits);
    w.next(kP, w.current.number + (oneIn(random, 2) ? 0 : 1));
    if (kind == Kind::Public)
        for (const std::string &name : kPeople)
            w.known.people[name].key = oneIn(random, 4) ? Bytes() : keyOf(name);

    for (size_t i = 1 + below(random, 10); i; --i) {
        const Cmd act = acts[below(random, 7)];
        const std::string author =
            act == Cmd::Leave || oneIn(random, 6) ? someone(random) : aBoss(random);
        const std::string about = act == Cmd::Leave ? author : someone(random);
        const int64_t time = kP + offsets[below(random, 8)] + int64_t(below(random, 100));
        w.say(act, author, about, time, time + delays[below(random, 4)]);
        SeenStatement &seen = w.book.statements.back();
        seen.statement.tag = random();
        if (oneIn(random, 8))
            seen.chan.clear(); // sent to the coordinator
        else if (oneIn(random, 8))
            seen.chan = "chan1";
        if (oneIn(random, 6)) { // it came again
            SeenStatement again = seen;
            again.statement.arrived += kHour;
            w.book.statements.push_back(again);
        }
    }
    // A part of what was said has been taken in, or is held.
    for (const SeenStatement &seen : w.book.statements) {
        if (oneIn(random, 6))
            w.current.list.applied.push_back(seen.statement.tag);
        else if (oneIn(random, 8))
            w.current.list.held.push_back(seen.statement.tag);
    }
    if (oneIn(random, 3))
        w.current.list.applied.insert(w.current.list.applied.begin(), Tag(random()));
    w.update();
    for (const Tag tag : w.current.list.applied)
        if (oneIn(random, 4))
            w.known.old.insert(tag);
    if (oneIn(random, 4)) { // somebody who is no admin has said something too
        Statement said{Cmd::Remove,
                       kPeople[3 + below(random, 3)],
                       someone(random),
                       Tag(random()),
                       (kP + 7) * 1000,
                       kP + 7,
                       {}};
        w.known.dropped.push_back(said);
    }
    for (size_t i = below(random, 4); i; --i) {
        const Order order = randomOrder(random, w);
        w.give(order);
        w.orders.back().made.tag = random();
        if (oneIn(random, 6))
            w.orders.back() = {
                {(kP - int64_t(below(random, 40)) * kDay) * 1000, w.orders.back().made.tag},
                order,
                true};
    }
    return w;
}
World worldOf(uint64_t seed) {
    Random random(seed);
    return randomWorld(random);
}
// The same book with the statements and the states in another order.
World mixed(World w, Random &random) {
    shuffle(random, w.book.statements);
    std::vector<size_t> order(w.book.states.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    shuffle(random, order);
    std::vector<SeenState> states;
    std::vector<size_t> placeOf(order.size());
    for (size_t i = 0; i < order.size(); ++i) {
        states.push_back(w.book.states[order[i]]);
        placeOf[order[i]] = i;
    }
    w.book.states = std::move(states);
    for (auto &[name, place] : w.book.once)
        place = placeOf[place];
    return w;
}

// --- real people ---------------------------------------------------------------------------------

Identity someoneReal(const std::string &name) {
    Identity made = publicChan("person " + name, 1, 1);
    made.chan = false;
    return made;
}
ByteView encryptionOf(const Identity &identity) {
    return {identity.keys.data() + 32, 32};
}
void checkChan(const State &state, const Identity &chan) {
    CHECK(state.chan.has_value());
    CHECK_EQ(hex(ByteView(state.chan->key.data(), state.chan->key.size())),
             hex(encryptionOf(chan)));
    CHECK_EQ(hex(state.chan->signing), hex(publicKeys(chan).signing));
}
// What writeState() makes of `state` is read again by the coordinator.
State writtenAndRead(const State &state, const Identity &coordinator) {
    const std::string body = writeState(state, coordinator, Seal::draw());
    auto read = readState(body, coordinator.address, {encryptionOf(coordinator), {}});
    CHECK(read.has_value());
    CHECK(read->opened);
    return std::move(*read);
}
} // namespace

// --- when ----------------------------------------------------------------------------------------

TEST(group_next_quiet) {
    World w({"dave", "erin"});
    const Tag added = w.say(Cmd::Add, "ben", "erin", kP - 100);
    const Tag removed = w.say(Cmd::Remove, "ben", "gina", kP - 90);
    const Tag waiting = w.say(Cmd::Remove, "ben", "dave", kP - 80);
    w.current.list.applied = {999, added, removed};
    w.current.list.held = {waiting};
    w.current.name = "+friends";
    w.current.about = "about us";
    w.current.requests = true;
    w.update();
    w.known.people["dave"].key = keyOf("another"); // the list has one, so this one is not taken
    const Planned planned = w.plan(kP + 10 * kDay);
    CHECK_EQ(at(planned), -1);
    CHECK(!planned.moves && !planned.full && !planned.closed && planned.requests);
    CHECK_EQ(planned.name, "+friends");
    CHECK_EQ(planned.about, "about us");
    CHECK_EQ(names(planned.list.members), "alice ben carl dave erin");
    CHECK_EQ(joined(planned.list.admins), "ben carl");
    // What shows is not listed any more, what nobody knows stays, and what waits stays held.
    CHECK_EQ(tagText(planned.list.applied), "999");
    CHECK_EQ(tagText(planned.list.held), std::to_string(waiting));
    CHECK(planned.crowded.empty() && planned.keyless.empty());
    CHECK_EQ(person(planned.list.members.at("dave")), "100 by alice, key of dave");
}

TEST(group_next_add) {
    const int64_t a = kP + 500;
    World w({"dave"});
    w.say(Cmd::Add, "ben", "erin", kP + 100, a);
    Planned planned = w.plan(a + 10);
    CHECK_EQ(at(planned), a + kDay);
    CHECK(!planned.moves);
    CHECK_EQ(names(planned.list.members), "alice ben carl dave erin");
    CHECK_EQ(person(planned.list.members.at("erin")),
             std::to_string(kToday) + " by ben, key of erin");
    CHECK(planned.list.applied.empty() && planned.list.held.empty());

    // The earliest arrival counts, and none as later than now.
    w.say(Cmd::Add, "ben", "frank", kP + 200, a - 50);
    CHECK_EQ(at(w.plan(a + 10)), a - 50 + kDay);
    World ahead({"dave"});
    ahead.say(Cmd::Add, "ben", "erin", kP + 100, kP + 5000);
    CHECK_EQ(at(ahead.plan(kP + 200)), kP + 200 + kDay);

    // What the state holds already is no reason: the earliest is of what is new.
    World held({"dave"});
    const Tag waiting = held.say(Cmd::Remove, "ben", "dave", kP - 1000);
    held.current.list.held = {waiting};
    held.update();
    held.say(Cmd::Add, "ben", "erin", kP + 100, a);
    CHECK_EQ(at(held.plan(a + 10)), a + kDay);

    // One that waits, and one that is refused: each goes into the next state.
    World waits({"dave"});
    waits.current.list.limits.add = 0;
    waits.update();
    const Tag one = waits.say(Cmd::Add, "ben", "erin", kP + 100, a);
    planned = waits.plan(a + 10);
    CHECK_EQ(at(planned), a + kDay);
    CHECK_EQ(tagText(planned.list.held), std::to_string(one));
    CHECK_EQ(names(planned.list.members), "alice ben carl dave");
    World refused({"dave"});
    const Tag other = refused.say(Cmd::Remove, "ben", "carl", kP + 100, a);
    planned = refused.plan(a + 10);
    CHECK_EQ(at(planned), a + kDay);
    CHECK_EQ(tagText(planned.list.applied), std::to_string(other));

    // Something is new and nothing counts, waits or is refused: a day after the last P.
    World ignored({"dave"});
    const Tag odd = ignored.say(Cmd::Add, "ben", "erin", kP + 100);
    ignored.book.statements.back().chan.clear(); // sent to the coordinator: it is none there
    ignored.book.states.front().last = kP + 14 * kDay;
    planned = ignored.plan(kP + 14 * kDay + 100);
    CHECK_EQ(tagText(planned.list.applied), std::to_string(odd));
    CHECK_EQ(at(planned), kP + 15 * kDay);
}

TEST(group_next_remove) {
    const int64_t a = kP + kDay;
    World w({"dave", "erin", "frank"});
    w.say(Cmd::Add, "alice", "gina", kP + 10, a - kDay);
    w.say(Cmd::Remove, "ben", "dave", a, a);
    w.say(Cmd::Remove, "ben", "erin", a + 30, a + 30);
    // Somebody who is no member is removed earlier: nobody goes because of this.
    w.say(Cmd::Remove, "ben", "zoe", a - 600, a - 600);
    Planned planned = w.plan(a + 100);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), a + 60);
    CHECK_EQ(names(planned.list.members), "alice ben carl frank gina");

    // A leave and a ban of a member do the same.
    World left({"dave"});
    left.leaves("dave", a);
    planned = left.plan(a + 100);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), a + 60);
    World banned({"dave"});
    banned.say(Cmd::Ban, "ben", "dave", a);
    planned = banned.plan(a + 100);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), a + 60);
    CHECK_EQ(bans(planned.list), "dave:ben");

    // Who has gone is what counts, so the earliest of those arrivals.
    World two({"dave", "erin"});
    two.say(Cmd::Remove, "ben", "dave", a, a);
    two.leaves("erin", a - 20);
    two.say(Cmd::Unban, "alice", "dave", a - 40); // an `unban` puts nobody out
    CHECK_EQ(at(two.plan(a + 100)), a - 20 + 60);
    World denied({"dave"});
    denied.say(Cmd::Remove, "ben", "carl", a - 100); // an admin cannot remove an admin
    denied.say(Cmd::Remove, "alice", "carl", a);
    CHECK_EQ(at(denied.plan(a + 100)), a + 60);
    // None as later than now.
    World ahead({"dave"});
    ahead.say(Cmd::Remove, "ben", "dave", a, a + 5000);
    CHECK_EQ(at(ahead.plan(a + 100)), a + 100 + 60);

    // A ban of a stranger takes nobody out, and in a public group a removal moves nothing.
    World stranger({"dave"});
    stranger.say(Cmd::Ban, "ben", "zoe", a);
    planned = stranger.plan(a + 100);
    CHECK(!planned.moves);
    CHECK_EQ(at(planned), a + kDay);
    CHECK_EQ(bans(planned.list), "zoe:ben");
    World open({"dave"}, Kind::Public);
    open.say(Cmd::Remove, "ben", "dave", a);
    planned = open.plan(a + 100);
    CHECK(!planned.moves);
    CHECK_EQ(at(planned), a + kDay);
}

TEST(group_next_history) {
    const int64_t a = kP + kDay;
    const auto added = [&](bool history, Kind kind = Kind::Private) {
        World w({"dave"}, kind);
        w.current.list.history = history;
        w.update();
        w.say(Cmd::Add, "ben", "erin", a);
        return w.plan(a + 100);
    };
    Planned planned = added(false);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), a + 60);
    planned = added(true);
    CHECK(!planned.moves);
    CHECK_EQ(at(planned), a + kDay);
    planned = added(false, Kind::Public);
    CHECK(!planned.moves);
    CHECK_EQ(at(planned), a + kDay);

    // With history on only those who go make the time, with it off those who come too.
    const auto both = [&](bool history) {
        World w({"dave"});
        w.current.list.history = history;
        w.update();
        w.say(Cmd::Add, "ben", "erin", a);
        w.say(Cmd::Remove, "ben", "dave", a + 30);
        return at(w.plan(a + 100));
    };
    CHECK_EQ(both(false), a + 60);
    CHECK_EQ(both(true), a + 90);
}

TEST(group_next_six) {
    const int64_t now = kP + 3 * kDay + 2 * kHour, today = (kToday + 3) * kDay;
    // A group with `moves` new numbers today, one of yesterday, and a removal that has just come.
    const auto with = [&](int moves, const Limits &limits) {
        World w({"dave"});
        w.current.list.limits = limits;
        w.update();
        w.next(now - kDay, 2); // yesterday
        for (int i = 0; i < moves; ++i)
            w.next(today + 60 * (i + 1), 3 + i);
        w.next(today + 600, w.current.number); // the same number again
        w.say(Cmd::Remove, "ben", "dave", now - 200, now - 100);
        return w;
    };
    const Limits six; // as of a new group
    const int64_t midnight = today + kDay, soon = now - 100 + 60;
    Planned planned = with(6, six).plan(now);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), midnight);
    CHECK_EQ(at(with(5, six).plan(now)), soon);
    Limits seven = six;
    seven.keyChanges = 7;
    CHECK_EQ(at(with(6, seven).plan(now)), soon);
    // A state counts by the P with which it was first seen: yesterday's stays yesterday's when it
    // is said again.
    World again = with(6, seven);
    again.book.states[1].last = now - 10;
    CHECK_EQ(at(again.plan(now)), soon);

    // A state whose box stayed closed has its number too.
    World closed = with(6, six);
    closed.book.states[4].listed = false;
    closed.book.states[4].chan.clear();
    CHECK_EQ(at(closed.plan(now)), midnight);
    // In whatever order the states came.
    World reversed = with(6, six);
    std::reverse(reversed.book.states.begin(), reversed.book.states.end());
    for (auto &[name, place] : reversed.book.once)
        place = reversed.book.states.size() - 1 - place;
    CHECK_EQ(at(reversed.plan(now)), midnight);

    // An order goes at once.
    World ordered = with(6, six);
    Order key;
    key.changeKey = true;
    ordered.give(key);
    planned = ordered.plan(now);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), now);

    // With no new numbers at all, the next order brings it, or else the state that would be said
    // again anyway.
    Limits none = six;
    none.keyChanges = 0;
    World waiting = with(0, none);
    CHECK_EQ(at(waiting.plan(now)), today + 600 + kStateAgain);
    waiting.book.states.back().last = now - 50;
    CHECK_EQ(at(waiting.plan(now)), now - 50 + kStateAgain);
    waiting.give(describing("more"));
    CHECK_EQ(at(waiting.plan(now)), now);
}

// --- orders --------------------------------------------------------------------------------------

TEST(group_next_settings) {
    const int64_t now = kP + kDay;
    // What one order changes, and nothing else.
    const auto with = [&](const Order &order, const auto &change, Kind kind = Kind::Private) {
        World w({"dave"}, kind);
        w.current.name = "+old";
        w.update();
        Planned expected = w.plan(now);
        CHECK_EQ(at(expected), -1);
        w.give(order);
        expected.at = now;
        expected.list.applied = {1000};
        change(expected);
        CHECK_EQ(describe(w.plan(now)), describe(expected));
    };
    const auto nothing = [](Planned &) {};

    with(appointing({"ben", "dave", "zoe", "alice", "dave"}), [](Planned &p) {
        p.list.admins = {"ben", "dave"}; // zoe is no member, and alice is the owner
    });
    with(appointing({}), [](Planned &p) { p.list.admins.clear(); });
    Order order;
    order.name = "+new";
    with(order, [](Planned &p) { p.name = "+new"; });
    order.name = "";
    with(order, [](Planned &p) { p.name = ""; });
    with(describing("more"), [](Planned &p) { p.about = "more"; });
    order = {};
    order.requests = true;
    with(order, [](Planned &p) { p.requests = true; });
    order = {};
    order.history = false;
    with(order, [](Planned &p) { p.list.history = false; });
    order = {};
    order.limits.emplace();
    order.limits->chat.hour = 7;
    order.limits->keyChanges = 2;
    with(order, [&order](Planned &p) { p.list.limits = *order.limits; });
    with(becoming(Kind::Private), nothing);
    with(becoming(Kind::Public), [](Planned &p) {
        p.list.kind = Kind::Public;
        p.moves = true;
    });
    order = {};
    order.allow = {77};
    with(order, nothing);
    order = {};
    order.refuse = {77};
    with(order, nothing);
    with(undoing("ben", kP), nothing); // ben has done nothing
    order = {};
    order.takeOver = Bytes(32, 1);
    with(order, nothing);
    order = {};
    order.changeKey = true;
    with(order, [](Planned &p) { p.moves = true; });
    with(order, nothing, Kind::Public);
    order = {};
    order.close = true;
    with(order, [](Planned &p) { p.closed = true; });
}

TEST(group_next_two_orders) {
    const int64_t now = kP + kDay;
    World w({"dave"});
    w.give(describing("one"));
    w.give(describing("two"));
    w.give(becoming(Kind::Public));
    w.give(becoming(Kind::Private));
    w.give(appointing({"carl"}));
    w.give(appointing({"dave"}));
    Planned planned = w.plan(now);
    CHECK_EQ(planned.about, "two");
    CHECK(planned.list.kind == Kind::Private);
    CHECK(!planned.moves);
    CHECK_EQ(joined(planned.list.admins), "dave");
    CHECK_EQ(tagText(planned.list.applied), "1000 1001 1002 1003 1004 1005");

    // One that is done is not carried out again, and its tag stays.
    World done({"dave"});
    done.current.about = "new";
    done.current.list.applied = {1000};
    done.update();
    done.give(describing("old"));
    done.orders.back().done = true;
    planned = done.plan(now);
    CHECK_EQ(planned.about, "new");
    CHECK_EQ(tagText(planned.list.applied), "1000");
    CHECK_EQ(at(planned), -1);
    // After 28 days it is not listed any more.
    done.orders.back().made.time = (now - 29 * kDay) * 1000;
    planned = done.plan(now);
    CHECK(planned.list.applied.empty());
    CHECK_EQ(at(planned), -1);

    // One that has waited for 40 days is carried out, and gets into `applied` too.
    World late({"dave"});
    late.give(describing("at last"));
    late.orders.back().made.time = (now - 40 * kDay) * 1000;
    planned = late.plan(now);
    CHECK_EQ(planned.about, "at last");
    CHECK_EQ(at(planned), now);
    CHECK_EQ(tagText(planned.list.applied), "1000");
}

// --- the owner's answers -------------------------------------------------------------------------

TEST(group_next_answers) {
    const auto name = [](int i) {
        return std::string("m") + (i < 10 ? "0" : "") + std::to_string(i);
    };
    std::vector<std::string> many;
    for (int i = 0; i < 30; ++i)
        many.push_back(name(i));
    const int64_t a = kP + kDay, now = a + 100;
    World w(many);
    std::vector<Tag> tags;
    for (int i = 0; i < 25; ++i)
        tags.push_back(w.say(Cmd::Remove, "ben", name(i), kP + 100 + i, a + i));
    const std::vector<Tag> over(tags.end() - 5, tags.end());

    // ben may put out 20: what arrived after that waits.
    Planned planned = w.plan(now);
    CHECK_EQ(planned.list.members.size(), size_t(33 - 20));
    CHECK(planned.list.members.count(name(20)) && !planned.list.members.count(name(19)));
    CHECK_EQ(tagText(planned.list.held), tagText(over));
    CHECK(planned.list.applied.empty());
    CHECK_EQ(at(planned), a + 60);

    const auto answer = [&](std::vector<Order> answers, const std::vector<Tag> &applied,
                            size_t left) {
        World one(many);
        one.book = w.book;
        for (const auto &order : answers)
            one.give(order);
        const Planned made = one.plan(now);
        CHECK_EQ(made.list.members.size(), left);
        CHECK(made.list.held.empty());
        std::vector<Tag> expected = applied;
        for (size_t i = 0; i < answers.size(); ++i)
            expected.push_back(Tag(1000 + i));
        CHECK_EQ(tagText(made.list.applied), tagText(expected));
        CHECK_EQ(at(made), now);
    };
    Order allow, refuse, both;
    allow.allow = over;
    refuse.refuse = over;
    both.allow = over;
    both.refuse = over;
    answer({allow}, {}, 8);
    answer({refuse}, over, 13);
    answer({allow, refuse}, over, 13);
    answer({refuse, allow}, {}, 8);
    answer({both}, over, 13); // a refusal ahead of everything

    // The answers of a done order count too, and nothing else of it.
    World done(many);
    done.book = w.book;
    refuse.about = "old";
    done.give(refuse);
    done.orders.back().done = true;
    planned = done.plan(now);
    CHECK_EQ(planned.list.members.size(), size_t(13));
    CHECK_EQ(planned.about, "");

    Order first, second, third;
    first.allow = {1, 2};
    second.refuse = {2, 3};
    third.allow = {3};
    const Answers answers = answersOf({{{}, first, false}, {{}, second, true}, {{}, third, false}});
    CHECK(answers.allow == (std::set<Tag>{1, 3}));
    CHECK(answers.refuse == (std::set<Tag>{2}));
}

// --- undo ----------------------------------------------------------------------------------------

TEST(group_next_undo) {
    // Without the undo carol and dave are out and erin is in.
    Planned planned = troubled().plan(kSince + kHour);
    CHECK_EQ(names(planned.list.members), "alice ben carl erin frank");

    // carol is back with her day, her `by` and her key. dave had left himself, and erin is out.
    planned = undone(troubled());
    CHECK_EQ(names(planned.list.members), "alice ben carl carol frank");
    CHECK_EQ(person(planned.list.members.at("carol")), "50 by alice, key of carol");
    CHECK_EQ(bans(planned.list), "");
    Undone shown = preview(troubled(), {"ben", kSince, {}});
    CHECK_EQ(joined(shown.out), "erin");
    CHECK_EQ(names(shown.back), "carol");
    CHECK(shown.bans.empty());

    // Whom the owner leaves out stays as ben has made it.
    CHECK_EQ(names(undone(troubled(), {"carol"}).list.members), "alice ben carl frank");
    CHECK_EQ(names(undone(troubled(), {"erin"}).list.members), "alice ben carl carol erin frank");

    // What ben said before kSince stands. What he said at that second is taken back.
    World edge = story({"tom", "uma"});
    edge.say(Cmd::Remove, "ben", "tom", kSince);
    edge.say(Cmd::Remove, "ben", "uma", kSince);
    edge.book.statements.back().statement.time = kSince * 1000 - 1;
    CHECK_EQ(names(undone(std::move(edge)).list.members), "alice ben carl carol dave frank tom");

    // frank, whom alice removed as well.
    World frank = troubled();
    frank.say(Cmd::Remove, "ben", "frank", kSince + 40);
    CHECK_EQ(names(undone(frank).list.members), "alice ben carl carol frank");
    frank.say(Cmd::Remove, "alice", "frank", kSince + 50);
    CHECK_EQ(names(undone(std::move(frank)).list.members), "alice ben carl carol");

    // gina, whom no state has had: she comes back as the add that let her in says. But not when
    // that was ben's, of the day of kSince or later.
    const auto gina = [](const std::string &by, int64_t added) {
        World w = troubled();
        w.known.people["gina"] = {7, "carl", keyOf("gina")}; // she has written, say
        w.say(Cmd::Add, by, "gina", added);
        w.say(Cmd::Remove, "ben", "gina", kSince + 60);
        return undone(std::move(w)).list.members;
    };
    CHECK_EQ(person(gina("alice", kSince - 50).at("gina")),
             std::to_string(kToday + 1) + " by alice, key of gina");
    CHECK(!gina("ben", kSince - 50).count("gina"));
    CHECK_EQ(person(gina("ben", kSince - kDay).at("gina")),
             std::to_string(kToday) + " by ben, key of gina");

    // Of two adds the later one says how.
    World twice = troubled();
    twice.say(Cmd::Add, "alice", "gina", kP + 200);
    twice.say(Cmd::Add, "carl", "gina", kSince - 50);
    twice.say(Cmd::Remove, "ben", "gina", kSince + 60);
    CHECK_EQ(undone(std::move(twice)).list.members.at("gina").by, "carl");

    // hal, whom ben let in and put out again.
    World hal = troubled();
    hal.say(Cmd::Add, "ben", "hal", kSince + 70);
    hal.say(Cmd::Remove, "ben", "hal", kSince + 80);
    CHECK_EQ(names(undone(std::move(hal)).list.members), "alice ben carl carol frank");

    // ivan, who left after ben had removed him.
    World ivan = troubled({"ivan"});
    ivan.say(Cmd::Remove, "ben", "ivan", kSince + 90);
    CHECK(undone(ivan).list.members.count("ivan"));
    ivan.leaves("ivan", kSince + 95);
    CHECK(!undone(std::move(ivan)).list.members.count("ivan"));
    // Also a leave that nobody hears any more, as a state without him has been made.
    World later = troubled({"ivan"});
    later.say(Cmd::Remove, "ben", "ivan", kSince + 90);
    later.advance(later.plan(kSince + 100), kSince + 100);
    CHECK(undone(later).list.members.count("ivan"));
    later.leaves("ivan", kSince + 200);
    CHECK(!undone(std::move(later)).list.members.count("ivan"));

    // What the owner has refused speaks against nobody.
    World refused = troubled();
    Order no;
    no.refuse = {refused.say(Cmd::Remove, "carl", "carol", kSince + 25)};
    refused.give(no);
    CHECK(undone(std::move(refused)).list.members.count("carol"));
    // An add that waits overtakes nothing.
    World waits = troubled();
    waits.current.list.limits.add = 0;
    waits.update();
    waits.say(Cmd::Add, "carl", "carol", kSince + 30);
    CHECK(undone(std::move(waits)).list.members.count("carol"));
    // Who is out with nothing said against them does not come back.
    World quiet = story();
    quiet.current.list.members.erase("carol");
    quiet.next(kP, 1);
    quiet.say(Cmd::Unban, "ben", "carol", kSince + 10);
    CHECK(!undone(std::move(quiet)).list.members.count("carol"));

    // A state had carol, and ben's add of the same kind of person who is a member already changes
    // nothing about how she comes back.
    World readded = story();
    readded.say(Cmd::Add, "ben", "carol", kSince + 5);
    readded.say(Cmd::Remove, "ben", "carol", kSince + 20);
    CHECK_EQ(person(undone(std::move(readded)).list.members.at("carol")),
             "50 by alice, key of carol");

    // In a private group nobody comes back without a key.
    World keyless = troubled();
    keyless.known.people["carol"].key.clear();
    CHECK_EQ(names(undone(keyless).list.members), "alice ben carl frank");
    World open = troubled({}, Kind::Public);
    open.known.people["carol"].key.clear();
    CHECK_EQ(names(undone(std::move(open)).list.members), "alice ben carl carol frank");
}

// The people whom ben let in go, but for the admins. Those of the days before stay.
TEST(group_next_undo_let_in) {
    World w = story({"pat", "quin", "rob"});
    w.current.list.members["pat"] = {kToday + 1, "ben", keyOf("pat")};
    w.current.list.members["quin"] = {kToday, "ben", keyOf("quin")};
    w.current.list.members["rob"] = {kToday + 1, "ben", keyOf("rob")};
    w.current.list.members["dave"] = {kToday + 1, "alice", keyOf("dave")};
    w.current.list.admins = {"ben", "carl", "pat"};
    w.restart();
    CHECK_EQ(joined(preview(w, {"ben", kSince, {}}).out), "rob");
    CHECK_EQ(names(undone(std::move(w)).list.members), "alice ben carl carol dave frank pat quin");
}

// judy, whom ben removes, and carl had removed long before.
TEST(group_next_undo_long_before) {
    const int64_t before = kP - 20 * kDay, then = kP - 10 * kDay;
    // A state had her, carl removed her, and the next state was made without her.
    const auto gone = [&] {
        World w = story({"judy"}, Kind::Private, before);
        w.say(Cmd::Remove, "carl", "judy", then);
        w.current.list.members.erase("judy");
        w.next(kP, 1);
        return w;
    };
    World w = gone();
    w.say(Cmd::Remove, "ben", "judy", kSince + 10);
    CHECK(!undone(std::move(w)).list.members.count("judy"));

    // An add in between, which came after the state: carl's removal has no say any more.
    World added = gone();
    added.say(Cmd::Add, "alice", "judy", kP - 5 * kDay, kP + 10);
    added.say(Cmd::Remove, "ben", "judy", kSince + 10);
    CHECK(undone(std::move(added)).list.members.count("judy"));

    // A state in between that had her: what its maker knew has no say either.
    World w3 = story({"judy"}, Kind::Private, before);
    const Tag carls = w3.say(Cmd::Remove, "carl", "judy", then);
    w3.current.list.applied = {carls};
    w3.next(kP, 1);
    w3.say(Cmd::Remove, "ben", "judy", kSince + 10);
    CHECK(undone(std::move(w3)).list.members.count("judy"));
}

TEST(group_next_undo_bans) {
    const auto banning = [](std::vector<std::string> admins = {"ben", "carl"}) {
        World w = story({"eve", "kim", "mia", "nia", "oz"});
        w.current.list.admins = std::move(admins);
        w.restart();
        return w;
    };
    // A ban with a statement: it goes, and kim is back.
    World w = banning();
    w.say(Cmd::Ban, "ben", "kim", kSince + 100);
    Planned planned = undone(w);
    CHECK_EQ(bans(planned.list), "");
    CHECK(planned.list.members.count("kim"));
    Undone shown = preview(w, {"ben", kSince, {}});
    CHECK(shown.bans == (std::map<std::string, std::string>{{"kim", ""}}));
    CHECK_EQ(names(shown.back), "kim");
    // But for whom the owner leaves out.
    planned = undone(std::move(w), {"kim"});
    CHECK_EQ(bans(planned.list), "kim:ben");
    CHECK(!planned.list.members.count("kim"));

    // A ban with no statement that is known: it stays, unless kSince is more than 28 days ago.
    World leo = banning();
    leo.current.list.banned = std::map<std::string, std::string>{{"leo", "ben"}};
    leo.update();
    CHECK(preview(leo, {"ben", kSince, {}}).bans.empty());
    CHECK(preview(leo, {"ben", kSince, {}}, kSince + 28 * kDay).bans.empty());
    CHECK(preview(leo, {"ben", kSince, {}}, kSince + 28 * kDay + 1).bans ==
          (std::map<std::string, std::string>{{"leo", ""}}));
    // One that ben said before kSince is known, so it stays.
    leo.say(Cmd::Ban, "ben", "leo", kSince - 100);
    CHECK(preview(leo, {"ben", kSince, {}}, kSince + 29 * kDay).bans.empty());

    // What carl has said too stays, and is his then.
    World mia = banning();
    mia.say(Cmd::Ban, "ben", "mia", kSince + 110);
    mia.say(Cmd::Ban, "carl", "mia", kSince + 120);
    planned = undone(mia);
    CHECK_EQ(bans(planned.list), "mia:carl");
    CHECK(!planned.list.members.count("mia"));
    CHECK(preview(mia, {"ben", kSince, {}}).bans ==
          (std::map<std::string, std::string>{{"mia", "carl"}}));
    // The owner's before the earliest of the others.
    World nia = banning({"ben", "carl", "eve"});
    nia.say(Cmd::Ban, "ben", "nia", kSince + 130);
    nia.say(Cmd::Ban, "carl", "nia", kSince + 141);
    nia.say(Cmd::Ban, "eve", "nia", kSince + 135);
    CHECK_EQ(bans(undone(nia).list), "nia:eve");
    nia.say(Cmd::Ban, "alice", "nia", kSince + 150);
    CHECK_EQ(bans(undone(std::move(nia)).list), "nia:alice");

    // Both have banned mia, ben first: both undos lift it, whichever is carried out first.
    World mias = banning();
    mias.say(Cmd::Ban, "ben", "mia", kSince + 110);
    mias.say(Cmd::Ban, "carl", "mia", kSince + 120);
    mias.give(undoing("carl", kSince));
    mias.give(undoing("ben", kSince));
    planned = mias.plan(kSince + kHour);
    CHECK_EQ(bans(planned.list), "");
    CHECK(planned.list.members.count("mia"));
    // The app shows that the ban of who comes back goes, also that of another whose undo is given.
    World kims = banning();
    kims.say(Cmd::Remove, "ben", "kim", kSince + 10);
    kims.say(Cmd::Ban, "carl", "kim", kSince + 20);
    kims.give(undoing("carl", kSince));
    shown = preview(kims, {"ben", kSince, {}});
    CHECK_EQ(names(shown.back), "kim");
    CHECK(shown.bans == (std::map<std::string, std::string>{{"kim", ""}}));

    // The owner's ban came after the state was made, so the list still names ben.
    World late = banning();
    late.current.list.members.erase("oz");
    late.current.list.banned = std::map<std::string, std::string>{{"oz", "ben"}};
    late.next(kP, 1);
    late.say(Cmd::Ban, "carl", "oz", kP - 3000);
    late.say(Cmd::Ban, "alice", "oz", kP - 2000, kP + 50);
    late.say(Cmd::Ban, "ben", "oz", kSince + 10);
    CHECK_EQ(bans(undone(std::move(late)).list), "oz:alice");

    // A later unban of it is known: the ban is lifted.
    const auto lifted = [&](bool unbanned) {
        World oz = banning();
        oz.current.list.members.erase("oz");
        oz.current.list.banned = std::map<std::string, std::string>{{"oz", "ben"}};
        oz.update();
        oz.say(Cmd::Ban, "carl", "oz", kP - 1000);
        if (unbanned)
            oz.say(Cmd::Unban, "alice", "oz", kP - 900);
        oz.say(Cmd::Ban, "ben", "oz", kSince + 10);
        return bans(undone(std::move(oz)).list);
    };
    CHECK_EQ(lifted(false), "oz:carl");
    CHECK_EQ(lifted(true), "");

    // The undo of the other admin hands the ban on: it is not lifted then, and they stay out. eve's
    // ban is older than the last state that had kim, so only the list and the bans tell of it.
    World eves = story({"kim"}, Kind::Private, kP - 5 * kDay);
    eves.current.list.admins = {"ben", "carl", "eve"};
    eves.current.list.members.erase("kim");
    eves.current.list.banned = std::map<std::string, std::string>{{"kim", "carl"}};
    eves.next(kP, 1);
    eves.say(Cmd::Ban, "eve", "kim", kP - 10 * kDay);
    eves.say(Cmd::Ban, "carl", "kim", kSince + 10);
    eves.say(Cmd::Remove, "ben", "kim", kSince + 20);
    eves.give(undoing("ben", kSince));
    eves.give(undoing("carl", kSince));
    planned = eves.plan(kSince + kHour);
    CHECK(!planned.list.members.count("kim"));
    CHECK_EQ(bans(planned.list), "kim:eve");

    // The owner's ban, whose statement is not known any more, keeps them out: ben's words alone
    // do not.
    World pia = banning();
    pia.current.list.members.erase("kim");
    pia.current.list.banned = std::map<std::string, std::string>{{"kim", "alice"}};
    pia.update();
    pia.say(Cmd::Remove, "ben", "kim", kSince + 10);
    planned = undone(std::move(pia));
    CHECK(!planned.list.members.count("kim"));
    CHECK_EQ(bans(planned.list), "kim:alice");
}

TEST(group_next_undo_waiting) {
    const auto name = [](int i) {
        return std::string("m") + (i < 10 ? "0" : "") + std::to_string(i);
    };
    std::vector<std::string> many;
    for (int i = 0; i < 30; ++i)
        many.push_back(name(i));
    World w(many);
    w.current.list.limits.add = 0;
    w.update();
    std::vector<Tag> tags;
    for (int i = 0; i < 25; ++i)
        tags.push_back(w.say(Cmd::Remove, "ben", name(i), kSince + i));
    const Tag carls = w.say(Cmd::Add, "carl", "zed", kSince + 40);
    CHECK_EQ(w.plan(kSince + kHour).list.held.size(), size_t(6));
    // What waits about whom the owner leaves out waits on.
    CHECK_EQ(tagText(undone(w, {name(24)}).list.held),
             std::to_string(tags[24]) + " " + std::to_string(carls));
    const Planned planned = undone(std::move(w));
    CHECK_EQ(planned.list.members.size(), size_t(33));
    CHECK_EQ(tagText(planned.list.held), std::to_string(carls));
    // What waited is refused: its tags are in `applied`.
    for (size_t i = 20; i < 25; ++i)
        CHECK(std::count(planned.list.applied.begin(), planned.list.applied.end(), tags[i]));
}

TEST(group_next_undo_full) {
    // 200 members: alice, ben, carl and 197 others, of whom c1, c2 and c3 are removed by ben.
    std::vector<std::string> many{"c1", "c2", "c3"};
    for (int i = 0; i < 194; ++i)
        many.push_back("m" + std::to_string(i));
    const auto full = [&](Kind kind) {
        World w(many, kind);
        CHECK_EQ(w.current.list.members.size(), size_t(200));
        w.say(Cmd::Remove, "ben", "c1", kSince + 10);
        w.say(Cmd::Remove, "ben", "c2", kSince + 11);
        w.say(Cmd::Remove, "ben", "c3", kSince + 12);
        w.say(Cmd::Add, "alice", "x1", kSince + 13);
        w.say(Cmd::Add, "alice", "x2", kSince + 14);
        w.say(Cmd::Add, "ben", "z1", kSince + 15);
        return w;
    };
    World w = full(Kind::Private);
    CHECK_EQ(w.plan(kSince + kHour).list.members.size(), size_t(200));
    CHECK_EQ(names(preview(w, {"ben", kSince, {}}).back), "c1 c2 c3");
    // z1 goes first, then those come back in the order of their addresses while there is room.
    Planned planned = undone(std::move(w));
    CHECK_EQ(planned.list.members.size(), size_t(200));
    CHECK(planned.list.members.count("c1") && planned.list.members.count("x1") &&
          planned.list.members.count("x2"));
    CHECK(!planned.list.members.count("c2") && !planned.list.members.count("c3") &&
          !planned.list.members.count("z1"));
    // A public group has room for 1000.
    planned = undone(full(Kind::Public));
    CHECK_EQ(planned.list.members.size(), size_t(202));
    // The room is that of the kind the group has now, whatever another order makes of it.
    World opening = full(Kind::Private);
    opening.give(becoming(Kind::Public));
    planned = undone(std::move(opening));
    CHECK(planned.list.kind == Kind::Public);
    CHECK_EQ(planned.list.members.size(), size_t(200));
}

TEST(group_next_undo_race) {
    // ben's removal was made before the P of a state that still had carol.
    const auto raced = [](int64_t arrived, int64_t saidAgain = kP) {
        World w = story();
        w.say(Cmd::Remove, "ben", "carol", kP - 1, arrived);
        w.book.states.front().last = saidAgain;
        w.give(undoing("ben", kP - kDay));
        return w.plan(saidAgain + kHour).list.members.count("carol") != 0;
    };
    CHECK(raced(kP + 5));  // it came after it: its maker did not know it
    CHECK(raced(kP));      // at the very P it did not come before
    CHECK(!raced(kP - 1)); // its maker knew it, and still had her: it has no say
    CHECK(raced(kP + 5 * kDay, kP + 14 * kDay)); // the first P of that state counts

    // A word that came again arrived when its first copy did, so its maker knew it.
    World copies = story();
    copies.say(Cmd::Remove, "ben", "carol", kP - 1, kP + 5);
    SeenStatement again = copies.book.statements.back();
    again.statement.arrived = kP - 5;
    copies.book.statements.push_back(again);
    copies.give(undoing("ben", kP - kDay));
    CHECK(!copies.plan(kP + kHour).list.members.count("carol"));
}

TEST(group_next_undo_dismiss) {
    const auto damaged = [] {
        World w = story();
        w.say(Cmd::Add, "ben", "erin", kSince + 10);
        w.say(Cmd::Remove, "ben", "carol", kSince + 20);
        w.say(Cmd::Ban, "ben", "dave", kSince + 30);
        return w;
    };
    Order order = undoing("ben", kSince);
    order.admins = std::vector<std::string>{"carl"};
    World both = damaged();
    both.give(order);
    Planned planned = both.plan(kSince + kHour);
    CHECK_EQ(names(planned.list.members), "alice ben carl carol dave frank");
    CHECK_EQ(joined(planned.list.admins), "carl");
    CHECK_EQ(bans(planned.list), "");
    CHECK_EQ(tagText(planned.list.applied), "1000"); // none of ben's
    CHECK(planned.list.held.empty());

    // The undo comes first: whom ben let in is out, and the same order cannot appoint them.
    Order other = undoing("ben", kSince);
    other.admins = std::vector<std::string>{"erin", "carl"};
    World appoints = damaged();
    appoints.give(other);
    const Planned appointed = appoints.plan(kSince + kHour);
    CHECK_EQ(joined(appointed.list.admins), "carl");
    CHECK(!appointed.list.members.count("erin"));
    // carl removes ben, who is no admin any more, and ben leaves too. It is only ben's own words
    // that are looked at as an admin's: carl's removal of him counts.
    World gone = damaged();
    gone.give(appointing({"carl"}));
    gone.advance(gone.plan(kSince + kHour), kSince + kHour);
    gone.say(Cmd::Remove, "carl", "ben", kSince + 2 * kHour);
    gone.leaves("ben", kSince + 2 * kHour + 1);
    gone.give(undoing("ben", kSince));
    CHECK(!gone.plan(kSince + 3 * kHour).list.members.count("ben"));

    // The dismissal in one state and the undo in the next.
    World later = damaged();
    later.give(appointing({"carl"}));
    Planned first = later.plan(kSince + kHour);
    CHECK_EQ(names(first.list.members), "alice ben carl erin frank");
    later.advance(first, kSince + kHour);
    later.give(undoing("ben", kSince));
    const Planned second = later.plan(kSince + 2 * kHour);
    CHECK_EQ(names(second.list.members), names(planned.list.members));
    CHECK_EQ(joined(second.list.admins), "carl");
    CHECK_EQ(bans(second.list), "");
    CHECK_EQ(person(second.list.members.at("carol")), "50 by alice, key of carol");

    // The owner removes ben later: what he did is undone all the same, and he stays out.
    World removed = damaged();
    removed.advance(removed.plan(kSince + kHour), kSince + kHour);
    removed.say(Cmd::Remove, "alice", "ben", kSince + 2 * kHour);
    removed.advance(removed.plan(kSince + 3 * kHour), kSince + 3 * kHour);
    CHECK_EQ(names(removed.current.list.members), "alice carl erin frank");
    removed.give(undoing("ben", kSince));
    CHECK_EQ(names(removed.plan(kSince + 4 * kHour).list.members), "alice carl carol dave frank");
}

TEST(group_next_undo_two) {
    const auto all = [] {
        World w = story({"erin"});
        for (const char *name : {"carol", "dave", "erin", "frank"}) {
            w.say(Cmd::Remove, "ben", name, kSince + 10);
            w.say(Cmd::Remove, "carl", name, kSince + 20);
        }
        return w;
    };
    const std::string nobody = "alice ben carl", everybody = "alice ben carl carol dave erin frank";
    CHECK_EQ(names(all().plan(kSince + kHour).list.members), nobody);
    const auto one = [&](const std::string &admin) {
        World w = all();
        w.give(undoing(admin, kSince));
        return names(w.plan(kSince + kHour).list.members);
    };
    CHECK_EQ(one("ben"), nobody);
    CHECK_EQ(one("carl"), nobody);
    World both = all();
    both.give(undoing("ben", kSince));
    both.give(undoing("carl", kSince));
    CHECK_EQ(names(both.plan(kSince + kHour).list.members), everybody);
    // In two states, whichever comes first.
    for (const auto &[first, second] :
         {std::pair<const char *, const char *>{"ben", "carl"}, {"carl", "ben"}}) {
        World w = all();
        w.give(undoing(first, kSince));
        Planned planned = w.plan(kSince + kHour);
        CHECK_EQ(names(planned.list.members), nobody);
        w.advance(planned, kSince + kHour);
        w.give(undoing(second, kSince));
        planned = w.plan(kSince + 2 * kHour);
        CHECK_EQ(names(planned.list.members), everybody);
    }
    // What one undo leaves as it is, it has not taken back for the other either.
    World kept = all();
    kept.give(undoing("ben", kSince));
    kept.give(undoing("carl", kSince, {"dave"}));
    CHECK_EQ(names(kept.plan(kSince + kHour).list.members), "alice ben carl carol erin frank");
    // What a done undo has taken back is what was said until its time, and no more.
    World later = all();
    later.give(undoing("ben", kSince));
    later.advance(later.plan(kSince + kHour), kSince + kHour);
    later.say(Cmd::Remove, "ben", "dave", kSince + 2 * kHour);
    later.give(undoing("carl", kSince));
    CHECK_EQ(names(later.plan(kSince + 3 * kHour).list.members), "alice ben carl carol erin frank");
}

// --- the kind ------------------------------------------------------------------------------------

TEST(group_next_to_public) {
    const int64_t now = kP + kDay;
    World w({"dave"});
    w.current.list.banned = std::map<std::string, std::string>{{"gina", "ben"}};
    w.update();
    w.give(becoming(Kind::Public));
    const Planned planned = w.plan(now);
    CHECK(planned.list.kind == Kind::Public);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), now);
    CHECK_EQ(names(planned.list.members), "alice ben carl dave");
    CHECK_EQ(joined(planned.list.admins), "ben carl");
    CHECK_EQ(bans(planned.list), "gina:ben");
    CHECK(planned.keyless.empty() && planned.crowded.empty());
}

TEST(group_next_to_private) {
    const int64_t now = kP + kDay;
    World w({"dave", "erin", "frank"}, Kind::Public);
    for (const char *name : {"ben", "dave", "frank"})
        w.known.people[name].key = keyOf(name);
    Planned planned = w.plan(now);
    CHECK_EQ(person(planned.list.members.at("ben")), "100 by alice, key of ben");
    CHECK(planned.list.members.at("erin").key.empty());

    w.give(becoming(Kind::Private));
    planned = w.plan(now);
    CHECK(planned.list.kind == Kind::Private);
    CHECK(planned.moves);
    CHECK_EQ(names(planned.list.members), "alice ben dave frank");
    CHECK_EQ(joined(planned.list.admins), "ben"); // carl's key is not known either
    CHECK_EQ(joined(planned.keyless), "carl erin");
    CHECK_EQ(person(planned.list.members.at("alice")), "100 by alice, key of alice");
    CHECK_EQ(person(planned.list.members.at("dave")), "100 by alice, key of dave");

    // A public group with 201 members, a key for each: too many for a private one.
    std::vector<std::string> many;
    for (int i = 0; i < 198; ++i)
        many.push_back("m" + std::to_string(i));
    const auto crowd = [&](size_t keyless = 0) {
        World big(many, Kind::Public);
        CHECK_EQ(big.current.list.members.size(), size_t(201));
        for (const auto &[name, member] : big.current.list.members)
            big.known.people[name].key = keyOf(name);
        if (keyless)
            big.known.people["m0"].key.clear();
        return big;
    };
    World big = crowd();
    big.give(describing("kept"));
    Order order = becoming(Kind::Private);
    order.about = "not this one";
    big.give(order);
    planned = big.plan(now);
    CHECK_EQ(planned.crowded.size(), size_t(1));
    CHECK_EQ(planned.crowded[0], size_t(1));
    CHECK(planned.list.kind == Kind::Public);
    CHECK_EQ(planned.about, "kept");
    CHECK(!planned.moves);
    CHECK(planned.keyless.empty());
    CHECK_EQ(tagText(planned.list.applied), "1000"); // not the crowded one's
    CHECK_EQ(at(planned), now);
    // Alone it is no reason for a state.
    World alone = crowd();
    alone.give(becoming(Kind::Private));
    planned = alone.plan(now);
    CHECK_EQ(at(planned), -1);
    CHECK_EQ(planned.crowded.size(), size_t(1));

    // 200 are left when one has no key.
    World less = crowd(1);
    less.give(becoming(Kind::Private));
    planned = less.plan(now);
    CHECK(planned.list.kind == Kind::Private);
    CHECK_EQ(planned.list.members.size(), size_t(200));
    CHECK_EQ(joined(planned.keyless), "m0");
    CHECK(planned.crowded.empty());

    // Of two orders only the one whose `kind` counts is carried out or crowded.
    World public2 = crowd();
    public2.give(becoming(Kind::Private));
    public2.give(becoming(Kind::Public));
    planned = public2.plan(now);
    CHECK(planned.crowded.empty() && planned.keyless.empty());
    CHECK_EQ(planned.list.members.size(), size_t(201));
    World private2 = crowd();
    private2.give(becoming(Kind::Public));
    private2.give(becoming(Kind::Private));
    planned = private2.plan(now);
    CHECK_EQ(planned.crowded.size(), size_t(1));
    CHECK_EQ(planned.crowded[0], size_t(1));
    World twice = crowd();
    twice.give(becoming(Kind::Private));
    twice.give(becoming(Kind::Private));
    planned = twice.plan(now);
    CHECK(planned.crowded == (std::vector<size_t>{0, 1}));
    CHECK(planned.list.kind == Kind::Public);

    // Private and public again in two orders at once: nobody is left out.
    World back = w;
    back.orders.clear();
    back.give(becoming(Kind::Private));
    back.give(becoming(Kind::Public));
    planned = back.plan(now);
    CHECK(planned.list.kind == Kind::Public);
    CHECK_EQ(names(planned.list.members), "alice ben carl dave erin frank");
    CHECK(planned.keyless.empty());
    CHECK(!planned.moves);
}

TEST(group_next_crowded_answers) {
    // 221 members, ben removes 21 of them, of whom one waits: 201 are left.
    std::vector<std::string> many;
    for (int i = 0; i < 218; ++i)
        many.push_back("m" + std::to_string(i));
    const auto world = [&] {
        World w(many, Kind::Public);
        w.current.list.limits.removePercent = 0; // else a tenth of 221 is 22
        w.update();
        for (const auto &[name, member] : w.current.list.members)
            w.known.people[name].key = keyOf(name);
        for (int i = 0; i < 21; ++i)
            w.say(Cmd::Remove, "ben", "m" + std::to_string(i), kP + 100 + i);
        return w;
    };
    const Planned plain = world().plan(kP + kDay);
    CHECK_EQ(plain.list.held.size(), size_t(1));
    CHECK_EQ(plain.list.members.size(), size_t(201));
    const Tag waiting = plain.list.held[0];

    // A crowded order's answers are not carried out.
    World w = world();
    Order order = becoming(Kind::Private);
    order.refuse = {waiting};
    w.give(order);
    Planned planned = w.plan(kP + kDay);
    CHECK_EQ(planned.crowded.size(), size_t(1));
    CHECK_EQ(tagText(planned.list.held), std::to_string(waiting));
    CHECK(!std::count(planned.list.applied.begin(), planned.list.applied.end(), waiting));
    // With its allow 200 are left, and it is carried out.
    World other = world();
    order = becoming(Kind::Private);
    order.allow = {waiting};
    other.give(order);
    planned = other.plan(kP + kDay);
    CHECK(planned.crowded.empty());
    CHECK_EQ(planned.list.members.size(), size_t(200));
    CHECK(planned.list.kind == Kind::Private);

    // Nothing of it is carried out, not even the undo that would bring people back.
    World undo = world();
    Order both = becoming(Kind::Private);
    both.undo = Undo{"ben", kP, {}};
    undo.give(both);
    planned = undo.plan(kP + kDay);
    CHECK_EQ(planned.crowded.size(), size_t(1));
    CHECK_EQ(planned.list.members.size(), size_t(201));
}

// --- what else -----------------------------------------------------------------------------------

TEST(group_next_new_admin) {
    const int64_t now = kP + kDay;
    World w({"dave", "eve"});
    // judge() has dropped what eve said before she was an admin.
    const Statement eves{Cmd::Remove, "eve", "dave", 500, (kP + 100) * 1000, kP + 100, {}};
    w.known.dropped = {eves};
    Planned planned = w.plan(now);
    CHECK(planned.list.applied.empty());
    CHECK_EQ(at(planned), -1);

    w.give(appointing({"ben", "carl", "eve"}));
    planned = w.plan(now);
    CHECK_EQ(tagText(planned.list.applied), "500 1000");
    CHECK(planned.list.members.count("dave"));
    CHECK(planned.list.held.empty());
    w.advance(planned, now);
    planned = w.plan(now);
    CHECK(planned.list.members.count("dave"));
    CHECK_EQ(at(planned), -1);

    // Also one that is in the book and in what was dropped: the fate of the book counts.
    World both({"dave", "eve"});
    both.current.list.limits.removeMin = 0;
    both.current.list.limits.removePercent = 0;
    both.update();
    both.say(Cmd::Remove, "ben", "dave", kP + 100);
    both.known.dropped = {both.book.statements.back().statement};
    planned = both.plan(now);
    CHECK_EQ(tagText(planned.list.held), std::to_string(both.tags));
    CHECK(planned.list.applied.empty());

    // What is older than 28 days is not listed.
    World old({"dave", "eve"});
    Statement ancient = eves;
    ancient.time = (now - 29 * kDay) * 1000;
    old.known.dropped = {ancient};
    old.give(appointing({"ben", "carl", "eve"}));
    CHECK_EQ(tagText(old.plan(now).list.applied), "1000");
}

TEST(group_next_old_tags) {
    const int64_t now = kP + kDay;
    World w({"dave"});
    // gina was let in and removed again: her add does not show, and is listed again.
    const Tag added = w.say(Cmd::Add, "ben", "gina", kP - 200);
    w.current.list.applied = {1111, added, 1000};
    w.current.list.held = {2222};
    w.update();
    w.give(describing("x"));
    w.orders.back().done = true;
    w.current.about = "x";
    Planned planned = w.plan(now);
    CHECK_EQ(tagText(planned.list.applied), "1111 " + std::to_string(added) + " 1000");
    CHECK_EQ(tagText(planned.list.held), "2222");
    CHECK_EQ(at(planned), -1);
    // What has stood in the states for 28 days goes, but for what something known still says.
    w.known.old = {1111, 2222, added, 1000};
    planned = w.plan(now);
    CHECK_EQ(tagText(planned.list.applied), std::to_string(added) + " 1000");
    CHECK(planned.list.held.empty());
    CHECK_EQ(at(planned), -1);
    CHECK(!planned.full);

    // With no room left in `applied` the first give way, and the plan says so.
    World packed({"dave"});
    for (Tag tag = 1; tag <= kMaxApplied; ++tag)
        packed.current.list.applied.push_back(5000 + tag);
    packed.update();
    packed.say(Cmd::Remove, "ben", "carl", kP + 100); // refused
    planned = packed.plan(now);
    CHECK(planned.full);
    CHECK_EQ(planned.list.applied.size(), kMaxApplied);
}

TEST(group_next_closed) {
    const int64_t now = kP + kDay;
    World w({"dave"});
    Order order;
    order.close = true;
    w.give(order);
    Planned planned = w.plan(now);
    CHECK(planned.closed);
    CHECK_EQ(at(planned), now);
    w.advance(planned, now);
    CHECK_EQ(at(w.plan(now)), -1);

    World closed({"dave"});
    closed.current.closed = true;
    closed.restart();
    closed.say(Cmd::Remove, "ben", "dave", kP - 100);
    closed.give(describing("late"));
    planned = closed.plan(now);
    CHECK(planned.closed);
    CHECK_EQ(at(planned), -1);
}

// --- the state itself ----------------------------------------------------------------------------

TEST(group_next_state) {
    const int64_t created = kP - 100;
    const Identity alice = someoneReal("alice"), ben = someoneReal("ben"),
                   carol = someoneReal("carol"), coordinator = coordinatorOf(alice, "Friends");
    State current = newGroup(alice, coordinator, "Friends", Kind::Private, created);
    current.rev = 3;
    current.number = 4;
    current.name = "+old";
    current.restored = Restored{1, Bytes(32, 7), 3};
    current.server = Bytes(8, 1);
    ChanKeys keys; // any keys: the chan that the state had
    std::memcpy(keys.key.data(), encryptionOf(carol).data(), 32);
    keys.signing = publicKeys(carol).signing;
    current.chan = std::move(keys);

    Planned planned;
    planned.list = current.list;
    planned.list.admins = {ben.address};
    planned.list.members[ben.address] = {kToday, alice.address, publicKeys(ben).encryption};
    planned.list.members[carol.address] = {kToday, ben.address, publicKeys(carol).encryption};
    planned.name = "+friends";
    planned.about = "us";
    planned.requests = true;

    State next = stateFrom(current, planned, coordinator);
    CHECK_EQ(next.created, created);
    CHECK_EQ(next.rev, 4);
    CHECK_EQ(next.number, 4);
    CHECK(!next.closed && next.requests);
    CHECK_EQ(next.name, "+friends");
    CHECK_EQ(next.title, "Friends");
    CHECK_EQ(next.about, "us");
    CHECK(next.restored == current.restored);
    CHECK(next.owner == current.owner);
    CHECK(next.list == planned.list);
    CHECK(next.server == current.server);
    checkChan(next, carol); // the number stays, and so do the keys
    State read = writtenAndRead(next, coordinator);
    CHECK_EQ(read.rev, 4);
    CHECK_EQ(read.number, 4);
    CHECK_EQ(read.about, "us");
    CHECK(read.list == next.list);
    checkChan(read, carol);

    planned.moves = true;
    next = stateFrom(current, planned, coordinator);
    CHECK_EQ(next.number, 5);
    checkChan(next,
              privateChan(coordinator, created, 5, {alice.address, ben.address, carol.address}));
    read = writtenAndRead(next, coordinator);
    CHECK_EQ(read.number, 5);
    checkChan(read,
              privateChan(coordinator, created, 5, {carol.address, alice.address, ben.address}));

    planned.closed = true;
    CHECK(stateFrom(current, planned, coordinator).closed);
    planned.list.kind = Kind::Public;
    next = stateFrom(current, planned, coordinator);
    CHECK(!next.chan.has_value());
    read = writtenAndRead(next, coordinator);
    CHECK(read.list.kind == Kind::Public);
    CHECK(read.closed);
}

TEST(group_next_first) {
    const int64_t created = kP;
    const Identity alice = someoneReal("alice"), coordinator = coordinatorOf(alice, "Friends");
    for (const Kind kind : {Kind::Private, Kind::Public}) {
        const State first = newGroup(alice, coordinator, "Friends", kind, created);
        CHECK_EQ(first.created, created);
        CHECK_EQ(first.rev, 0);
        CHECK_EQ(first.number, 1);
        CHECK(!first.closed && !first.requests);
        CHECK_EQ(first.title, "Friends");
        CHECK(first.name.empty() && first.about.empty() && !first.restored);
        CHECK(ownerSigned(first.owner, coordinator.address, created));
        CHECK_EQ(first.owner.address, alice.address);
        CHECK(first.list.kind == kind);
        CHECK(!first.list.history && first.list.limits == Limits{});
        CHECK_EQ(first.list.owner, alice.address);
        CHECK(first.list.admins.empty());
        CHECK_EQ(first.list.members.size(), size_t(1));
        const Member &owner = first.list.members.at(alice.address);
        CHECK_EQ(owner.day, int(created / kDay));
        CHECK_EQ(owner.by, alice.address);
        CHECK_EQ(hex(owner.key), hex(publicKeys(alice).encryption));
        CHECK(first.list.banned.has_value() && first.list.banned->empty());

        const Book book = newBook(first, coordinator.address, created + 10);
        CHECK_EQ(book.states.size(), size_t(1));
        CHECK(book.states[0].listed);
        CHECK_EQ(book.states[0].first, created + 10);
        CHECK_EQ(book.states[0].last, created + 10);
        const std::string open = publicChan(coordinator.address, created, 1).address;
        CHECK_EQ(book.states[0].chan, kind == Kind::Public ? open : "");
        CHECK_EQ(book.once.size(), size_t(1));
        CHECK(book.state == first.list);
        CHECK_EQ(book.coordinator, coordinator.address);
        CHECK(book.statements.empty());

        Order wishes;
        wishes.kind = kind;
        wishes.name = "+friends";
        wishes.about = "us";
        wishes.requests = true;
        wishes.history = true;
        wishes.limits.emplace();
        wishes.limits->add = 7;
        const std::vector<Given> orders{{{created * 1000, 5}, wishes, false}};
        const Planned planned = planNext(first, book, orders, {}, created + 20);
        CHECK_EQ(at(planned), created + 20);
        CHECK(!planned.moves);
        const State state = stateFrom(first, planned, coordinator);
        CHECK_EQ(state.rev, 1);
        CHECK_EQ(state.number, 1);
        CHECK_EQ(state.name, "+friends");
        CHECK_EQ(state.about, "us");
        CHECK(state.requests);
        CHECK(state.list.history && state.list.limits.add == 7);
        CHECK_EQ(state.list.members.size(), size_t(1));
        CHECK_EQ(tagText(state.list.applied), "5");
        if (kind == Kind::Private)
            checkChan(state, privateChan(coordinator, created, 1, {alice.address}));
        else
            CHECK(!state.chan.has_value());
        const State read = writtenAndRead(state, coordinator);
        CHECK_EQ(read.rev, 1);
        CHECK_EQ(read.number, 1);
    }
}

// --- all of it -----------------------------------------------------------------------------------

TEST(group_next_settles) {
    constexpr uint64_t kSeed = 20261225;
    constexpr int kGroups = 2000;
    int due = 0, two = 0, moved = 0, crowded = 0, undone = 0;
    for (int group = 0; group < kGroups; ++group) {
        const uint64_t seed = kSeed * 1000003 + uint64_t(group);
        const auto failed = [&](const std::string &what) {
            bmc::test::fail(__FILE__, __LINE__,
                            "seed " + std::to_string(kSeed) + ", group " + std::to_string(group) +
                                ": " + what);
        };
        Random random(seed * 7);
        const int64_t now = kP + 10 + int64_t(below(random, 3 * kDay));
        const World w = worldOf(seed);
        const Planned planned = w.plan(now);
        due += planned.at.has_value();
        moved += planned.moves;
        crowded += !planned.crowded.empty();
        for (const auto &given : w.orders)
            undone += given.order.undo && !given.done;

        // The same whatever order the book is in.
        const Planned again = mixed(worldOf(seed), random).plan(now);
        if (describe(again) != describe(planned))
            failed("another order of the book:\n" + describe(planned) + "\nand\n" +
                   describe(again));

        // The state goes into the book, and nothing more is due.
        World after = worldOf(seed);
        after.advance(planned, now);
        const int64_t later = now + int64_t(below(random, kDay));
        const Planned second = after.plan(later);
        if (second.at)
            failed("more is due:\n" + describe(planned) + "\nand then\n" + describe(second));

        // Made by a program that had only half of the statements: the others make at most two
        // more.
        World half = worldOf(seed), all = worldOf(seed);
        for (size_t i = half.book.statements.size(); i > 0; --i)
            if (oneIn(random, 2))
                half.book.statements.erase(half.book.statements.begin() + std::ptrdiff_t(i - 1));
        all.advance(half.plan(now), now, false);
        int more = 0;
        int64_t time = now;
        for (; more < 3; ++more) {
            time += int64_t(below(random, kHour));
            const Planned next = all.plan(time);
            if (!next.at)
                break;
            all.advance(next, time, false);
        }
        two += more == 2;
        if (more > 2)
            failed("still due after two more:\n" + describe(all.plan(time)));
    }
    std::printf("     %d of %d due, %d move, %d crowded, %d undos, %d needed two more\n", due,
                kGroups, moved, crowded, undone, two);
    // All of the above holds of groups that leave nothing to do, so most of them have to.
    CHECK(due > kGroups / 2);
    CHECK(moved > kGroups / 4);
}
