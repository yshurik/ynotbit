// What the coordinator's program makes of all that it knows (bmc/group_next.h): what the next state
// of a group says, and when it is due. The books are built by hand, with people called by their
// names. All times are in seconds, but the `time` of a statement and of an order.
#include <algorithm>
#include <bmc/bytes.h>
#include <bmc/group_keys.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
#include <bmc/hash.h>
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
    // An order of the owner, given at `given`. Its tag is 1000 and its place.
    void give(const Order &order, int64_t given = kP) {
        orders.push_back({{kP * 1000, Tag(1000 + orders.size())}, order, false, given});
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
                left.back() = {
                    {now * 1000, orders[i].made.tag}, orders[i].order, true, orders[i].given};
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
        << at(planned) << "\ncrowded " << joined(crowded);
    return out.str();
}

// --- groups for the undo -------------------------------------------------------------------------

constexpr int64_t kSince = kP + kDay; // 08:00 of the day after the first state

// What the store forgets once the newest listed state has this P.
void forget(World &w, int64_t published) {
    std::erase_if(w.book.statements, [before = published - kKept](const auto &seen) {
        return seen.statement.time / 1000 < before && seen.statement.arrived < before;
    });
}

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
// The plan of an undo of ben since kSince. With `taken` a state has been made first, with all that
// was said, else no state has seen any of it.
Planned undone(World w, std::vector<std::string> except = {}, bool taken = false) {
    if (taken)
        w.advance(w.plan(kSince + kHour), kSince + kHour);
    w.give(undoing("ben", kSince, std::move(except)));
    return w.plan(kSince + 2 * kHour);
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
    // Now and then a public group has more members with a key than a private one has room for.
    const bool crowd = kind == Kind::Public && oneIn(random, 10);
    for (int i = 0; crowd && i < 200; ++i)
        w.current.list.members["x" + std::to_string(i)] = {kToday, "alice", {}};
    w.next(kP, w.current.number + (oneIn(random, 2) ? 0 : 1));
    if (kind == Kind::Public)
        for (const std::string &name : kPeople)
            w.known.people[name].key = oneIn(random, 4) ? Bytes() : keyOf(name);
    for (int i = 0; crowd && i < 200; ++i)
        w.known.people["x" + std::to_string(i)].key = keyOf("x");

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
                true,
                kP};
    }
    if (crowd) { // and is to become one
        w.give(becoming(Kind::Private));
        w.orders.back().made.tag = random();
    }
    // Some members of a private group have no key in its state, and the store has some by now.
    if (kind == Kind::Private) {
        for (auto &[name, member] : w.current.list.members)
            if (name != "alice" && oneIn(random, 8)) {
                member.key.clear();
                w.known.people[name].key = oneIn(random, 2) ? keyOf(name) : Bytes();
            }
        w.update();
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
// Who has the key and is not on the list of the next state has it no more: the number goes up.
// Every member of the state has the key, and whoever an `add` that counts or is refused names may
// have it.
bool keyGoes(const World &w, const Planned &planned) {
    const List &state = w.book.state;
    if (planned.moves || state.kind != Kind::Private || planned.list.kind != Kind::Private)
        return true;
    std::set<std::string> holders;
    for (const auto &[name, member] : state.members)
        holders.insert(name);
    std::vector<Given> carried;
    for (size_t i = 0; i < w.orders.size(); ++i)
        if (!std::count(planned.crowded.begin(), planned.crowded.end(), i))
            carried.push_back(w.orders[i]);
    const std::vector<Fate> fates = settle(w.book, answersOf(carried)).fates;
    for (size_t i = 0; i < fates.size(); ++i) {
        const Statement &s = w.book.statements[i].statement;
        if (s.act == Cmd::Add && (fates[i] == Fate::Counts || fates[i] == Fate::Refused))
            holders.insert(s.address);
    }
    return std::all_of(holders.begin(), holders.end(), [&planned](const std::string &name) {
        return planned.list.members.count(name) != 0;
    });
}

// --- histories told twice ------------------------------------------------------------------------

// A history of some days: who is in the group at its start, what is said in it, and what the undo
// at its end has to take back. The group is alice's, ben, carl and dan are its admins.
const std::vector<std::string> kFolk{"p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8", "p9"};
const std::vector<std::string> kAdmins{"ben", "carl", "dan"};
struct History {
    int64_t start = 0, since = 0, end = 0;
    std::map<std::string, int> days; // of the members at the start, but for alice and the admins
    std::vector<std::string> bad;    // the admins whose words are undone
    std::map<std::string, std::vector<std::string>> except;
    std::vector<Statement> said;    // the earliest first
    std::vector<Statement> planted; // words that never counted
};

bool among(const std::vector<std::string> &all, const std::string &one) {
    return std::count(all.begin(), all.end(), one) != 0;
}
// "Taken back is every statement of A with a `time` not before s, but for a `leave` and for what
// is about somebody in `except`."
bool takenBack(const History &history, const Statement &s) {
    const auto spared = history.except.find(s.author);
    return s.act != Cmd::Leave && among(history.bad, s.author) && s.time / 1000 >= history.since &&
           !(spared != history.except.end() && among(spared->second, s.address));
}

// `far`: what is taken back is up to 36 days old.
History historyOf(Random &random, bool far) {
    History h;
    h.start = 20000 * kDay + int64_t(below(random, kDay));
    h.bad = {"ben"};
    if (oneIn(random, 3))
        h.bad.push_back("carl");
    for (const auto &name : kFolk)
        if (below(random, 5) < 3)
            h.days[name] = 19000 + int(below(random, 900));
    h.since = (h.start / kDay + 1 + int64_t(below(random, 3))) * kDay;
    const int64_t days = far ? 27 + int64_t(below(random, 9)) : 1 + int64_t(below(random, 5));
    h.end = h.since + days * kDay + int64_t(below(random, kDay));
    std::vector<std::string> authors{"ben", "carl", "dan", "alice", "leave"};
    authors.insert(authors.end(), h.bad.begin(), h.bad.end()); // who is undone says more
    authors.insert(authors.end(), h.bad.begin(), h.bad.end());
    constexpr Cmd acts[] = {Cmd::Add, Cmd::Add, Cmd::Remove, Cmd::Remove, Cmd::Ban, Cmd::Unban};
    const size_t count = 4 + below(random, 22);
    for (size_t i = 0; i < count; ++i) {
        const int64_t at = h.start + 60 + int64_t(below(random, size_t(h.end - h.start - 120)));
        std::string author = authors[below(random, authors.size())];
        const std::string about = kFolk[below(random, kFolk.size())];
        const Cmd act = author == "leave" ? Cmd::Leave : acts[below(random, 6)];
        if (act == Cmd::Leave)
            author = about;
        const int64_t time = at * 1000 + int64_t(below(random, 1000));
        Statement said{act, author, about, Tag(i + 1), time, at, {}};
        if (act == Cmd::Add)
            said.key = keyOf(about);
        h.said.push_back(std::move(said));
    }
    std::sort(h.said.begin(), h.said.end(),
              [](const Statement &a, const Statement &b) { return later(b, a); });
    for (const auto &admin : h.bad)
        if (below(random, 10) < 3)
            for (const auto &name : kFolk)
                if (oneIn(random, 10))
                    h.except[admin].push_back(name);
    // An admin who is undone may also send words that are dated back past the 28 days: they are
    // older than that when they come, at whatever time of the history, so they never count.
    if (oneIn(random, 3))
        for (size_t i = 0, planted = 1 + below(random, 3); i < planted; ++i) {
            const Cmd act = acts[below(random, 6)];
            const std::string about = kFolk[below(random, kFolk.size())];
            const int64_t age = below(random, size_t(oneIn(random, 2) ? kDay : 400 * kDay));
            const int64_t time = h.start - 28 * kDay - 1 - age;
            const int64_t arrived =
                h.start + 60 + int64_t(below(random, size_t(h.end - h.start - 120)));
            Statement said{
                act, h.bad[below(random, h.bad.size())], about, Tag(500 + i), time * 1000, arrived,
                {}};
            if (act == Cmd::Add)
                said.key = keyOf(about);
            h.planted.push_back(std::move(said));
        }
    return h;
}

// The group at the start of a history. Its limits are wide, so that nothing waits.
World startOf(const History &h) {
    World w(kFolk, Kind::Private, h.start);
    List &list = w.current.list;
    for (const auto &name : kFolk) {
        if (const auto day = h.days.find(name); day != h.days.end())
            list.members[name].day = day->second;
        else
            list.members.erase(name);
    }
    list.members["dan"] = {100, "alice", keyOf("dan")};
    list.admins = kAdmins;
    list.limits.add = 500;
    list.limits.removePercent = 100;
    list.limits.removeMin = 200;
    w.restart();
    return w;
}
// Tells a history: what arrives is kept when its author may still ask then, and states are made
// when they are due or some time later. A statement is forgotten when its time and its arrival are
// both kKept old. `orders`: what the owner gives, and when. `lost`: the first time at which
// somebody kept the key.
World told(const History &h, const std::vector<Statement> &said,
           const std::vector<std::pair<int64_t, Order>> &orders, Random &random, int64_t &lost) {
    World w = startOf(h);
    int64_t now = h.start;
    const auto make = [&w, &lost](const Planned &planned, int64_t when) {
        if (!lost && !keyGoes(w, planned))
            lost = when;
        w.advance(planned, when);
        forget(w, when);
    };
    // Makes the next state before `until` if one is due by then.
    const auto next = [&w, &now, &random, &make](int64_t until) {
        constexpr int64_t later[] = {0, 60, kHour, kDay};
        const Planned due = w.plan(now);
        if (!due.at)
            return false;
        const int64_t when = std::max(*due.at, now + 1) + later[below(random, 4)];
        if (when >= until)
            return false;
        const Planned planned = w.plan(when);
        if (!planned.at || *planned.at > when)
            return false;
        make(planned, when);
        now = when;
        return true;
    };
    std::set<int64_t> moments;
    for (const Statement &s : said)
        moments.insert(s.arrived);
    for (const auto &[at, order] : orders)
        moments.insert(at);
    for (const int64_t moment : moments) {
        while (next(moment)) {
        }
        now = std::max(now, moment);
        for (const Statement &s : said)
            if (s.arrived == moment && (s.act == Cmd::Leave || s.author == "alice" ||
                                        among(w.current.list.admins, s.author)))
                w.book.statements.push_back({s, s.time / 1000 + lifeOf(s.act), w.chan()});
        bool ordered = false;
        for (const auto &[at, order] : orders)
            if (at == moment) {
                w.give(order, at);
                ordered = true;
            }
        if (ordered) {
            ++now;
            make(w.plan(now), now);
        }
    }
    for (int i = 0; i < 8 && next(now + 30 * kDay); ++i) {
    }
    return w;
}
std::string standing(const List &list, const std::string &name) {
    if (const auto member = list.members.find(name); member != list.members.end())
        return "member (" + person(member->second) + ")";
    if (list.banned && list.banned->count(name))
        return "banned by " + list.banned->at(name);
    return "out";
}
std::string wordsAbout(const History &h, const std::string &name) {
    std::string out;
    for (const Statement &s : h.said)
        if (s.address == name)
            out += "\n    " + std::to_string(s.time / 1000 - h.start) + " " + s.author + " " +
                   std::to_string(int(s.act)) + (takenBack(h, s) ? " taken back" : "");
    for (const Statement &s : h.planted)
        if (s.address == name)
            out += "\n    " + std::to_string(s.time / 1000 - h.start) + " " + s.author + " " +
                   std::to_string(int(s.act)) + " planted, came at " +
                   std::to_string(s.arrived - h.start);
    return out;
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
    CHECK(planned.crowded.empty());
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

    // The earliest arrival counts, and one later than now as the last P.
    w.say(Cmd::Add, "ben", "frank", kP + 200, a - 50);
    CHECK_EQ(at(w.plan(a + 10)), a - 50 + kDay);
    World ahead({"dave"});
    ahead.say(Cmd::Add, "ben", "erin", kP + 100, kP + 5000);
    CHECK_EQ(at(ahead.plan(kP + 200)), kP + kDay);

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
    // One later than now as the last P.
    World ahead({"dave"});
    ahead.say(Cmd::Remove, "ben", "dave", a, a + 5000);
    CHECK_EQ(at(ahead.plan(a + 100)), kP + 60);
    // Who left and is added again stays: the time goes by the removal of who goes.
    World back({"dave", "erin"});
    back.leaves("dave", a, a);
    back.say(Cmd::Add, "alice", "dave", a + 10, a + 10);
    back.say(Cmd::Remove, "ben", "erin", a + 20, a + 500);
    CHECK_EQ(at(back.plan(a + 600)), a + 500 + 60);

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

// Whoever is let in may have the key at once. Out again before a state had them, they have to lose
// it.
TEST(group_next_put_out) {
    const int64_t a = kP + 500, b = kP + 900;
    const auto added = [a](Kind kind = Kind::Private) {
        World w({"dave"}, kind);
        w.say(Cmd::Add, "ben", "erin", kP + 100, a);
        return w;
    };
    const auto putOut = [b](World &w, Cmd act) {
        if (act == Cmd::Leave)
            w.leaves("erin", kP + 200, b);
        else
            w.say(act, "carl", "erin", kP + 200, b);
    };
    // A history that is hidden now is no difference: it may have been open when they came.
    for (const bool open : {true, false})
        for (const Cmd act : {Cmd::Remove, Cmd::Ban, Cmd::Leave}) {
            World w = added();
            w.current.list.history = open;
            w.update();
            putOut(w, act);
            const Planned planned = w.plan(b + 10);
            CHECK(planned.moves);
            CHECK_EQ(at(planned), b + 60);
            CHECK(!planned.list.members.count("erin"));
        }

    // An `add` that waits is not decided. Refused, it may still have handed the key over, as its
    // author may not have known that it waits; and so may one that an undo takes back.
    World waits({"dave"});
    waits.current.list.limits.add = 0;
    waits.update();
    Order no;
    no.refuse = {waits.say(Cmd::Add, "ben", "erin", kP + 100, a)};
    CHECK(!waits.plan(a + 10).moves);
    waits.give(no);
    World taken = added();
    CHECK(!taken.plan(a + 10).moves);
    taken.give(undoing("ben", kP));
    for (const World *w : {&waits, &taken}) {
        const Planned planned = w->plan(a + 10);
        CHECK(planned.moves);
        CHECK_EQ(at(planned), a + 10);
        CHECK(!planned.list.members.count("erin"));
    }

    // Due also where nothing else changes: an `add` and a removal that come late, by then too old
    // to be listed.
    World late({"dave"});
    late.say(Cmd::Add, "ben", "erin", kP - 20 * kDay, kP + 10 * kDay);
    late.say(Cmd::Remove, "carl", "erin", kP - 19 * kDay, kP + 10 * kDay);
    const Planned forgotten = late.plan(kP + 10 * kDay);
    CHECK(forgotten.moves);
    CHECK_EQ(at(forgotten), kP + kDay);
    CHECK(forgotten.list.applied.empty() && forgotten.list.held.empty());

    // In a public group the number stays.
    World all = added(Kind::Public);
    putOut(all, Cmd::Remove);
    CHECK(!all.plan(b + 10).moves);
}

// A clock that was ahead does not say when something arrived: it counts as the last P.
TEST(group_next_clock_back) {
    World w({"dave"});
    w.say(Cmd::Remove, "ben", "dave", kP + 100, kP + 200 + 3 * kDay);
    const Planned planned = w.plan(kP + 200);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), kP + 60);
    CHECK_EQ(at(w.plan(kP + 200 + 3 * kDay)), kP + 200 + 3 * kDay + 60);
    World add({"dave"});
    add.say(Cmd::Add, "ben", "erin", kP + 100, kP + 200 + 3 * kDay);
    CHECK_EQ(at(add.plan(kP + 200)), kP + kDay);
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
            one.give(order, now);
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

    // An `allow` is for what had arrived when it was given: what came in that second had come by
    // then, what comes later waits on.
    World early(many);
    early.book = w.book;
    early.give(allow, a + 22);
    planned = early.plan(now);
    CHECK_EQ(planned.list.members.size(), size_t(33 - 23));
    CHECK_EQ(tagText(planned.list.held), tagText({tags[23], tags[24]}));

    // The answers of a done order count too, and nothing else of it.
    World done(many);
    done.book = w.book;
    refuse.about = "old";
    done.give(refuse, now);
    done.orders.back().done = true;
    planned = done.plan(now);
    CHECK_EQ(planned.list.members.size(), size_t(13));
    CHECK_EQ(planned.about, "");

    // Of two orders that allow one tag the later one counts, with its time.
    Order first, second, third, fourth;
    first.allow = {1, 2};
    second.refuse = {2, 3};
    third.allow = {3};
    fourth.allow = {1};
    const Answers answers = answersOf({{{}, first, false, 10},
                                       {{}, second, true, 20},
                                       {{}, third, false, 30},
                                       {{}, fourth, false, 40}});
    CHECK(answers.allow == (std::map<Tag, int64_t>{{1, 40}, {3, 30}}));
    CHECK(answers.refuse == (std::set<Tag>{2}));
}

// --- undo ----------------------------------------------------------------------------------------

// ben lets erin in and puts carol and dave out; dave had left before. All of it comes twice: with
// the undo before a state has taken any of it in, and after one.
TEST(group_next_undo) {
    // Without the undo carol and dave are out and erin is in.
    CHECK_EQ(names(troubled().plan(kSince + kHour).list.members), "alice ben carl erin frank");

    for (const bool taken : {false, true}) {
        const auto after = [taken](World w, std::vector<std::string> except = {}) {
            return undone(std::move(w), std::move(except), taken);
        };
        // carol is back with her day, her `by` and her key. dave had left himself, erin is out.
        Planned planned = after(troubled());
        CHECK_EQ(names(planned.list.members), "alice ben carl carol frank");
        CHECK_EQ(person(planned.list.members.at("carol")), "50 by alice, key of carol");
        CHECK_EQ(bans(planned.list), "");
        // Whom the owner leaves out stays as ben has made it.
        CHECK_EQ(names(after(troubled(), {"carol"}).list.members), "alice ben carl frank");
        CHECK_EQ(names(after(troubled(), {"erin"}).list.members),
                 "alice ben carl carol erin frank");
        // What ben said before kSince stands. What he said at that second is taken back.
        World edge = story({"tom", "uma"});
        edge.say(Cmd::Remove, "ben", "tom", kSince);
        edge.say(Cmd::Remove, "ben", "uma", kSince);
        edge.book.statements.back().statement.time = kSince * 1000 - 1;
        CHECK_EQ(names(after(std::move(edge)).list.members), "alice ben carl carol dave frank tom");

        // frank, whom alice removes as well.
        World frank = troubled();
        frank.say(Cmd::Remove, "ben", "frank", kSince + 40);
        CHECK_EQ(names(after(frank).list.members), "alice ben carl carol frank");
        frank.say(Cmd::Remove, "alice", "frank", kSince + 50);
        CHECK_EQ(names(after(std::move(frank)).list.members), "alice ben carl carol");

        // gina, whom no state has had. An add of the day of kSince stands when it was said before
        // that second, also one of ben's. That the store knows her, as she has written, makes her
        // no member.
        const auto gina = [&after](const std::string &by, int64_t added) {
            World w = troubled();
            w.known.people["gina"] = {7, "carl", keyOf("gina")};
            w.say(Cmd::Add, by, "gina", added);
            w.say(Cmd::Remove, "ben", "gina", kSince + 60);
            return after(std::move(w)).list.members;
        };
        const std::string joinedThen = std::to_string(kToday + 1);
        CHECK_EQ(person(gina("alice", kSince - 50).at("gina")),
                 joinedThen + " by alice, key of gina");
        CHECK_EQ(person(gina("ben", kSince - 50).at("gina")), joinedThen + " by ben, key of gina");
        CHECK(!gina("ben", kSince + 50).count("gina"));

        // Of the adds since the last word against somebody the earliest says how. Where no state
        // has seen that word, the rules of the list say it: the earliest add that has a say.
        World twice = troubled();
        twice.say(Cmd::Add, "alice", "gina", kP + 200);
        twice.say(Cmd::Remove, "carl", "gina", kP + 300);
        twice.say(Cmd::Add, "carl", "gina", kSince - 50);
        twice.say(Cmd::Remove, "ben", "gina", kSince + 60);
        CHECK_EQ(after(std::move(twice)).list.members.at("gina").by, taken ? "carl" : "alice");
        World two = troubled();
        two.say(Cmd::Remove, "carl", "gina", kP + 300);
        two.say(Cmd::Add, "carl", "gina", kP + 400);
        two.say(Cmd::Add, "alice", "gina", kP + 500);
        two.say(Cmd::Remove, "ben", "gina", kSince + 60);
        CHECK_EQ(after(std::move(two)).list.members.at("gina").by, "carl");

        // hal, whom ben let in and put out again, also when a state had him in between.
        World hal = troubled();
        hal.say(Cmd::Add, "ben", "hal", kSince + 70);
        World had = hal;
        had.advance(had.plan(kSince + 75), kSince + 75);
        for (World w : {hal, had}) {
            w.say(Cmd::Remove, "ben", "hal", kSince + 80);
            CHECK_EQ(names(after(std::move(w)).list.members), "alice ben carl carol frank");
        }

        // ivan, who left after ben had removed him: before a state without him, or after it.
        World ivan = troubled({"ivan"});
        ivan.say(Cmd::Remove, "ben", "ivan", kSince + 90);
        CHECK(after(ivan).list.members.count("ivan"));
        World later = ivan;
        later.advance(later.plan(kSince + 100), kSince + 100);
        ivan.leaves("ivan", kSince + 95);
        CHECK(!after(std::move(ivan)).list.members.count("ivan"));
        CHECK(after(later).list.members.count("ivan"));
        later.leaves("ivan", kSince + 200);
        CHECK(!after(std::move(later)).list.members.count("ivan"));

        // judy, whom ben removes, and carl had removed long before: a state had her, carl removed
        // her, and the next state was made without her.
        const int64_t first = kP - 20 * kDay, then = kP - 10 * kDay;
        const auto gone = [first, then] {
            World w = story({"judy"}, Kind::Private, first);
            w.say(Cmd::Remove, "carl", "judy", then);
            w.current.list.members.erase("judy");
            w.next(kP, 1);
            return w;
        };
        World judy = gone();
        judy.say(Cmd::Remove, "ben", "judy", kSince + 10);
        CHECK(!after(std::move(judy)).list.members.count("judy"));
        // An add in between, which came after that state: carl's removal has no say any more.
        World added = gone();
        added.say(Cmd::Add, "alice", "judy", kP - 5 * kDay, kP + 10);
        added.say(Cmd::Remove, "ben", "judy", kSince + 10);
        CHECK_EQ(person(after(std::move(added)).list.members.at("judy")),
                 std::to_string(kToday - 5) + " by alice, key of judy");
        // A state in between that still had her, although carl's removal had come before it:
        // another computer may have made it without having heard of it. It counts, and she stays
        // out once a state has been made without her. So it is also with a word that had no effect
        // when a state took it in, which no state tells.
        World between = story({"judy"}, Kind::Private, first);
        between.current.list.applied = {between.say(Cmd::Remove, "carl", "judy", then)};
        between.next(kP, 1);
        between.say(Cmd::Remove, "ben", "judy", kSince + 10);
        CHECK_EQ(after(std::move(between)).list.members.count("judy"), size_t(!taken));

        // A ban with a statement goes and kim is back, but for whom the owner leaves out.
        const auto banning = [](std::vector<std::string> admins = {"ben", "carl"}) {
            World w = story({"eve", "kim", "mia", "nia"});
            w.current.list.admins = std::move(admins);
            w.restart();
            return w;
        };
        World kim = banning();
        kim.say(Cmd::Ban, "ben", "kim", kSince + 100);
        planned = after(kim);
        CHECK_EQ(bans(planned.list), "");
        CHECK(planned.list.members.count("kim"));
        planned = after(std::move(kim), {"kim"});
        CHECK_EQ(bans(planned.list), "kim:ben");
        CHECK(!planned.list.members.count("kim"));
        // One that carl has said too stays, and is his.
        World mia = banning();
        mia.say(Cmd::Ban, "ben", "mia", kSince + 110);
        mia.say(Cmd::Ban, "carl", "mia", kSince + 120);
        planned = after(std::move(mia));
        CHECK_EQ(bans(planned.list), "mia:carl");
        CHECK(!planned.list.members.count("mia"));
        // It is the owner's when the owner has said one, else that of the earliest.
        World nia = banning({"ben", "carl", "eve"});
        nia.say(Cmd::Ban, "ben", "nia", kSince + 130);
        nia.say(Cmd::Ban, "carl", "nia", kSince + 141);
        nia.say(Cmd::Ban, "eve", "nia", kSince + 135);
        CHECK_EQ(bans(after(nia).list), "nia:eve");
        nia.say(Cmd::Ban, "alice", "nia", kSince + 150);
        CHECK_EQ(bans(after(std::move(nia)).list), "nia:alice");
        // Only the bans since the last unban count, the owner's among them too.
        World lifted = banning({"ben", "carl", "eve"});
        lifted.say(Cmd::Ban, "alice", "nia", kP + 100);
        lifted.say(Cmd::Unban, "alice", "nia", kP + 200);
        lifted.say(Cmd::Ban, "carl", "nia", kP + 300);
        lifted.say(Cmd::Ban, "eve", "nia", kP + 400);
        lifted.say(Cmd::Ban, "ben", "nia", kSince + 130);
        CHECK_EQ(bans(after(std::move(lifted)).list), "nia:carl");
    }

    // A ban of ben's about which no statement is known stays, unless kSince is more than 28 days
    // before now. One that he said before kSince is known.
    const auto leos = [](int64_t now, std::vector<std::string> except = {}, bool said = false) {
        World w = story();
        w.current.list.banned = std::map<std::string, std::string>{{"leo", "ben"}};
        w.restart();
        if (said)
            w.say(Cmd::Ban, "ben", "leo", kSince - 100);
        w.give(undoing("ben", kSince, std::move(except)));
        return bans(w.plan(now).list);
    };
    CHECK_EQ(leos(kSince + kHour), "leo:ben");
    CHECK_EQ(leos(kSince + 28 * kDay), "leo:ben");
    CHECK_EQ(leos(kSince + 28 * kDay + 1), "");
    CHECK_EQ(leos(kSince + 28 * kDay + 1, {"leo"}), "leo:ben");
    CHECK_EQ(leos(kSince + 29 * kDay, {}, true), "leo:ben");

    // In a private group whoever has no known key comes back without one. An add brings one, and
    // so does the store.
    World keyless = troubled();
    keyless.say(Cmd::Add, "alice", "gina", kP + 200);
    keyless.book.statements.back().statement.key.clear();
    keyless.say(Cmd::Remove, "ben", "gina", kSince + 60);
    CHECK(undone(keyless, {}, true).list.members.at("gina").key.empty());
    keyless.known.people["gina"].key = keyOf("gina");
    CHECK_EQ(person(undone(std::move(keyless), {}, true).list.members.at("gina")),
             std::to_string(kToday) + " by alice, key of gina");

    // A state takes carol's removal in, and then the store loses her key: she comes back all the
    // same, to a private group and to a public one.
    for (const Kind kind : {Kind::Private, Kind::Public}) {
        World w = troubled({}, kind);
        w.advance(w.plan(kSince + kHour), kSince + kHour);
        w.known.people["carol"].key.clear();
        w.give(undoing("ben", kSince));
        const Planned planned = w.plan(kSince + 2 * kHour);
        CHECK_EQ(names(planned.list.members), "alice ben carl carol frank");
        CHECK(planned.list.members.at("carol").key.empty());
    }
}

// The people whom ben let in go, but for the admins: those of the state, or those whom the last
// order makes admins. Who was let in before the day of kSince stays.
TEST(group_next_undo_let_in) {
    World w = story({"pat", "quin", "rob"});
    w.current.list.members["pat"] = {kToday + 1, "ben", keyOf("pat")};
    w.current.list.members["quin"] = {kToday, "ben", keyOf("quin")};
    w.current.list.members["rob"] = {kToday + 1, "ben", keyOf("rob")};
    w.current.list.members["dave"] = {kToday + 1, "alice", keyOf("dave")};
    w.current.list.admins = {"ben", "carl", "pat"};
    w.restart();
    const Planned planned = undone(w);
    CHECK_EQ(names(planned.list.members), "alice ben carl carol dave frank pat quin");
    CHECK_EQ(joined(planned.list.admins), "ben carl pat");
    CHECK_EQ(names(undone(w, {"rob"}).list.members),
             "alice ben carl carol dave frank pat quin rob");

    // Of the orders that make admins the last one counts, and none that is done.
    const auto made = [&w](const std::vector<std::vector<std::string>> &all, bool done = false) {
        World ordered = w;
        for (const auto &admins : all)
            ordered.give(appointing(admins));
        ordered.orders.back().done = done;
        ordered.give(undoing("ben", kSince));
        return names(ordered.plan(kSince + kHour).list.members);
    };
    CHECK_EQ(made({{"rob", "carl"}}), "alice ben carl carol dave frank quin rob");
    CHECK_EQ(made({{"rob"}, {"carl"}}), "alice ben carl carol dave frank quin");
    CHECK_EQ(made({{"rob"}}, true), "alice ben carl carol dave frank pat quin");

    // What one who goes has said as an admin does not count any more.
    World said = w;
    said.say(Cmd::Remove, "pat", "frank", kSince + 5);
    said.give(appointing({"carl"}));
    said.give(undoing("ben", kSince));
    CHECK(said.plan(kSince + kHour).list.members.count("frank"));

    // Who was let in so long ago that ben's word is forgotten goes all the same, and stays when
    // another has let them in too: with that one's entry.
    World forgotten = story();
    forgotten.current.list.members["zed"] = {kToday + 1, "ben", keyOf("zed")};
    forgotten.restart();
    World also = forgotten;
    also.say(Cmd::Add, "carl", "zed", kP - 100);
    CHECK(!undone(std::move(forgotten)).list.members.count("zed"));
    CHECK_EQ(person(undone(std::move(also)).list.members.at("zed")),
             std::to_string(kToday) + " by carl, key of zed");
}

TEST(group_next_undo_left) {
    for (const bool taken : {false, true}) {
        const auto after = [taken](World w) { return undone(std::move(w), {}, taken); };
        // carl removed carol, ben let her in and put her out again: she is out, with a state after
        // carl's word or without one.
        World carol = story();
        carol.say(Cmd::Remove, "carl", "carol", kSince + 5);
        World seen = carol;
        seen.advance(seen.plan(kSince + 8), kSince + 8);
        for (World w : {carol, seen}) {
            w.say(Cmd::Add, "ben", "carol", kSince + 10);
            w.say(Cmd::Remove, "ben", "carol", kSince + 20);
            CHECK(!after(std::move(w)).list.members.count("carol"));
        }

        // ben's own ban of before, then his `unban` and `ban`: his ban stands.
        World kim = story({"kim"});
        kim.say(Cmd::Ban, "ben", "kim", kP + 100);
        kim.advance(kim.plan(kP + 200), kP + 200);
        kim.say(Cmd::Unban, "ben", "kim", kSince + 10);
        kim.say(Cmd::Ban, "ben", "kim", kSince + 20);
        Planned planned = after(std::move(kim));
        CHECK_EQ(bans(planned.list), "kim:ben");
        CHECK(!planned.list.members.count("kim"));

        // An `unban` of ben is undone: carl's ban is back. Also when alice has let dave in again
        // since, for who is banned is no member.
        World dave = story();
        dave.say(Cmd::Ban, "carl", "dave", kP + 100);
        dave.advance(dave.plan(kP + 200), kP + 200);
        dave.say(Cmd::Unban, "ben", "dave", kSince + 10);
        World again = dave;
        again.say(Cmd::Add, "alice", "dave", kSince + 20);
        for (World w : {dave, again}) {
            planned = after(std::move(w));
            CHECK_EQ(bans(planned.list), "dave:carl");
            CHECK(!planned.list.members.count("dave"));
        }

        // ben's own leave stays.
        World left = story();
        left.say(Cmd::Remove, "ben", "carol", kSince + 5);
        left.leaves("ben", kSince + 10);
        CHECK_EQ(names(after(std::move(left)).list.members), "alice carl carol dave frank");

        // A removal by carl that the owner has refused keeps nobody out.
        World refused = troubled();
        Order no;
        no.refuse = {refused.say(Cmd::Remove, "carl", "carol", kSince + 25)};
        refused.give(no);
        CHECK(after(std::move(refused)).list.members.count("carol"));

        // erin, let in by ben and then by carl too: she stays, as carl's.
        World erin = story();
        erin.say(Cmd::Add, "ben", "erin", kSince + 10);
        erin.say(Cmd::Add, "carl", "erin", kSince + 20);
        CHECK_EQ(person(after(std::move(erin)).list.members.at("erin")),
                 std::to_string(kToday + 1) + " by carl, key of erin");
    }

    // An `add` of carl, whom alice is putting out, lets nobody in.
    World out = story();
    out.say(Cmd::Add, "carl", "mallory", kSince + 10);
    out.say(Cmd::Add, "ben", "mallory", kSince + 15);
    out.say(Cmd::Remove, "alice", "carl", kSince + 20);
    const Planned planned = undone(std::move(out));
    CHECK_EQ(names(planned.list.members), "alice ben carol dave frank");

    // A leave is left whatever became of it, also one that is too old to count of somebody who is
    // an admin: fay, whom ben let in and the owner no longer makes an admin, left after dan had
    // added them.
    World fay = story({"fay"});
    fay.current.list.admins = {"ben", "carl", "fay"};
    fay.current.list.members["fay"] = {kToday, "ben", keyOf("fay")};
    fay.restart();
    fay.say(Cmd::Add, "dan", "fay", kP - 31 * kDay);
    fay.leaves("fay", kP - 30 * kDay);
    Order dismissing = undoing("ben", kP - kDay);
    dismissing.admins = std::vector<std::string>{"ben", "carl"};
    fay.give(dismissing);
    CHECK(!fay.plan(kSince + kHour).list.members.count("fay"));

    // What is more than 28 days old by now is left too: a state had it before it grew old. ben and
    // another remove carol at about the same time, and ben is undone 29 days later.
    for (const char *other : {"alice", "carl"}) {
        World old = story();
        old.say(Cmd::Remove, "ben", "carol", kSince + 10);
        old.say(Cmd::Remove, other, "carol", kSince + 20);
        old.advance(old.plan(kSince + kHour), kSince + kHour);
        old.book.states.back().last = kSince + 28 * kDay + 2 * kHour; // said again since
        old.give(undoing("ben", kSince));
        CHECK(!old.plan(kSince + 29 * kDay).list.members.count("carol"));
    }

    // Who had left and is on the list only because of an add of ben's goes with it: dave left, and
    // before a state had taken that in, ben added them again, so they stayed.
    const std::string daveOut = "alice ben carl carol frank",
                      daveIn = "alice ben carl carol dave frank";
    const auto back = [] {
        World w = story();
        w.leaves("dave", kSince + 10);
        w.say(Cmd::Add, "ben", "dave", kSince + 20);
        return w;
    };
    for (const bool taken : {false, true}) {
        const auto after = [taken](World w, std::vector<std::string> except = {}) {
            return names(undone(std::move(w), std::move(except), taken).list.members);
        };
        CHECK_EQ(after(back()), daveOut);
        // ben has dated the add ahead: the leave is said after it, and is still the earlier one.
        World ahead = story();
        ahead.say(Cmd::Add, "ben", "dave", kSince + 3 * kHour - 60, kSince + 10);
        ahead.leaves("dave", kSince + 20);
        CHECK_EQ(after(std::move(ahead)), daveOut);
        // A state had taken the leave in before ben's add.
        World gone = story();
        gone.leaves("dave", kSince + 10);
        gone.advance(gone.plan(kSince + 15), kSince + 15);
        gone.say(Cmd::Add, "ben", "dave", kSince + 20);
        CHECK_EQ(after(std::move(gone)), daveOut);
        // carl has added them after ben, or ben's add is left out of the undo: they stay.
        World carls = back();
        carls.say(Cmd::Add, "carl", "dave", kSince + 30);
        CHECK_EQ(after(std::move(carls)), daveIn);
        CHECK_EQ(after(back(), {"dave"}), daveIn);
        // Who has not left stays, although ben has added them after carl.
        World added = story();
        added.say(Cmd::Add, "carl", "dave", kSince + 10);
        added.say(Cmd::Add, "ben", "dave", kSince + 20);
        CHECK_EQ(after(std::move(added)), daveIn);
    }
    // The admins of the new list stay.
    World boss = back();
    boss.advance(boss.plan(kSince + kHour), kSince + kHour);
    boss.give(appointing({"ben", "carl", "dave"}));
    boss.give(undoing("ben", kSince));
    CHECK_EQ(names(boss.plan(kSince + 2 * kHour).list.members), daveIn);

    // A state that has taken a leave in and still has who left. An add of ben's that is later than
    // the leave is why, and they go. Not when the add is earlier, or when an undo has taken it back
    // already. And the owner stays whatever has been said.
    const auto kept = [](const std::string &who, int64_t added, bool done) {
        World w = story();
        w.current.list.applied = {w.leaves(who, kSince + 10), w.say(Cmd::Add, "ben", who, added)};
        w.next(kSince + 30, 1);
        if (done)
            w.orders.push_back({{(kSince + 40) * 1000, Tag(1000)}, undoing("ben", kSince), true});
        w.give(undoing(done ? "carl" : "ben", kSince));
        return names(w.plan(kSince + 2 * kHour).list.members);
    };
    CHECK_EQ(kept("dave", kSince + 20, false), daveOut);
    CHECK_EQ(kept("dave", kSince + 5, false), daveIn);
    CHECK_EQ(kept("dave", kSince + 20, true), daveIn);
    CHECK_EQ(kept("alice", kSince + 20, false), daveIn);
    // It is an add of ben's that counts for this, no other word of ben's.
    World removed = story();
    removed.current.list.applied = {removed.leaves("dave", kSince + 10),
                                    removed.say(Cmd::Remove, "ben", "dave", kSince + 20)};
    removed.next(kSince + 30, 1);
    removed.give(undoing("ben", kSince));
    CHECK_EQ(names(removed.plan(kSince + 2 * kHour).list.members), daveIn);
}

// ben removed carol and, before a state had taken that in, added her again, so she stayed. Without
// that add the removal is the last word about her again, and she goes. A removal by somebody else
// has lost no force by ben's add: who is on the list against one is there because the owner has
// refused it.
TEST(group_next_undo_removed) {
    const std::string carolOut = "alice ben carl dave frank",
                      carolIn = "alice ben carl carol dave frank";
    for (const bool taken : {false, true}) {
        World w = story();
        w.say(Cmd::Remove, "ben", "carol", kSince - 100);
        w.say(Cmd::Add, "ben", "carol", kSince + 10);
        CHECK_EQ(names(undone(std::move(w), {}, taken).list.members), carolOut);
    }
    // A state between the two: she went then, and ben let her in again.
    World between = story();
    between.say(Cmd::Remove, "ben", "carol", kSince - 100);
    between.advance(between.plan(kSince), kSince);
    CHECK(!between.current.list.members.count("carol"));
    between.say(Cmd::Add, "ben", "carol", kSince + 10);
    CHECK_EQ(names(undone(std::move(between), {}, true).list.members), carolOut);

    // carl's removal, which the owner has refused: on the computer that refused it, and on the
    // other one of the owner, where it looks done as its tag is in `applied`.
    World here = story();
    Order no;
    no.refuse = {here.say(Cmd::Remove, "carl", "carol", kSince - 100)};
    here.give(no);
    here.say(Cmd::Add, "ben", "carol", kSince + 10);
    CHECK_EQ(names(undone(std::move(here), {}, true).list.members), carolIn);
    World there = story();
    there.current.list.applied = {there.say(Cmd::Remove, "carl", "carol", kSince - 100)};
    there.next(kSince, 1);
    there.say(Cmd::Add, "ben", "carol", kSince + 10);
    CHECK_EQ(names(undone(std::move(there), {}, true).list.members), carolIn);

    // Two undos, one after the other, where carl has added her too. At the undo of ben carl's add
    // is the last word about her. The one of carl finds ben's removal behind it, and ben's add
    // counts as taken back, although an earlier undo took it.
    World two = story();
    two.say(Cmd::Remove, "ben", "carol", kSince - 100);
    two.say(Cmd::Add, "ben", "carol", kSince + 10);
    two.say(Cmd::Add, "carl", "carol", kSince + 20);
    two.advance(two.plan(kSince + kHour), kSince + kHour);
    two.give(undoing("ben", kSince));
    two.advance(two.plan(kSince + 2 * kHour), kSince + 2 * kHour);
    CHECK(two.current.list.members.count("carol"));
    two.give(undoing("carl", kSince));
    CHECK_EQ(names(two.plan(kSince + 3 * kHour).list.members), carolOut);

    // Nor need the undo that looks at somebody take an add back. dave left, ben added them again,
    // and carl removed them, but the owner put carl out before a state had taken any of it in. The
    // undo of carl takes the removal back, and dave has left.
    World late = story();
    late.leaves("dave", kSince + 10);
    late.say(Cmd::Add, "ben", "dave", kSince + 20);
    late.say(Cmd::Remove, "carl", "dave", kSince + 30);
    late.say(Cmd::Remove, "alice", "carl", kSince + 40);
    late.advance(late.plan(kSince + kHour), kSince + kHour);
    late.give(undoing("ben", kSince));
    late.advance(late.plan(kSince + 2 * kHour), kSince + 2 * kHour);
    CHECK(late.current.list.members.count("dave"));
    late.give(undoing("carl", kSince));
    CHECK_EQ(names(late.plan(kSince + 3 * kHour).list.members), "alice ben carol frank");
}

// The words of an admin whom the owner puts out are ignored, and they stay so in the settle() of
// the rest: an undo that takes nothing of theirs back changes nothing about them.
TEST(group_next_undo_putting_out) {
    World w = story();
    w.say(Cmd::Add, "alice", "gina", kSince + 10);
    w.say(Cmd::Remove, "carl", "gina", kSince + 20);
    w.say(Cmd::Remove, "alice", "carl", kSince + 30);
    const std::string all = "alice ben carol dave frank gina";
    CHECK_EQ(names(w.plan(kSince + kHour).list.members), all);
    CHECK_EQ(names(undone(w).list.members), all); // ben has said nothing
    w.orders.push_back({{(kP - 100) * 1000, Tag(1000)}, undoing("ben", kP - kDay), true});
    CHECK_EQ(names(w.plan(kSince + kHour).list.members), all); // also with an undo that is done
}

// An `unban` of an admin has no say after a ban by the owner.
TEST(group_next_undo_owners_ban) {
    // The list has alice's ban of mal, whose statement may be forgotten. dan, an admin of before,
    // has said `unban`, ben says it too, and ben is undone.
    for (const bool known : {false, true}) {
        World w = story();
        w.current.list.banned = std::map<std::string, std::string>{{"mal", "alice"}};
        w.restart();
        if (known)
            w.say(Cmd::Ban, "alice", "mal", kP - 100);
        w.say(Cmd::Unban, "dan", "mal", kP + 100);
        w.say(Cmd::Unban, "ben", "mal", kSince + 10);
        CHECK_EQ(bans(undone(std::move(w)).list), "mal:alice");
    }

    // The list still names carl, as alice's ban came after the state: dan's `unban` ends neither.
    World late = story();
    late.current.list.banned = std::map<std::string, std::string>{{"oz", "carl"}};
    late.restart();
    late.say(Cmd::Ban, "carl", "oz", kP - 3000);
    late.say(Cmd::Ban, "alice", "oz", kP - 2000, kP + 50);
    late.say(Cmd::Unban, "dan", "oz", kP - 1000);
    late.say(Cmd::Unban, "ben", "oz", kSince + 10);
    CHECK_EQ(bans(undone(std::move(late)).list), "oz:alice");

    // A forgotten ban of alice's stays hers when an admin has banned them since.
    World again = story();
    again.current.list.banned = std::map<std::string, std::string>{{"mal", "alice"}};
    again.restart();
    again.say(Cmd::Ban, "carl", "mal", kP - 100);
    again.say(Cmd::Unban, "ben", "mal", kSince + 10);
    CHECK_EQ(bans(undone(std::move(again)).list), "mal:alice");

    // Without a ban of alice's the `unban` of an admin lifts it, and hers lifts her own.
    World theirs = story();
    theirs.current.list.banned = std::map<std::string, std::string>{{"pat", "carl"}};
    theirs.restart();
    theirs.say(Cmd::Unban, "dan", "pat", kP + 100);
    theirs.say(Cmd::Unban, "ben", "pat", kSince + 10);
    CHECK_EQ(bans(undone(std::move(theirs)).list), "");
    World hers = story();
    hers.current.list.banned = std::map<std::string, std::string>{{"mal", "carl"}};
    hers.restart();
    hers.current.list.applied = {hers.say(Cmd::Ban, "alice", "mal", kP - 3000),
                                 hers.say(Cmd::Unban, "alice", "mal", kP - 2000)};
    hers.update();
    hers.say(Cmd::Ban, "ben", "mal", kSince + 10);
    CHECK_EQ(bans(undone(std::move(hers)).list), "");
}

// What the owner has refused is not left, whatever its fate is now.
TEST(group_next_undo_refused) {
    // carl's removal of gina is refused. Also once carl is dismissed it keeps nobody out.
    const auto gina = [](bool dismissed) {
        World w = story();
        w.say(Cmd::Add, "alice", "gina", kSince + 5);
        w.say(Cmd::Remove, "ben", "gina", kSince + 7);
        Order no;
        no.refuse = {w.say(Cmd::Remove, "carl", "gina", kSince + 10)};
        w.give(no);
        w.advance(w.plan(kSince + kHour), kSince + kHour);
        if (dismissed) {
            w.give(appointing({"ben"}));
            w.advance(w.plan(kSince + 2 * kHour), kSince + 2 * kHour);
        }
        w.give(undoing("ben", kSince));
        return w.plan(kSince + 3 * kHour).list.members.count("gina") != 0;
    };
    CHECK(gina(false));
    CHECK(gina(true));

    // The state that refused it has it in `applied`, so it is done now, and carl is an admin still.
    World w = story();
    w.say(Cmd::Add, "ben", "gina", kSince + 5);
    w.say(Cmd::Add, "alice", "gina", kSince + 8);
    Order no;
    no.refuse = {w.say(Cmd::Remove, "carl", "gina", kSince + 10)};
    w.give(no);
    w.advance(w.plan(kSince + kHour), kSince + kHour);
    w.give(undoing("ben", kSince));
    const Planned planned = w.plan(kSince + 2 * kHour);
    CHECK(planned.list.members.count("gina"));
    CHECK_EQ(person(planned.list.members.at("gina")),
             std::to_string(kToday + 1) + " by alice, key of gina");

    // Nor does a ban that the owner has refused ban anybody.
    World kim = story();
    Order refused;
    refused.refuse = {kim.say(Cmd::Ban, "carl", "kim", kP + 100)};
    kim.give(refused);
    kim.advance(kim.plan(kP + kHour), kP + kHour);
    kim.give(appointing({"ben"}));
    kim.advance(kim.plan(kP + 2 * kHour), kP + 2 * kHour);
    kim.say(Cmd::Unban, "ben", "kim", kSince + 10);
    kim.give(undoing("ben", kSince));
    CHECK_EQ(bans(kim.plan(kSince + kHour).list), "");
}

TEST(group_next_undo_stranger) {
    // mallory left 40 days before and the leave is forgotten. ben bans them, and the undo lifts
    // the ban: they stay out.
    for (const bool taken : {false, true}) {
        World w = story({"mallory"}, Kind::Private, kP - 50 * kDay);
        w.current.list.members.erase("mallory");
        w.next(kP - 40 * kDay, 1);
        w.next(kP, 1);
        w.say(Cmd::Ban, "ben", "mallory", kSince + 10);
        const Planned planned = undone(std::move(w), {}, taken);
        CHECK_EQ(bans(planned.list), "");
        CHECK(!planned.list.members.count("mallory"));
    }

    // What ben said up to 3 hours after the first state without oz may still be why oz is out, for
    // clocks that go wrong. What he said later is not.
    const auto back = [](int64_t after, int64_t saidAgain = kP, bool more = false) {
        World w = story({"oz"}, Kind::Private, kP - kDay);
        w.current.list.members.erase("oz");
        w.next(kP, 1);
        w.book.states.back().last = saidAgain;
        if (more)
            w.next(kP + 10 * kHour, 1);
        w.say(Cmd::Remove, "ben", "oz", kP + after);
        w.give(undoing("ben", kP - kDay));
        return w.plan(kSince + kHour).list.members.count("oz") != 0;
    };
    CHECK(back(3 * kHour));
    CHECK(!back(3 * kHour + 1));
    CHECK(!back(3 * kHour + 1, kP + kDay)); // the first P of that state counts
    CHECK(!back(3 * kHour + 1, kP, true));  // and the first of the states without oz

    // Only a removal or a ban of theirs that is taken back may be why: not an add of ben's, and not
    // what he said about another.
    World added = story({"oz"}, Kind::Private, kP - kDay);
    added.current.list.members.erase("oz");
    added.next(kP, 1);
    added.say(Cmd::Add, "ben", "oz", kP - 200);
    added.say(Cmd::Remove, "ben", "yan", kP - 100);
    added.give(undoing("ben", kP - kDay));
    CHECK(!added.plan(kSince + kHour).list.members.count("oz"));
}

TEST(group_next_undo_race) {
    // ben's removal is of the second before the P of a state that still had carol, and it arrived
    // after it: the next state takes it in, and the undo brings her back.
    World w = story();
    w.say(Cmd::Remove, "ben", "carol", kP - 1, kP + 5);
    w.advance(w.plan(kP + kHour), kP + kHour);
    CHECK(!w.current.list.members.count("carol"));
    w.give(undoing("ben", kP - kDay));
    CHECK(w.plan(kP + 2 * kHour).list.members.count("carol"));

    // What others have said against her counts also when it arrived before the first P of the state
    // that had her: another computer of the owner may have made it without having heard of it.
    const auto carls = [](int64_t arrived, int64_t saidAgain = kP, bool copy = false) {
        World w = story();
        w.say(Cmd::Remove, "carl", "carol", kP - 1, arrived);
        if (copy) { // it came again, and arrived when its first copy did
            SeenStatement again = w.book.statements.back();
            again.statement.arrived = kP - 5;
            w.book.statements.push_back(again);
        }
        w.book.states.front().last = saidAgain;
        w.say(Cmd::Remove, "ben", "carol", kP + 10);
        w.advance(w.plan(saidAgain + kHour), saidAgain + kHour);
        w.give(undoing("ben", kP - kDay));
        return w.plan(saidAgain + 2 * kHour).list.members.count("carol") != 0;
    };
    CHECK(!carls(kP + 5));
    CHECK(!carls(kP));
    CHECK(!carls(kP - 1));
    CHECK(!carls(kP + 5 * kDay, kP + 14 * kDay));
    CHECK(!carls(kP + 5, kP, true));
    // What came after that state says nothing about what its maker had heard. carl has added her
    // again since: the removal still counts as unheard, and she comes back with that add.
    World since = story();
    since.say(Cmd::Remove, "carl", "carol", kP - 1);
    since.say(Cmd::Add, "carl", "carol", kP + 5);
    since.say(Cmd::Remove, "ben", "carol", kP + 10);
    since.advance(since.plan(kP + kHour), kP + kHour);
    since.give(undoing("ben", kP - kDay));
    CHECK_EQ(person(since.plan(kP + 2 * kHour).list.members.at("carol")),
             std::to_string(kToday) + " by carl, key of carol");

    // So it is with a leave of theirs from before that state.
    World left = story({"pat"}, Kind::Private, kP - kDay);
    left.leaves("pat", kP - 2 * kDay);
    left.say(Cmd::Remove, "ben", "pat", kP - kDay + 100);
    left.current.list.members.erase("pat");
    left.next(kP, 1);
    left.give(undoing("ben", kP - kDay));
    CHECK(!left.plan(kSince + kHour).list.members.count("pat"));

    // Unless an add came after it, before that state: then its maker knew what had come, and who
    // comes back has the old entry. Of what came twice the first arrival counts.
    World again = story({"pat"}, Kind::Private, kP - kDay);
    again.current.list.applied = {again.leaves("pat", kP - 3 * kDay),
                                  again.say(Cmd::Add, "carl", "pat", kP - 2 * kDay)};
    SeenStatement copy = again.book.statements.back();
    copy.statement.arrived = kP - 100;
    again.book.statements.push_back(copy);
    again.say(Cmd::Remove, "ben", "pat", kP - kDay + 100);
    again.current.list.members.erase("pat");
    again.next(kP, 1);
    again.give(undoing("ben", kP - kDay));
    CHECK_EQ(person(again.plan(kSince + kHour).list.members.at("pat")), "100 by alice, key of pat");

    // An `unban` says nothing about that. Behind one the `add` shows that the maker had heard, so
    // it does not count a second time and pat stays out.
    World back = story({"pat"});
    back.current.list.applied = {back.say(Cmd::Add, "carl", "pat", kP - 2 * kDay),
                                 back.say(Cmd::Unban, "carl", "pat", kP - kDay)};
    back.restart();
    back.current.list.members.erase("pat"); // the owner has taken them out
    back.next(kP + 200, 1);
    back.say(Cmd::Ban, "ben", "pat", kSince + 10);
    back.give(undoing("ben", kP - kDay));
    CHECK(!back.plan(kSince + kHour).list.members.count("pat"));
}

// Where another computer of the owner has undone more already, an older word of ben's bans nobody
// again and lets nobody in again: an undo takes back and does nothing a second time.
TEST(group_next_undo_after_undo) {
    // ben banned dave and let erin in before kSince, and said both again after it. A state has had
    // all of it, and an undo that reached back further has taken it back: dave is in, erin is not.
    World w = story();
    w.current.list.applied = {
        w.say(Cmd::Ban, "ben", "dave", kSince - 100), w.say(Cmd::Add, "ben", "erin", kSince - 100),
        w.say(Cmd::Ban, "ben", "dave", kSince + 100), w.say(Cmd::Add, "ben", "erin", kSince + 100)};
    w.next(kSince + 200, 1);
    Planned planned = undone(w);
    CHECK_EQ(names(planned.list.members), "alice ben carl carol dave frank");
    CHECK_EQ(bans(planned.list), "");

    // Where the state bans dave by ben, the ban of before kSince stays.
    World banned = w;
    banned.current.list.members.erase("dave");
    (*banned.current.list.banned)["dave"] = "ben";
    banned.update();
    planned = undone(banned);
    CHECK_EQ(bans(planned.list), "dave:ben");
    CHECK_EQ(names(planned.list.members), "alice ben carl carol frank");

    // ben's unban after kSince of gina, whom carl had banned, is taken back: carl's ban is there
    // again, although the state had none.
    World lifted = story();
    lifted.current.list.applied = {lifted.say(Cmd::Ban, "carl", "gina", kSince - 100),
                                   lifted.say(Cmd::Unban, "ben", "gina", kSince + 100)};
    lifted.next(kSince + 200, 1);
    CHECK_EQ(bans(undone(lifted).list), "gina:carl");
}

// alice removes carol, or carol leaves. Ten days later ben says that he removes her, with a time
// before that, which has no effect. When the word because of which she went is more than 35 days
// old the store forgets it, but not ben's, which came later. The undo of ben must not take his
// word for the reason why she is out.
TEST(group_next_undo_long_gone) {
    for (const bool leaves : {false, true})
        for (const int64_t days : {12, 34, 36, 44}) {
            World w = story();
            if (leaves)
                w.leaves("carol", kP + 100);
            else
                w.say(Cmd::Remove, "alice", "carol", kP + 100);
            w.advance(w.plan(kP + 200), kP + 200);
            const int64_t later = kP + 10 * kDay, now = kP + days * kDay;
            w.say(Cmd::Remove, "ben", "carol", kP + 150, later);
            w.advance(w.plan(later + 100), later + 100);
            w.advance(w.plan(now), now);
            forget(w, now);
            w.give(undoing("ben", kP + 150), now + kHour);
            CHECK(!w.plan(now + kHour).list.members.count("carol"));
        }

    // Who was put out by ben's word alone comes back, up to 35 days after they went: until the last
    // P of the newest state, which may have been said again since it was made.
    const auto bens = [](int64_t after, int64_t again = 0) {
        World w = story();
        w.say(Cmd::Remove, "ben", "carol", kP + 100);
        w.advance(w.plan(kP + 200), kP + 200);
        const int64_t made = kP + 200 + after, now = made + again + kHour;
        w.advance(w.plan(made), made);
        w.book.states.back().last = made + again;
        w.give(undoing("ben", kP + 100), now);
        return w.plan(now).list.members.count("carol") != 0;
    };
    CHECK(bens(34 * kDay));
    CHECK(bens(35 * kDay));
    CHECK(!bens(35 * kDay + 1));
    CHECK(!bens(34 * kDay, kDay + 1));
}

// An add or an unban from longer ago than the store keeps statements lets nobody in: the word that
// has taken its force is forgotten sooner, when the add has come later than that word.
TEST(group_next_undo_old_word) {
    // ben's add of carol, which he says is from before alice's removal of her, comes ten days after
    // it and has no effect. On `day` ben removes carol, and is undone.
    for (const int64_t day : {34, 36, 37, 44}) {
        World w = story();
        w.say(Cmd::Remove, "alice", "carol", kP + 100);
        w.advance(w.plan(kP + 200), kP + 200);
        w.say(Cmd::Add, "ben", "carol", kP + 50, kP + 10 * kDay);
        const int64_t now = kP + day * kDay;
        w.say(Cmd::Remove, "ben", "carol", now - 100);
        w.advance(w.plan(now), now);
        forget(w, now);
        w.give(undoing("ben", now - 100), now + kHour);
        CHECK(!w.plan(now + kHour).list.members.count("carol"));
    }

    // gina, whom no state has had: ben lets her in and alice removes her before a state is made.
    World g = story();
    g.say(Cmd::Add, "ben", "gina", kP + 50);
    g.say(Cmd::Remove, "alice", "gina", kP + 100);
    g.advance(g.plan(kP + 200), kP + 200);
    g.say(Cmd::Add, "ben", "gina", kP + 60, kP + 10 * kDay);
    int64_t now = kP + 37 * kDay;
    g.say(Cmd::Remove, "ben", "gina", now - 100);
    g.advance(g.plan(now), now);
    forget(g, now);
    g.give(undoing("ben", now - 100), now + kHour);
    CHECK(!g.plan(now + kHour).list.members.count("gina"));

    // So it is with an unban of hal, whom carl has banned.
    World h = story();
    h.say(Cmd::Ban, "carl", "hal", kP + 100);
    h.advance(h.plan(kP + 200), kP + 200);
    h.say(Cmd::Unban, "ben", "hal", kP + 50, kP + 10 * kDay);
    h.say(Cmd::Ban, "ben", "hal", now - 100);
    h.advance(h.plan(now), now);
    forget(h, now);
    h.give(undoing("ben", now - 100), now + kHour);
    CHECK_EQ(bans(h.plan(now + kHour).list), "hal:carl");

    // carl lets carol in again 40 days after she went, and ben removes her before a state is made:
    // carl's add is new, and she comes back.
    World again = story();
    again.say(Cmd::Remove, "ben", "carol", kP + 100);
    again.advance(again.plan(kP + 200), kP + 200);
    now = kP + 40 * kDay;
    again.say(Cmd::Add, "carl", "carol", now - 200);
    again.say(Cmd::Remove, "ben", "carol", now - 100);
    again.advance(again.plan(now), now);
    forget(again, now);
    again.give(undoing("ben", now - 150), now + kHour);
    CHECK(again.plan(now + kHour).list.members.count("carol"));

    // To the second: carl's add of gina and ben's removal of her are taken in together. The undo of
    // ben lets her in by that add while it is no more than 35 days before the last P.
    const auto gina = [](int64_t after) {
        World w = story();
        w.say(Cmd::Add, "carl", "gina", kP + 100);
        w.say(Cmd::Remove, "ben", "gina", kP + 110);
        w.advance(w.plan(kP + 200), kP + 200);
        const int64_t made = kP + 100 + after;
        w.advance(w.plan(made), made);
        w.give(undoing("ben", kP + 105), made + kHour);
        return w.plan(made + kHour).list.members.count("gina") != 0;
    };
    CHECK(gina(35 * kDay));
    CHECK(!gina(35 * kDay + 1));

    // A word against somebody stays left however old it is, while it is known. alice's removal of
    // carol came late, and is kept when it is 36 days old.
    World late = story();
    late.say(Cmd::Remove, "alice", "carol", kP + 100, kP + 2 * kDay);
    late.say(Cmd::Remove, "ben", "carol", kP + 200, kP + 2 * kDay);
    late.advance(late.plan(kP + 2 * kDay + 100), kP + 2 * kDay + 100);
    now = kP + 36 * kDay;
    late.advance(late.plan(now), now);
    forget(late, now);
    late.give(undoing("ben", kP + 150), now + kHour);
    CHECK(!late.plan(now + kHour).list.members.count("carol"));
}

TEST(group_next_undo_late) {
    World w = story();
    w.give(undoing("ben", kSince));
    const int64_t done = kSince + kHour;
    w.advance(w.plan(done), done);

    // A removal from before the undo arrives after its state: everybody stays, and its tag goes
    // into a state a day later.
    World late = w;
    const Tag tag = late.say(Cmd::Remove, "ben", "carol", kSince + 100, done + 500);
    Planned planned = late.plan(done + kHour);
    CHECK(planned.list.members.count("carol"));
    CHECK(std::count(planned.list.applied.begin(), planned.list.applied.end(), tag));
    CHECK_EQ(at(planned), done + 500 + kDay);
    late.advance(planned, at(planned));
    planned = late.plan(done + 2 * kDay);
    CHECK(planned.list.members.count("carol"));
    CHECK_EQ(at(planned), -1);

    // Up to the second of the undo what ben says is taken back; after it, it counts.
    World edge = w;
    edge.say(Cmd::Remove, "ben", "carol", done, done + 500);
    edge.say(Cmd::Add, "ben", "erin", done - 50, done + 500);
    CHECK_EQ(names(edge.plan(done + kHour).list.members), "alice ben carl carol dave frank");
    edge.say(Cmd::Remove, "ben", "dave", done + 1, done + 500);
    planned = edge.plan(done + kHour);
    CHECK_EQ(names(planned.list.members), "alice ben carl carol frank");
    CHECK_EQ(at(planned), done + 500 + 60);

    // Whom ben lets in: the undo that is done reaches the day of its own time, none after it. carl
    // removes xavier, and an undo of carl brings them back, but for ben's of that day.
    const auto xavier = [done](int64_t day, std::vector<std::string> except = {}) {
        World w = story();
        w.give(undoing("ben", kSince, std::move(except)));
        w.advance(w.plan(done), done);
        w.current.list.members["xavier"] = {int(day), "ben", keyOf("xavier")};
        w.next(done + kDay, 1);
        w.say(Cmd::Remove, "carl", "xavier", done + kDay + 10);
        w.advance(w.plan(done + kDay + kHour), done + kDay + kHour);
        w.give(undoing("carl", done + kDay));
        return w.plan(done + kDay + 2 * kHour).list.members.count("xavier") != 0;
    };
    CHECK(!xavier(done / kDay));
    CHECK(xavier(done / kDay + 1));
    CHECK(xavier(done / kDay, {"xavier"}));

    // Only the undos that are not done say who is looked at. ben's has brought oz back, and carl
    // has removed them since, in words that are forgotten: an undo of carl from later leaves them
    // out.
    World again = story({"oz"}, Kind::Private, kP - 2 * kDay);
    const Member oz = again.current.list.members.at("oz");
    again.say(Cmd::Remove, "ben", "oz", kP - kDay);
    again.current.list.members.erase("oz");
    again.next(kP - kDay + 100, 1);
    again.current.list.members["oz"] = oz;
    again.next(kP - 100, 1);
    again.current.list.members.erase("oz");
    again.next(kP, 1);
    again.orders.push_back({{(kP - 100) * 1000, Tag(1000)}, undoing("ben", kP - 2 * kDay), true});
    again.give(undoing("carl", kP + 100));
    CHECK(!again.plan(kSince + kHour).list.members.count("oz"));

    // And what is done takes nobody off the list any more, also not on the day of its own time.
    World yan = story();
    yan.current.list.members["yan"] = {kToday, "ben", keyOf("yan")};
    yan.restart();
    yan.orders.push_back({{(kP - 100) * 1000, Tag(1000)}, undoing("ben", kP - 2 * kDay), true});
    yan.give(undoing("carl", kP));
    CHECK(yan.plan(kSince + kHour).list.members.count("yan"));
}

// The undo of the other admin hands the ban on, a late word, and the other cases of bans.
TEST(group_next_undo_bans) {
    const auto banning = [](std::vector<std::string> admins = {"ben", "carl"}) {
        World w = story({"eve", "kim", "mia", "oz"});
        w.current.list.admins = std::move(admins);
        w.restart();
        return w;
    };
    // Both have banned mia, ben first: both undos lift it, whichever is carried out first.
    for (const bool taken : {false, true}) {
        for (const auto &[first, second] :
             {std::pair<const char *, const char *>{"ben", "carl"}, {"carl", "ben"}}) {
            World w = banning();
            w.say(Cmd::Ban, "ben", "mia", kSince + 110);
            w.say(Cmd::Ban, "carl", "mia", kSince + 120);
            if (taken)
                w.advance(w.plan(kSince + kHour), kSince + kHour);
            w.give(undoing(first, kSince));
            w.give(undoing(second, kSince));
            const Planned planned = w.plan(kSince + 2 * kHour);
            CHECK_EQ(bans(planned.list), "");
            CHECK(planned.list.members.count("mia"));
        }
        // The ban of one who comes back goes; that of another stays, whose undo is not given.
        World w = banning();
        w.say(Cmd::Remove, "ben", "kim", kSince + 10);
        w.say(Cmd::Ban, "carl", "kim", kSince + 20);
        Planned planned = undone(w, {}, taken);
        CHECK_EQ(bans(planned.list), "kim:carl");
        CHECK(!planned.list.members.count("kim"));
        w.give(undoing("carl", kSince));
        planned = undone(std::move(w), {}, taken);
        CHECK_EQ(bans(planned.list), "");
        CHECK(planned.list.members.count("kim"));
    }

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
    const auto oz = [&](bool unbanned, bool taken) {
        World w = banning();
        w.current.list.members.erase("oz");
        w.current.list.banned = std::map<std::string, std::string>{{"oz", "ben"}};
        w.update();
        w.say(Cmd::Ban, "carl", "oz", kP - 1000);
        if (unbanned)
            w.say(Cmd::Unban, "alice", "oz", kP - 900);
        w.say(Cmd::Ban, "ben", "oz", kSince + 10);
        return bans(undone(std::move(w), {}, taken).list);
    };
    for (const bool taken : {false, true}) {
        CHECK_EQ(oz(false, taken), "oz:carl");
        CHECK_EQ(oz(true, taken), "");
    }

    // ben's ban of which no statement is known: a ban or an unban of carl's that another undo
    // takes back leads to it, and the except of ben's undo keeps it.
    const auto leo = [&](std::vector<std::string> except) {
        World w = banning();
        w.current.list.banned = std::map<std::string, std::string>{{"leo", "ben"}};
        w.update();
        w.say(Cmd::Ban, "carl", "leo", kSince + 10);
        w.give(undoing("carl", kSince));
        w.give(undoing("ben", kSince, std::move(except)));
        return bans(w.plan(kSince + kHour).list);
    };
    CHECK_EQ(leo({}), "");
    CHECK_EQ(leo({"leo"}), "leo:ben");

    // The undo of the other admin hands the ban on: it is not lifted then. eve's ban is older
    // than the last state that had kim.
    for (const bool taken : {false, true}) {
        World w = story({"eve", "kim"}, Kind::Private, kP - 5 * kDay);
        w.current.list.admins = {"ben", "carl", "eve"};
        w.current.list.members.erase("kim");
        w.current.list.banned = std::map<std::string, std::string>{{"kim", "carl"}};
        w.next(kP, 1);
        w.say(Cmd::Ban, "eve", "kim", kP - 10 * kDay);
        w.say(Cmd::Ban, "carl", "kim", kSince + 10);
        w.say(Cmd::Remove, "ben", "kim", kSince + 20);
        if (taken)
            w.advance(w.plan(kSince + kHour), kSince + kHour);
        w.give(undoing("ben", kSince));
        w.give(undoing("carl", kSince));
        const Planned planned = w.plan(kSince + 2 * kHour);
        CHECK(!planned.list.members.count("kim"));
        CHECK_EQ(bans(planned.list), "kim:eve");
    }

    // The owner's ban, whose statement is not known any more, keeps them out.
    World pia = banning();
    pia.current.list.members.erase("kim");
    pia.current.list.banned = std::map<std::string, std::string>{{"kim", "alice"}};
    pia.update();
    pia.say(Cmd::Remove, "ben", "kim", kSince + 10);
    const Planned planned = undone(std::move(pia));
    CHECK(!planned.list.members.count("kim"));
    CHECK_EQ(bans(planned.list), "kim:alice");

    // Nobody bans the owner, also not with the word of an admin of before.
    World owner = banning();
    owner.say(Cmd::Ban, "dan", "alice", kP + 100);
    owner.say(Cmd::Unban, "ben", "alice", kSince + 10);
    const Planned kept = undone(std::move(owner));
    CHECK_EQ(bans(kept.list), "");
    CHECK(kept.list.members.count("alice"));

    // Since more than 28 days: a ban of ben's of which nothing is known goes, but for the except,
    // also where carl has said it too.
    const auto ned = [&](std::vector<std::string> except) {
        World w = banning();
        w.current.list.banned = std::map<std::string, std::string>{{"ned", "ben"}};
        w.update();
        w.say(Cmd::Ban, "carl", "ned", kP - 100);
        w.give(undoing("ben", kSince - 30 * kDay, std::move(except)));
        return bans(w.plan(kSince + kHour).list);
    };
    CHECK_EQ(ned({}), "ned:carl");
    CHECK_EQ(ned({"ned"}), "ned:ben");
    // Of two bans of ben's in the list, the one that is known, said before that second, stays. The
    // one of which no ban is known goes, also where an older removal of theirs is.
    World known = banning();
    known.current.list.banned = std::map<std::string, std::string>{{"leo", "ben"}, {"ned", "ben"}};
    known.update();
    known.say(Cmd::Ban, "ben", "ned", kSince - 31 * kDay);
    known.say(Cmd::Remove, "ben", "leo", kSince - 31 * kDay);
    known.give(undoing("ben", kSince - 30 * kDay));
    CHECK_EQ(bans(known.plan(kSince + kHour).list), "ned:ben");

    // Only a `ban` or an `unban` that is taken back says anything about a ban.
    World removed = banning();
    removed.current.list.banned = std::map<std::string, std::string>{{"leo", "ben"}};
    removed.update();
    removed.say(Cmd::Remove, "ben", "leo", kSince + 10);
    CHECK_EQ(bans(undone(std::move(removed)).list), "leo:ben");
}

// 500 bans at most: one that finds no room only puts out. Those that are lifted go first.
TEST(group_next_undo_banned_full) {
    const auto full = [](size_t others) {
        World w = story({"kim"});
        auto &banned = w.current.list.banned.emplace();
        for (size_t i = 0; i < others; ++i)
            banned["x" + std::to_string(1000 + i)] = "carl";
        w.restart();
        w.say(Cmd::Ban, "carl", "kim", kP + 100);
        w.current.list.applied = {w.book.statements.back().statement.tag};
        w.update();
        w.say(Cmd::Unban, "ben", "kim", kSince + 10);
        return w;
    };
    Planned planned = undone(full(499));
    CHECK_EQ(planned.list.banned->size(), size_t(500));
    CHECK(planned.list.banned->count("kim") && !planned.list.members.count("kim"));
    planned = undone(full(500));
    CHECK_EQ(planned.list.banned->size(), size_t(500));
    CHECK(!planned.list.banned->count("kim") && !planned.list.members.count("kim"));

    // lee's ban, which is ben's, goes and makes room for kim's.
    World w = full(499);
    (*w.current.list.banned)["lee"] = "ben";
    w.update();
    w.say(Cmd::Ban, "ben", "lee", kSince + 20);
    planned = undone(std::move(w));
    CHECK_EQ(planned.list.banned->size(), size_t(500));
    CHECK(planned.list.banned->count("kim") && !planned.list.banned->count("lee"));

    // With the list full a ban still changes hands: carl has banned lee too.
    World kept = full(499);
    (*kept.current.list.banned)["lee"] = "ben";
    kept.update();
    kept.say(Cmd::Ban, "carl", "lee", kP - 100);
    kept.say(Cmd::Ban, "ben", "lee", kSince + 20);
    CHECK_EQ(undone(std::move(kept)).list.banned->at("lee"), "carl");
}

TEST(group_next_undo_waiting) {
    const auto name = [](int i) {
        return std::string("m") + (i < 10 ? "0" : "") + std::to_string(i);
    };
    std::vector<std::string> many;
    for (int i = 0; i < 30; ++i)
        many.push_back(name(i));
    for (const bool taken : {false, true}) {
        World w(many);
        w.current.list.limits.add = 0;
        w.update();
        std::vector<Tag> tags;
        for (int i = 0; i < 25; ++i)
            tags.push_back(w.say(Cmd::Remove, "ben", name(i), kSince + i));
        const Tag carls = w.say(Cmd::Add, "carl", "zed", kSince + 40);
        CHECK_EQ(w.plan(kSince + kHour).list.held.size(), size_t(6));
        // What a state holds about whom the owner leaves out waits on. Where no state holds it yet,
        // the others take no place any more: it is within the limit and counts.
        const Planned spared = undone(w, {name(24)}, taken);
        CHECK_EQ(tagText(spared.list.held),
                 taken ? std::to_string(tags[24]) + " " + std::to_string(carls)
                       : std::to_string(carls));
        CHECK_EQ(spared.list.members.count(name(24)), size_t(taken ? 1 : 0));
        const Planned planned = undone(std::move(w), {}, taken);
        CHECK_EQ(planned.list.members.size(), size_t(33));
        CHECK_EQ(tagText(planned.list.held), std::to_string(carls));
        // What waited is refused: its tags are in `applied`.
        for (size_t i = 20; i < 25; ++i)
            CHECK(std::count(planned.list.applied.begin(), planned.list.applied.end(), tags[i]));
    }
    // What waits in the settle() of what is not taken back is held, also where the whole book would
    // count it: without the six whom ben let in, carl may put out five only.
    World w = story({"p1", "p2", "p3", "p4"});
    for (int i = 0; i < 6; ++i)
        w.current.list.members["q" + std::to_string(i)] = {kToday + 1, "ben", keyOf("q")};
    w.current.list.limits.removeMin = 1;
    w.current.list.limits.removePercent = 50;
    w.restart();
    std::vector<Tag> said;
    int64_t time = kSince;
    for (const char *name : {"carol", "dave", "frank", "p1", "p2", "p3", "p4"})
        said.push_back(w.say(Cmd::Remove, "carl", name, ++time));
    CHECK(w.plan(kSince + kHour).list.held.empty());
    const Planned planned = undone(std::move(w));
    CHECK_EQ(tagText(planned.list.held), std::to_string(said[5]) + " " + std::to_string(said[6]));
    CHECK(planned.list.members.count("p3") && planned.list.members.count("p4"));

    // What is done keeps its fate, also where the settle() of the rest has it otherwise: gus's
    // leave, whose clock is ahead, has no add to answer any more, and its tag stays.
    World ahead = story();
    const Tag gone = ahead.leaves("gus", kSince + 3 * kHour, kSince);
    ahead.current.list.applied = {gone};
    ahead.update();
    ahead.say(Cmd::Add, "ben", "gus", kSince + 10);
    const Planned listed = undone(std::move(ahead));
    CHECK(std::count(listed.list.applied.begin(), listed.list.applied.end(), gone));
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
    const auto in = [](const Planned &planned) {
        std::string out;
        for (const char *name : {"c1", "c2", "c3", "x1", "x2", "z1"})
            if (planned.list.members.count(name))
                out += std::string(name) + " ";
        return out;
    };
    CHECK_EQ(full(Kind::Private).plan(kSince + kHour).list.members.size(), size_t(200));
    // No state has seen ben's removals: they are on the list, and alice's two find no room.
    Planned planned = undone(full(Kind::Private));
    CHECK_EQ(planned.list.members.size(), size_t(200));
    CHECK_EQ(in(planned), "c1 c2 c3 ");
    // After a state z1 goes first, then those come back in the order of their addresses while
    // there is room.
    planned = undone(full(Kind::Private), {}, true);
    CHECK_EQ(planned.list.members.size(), size_t(200));
    CHECK_EQ(in(planned), "c1 x1 x2 ");
    // A public group has room for 1000.
    planned = undone(full(Kind::Public), {}, true);
    CHECK_EQ(planned.list.members.size(), size_t(202));
    // The room is that of the kind the group has now, whatever another order makes of it.
    World opening = full(Kind::Private);
    opening.advance(opening.plan(kSince + kHour), kSince + kHour);
    opening.give(becoming(Kind::Public));
    opening.give(undoing("ben", kSince));
    planned = opening.plan(kSince + 2 * kHour);
    CHECK(planned.list.kind == Kind::Public);
    CHECK_EQ(planned.list.members.size(), size_t(200));
    // An order that would make a private group of too many takes nothing back either.
    World many202 = full(Kind::Public);
    many202.advance(many202.plan(kSince + kHour), kSince + kHour);
    for (auto &[name, member] : many202.known.people)
        member.key = keyOf(name);
    Order both = undoing("ben", kSince);
    both.kind = Kind::Private;
    many202.give(both);
    planned = many202.plan(kSince + 2 * kHour);
    CHECK_EQ(planned.crowded.size(), size_t(1));
    CHECK(planned.list.members.count("z1") && !planned.list.members.count("c1"));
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
    const Planned planned = both.plan(kSince + kHour);
    CHECK_EQ(names(planned.list.members), "alice ben carl carol dave frank");
    CHECK_EQ(joined(planned.list.admins), "carl");
    CHECK_EQ(bans(planned.list), "");
    CHECK_EQ(tagText(planned.list.applied), "1000"); // none of ben's
    CHECK(planned.list.held.empty());

    // The dismissal in one state and the undo in the next: the same list.
    World later = damaged();
    later.give(appointing({"carl"}));
    const Planned first = later.plan(kSince + kHour);
    CHECK_EQ(names(first.list.members), "alice ben carl erin frank");
    later.advance(first, kSince + kHour);
    later.give(undoing("ben", kSince));
    const Planned second = later.plan(kSince + 2 * kHour);
    CHECK_EQ(names(second.list.members), names(planned.list.members));
    CHECK_EQ(joined(second.list.admins), "carl");
    CHECK_EQ(bans(second.list), "");
    CHECK_EQ(person(second.list.members.at("carol")), "50 by alice, key of carol");

    // carl, dismissed too and not undone, had removed carol as well: she stays out.
    for (const bool apart : {false, true}) {
        World w = damaged();
        w.say(Cmd::Remove, "carl", "carol", kSince + 25);
        Order none = undoing("ben", kSince);
        none.admins = std::vector<std::string>{};
        if (apart) {
            w.give(appointing({}));
            w.advance(w.plan(kSince + kHour), kSince + kHour);
            w.give(undoing("ben", kSince));
        } else {
            w.give(none);
        }
        const Planned after = w.plan(kSince + 2 * kHour);
        CHECK_EQ(names(after.list.members), "alice ben carl dave frank");
    }

    // Whom ben let in and no state has cannot be made an admin by the order that undoes him. A
    // member whom the new admins name stays.
    Order other = undoing("ben", kSince);
    other.admins = std::vector<std::string>{"erin", "carl"};
    World appoints = damaged();
    appoints.give(other);
    Planned appointed = appoints.plan(kSince + kHour);
    CHECK_EQ(joined(appointed.list.admins), "carl");
    CHECK(!appointed.list.members.count("erin"));
    World kept = damaged();
    kept.advance(kept.plan(kSince + kHour), kSince + kHour);
    kept.give(other);
    appointed = kept.plan(kSince + 2 * kHour);
    CHECK_EQ(joined(appointed.list.admins), "erin carl");
    CHECK(appointed.list.members.count("erin"));

    // carl removes ben, who is no admin any more, and ben leaves too: they stay out.
    World gone = damaged();
    gone.give(appointing({"carl"}));
    gone.advance(gone.plan(kSince + kHour), kSince + kHour);
    gone.say(Cmd::Remove, "carl", "ben", kSince + 2 * kHour);
    gone.leaves("ben", kSince + 2 * kHour + 1);
    gone.give(undoing("ben", kSince));
    CHECK(!gone.plan(kSince + 3 * kHour).list.members.count("ben"));

    // The owner removes ben later: what they did is undone all the same, and they stay out.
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
    // ben let erin in, and carl put her out.
    const auto erins = [] {
        World w = story();
        w.say(Cmd::Add, "ben", "erin", kSince + 10);
        w.say(Cmd::Remove, "carl", "erin", kSince + 20);
        return w;
    };
    for (const bool taken : {false, true}) {
        const auto one = [&](World w, const std::string &admin) {
            if (taken)
                w.advance(w.plan(kSince + kHour), kSince + kHour);
            w.give(undoing(admin, kSince));
            return names(w.plan(kSince + 2 * kHour).list.members);
        };
        CHECK_EQ(one(all(), "ben"), nobody);
        CHECK_EQ(one(all(), "carl"), nobody);
        // Both undos, whichever comes first: in one state, or in two.
        for (const auto &[first, second] :
             {std::pair<const char *, const char *>{"ben", "carl"}, {"carl", "ben"}}) {
            for (const bool apart : {false, true}) {
                for (World w : {all(), erins()}) {
                    const bool fromBen = !w.current.list.members.count("erin");
                    if (taken)
                        w.advance(w.plan(kSince + kHour), kSince + kHour);
                    w.give(undoing(first, kSince));
                    if (apart)
                        w.advance(w.plan(kSince + 2 * kHour), kSince + 2 * kHour);
                    w.give(undoing(second, kSince));
                    CHECK_EQ(names(w.plan(kSince + 3 * kHour).list.members),
                             fromBen ? "alice ben carl carol dave frank" : everybody);
                }
            }
        }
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

    // carl removes hal, whom ben had let in: with both undone hal is back, unless ben's undo takes
    // back that ben let them in.
    const auto hal = [](std::vector<std::string> except) {
        World w = story();
        w.current.list.members["hal"] = {kToday + 1, "ben", keyOf("hal")};
        w.next(kSince + 100, 1);
        w.say(Cmd::Remove, "carl", "hal", kSince + 200);
        w.advance(w.plan(kSince + kHour), kSince + kHour);
        w.give(undoing("carl", kSince));
        w.give(undoing("ben", kSince, std::move(except)));
        return names(w.plan(kSince + 2 * kHour).list.members);
    };
    CHECK_EQ(hal({}), "alice ben carl carol dave frank");
    CHECK_EQ(hal({"hal"}), "alice ben carl carol dave frank hal");
}

// A word that was more than 28 days old already when it arrived has never counted and nobody has
// seen it, so the undo of a later attack must not go by one that an admin has planted: ben sends it
// when the first state is made, long before his attack.
TEST(group_next_undo_planted) {
    const std::string everybody = "alice ben carl carol dave frank";
    for (const Cmd planted : {Cmd::Remove, Cmd::Ban, Cmd::Add})
        for (const int64_t age : {28 * kDay + 1, 32 * kDay, 40 * kDay, 400 * kDay})
            for (const bool between : {false, true}) {
                World w = story();
                // The add is about gina, whom no state has had.
                const std::string who = planted == Cmd::Add ? "gina" : "carol";
                w.say(planted, "ben", who, kP - age, kP);
                if (between)
                    w.next(kP + 100, 1);
                w.say(planted == Cmd::Ban ? Cmd::Ban : Cmd::Remove, "ben", who, kSince + 10);
                w.say(Cmd::Remove, "ben", "dave", kSince + 20);
                for (const bool taken : {false, true}) {
                    const Planned after = undone(w, {}, taken);
                    CHECK_EQ(names(after.list.members), everybody);
                    CHECK_EQ(bans(after.list), "");
                }
            }

    // So it is also when ben has been dismissed by then, although what somebody who was an admin
    // has said is left otherwise.
    World gone = story();
    gone.say(Cmd::Remove, "ben", "carol", kP - 40 * kDay, kP);
    gone.say(Cmd::Remove, "ben", "carol", kSince + 10);
    gone.advance(gone.plan(kSince + kHour), kSince + kHour);
    gone.give(appointing({"carl"}));
    gone.advance(gone.plan(kSince + kHour + 60), kSince + kHour + 60);
    gone.give(undoing("ben", kSince));
    CHECK_EQ(names(gone.plan(kSince + 2 * kHour).list.members), everybody);

    // What was not that old when it came stands: after a state has carried the attack out, ben's
    // earlier removal of carol keeps them out.
    const auto carols = [](int64_t time, int64_t arrived) {
        World w = story();
        w.say(Cmd::Remove, "ben", "carol", time, arrived);
        w.say(Cmd::Remove, "ben", "carol", kSince + 10);
        return names(undone(std::move(w), {}, true).list.members);
    };
    CHECK_EQ(carols(kP - 1 - 28 * kDay, kP - 1), "alice ben carl dave frank"); // 28 days exactly
    CHECK_EQ(carols(kP - 30 * kDay, kP - 30 * kDay), "alice ben carl dave frank");
    // And a leave stands, however old it was.
    World left = story();
    left.leaves("dave", kP - 40 * kDay, kP);
    left.say(Cmd::Remove, "ben", "dave", kSince + 10);
    CHECK_EQ(names(undone(std::move(left), {}, true).list.members), "alice ben carl carol frank");
    // A word that a state has taken in has counted, whenever it has come here.
    World done = story();
    done.current.list.applied = {
        done.say(Cmd::Remove, "carl", "carol", kSince + 110 - 28 * kDay, kSince + kHour)};
    done.current.list.members.erase("carol");
    done.say(Cmd::Remove, "ben", "carol", kSince + 10);
    done.next(kSince + 100, 1);
    CHECK_EQ(names(undone(std::move(done)).list.members), "alice ben carl dave frank");

    // Nor does a planted ban pass for the known reason of a ban. The other computer of the owner
    // has taken a ban of carol by ben in, which has never come here: an undo that reaches back more
    // than 28 days lifts it, whether or not ben has planted one.
    for (const bool planted : {false, true}) {
        World w = story();
        if (planted)
            w.say(Cmd::Ban, "ben", "carol", kP - 400 * kDay, kP);
        w.current.list.members.erase("carol");
        (*w.current.list.banned)["carol"] = "ben";
        w.next(kSince + 100, 2);
        w.say(Cmd::Remove, "ben", "dave", kSince + 200);
        w.give(undoing("ben", kSince - 29 * kDay), kSince + kHour);
        CHECK_EQ(bans(w.plan(kSince + kHour).list), "");
    }
    // A ban of ben's from before `since` that a state has had keeps the ban.
    World had = story({}, Kind::Private, kP - 31 * kDay);
    had.say(Cmd::Ban, "ben", "carol", kP - 30 * kDay);
    had.advance(had.plan(kP - 30 * kDay + kHour), kP - 30 * kDay + kHour);
    had.give(undoing("ben", kP - 29 * kDay));
    CHECK_EQ(bans(had.plan(kP).list), "carol:ben");
}

TEST(group_next_undo_worlds) {
    constexpr uint64_t kSeed = 20261225;
    constexpr int kGroups = 2000, kFar = 1000; // the last ones reach back further than statements
    int compared = 0, touched = 0, skipped = 0;
    for (int group = 0; group < kGroups + kFar; ++group) {
        Random random(kSeed * 1000003 + uint64_t(group));
        const History h = historyOf(random, group >= kGroups);
        std::vector<Order> undos;
        for (const auto &admin : h.bad) {
            const auto spared = h.except.find(admin);
            undos.push_back(
                undoing(admin, h.since,
                        spared == h.except.end() ? std::vector<std::string>{} : spared->second));
        }
        shuffle(random, undos);
        std::vector<std::string> good;
        for (const auto &admin : kAdmins)
            if (!among(h.bad, admin))
                good.push_back(admin);
        // In one state or in two, before, with or after a dismissal.
        const size_t how = below(random, 5);
        std::vector<std::pair<int64_t, Order>> orders;
        if (how == 2 || how == 3)
            orders.emplace_back(h.end, appointing(good));
        for (size_t i = 0; i < undos.size(); ++i)
            orders.emplace_back(how == 1   ? h.end + int64_t(i) * kHour
                                : how == 2 ? h.end + kHour + int64_t(i)
                                           : h.end,
                                undos[i]);
        if (how == 4)
            orders.emplace_back(h.end + kHour, appointing(good));
        // The other telling has the dismissal, or an order that changes nothing.
        std::vector<std::pair<int64_t, Order>> others;
        for (const auto &one : orders)
            if (one.second.admins)
                others.push_back(one);
        if (others.empty())
            others.emplace_back(h.end, appointing(kAdmins));
        // A part of what is taken back arrives only after the undo.
        std::vector<Statement> heard = h.said, clean;
        for (Statement &s : heard)
            if (takenBack(h, s) && oneIn(random, 5))
                s.arrived = h.end + 3 * kHour + int64_t(below(random, 17 * kHour));
        for (const Statement &s : h.said)
            if (!takenBack(h, s))
                clean.push_back(s);
        // What never counted is in both, and says nothing: it is left out of what is looked at
        // below.
        heard.insert(heard.end(), h.planted.begin(), h.planted.end());
        std::vector<Statement> kept = clean;
        kept.insert(kept.end(), h.planted.begin(), h.planted.end());

        Random first(random()), second(random());
        int64_t lost = 0;
        const World with = told(h, heard, orders, first, lost);
        const World without = told(h, kept, others, second, lost);
        if (lost)
            bmc::test::fail(__FILE__, __LINE__,
                            "seed " + std::to_string(kSeed) + ", group " + std::to_string(group) +
                                ": somebody kept the key at " + std::to_string(lost - h.start));

        // Not compared: people about whom the others have said opposite things, and those whom the
        // undone have both put out and let in.
        const auto out = [](Cmd act) {
            return act == Cmd::Remove || act == Cmd::Ban || act == Cmd::Leave;
        };
        std::set<std::string> leftOut, undone;
        for (const auto &name : kFolk) {
            bool adds = false, outs = false, bans = false, unbans = false;
            for (const Statement &s : clean)
                if (s.address == name) {
                    adds |= s.act == Cmd::Add;
                    outs |= out(s.act);
                    bans |= s.act == Cmd::Ban;
                    unbans |= s.act == Cmd::Unban;
                }
            bool theirAdd = false, theirOut = false;
            for (const Statement &s : h.said)
                if (s.address == name && takenBack(h, s)) {
                    undone.insert(name);
                    theirAdd |= s.act == Cmd::Add;
                    theirOut |= out(s.act);
                }
            // Where statements grow old: a ban whose words are forgotten cannot come back when
            // the `unban` is undone; of a ban of an undone admin that is too old nobody can tell
            // whether it was said before `since`; and what put somebody out may be forgotten.
            bool theirBan = false, forgotten = false, oldBan = false, tooOld = false;
            for (const Statement &s : h.said)
                if (s.address == name && takenBack(h, s)) {
                    theirBan |= s.act == Cmd::Ban || s.act == Cmd::Unban;
                    forgotten |= out(s.act) && s.time / 1000 < h.end - 33 * kDay;
                }
            for (const Statement &s : clean)
                if (s.address == name && s.act == Cmd::Ban) {
                    oldBan |= s.time / 1000 < h.end - 29 * kDay;
                    tooOld |= among(h.bad, s.author) && s.time / 1000 < h.end - 26 * kDay;
                }
            if ((adds && outs) || (bans && unbans) || (theirAdd && theirOut) ||
                (theirBan && oldBan) || tooOld || forgotten)
                leftOut.insert(name);
        }
        skipped += int(leftOut.size());

        std::vector<std::string> everybody = kFolk;
        everybody.insert(everybody.end(), kAdmins.begin(), kAdmins.end());
        for (const auto &name : everybody) {
            if (leftOut.count(name))
                continue;
            ++compared;
            touched += int(undone.count(name));
            const List &a = with.current.list, &b = without.current.list;
            bool same = a.members.count(name) == b.members.count(name) &&
                        a.banned->count(name) == b.banned->count(name);
            // Who has nothing left about them has the same entry.
            const bool quiet = std::none_of(clean.begin(), clean.end(),
                                            [&name](const auto &s) { return s.address == name; });
            if (same && quiet && a.members.count(name))
                same = a.members.at(name) == b.members.at(name);
            if (!same)
                bmc::test::fail(__FILE__, __LINE__,
                                "seed " + std::to_string(kSeed) + ", group " +
                                    std::to_string(group) + ", how " + std::to_string(how) + ", " +
                                    name + ": " + standing(a, name) + ", without the words " +
                                    standing(b, name) + "; since " +
                                    std::to_string(h.since - h.start) + wordsAbout(h, name));
        }
    }
    std::printf("     %d people compared, %d of them undone about, %d left out\n", compared,
                touched, skipped);
    CHECK(touched > kGroups);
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
    CHECK(planned.crowded.empty());
}

TEST(group_next_to_private) {
    const int64_t now = kP + kDay;
    World w({"dave", "erin", "frank"}, Kind::Public);
    for (const char *name : {"ben", "dave", "frank"})
        w.known.people[name].key = keyOf(name);
    Planned planned = w.plan(now);
    CHECK_EQ(person(planned.list.members.at("ben")), "100 by alice, key of ben");
    CHECK(planned.list.members.at("erin").key.empty());

    // Everybody stays, also those whose key is not known, and an admin of them stays one.
    w.give(becoming(Kind::Private));
    planned = w.plan(now);
    CHECK(planned.list.kind == Kind::Private);
    CHECK(planned.moves);
    CHECK_EQ(at(planned), now); // the order goes out at once, whatever keys are known
    CHECK_EQ(names(planned.list.members), "alice ben carl dave erin frank");
    CHECK_EQ(joined(planned.list.admins), "ben carl");
    CHECK(planned.list.members.at("carl").key.empty());
    CHECK(planned.list.members.at("erin").key.empty());
    CHECK_EQ(person(planned.list.members.at("alice")), "100 by alice, key of alice");
    CHECK_EQ(person(planned.list.members.at("dave")), "100 by alice, key of dave");

    // A public group with 201 members: too many for a private one, whether all their keys are
    // known or not.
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
    for (const size_t keyless : {0, 1}) {
        World big = crowd(keyless);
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
        CHECK_EQ(tagText(planned.list.applied), "1000"); // not the crowded one's
        CHECK_EQ(at(planned), now);
    }
    // Alone it is no reason for a state.
    World alone = crowd();
    alone.give(becoming(Kind::Private));
    planned = alone.plan(now);
    CHECK_EQ(at(planned), -1);
    CHECK_EQ(planned.crowded.size(), size_t(1));

    // Of two orders only the one whose `kind` counts is carried out or crowded.
    World public2 = crowd();
    public2.give(becoming(Kind::Private));
    public2.give(becoming(Kind::Public));
    planned = public2.plan(now);
    CHECK(planned.crowded.empty());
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

    // Private and public again in two orders at once: nothing moves.
    World back = w;
    back.orders.clear();
    back.give(becoming(Kind::Private));
    back.give(becoming(Kind::Public));
    planned = back.plan(now);
    CHECK(planned.list.kind == Kind::Public);
    CHECK_EQ(names(planned.list.members), "alice ben carl dave erin frank");
    CHECK_EQ(joined(planned.list.admins), "ben carl");
    CHECK(!planned.moves);
}

// A member of a private group stands in its state without a key: a state is due an hour after that
// one when the store has the key.
TEST(group_next_key_found) {
    World w({"carol", "dave"});
    w.current.list.members["carol"].key.clear();
    w.restart();
    const int64_t hour = kP + kHour, midnight = (kP / kDay + 1) * kDay;
    CHECK_EQ(at(w.plan(kP + 2 * kDay)), -1); // her key is still missing

    w.known.people["carol"].key = keyOf("carol");
    for (const int64_t now : {kP + 100, kP + 2 * kDay}) {
        const Planned planned = w.plan(now);
        CHECK_EQ(at(planned), hour);
        CHECK(!planned.moves);
        CHECK_EQ(person(planned.list.members.at("carol")), "100 by alice, key of carol");
    }
    World after = w;
    after.advance(after.plan(hour), hour);
    CHECK_EQ(after.current.number, w.current.number);
    CHECK_EQ(at(after.plan(hour + 100)), -1);

    // A removal that is due before that goes out then, with her key.
    World removal = w;
    removal.say(Cmd::Remove, "ben", "dave", kP + 10);
    Planned planned = removal.plan(kP + 20);
    CHECK_EQ(at(planned), kP + 70);
    CHECK(planned.moves);
    CHECK(!planned.list.members.at("carol").key.empty());

    // One that `keyChanges` holds back until tomorrow goes with it.
    World held = w;
    held.current.list.limits.keyChanges = 1;
    held.next(kP + 5, held.current.number + 1);
    held.say(Cmd::Remove, "ben", "dave", kP + 10);
    planned = held.plan(kP + 20);
    CHECK_EQ(at(planned), kP + 5 + kHour);
    CHECK(planned.moves);
    held.known.people["carol"].key.clear();
    CHECK_EQ(at(held.plan(kP + 20)), midnight);

    // Nothing is due for the key of somebody who is on the list no more.
    World gone = w;
    gone.current.list.limits.keyChanges = 1;
    gone.next(kP + 5, gone.current.number + 1);
    gone.say(Cmd::Remove, "ben", "carol", kP + 10);
    CHECK_EQ(at(gone.plan(kP + 20)), midnight);

    // Nor for the key that somebody new brings: their add makes a state due as any add does.
    World added = w;
    added.known.people["carol"].key.clear();
    added.say(Cmd::Add, "ben", "zoe", kP + 10);
    CHECK_EQ(at(added.plan(kP + 20)), kP + 10 + kDay);

    // An order goes out at once, as ever.
    World ordered = w;
    ordered.give(describing("new"));
    CHECK_EQ(at(ordered.plan(kP + 100)), kP + 100);

    // Nothing is due in a public group, or after the group is closed.
    World open({"carol"}, Kind::Public);
    open.known.people["carol"].key = keyOf("carol");
    CHECK_EQ(at(open.plan(kP + 2 * kDay)), -1);
    World closed = w;
    closed.current.closed = true;
    closed.restart();
    closed.known.people["carol"].key = keyOf("carol");
    CHECK_EQ(at(closed.plan(kP + 2 * kDay)), -1);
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
    other.give(order, kP + kDay);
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
        if (!keyGoes(w, planned))
            failed("somebody keeps the key:\n" + describe(planned));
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
        const Planned halved = half.plan(now);
        if (!keyGoes(half, halved))
            failed("somebody keeps the key, with half:\n" + describe(halved));
        all.advance(halved, now, false);
        int more = 0;
        int64_t time = now;
        for (; more < 3; ++more) {
            time += int64_t(below(random, kHour));
            const Planned next = all.plan(time);
            if (!keyGoes(all, next))
                failed("somebody keeps the key, later:\n" + describe(next));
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
    CHECK(crowded > 20);
}

// --- a state that turns up late ------------------------------------------------------------------

namespace {
enum class Stands { Out, In, Banned };
Stands standsOf(const State &state, const std::string &who) {
    if (state.list.banned && state.list.banned->count(who))
        return Stands::Banned;
    return state.list.members.count(who) ? Stands::In : Stands::Out;
}
bool adminIn(const State &state, const std::string &who) {
    return std::count(state.list.admins.begin(), state.list.admins.end(), who) != 0;
}
// A state of alice's private group, of which she is the only member. `mark` says which branch it
// is of: in the entries that stand() makes.
State lateState(int mark) {
    State state;
    state.created = 1;
    state.rev = 10 + mark;
    state.number = 2;
    state.title = "Friends";
    state.owner.address = "alice";
    state.list.kind = Kind::Private;
    state.list.owner = "alice";
    state.list.members["alice"] = {100, "alice", keyOf("alice")};
    state.list.banned.emplace();
    return state;
}
void stand(State &state, const std::string &who, Stands how, int mark) {
    const std::string by = "by" + std::to_string(mark);
    if (how == Stands::In)
        state.list.members[who] = {mark, by, keyOf(who + std::to_string(mark))};
    if (how == Stands::Banned)
        state.list.banned->emplace(who, by);
}
// Somebody of a crowd whose keys are made in no time.
Identity crowdOne(int number) {
    const auto made = hash(Digest::Sha512, view("late " + std::to_string(number)));
    Identity identity;
    std::memcpy(identity.keys.data(), made.data(), identity.keys.size());
    identity.address = addressOf(publicKeys(identity));
    return identity;
}
} // namespace

// The group goes on from `rev` 17, which is not on the network any more.
TEST(group_next_going_on) {
    State from = lateState(1);
    from.rev = 17;
    from.sha256 = Bytes(32, 7);
    State next = lateState(1);
    next.rev = 18; // as stateFrom() makes it
    next = goingOn(std::move(next), from);
    CHECK_EQ(next.rev, 1017);
    CHECK(next.restored == (Restored{17, Bytes(32, 7), 1017}));

    // The one after it goes on in the same way, and a state from another gap takes over.
    const Identity alice = someoneReal("alice"), coordinator = coordinatorOf(alice, "Friends");
    Planned planned;
    planned.list = next.list;
    planned.list.kind = Kind::Public;
    State after = stateFrom(next, planned, coordinator);
    CHECK_EQ(after.rev, 1018);
    CHECK(after.restored == next.restored);
    after.sha256 = Bytes(32, 9);
    const State later = goingOn(lateState(1), after);
    CHECK_EQ(later.rev, 2018);
    CHECK(later.restored == (Restored{1018, Bytes(32, 9), 2018}));

    State old = lateState(1);
    old.rev = 17;
    old.sha256 = Bytes(32, 7);
    CHECK(!goneOnWithout(next, old));
    old.rev = 18;
    old.sha256 = Bytes(32, 8);
    CHECK(goneOnWithout(next, old));
    const Version seventeen{1, 17, Bytes(32, 7)}, eighteen{1, 18, Bytes(32, 8)};
    CHECK(wentOnFrom(next, seventeen));
    CHECK(!wentOnFrom(next, eighteen));
    CHECK(!wentOnFrom(next, {2, 17, Bytes(32, 7)}));
    CHECK(!wentOnFrom(lateState(1), seventeen));
    // A state that has turned up since is named.
    next.restored = Restored{18, Bytes(32, 8), 1017};
    CHECK(!wentOnFrom(next, eighteen));
    CHECK(!wentOnFrom(next, seventeen));
}

// What `current` has if it differs from `base`, else what `sent` has.
TEST(group_next_taken_over) {
    const Stands all[] = {Stands::Out, Stands::In, Stands::Banned};
    for (const Stands inBase : all)
        for (const Stands inSent : all)
            for (const Stands inCurrent : all) {
                State base = lateState(1), sent = lateState(2), current = lateState(3);
                stand(base, "zoe", inBase, 1);
                stand(sent, "zoe", inSent, 2);
                stand(current, "zoe", inCurrent, 3);
                const State made = takenOver(sent, base, current);
                // The bans here are by different people, so a ban has always moved them.
                const bool changed = inCurrent != inBase || inCurrent == Stands::Banned;
                const Stands want = changed ? inCurrent : inSent;
                CHECK(standsOf(made, "zoe") == want);
                const int mark = changed ? 3 : 2;
                if (want == Stands::In) {
                    const Member &zoe = made.list.members.at("zoe");
                    CHECK_EQ(zoe.day, mark);
                    CHECK_EQ(zoe.by, "by" + std::to_string(mark));
                    CHECK(zoe.key == keyOf("zoe" + std::to_string(mark)));
                }
                if (want == Stands::Banned)
                    CHECK_EQ(made.list.banned->at("zoe"), "by" + std::to_string(mark));
                CHECK(standsOf(made, "alice") == Stands::In);
            }

    // Who has given a ban is part of where somebody is: an admin's ban that the owner has made
    // their own since `base` stays, also when `sent` has lifted it or has the admin's still.
    const auto ban = [](State &state, const char *by) { state.list.banned->emplace("zoe", by); };
    for (const std::string inSent : {"admin", "lifted", "member"}) {
        State base = lateState(1), sent = lateState(2), current = lateState(3);
        ban(base, "ben");
        ban(current, "alice");
        if (inSent == "admin")
            ban(sent, "ben");
        if (inSent == "member")
            stand(sent, "zoe", Stands::In, 2);
        const State made = takenOver(sent, base, current);
        CHECK(standsOf(made, "zoe") == Stands::Banned);
        CHECK_EQ(made.list.banned->at("zoe"), "alice");
    }
    // The other way round: only `sent` has the owner's ban, and that is the one.
    {
        State base = lateState(1), sent = lateState(2), current = lateState(3);
        ban(base, "ben");
        ban(current, "ben");
        ban(sent, "alice");
        CHECK_EQ(takenOver(sent, base, current).list.banned->at("zoe"), "alice");
    }

    // A member whose key that state does not know has the one that another has.
    {
        State base = lateState(1), sent = lateState(2), current = lateState(3);
        stand(base, "zoe", Stands::In, 1);
        stand(sent, "zoe", Stands::In, 2);
        stand(current, "zoe", Stands::In, 3);
        sent.list.members.at("zoe").key.clear();
        const State made = takenOver(sent, base, current);
        CHECK(made.list.members.at("zoe").key == keyOf("zoe3"));
        CHECK_EQ(made.list.members.at("zoe").day, 2);
    }
    // Who is an admin, and only of a member.
    for (const bool inBase : {false, true})
        for (const bool inSent : {false, true})
            for (const bool inCurrent : {false, true}) {
                State base = lateState(1), sent = lateState(2), current = lateState(3);
                for (State *state : {&base, &sent, &current})
                    stand(*state, "zoe", Stands::In, 1);
                if (inBase)
                    base.list.admins = {"zoe"};
                if (inSent)
                    sent.list.admins = {"zoe", "alice"}; // the owner is none
                if (inCurrent)
                    current.list.admins = {"zoe"};
                const State made = takenOver(sent, base, current);
                const bool want = inCurrent != inBase ? inCurrent : inSent;
                CHECK(made.list.admins ==
                      (want ? std::vector<std::string>{"zoe"} : std::vector<std::string>()));
                current.list.members.erase("zoe"); // put out since `base`
                CHECK(takenOver(sent, base, current).list.admins.empty());
            }

    // One line for each setting.
    struct Setting {
        void (*set)(State &, bool);
        bool (*has)(const State &);
    };
    const Setting settings[] = {
        {[](State &s, bool v) { s.list.kind = v ? Kind::Public : Kind::Private; },
         [](const State &s) { return s.list.kind == Kind::Public; }},
        {[](State &s, bool v) { s.list.limits.add = v ? 7 : 50; },
         [](const State &s) { return s.list.limits.add == 7; }},
        {[](State &s, bool v) { s.name = v ? "+b" : "+a"; },
         [](const State &s) { return s.name == "+b"; }},
        {[](State &s, bool v) { s.about = v ? "b" : "a"; },
         [](const State &s) { return s.about == "b"; }},
        {[](State &s, bool v) { s.requests = v; }, [](const State &s) { return s.requests; }},
        {[](State &s, bool v) { s.list.history = v; },
         [](const State &s) { return s.list.history; }},
        {[](State &s, bool v) { s.closed = v; }, [](const State &s) { return s.closed; }},
    };
    for (const Setting &setting : settings)
        for (int values = 0; values < 8; ++values) {
            State base = lateState(1), sent = lateState(2), current = lateState(3);
            const bool inBase = values & 1, inSent = values & 2, inCurrent = values & 4;
            setting.set(base, inBase);
            setting.set(sent, inSent);
            setting.set(current, inCurrent);
            const State made = takenOver(sent, base, current);
            CHECK_EQ(setting.has(made), inCurrent != inBase ? inCurrent : inSent);
        }

    // Nothing has changed: the list of `sent`. `sent` = `base`: that of `current`.
    State base = lateState(1), sent = lateState(2);
    stand(sent, "zoe", Stands::In, 2);
    sent.list.admins = {"zoe"};
    sent.name = "+sent";
    sent.list.history = true;
    CHECK(sayTheSame(takenOver(sent, base, base), sent));
    CHECK(sayTheSame(takenOver(base, base, sent), sent));
    CHECK(!sayTheSame(takenOver(base, base, sent), base));

    // What does not count for sayTheSame(), and what does.
    State other = lateState(1);
    stand(other, "zoe", Stands::In, 9);
    CHECK(sayTheSame(lateState(1), lateState(3)));
    State one = lateState(1);
    stand(one, "zoe", Stands::In, 2);
    CHECK(sayTheSame(one, other)); // another day, `by` and key
    one.list.applied = {1};
    one.rev = 99;
    one.number = 7;
    CHECK(sayTheSame(one, other));
    State absent = lateState(1), empty = lateState(1);
    absent.list.banned.reset();
    CHECK(sayTheSame(absent, empty));
    stand(one, "yan", Stands::Banned, 1);
    CHECK(!sayTheSame(one, other));
    stand(other, "yan", Stands::Banned, 2); // banned by somebody else
    CHECK(!sayTheSame(one, other));
    other.list.banned->erase("yan");
    stand(other, "yan", Stands::Banned, 1); // same ban author
    CHECK(sayTheSame(one, other));
    one.list.admins = {"zoe"};
    CHECK(!sayTheSame(one, other));
    other.list.admins = {"zoe"};
    CHECK(sayTheSame(one, other));
    other.about = "b";
    CHECK(!sayTheSame(one, other));

    // What the state says of itself is that of `current`.
    State later = lateState(3);
    later.rev = 40;
    later.restored = Restored{5, Bytes(32, 1), 1005};
    later.server = Bytes(8, 2);
    later.title = "Friends";
    const State made = takenOver(sent, base, later);
    CHECK_EQ(made.created, 1);
    CHECK_EQ(made.rev, 40);
    CHECK(made.restored == later.restored);
    CHECK(made.server == later.server);
    CHECK(made.owner == later.owner);
    CHECK(!made.chan.has_value());

    // The number: the higher one, and one more for a private group, or where the two differ.
    const auto number = [](Kind sentKind, int64_t sentNumber, Kind currentKind,
                           int64_t currentNumber) {
        State base = lateState(1), sent = lateState(2), current = lateState(3);
        base.list.kind = currentKind;
        sent.list.kind = sentKind;
        current.list.kind = currentKind;
        sent.number = sentNumber;
        current.number = currentNumber;
        return takenOver(sent, base, current).number;
    };
    CHECK_EQ(number(Kind::Private, 4, Kind::Private, 6), 7);
    CHECK_EQ(number(Kind::Private, 6, Kind::Private, 4), 7);
    CHECK_EQ(number(Kind::Private, 5, Kind::Private, 5), 6);
    CHECK_EQ(number(Kind::Public, 5, Kind::Public, 5), 5);
    CHECK_EQ(number(Kind::Public, 4, Kind::Public, 6), 7);
    CHECK_EQ(number(Kind::Public, 5, Kind::Private, 5), 6); // `sent` had moved it to the public
}

TEST(group_next_taken_twice) {
    State base = lateState(1), sent = lateState(2), current = lateState(3);
    stand(base, "bob", Stands::In, 1);
    stand(sent, "bob", Stands::In, 1);
    stand(sent, "zoe", Stands::In, 2); // the branch of `sent` has let zoe in
    sent.list.applied = {1, 2};
    current.list.applied = {2, 3};
    current.name = "+friends";
    const State first = takenOver(sent, base, current);
    CHECK_EQ(first.name, "+friends");
    CHECK(standsOf(first, "zoe") == Stands::In);
    CHECK(standsOf(first, "bob") == Stands::Out);
    CHECK_EQ(tagText(first.list.applied), "1 2 3");
    for (const State *from : {&base, &sent}) {
        const State again = takenOver(sent, *from, first);
        CHECK(sayTheSame(again, first));
        CHECK(again.list.applied == first.list.applied);
        CHECK(again.list.members == first.list.members);
    }
    // A newer one of the branch, which has put zoe out again.
    State newer = lateState(2);
    stand(newer, "bob", Stands::In, 1);
    CHECK(standsOf(takenOver(newer, sent, first), "zoe") == Stands::Out);
}

// More than there is room for: 11 admins, 501 banned, 201 members, 2,100 tags.
TEST(group_next_taken_full) {
    const Identity alice = someoneReal("alice"), coordinator = coordinatorOf(alice, "Friends");
    std::vector<std::pair<std::string, Member>> crowd;
    for (int i = 0; i < 800; ++i) {
        const Identity one = crowdOne(i);
        crowd.push_back({one.address, {100, alice.address, publicKeys(one).encryption}});
    }
    const auto states = [&](State &state) {
        state = newGroup(alice, coordinator, "Friends", Kind::Private, kP);
        state.number = 3;
        state.rev = 5;
    };
    const auto add = [&](State &state, int from, int count) {
        for (int i = from; i < from + count; ++i)
            state.list.members.insert(crowd[size_t(i)]);
    };
    const auto ban = [&](State &state, int from, int count) {
        for (int i = from; i < from + count; ++i)
            state.list.banned->emplace(crowd[size_t(i)].first, alice.address);
    };
    const auto written = [&](const State &made) {
        const Planned planned = planNext(made, newBook(made, coordinator.address, kP), {}, {}, kP);
        return writtenAndRead(stateFrom(made, planned, coordinator), coordinator);
    };
    State base, sent, current;
    states(base);
    states(sent);
    states(current);
    for (State *state : {&base, &sent, &current})
        add(*state, 0, 12);
    const auto name = [&](int i) { return crowd[size_t(i)].first; };
    for (int i = 0; i < 10; ++i)
        current.list.admins.push_back(name(i));
    for (int i = 2; i < 12; ++i) // 2 to 9 are in both, 10 and 11 in `sent` alone
        sent.list.admins.push_back(name(i));
    ban(current, 100, 250);
    ban(sent, 350, 251);
    for (Tag tag = 1; tag <= 1100; ++tag)
        sent.list.applied.push_back(tag);
    for (Tag tag = 1001; tag <= 2100; ++tag)
        current.list.applied.push_back(tag);
    sent.list.held = {5000, 2000};
    current.list.held = {5000, 6000, 600};
    State made = takenOver(sent, base, current);
    CHECK_EQ(made.list.admins.size(), size_t(10));
    CHECK(made.list.admins == current.list.admins);
    CHECK_EQ(made.list.banned->size(), size_t(500));
    for (const auto &[person, who] : *current.list.banned)
        CHECK(made.list.banned->count(person));
    CHECK_EQ(made.list.applied.size(), size_t(2000));
    CHECK_EQ(made.list.applied.front(), Tag(101));
    CHECK_EQ(made.list.applied.back(), Tag(2100));
    CHECK_EQ(tagText(made.list.held), "5000 6000");
    const State read = written(made);
    CHECK_EQ(read.list.applied.size(), size_t(2000));
    CHECK_EQ(read.list.banned->size(), size_t(500));
    CHECK_EQ(read.list.admins.size(), size_t(10));

    states(base);
    states(sent);
    states(current);
    add(sent, 100, 100);
    add(current, 200, 100);
    made = takenOver(sent, base, current);
    CHECK_EQ(made.list.members.size(), size_t(201));
    const Planned planned = planNext(made, newBook(made, coordinator.address, kP), {}, {}, kP);
    CHECK_THROWS(writeState(stateFrom(made, planned, coordinator), coordinator, Seal::draw()));
}

// takenOver() against a plain working out of the rules, over states made by chance.
TEST(group_next_taken_worlds) {
    Random random(20261229);
    const std::vector<std::string> people{"alice", "bob", "carl", "dan", "eve", "fay"};
    const auto make = [&](int mark) {
        State state = lateState(mark);
        state.number = int64_t(1 + below(random, 3));
        state.list.kind = oneIn(random, 3) ? Kind::Public : Kind::Private;
        state.list.history = oneIn(random, 2);
        state.list.limits.add = int64_t(below(random, 2));
        state.name = oneIn(random, 2) ? "+a" : "+b";
        state.about = oneIn(random, 2) ? "a" : "b";
        state.requests = oneIn(random, 2);
        state.closed = oneIn(random, 4);
        for (size_t i = 1; i < people.size(); ++i) {
            stand(state, people[i], Stands(below(random, 3)), int(1 + below(random, 4)));
            if (state.list.members.count(people[i]) && oneIn(random, 4))
                state.list.members.at(people[i]).key.clear();
        }
        for (const auto &who : people)
            if (oneIn(random, 3))
                state.list.admins.push_back(who); // also of one who is no member
        for (Tag tag = 1; tag <= 8; ++tag)
            if (oneIn(random, 3))
                (oneIn(random, 2) ? state.list.applied : state.list.held).push_back(tag);
        shuffle(random, state.list.admins);
        return state;
    };
    for (int world = 0; world < 3000; ++world) {
        const State base = make(1), sent = make(2), current = make(3);
        const State made = takenOver(sent, base, current);
        const auto failed = [&](const std::string &what) {
            bmc::test::fail(__FILE__, __LINE__, "world " + std::to_string(world) + ": " + what);
        };
        std::vector<std::string> admins;
        for (const auto &who : people) {
            // Of a ban, who has given it is part of where somebody stands.
            const bool moved = standsOf(current, who) != standsOf(base, who) ||
                               (standsOf(current, who) == Stands::Banned &&
                                current.list.banned->at(who) != base.list.banned->at(who));
            const State &from = moved ? current : sent;
            const Stands want = who == "alice" ? Stands::In : standsOf(from, who);
            if (standsOf(made, who) != want)
                failed(who + " stands elsewhere");
            if (want == Stands::In) {
                const Member &got = made.list.members.at(who);
                const Member &had = from.list.members.at(who);
                if (got.day != had.day || got.by != had.by)
                    failed(who + " has another entry");
                bool known = false, found = had.key.empty() && got.key.empty();
                for (const State *one : {&base, &sent, &current}) {
                    const auto entry = one->list.members.find(who);
                    if (entry == one->list.members.end() || entry->second.key.empty())
                        continue;
                    known = true;
                    found = had.key.empty() ? found || got.key == entry->second.key
                                            : got.key == had.key;
                }
                if (known ? !found || got.key.empty() : !got.key.empty())
                    failed(who + " has another key");
            }
            if (want == Stands::Banned && made.list.banned->at(who) != from.list.banned->at(who))
                failed(who + " is banned by somebody else");
        }
        const auto isAdmin = [&](const std::string &who) {
            const bool admin = adminIn(current, who) != adminIn(base, who) ? adminIn(current, who)
                                                                           : adminIn(sent, who);
            return admin && who != "alice" && standsOf(made, who) == Stands::In;
        };
        for (const State *from : {&current, &sent})
            for (const auto &who : from->list.admins)
                if (isAdmin(who) && !std::count(admins.begin(), admins.end(), who))
                    admins.push_back(who);
        if (made.list.admins != admins)
            failed("other admins");
        const auto takes = [&](const auto &has) {
            return has(current) != has(base) ? has(current) : has(sent);
        };
        if (made.list.kind != takes([](const State &s) { return s.list.kind; }) ||
            made.list.history != takes([](const State &s) { return s.list.history; }) ||
            made.list.limits.add != takes([](const State &s) { return s.list.limits.add; }) ||
            made.name != takes([](const State &s) { return s.name; }) ||
            made.about != takes([](const State &s) { return s.about; }) ||
            made.requests != takes([](const State &s) { return s.requests; }) ||
            made.closed != takes([](const State &s) { return s.closed; }))
            failed("other settings");
        std::vector<Tag> applied, held;
        const auto has = [](const std::vector<Tag> &tags, Tag tag) {
            return std::count(tags.begin(), tags.end(), tag) != 0;
        };
        for (const State *from : {&sent, &current})
            for (const Tag tag : from->list.applied)
                if (!has(applied, tag))
                    applied.push_back(tag);
        for (const State *from : {&sent, &current})
            for (const Tag tag : from->list.held)
                if (!has(applied, tag) && !has(held, tag))
                    held.push_back(tag);
        if (made.list.applied != applied || made.list.held != held)
            failed("other tags");
        int64_t number = std::max(sent.number, current.number);
        if (made.list.kind == Kind::Private || sent.number != current.number ||
            sent.list.kind != current.list.kind)
            ++number;
        if (made.number != number || made.rev != current.rev)
            failed("another number or rev");
    }
}
