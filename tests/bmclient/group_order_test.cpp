// All programs with the same states, the same P and the same statements come to the same list, in
// whatever order these came (docs/groups.md, "The list" and "What a program takes from the
// chan"). A small program does with judge() and listAfter() what the document asks of one, step by
// step, and is given the states and the statements of random groups in many orders. settle() of
// all that has come has to say the same after each step.
#include <algorithm>
#include <bmc/group_book.h>
#include <bmc/group_chan.h>
#include <bmc/group_rules.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace bmc::group;

namespace {
constexpr int64_t kHour = 3600, kDay = 86400; // in seconds
constexpr int64_t kP = 1800000000;            // the time of the first state, at 08:00 of a day
constexpr int kGroups = 5000;
constexpr std::string_view kChans[] = {"chan1", "chan2", "chan3", "chan4", "chan5"};

// --- random groups ------------------------------------------------------------------------------

// The owner, the two admins and the two members of the first state, and two strangers to it.
const std::vector<std::string> kPeople{"alice", "ben", "carol", "dave", "erin", "frank", "gina"};

struct Given { // a state
    List list;
    int64_t published = 0; // its P
    bool closed = false;
    size_t chan = 0;
    int rev = 1; // the same for a state that is said again, whose P is later
};
struct Sent { // a statement, in the chan of one of the states
    Statement statement;
    size_t chan = 0;
};
// One to three states, the newer ones often in another chan, perhaps one of them said again, and
// what was said. The states stand in the order of `rev`, and of P where one was said again.
struct World {
    std::vector<Given> states;
    std::vector<Sent> sent;
};

// The distributions of the library differ between platforms, so the engine is used as it is.
using Random = std::mt19937;
size_t below(Random &random, size_t n) {
    return random() % n;
}
bool oneIn(Random &random, size_t n) {
    return below(random, n) == 0;
}
const std::string &someone(Random &random) {
    return kPeople[below(random, kPeople.size())];
}
// std::shuffle differs between platforms.
template <class T> void shuffle(Random &random, std::vector<T> &all) {
    for (size_t i = all.size(); i > 1; --i)
        std::swap(all[i - 1], all[below(random, i)]);
}

// A list that says nothing but who owns the group, with a day's limit on letting people in.
List emptyList(Random &random) {
    constexpr int64_t adds[] = {1, 2, 50};
    List list;
    list.kind = oneIn(random, 2) ? Kind::Private : Kind::Public;
    list.owner = "alice";
    list.banned.emplace();
    list.limits.add = adds[below(random, 3)];
    return list;
}
Given firstState(Random &random) {
    Given state;
    state.list = emptyList(random);
    state.published = kP;
    state.list.admins = {"ben", "carol"};
    for (const char *name : {"alice", "ben", "carol", "dave", "erin"})
        state.list.members[name] = {100, "alice", {}};
    if (oneIn(random, 2))
        (*state.list.banned)["gina"] = oneIn(random, 2) ? "alice" : "ben";
    return state;
}
// Other members and admins than the first had. In the chan of the state before or in a new one.
Given nextState(Random &random, const Given &before) {
    constexpr int64_t gaps[] = {kHour, kDay, 5 * kDay, 9 * kDay};
    Given state;
    state.list = emptyList(random);
    state.published = before.published + gaps[below(random, 4)];
    state.closed = oneIn(random, 4);
    state.chan = before.chan + (oneIn(random, 3) ? 0 : 1);
    state.rev = before.rev + 1;
    List &list = state.list;
    list.members["alice"] = {100, "alice", {}};
    for (size_t i = 1; i < kPeople.size(); ++i) {
        const std::string &name = kPeople[i];
        if (below(random, 3) < 2) {
            list.members[name] = {101, "alice", {}};
            if (oneIn(random, 3))
                list.admins.push_back(name);
        } else if (oneIn(random, 3)) {
            (*list.banned)[name] = oneIn(random, 2) ? "alice" : "ben";
        }
    }
    return state;
}
// Mostly by the owner or an admin of the first state, made around the time of one of the states and
// sent in the chan of one of them.
Sent statement(Random &random, const std::vector<Given> &states) {
    // Adds and leaves twice as often: their order matters most.
    constexpr Cmd acts[] = {Cmd::Add,   Cmd::Add,   Cmd::Remove, Cmd::Ban,
                            Cmd::Unban, Cmd::Leave, Cmd::Leave};
    constexpr int64_t offsets[] = {-kHour, -5, 5, kHour, kDay, 7 * kDay, 9 * kDay};
    constexpr int64_t delays[] = {3, 3, kHour, kDay};
    Sent sent;
    Statement &s = sent.statement;
    s.act = acts[below(random, 7)];
    if (s.act == Cmd::Leave) {
        // Half of them by an admin, the others by anybody, also by a stranger who was let in.
        s.author = oneIn(random, 2) ? kPeople[1 + below(random, 2)] : someone(random);
        s.address = s.author;
    } else {
        s.author = below(random, 5) < 4 ? kPeople[below(random, 3)] : someone(random);
        s.address = someone(random);
    }
    sent.chan = states[below(random, states.size())].chan;
    const int64_t made = states[below(random, states.size())].published + offsets[below(random, 7)];
    s.time = made * 1000 + int64_t(below(random, 1000));
    s.arrived = made + delays[below(random, 4)];
    s.tag = random();
    return sent;
}
// `revs` states and `count` statements. 0: one to three states, two or three statements.
World randomWorld(Random &random, size_t revs = 0, size_t count = 0) {
    World world;
    world.states.push_back(firstState(random));
    if (!revs)
        revs = oneIn(random, 2) ? 1 : 2 + below(random, 2);
    while (world.states.size() < revs)
        world.states.push_back(nextState(random, world.states.back()));
    if (!count)
        count = 2 + (revs < 3 ? below(random, 2) : 0);
    for (size_t i = 0; i < count; ++i)
        world.sent.push_back(statement(random, world.states));
    for (Given &state : world.states) // a part of what was said has been taken in
        for (const Sent &one : world.sent)
            if (state.rev > 1 && oneIn(random, 4))
                state.list.applied.push_back(one.statement.tag);
    if (revs > 1 && oneIn(random, 4)) {
        const size_t which = below(random, revs);
        Given again = world.states[which];
        again.published += oneIn(random, 2) ? 3 * kDay : 14 * kDay;
        world.states.insert(world.states.begin() + std::ptrdiff_t(which) + 1, std::move(again));
    }
    return world;
}

// --- a program ----------------------------------------------------------------------------------

// listAfter() of a state with some of the statements, a bit for each, worked out once for all
// orders.
class Lists {
  public:
    explicit Lists(const World &world) : world_(world) {}
    const List &of(size_t state, unsigned taken) {
        const auto [made, fresh] = made_.try_emplace({state, taken});
        if (fresh) {
            std::vector<Statement> statements;
            for (size_t i = 0; i < world_.sent.size(); ++i)
                if (taken >> i & 1)
                    statements.push_back(world_.sent[i].statement);
            const Given &given = world_.states[state];
            made->second = listAfter(given.list, given.published, statements).list;
        }
        return made->second;
    }

  private:
    const World &world_;
    std::map<std::pair<size_t, unsigned>, List> made_;
};

// What a program does with what comes, in the words of docs/groups.md. The things that come are
// numbered: the states of the world first, then its statements.
class Program {
  public:
    Program(const World &world, Lists &lists) : world_(world), lists_(lists) {}

    const List &list() {
        return lists_.of(size_t(newest_), taken_);
    }
    void get(size_t thing) {
        const size_t states = world_.states.size();
        const bool state = thing < states;
        if (state)
            seen_.push_back(thing);
        else
            came_ |= 1u << (thing - states);
        if (state && int(thing) > newest_) {
            newest_ = int(thing);
            std::set<std::string> newcomers; // everything is judged again all the same
            notice(newcomers);
        }
        if (newest_ < 0)
            return; // there is nothing to judge by yet
        // What can be opened and has not been judged, and with a state everything.
        std::vector<size_t> open;
        for (size_t i = 0; i < world_.sent.size(); ++i)
            if (canOpen(i) && (state || !(judged_ >> i & 1)))
                open.push_back(i);
        for (int rounds = 0; !open.empty(); ++rounds) {
            CHECK(rounds < 20); // it has to come to an end
            bool changed = false;
            std::set<std::string> newcomers;
            for (const size_t i : open) {
                judged_ |= 1u << i;
                if (takes(i) != bool(taken_ >> i & 1)) {
                    taken_ ^= 1u << i;
                    changed = true;
                    notice(newcomers);
                }
            }
            // With a state everything again, until nothing changes. Else what was dropped of those
            // who have become a member or an admin.
            open.clear();
            for (size_t i = 0; i < world_.sent.size(); ++i) {
                const bool theirs =
                    !(taken_ >> i & 1) && newcomers.count(world_.sent[i].statement.author) > 0;
                if (canOpen(i) && ((state && changed) || theirs))
                    open.push_back(i);
            }
        }
    }

  private:
    // Nobody has given the program the key of a chan before one of its states came.
    bool canOpen(size_t i) const {
        return (came_ >> i & 1) && std::any_of(seen_.begin(), seen_.end(), [&](size_t state) {
                   return world_.states[state].chan == world_.sent[i].chan;
               });
    }
    // The earliest P it has seen of a state that is newer than every one that `fits`.
    template <class Fits> int64_t firstNewerThan(Fits fits) const {
        int last = 0;
        for (const size_t state : seen_)
            if (fits(world_.states[state]))
                last = std::max(last, world_.states[state].rev);
        int64_t earliest = INT64_MAX;
        for (const size_t state : seen_)
            if (world_.states[state].rev > last)
                earliest = std::min(earliest, world_.states[state].published);
        return earliest;
    }
    // Keeps up with the list: who went out of it, and who has come in or become an admin.
    void notice(std::set<std::string> &newcomers) {
        const List &now = list();
        for (const auto &name : members_)
            if (!now.members.count(name))
                wentOut_.try_emplace(name, world_.states[size_t(newest_)].published);
        std::set<std::string> members;
        for (const auto &[name, member] : now.members) {
            members.insert(name);
            wentOut_.erase(name);
            if (!members_.count(name))
                newcomers.insert(name);
        }
        for (const auto &name : now.admins)
            if (!admins_.count(name))
                newcomers.insert(name);
        members_ = std::move(members);
        admins_ = {now.admins.begin(), now.admins.end()};
    }
    bool takes(size_t i) {
        const Sent &sent = world_.sent[i];
        const Statement &s = sent.statement;
        const Given &newest = world_.states[size_t(newest_)];
        Place place{list(), newest.list, "coordinator", kChans[sent.chan]};
        if (newest.chan != sent.chan)
            place.left =
                firstNewerThan([&](const Given &state) { return state.chan == sent.chan; });
        if (newest.closed)
            place.closed = firstNewerThan([](const Given &state) { return !state.closed; });
        if (const auto out = wentOut_.find(s.author); out != wentOut_.end())
            place.wentOut = out->second;
        const Arrival arrival{s.act, s.author, s.time, s.time / 1000 + lifeOf(s.act), s.arrived, 0};
        return judge(arrival, place, [](int64_t) { return Taken{}; }) == Verdict::Take;
    }

    const World &world_;
    Lists &lists_;
    int newest_ = -1;                            // the newest state it has, with the latest P
    std::vector<size_t> seen_;                   // the states that came
    unsigned came_ = 0, judged_ = 0, taken_ = 0; // statements, a bit for each
    std::set<std::string> members_, admins_;     // of the list
    std::map<std::string, int64_t> wentOut_;     // of who was a member and is none now
};

// --- what a failure shows -----------------------------------------------------------------------

std::string peopleText(const List &list) {
    std::vector<std::string> admins = list.admins;
    std::sort(admins.begin(), admins.end());
    std::string out = "admins";
    for (const auto &admin : admins)
        out += ' ' + admin;
    out += "; members";
    for (const auto &[name, member] : list.members)
        out += ' ' + name + ':' + std::to_string(member.day) + ':' + member.by;
    out += "; banned";
    for (const auto &[name, by] : *list.banned)
        out += ' ' + name + ':' + by;
    return out;
}
std::string when(int64_t seconds) {
    return "P" + std::string(seconds < kP ? "" : "+") + std::to_string(seconds - kP);
}
std::string worldText(const World &world) {
    constexpr const char *acts[] = {"", "", "add", "remove", "ban", "unban", "leave"};
    std::string out;
    for (size_t i = 0; i < world.states.size(); ++i) {
        const Given &state = world.states[i];
        out += "\n  state " + std::to_string(i) + " (rev " + std::to_string(state.rev) + ", chan " +
               std::to_string(state.chan) + "), " +
               (state.list.kind == Kind::Private ? "private" : "public") +
               (state.closed ? ", closed" : "") + ", P " + when(state.published) + ", add " +
               std::to_string(state.list.limits.add) + ": " + peopleText(state.list) + "; applied";
        for (const Tag tag : state.list.applied)
            out += ' ' + std::to_string(tag);
    }
    for (size_t i = 0; i < world.sent.size(); ++i) {
        const Statement &s = world.sent[i].statement;
        out += "\n  statement " + std::to_string(i) + " (chan " +
               std::to_string(world.sent[i].chan) + "): " + s.author + " " + acts[int(s.act)] +
               " " + s.address + ", made " + when(s.time / 1000) + ", arrived " + when(s.arrived) +
               ", tag " + std::to_string(s.tag);
    }
    return out;
}
std::string orderText(const World &world, const std::vector<size_t> &order) {
    std::string out;
    for (const size_t thing : order)
        out += thing < world.states.size()
                   ? " state" + std::to_string(thing)
                   : " statement" + std::to_string(thing - world.states.size());
    return out;
}

// --- a book -------------------------------------------------------------------------------------

// What a program has of the world after the things in `came`, a bit for each. What it cannot open
// yet is not in it, and two states of one rev are one that came with two P.
Book bookOf(const World &world, unsigned came) {
    Book book;
    book.coordinator = "coordinator";
    const size_t states = world.states.size();
    for (size_t i = 0; i < states; ++i) {
        if (!(came >> i & 1))
            continue;
        const Given &given = world.states[i];
        auto seen = std::find_if(book.states.begin(), book.states.end(), [&](const SeenState &one) {
            return one.version.rev == given.rev;
        });
        if (seen == book.states.end()) {
            book.states.push_back({{1, given.rev, {}},
                                   int64_t(given.chan) + 1,
                                   std::string(kChans[given.chan]),
                                   true,
                                   given.closed,
                                   given.published,
                                   given.published});
            seen = book.states.end() - 1;
        }
        seen->first = std::min(seen->first, given.published);
        seen->last = std::max(seen->last, given.published);
        // The states stand in the order of their revs, so the last one here is the newest.
        book.state = given.list;
        for (const auto &[name, member] : given.list.members)
            book.once[name] = size_t(seen - book.states.begin());
    }
    for (size_t i = 0; i < world.sent.size(); ++i) {
        const Sent &sent = world.sent[i];
        const bool open =
            std::any_of(book.states.begin(), book.states.end(),
                        [&](const SeenState &one) { return one.chan == kChans[sent.chan]; });
        if ((came >> (states + i) & 1) && open) {
            const Statement &s = sent.statement;
            book.statements.push_back(
                {s, s.time / 1000 + lifeOf(s.act), std::string(kChans[sent.chan])});
        }
    }
    // The order in which a book has things plays no part, so it gets a mixed one. `once` goes
    // along with the states.
    Random random(came);
    std::vector<size_t> from(book.states.size()), to(book.states.size());
    std::iota(from.begin(), from.end(), size_t(0));
    shuffle(random, from);
    std::vector<SeenState> mixed;
    for (const size_t i : from) {
        to[i] = mixed.size();
        mixed.push_back(std::move(book.states[i]));
    }
    book.states = std::move(mixed);
    for (auto &[name, place] : book.once)
        place = to[place];
    shuffle(random, book.statements);
    return book;
}
// Who is who by settle() of that, worked out once for each set of things, not once for each order.
class Books {
  public:
    explicit Books(const World &world) : world_(world) {}
    const std::string &people(unsigned came) {
        const auto [made, fresh] = made_.try_emplace(came);
        if (fresh)
            made->second = peopleText(settle(bookOf(world_, came)).list);
        return made->second;
    }

  private:
    const World &world_;
    std::map<unsigned, std::string> made_;
};

// Gives a new program the things in this order. After each, as soon as there is a state, settle()
// of all that has come has to say what the program says. Its list at the end.
std::string follow(const World &world, Lists &lists, Books &books, const std::vector<size_t> &order,
                   int group) {
    const unsigned stateBits = (1u << world.states.size()) - 1;
    Program program(world, lists);
    unsigned came = 0;
    for (size_t i = 0; i < order.size(); ++i) {
        program.get(order[i]);
        came |= 1u << order[i];
        if (!(came & stateBits))
            continue; // there is no list before the first state
        const std::string stepped = peopleText(program.list());
        if (stepped != books.people(came))
            bmc::test::fail(
                __FILE__, __LINE__,
                "group " + std::to_string(group) + ": settle() differs" + worldText(world) +
                    "\n  after" +
                    orderText(world, {order.begin(), order.begin() + std::ptrdiff_t(i) + 1}) +
                    "\n  program: " + stepped + "\n  settle: " + books.people(came));
    }
    return peopleText(program.list());
}
} // namespace

TEST(group_order_one_list) {
    Random random(1);
    for (int group = 0; group < kGroups; ++group) {
        const World world = randomWorld(random);
        Lists lists(world);
        Books books(world);
        std::vector<size_t> order(world.states.size() + world.sent.size()), first;
        std::iota(order.begin(), order.end(), size_t(0));
        std::string wanted;
        do {
            const std::string got = follow(world, lists, books, order, group);
            if (first.empty()) {
                first = order;
                wanted = got;
            } else if (got != wanted) {
                bmc::test::fail(__FILE__, __LINE__,
                                "group " + std::to_string(group) + " has two lists" +
                                    worldText(world) + "\n  order" + orderText(world, first) +
                                    ": " + wanted + "\n  order" + orderText(world, order) + ": " +
                                    got);
            }
        } while (std::next_permutation(order.begin(), order.end()));
    }
}

TEST(group_order_bigger_groups) {
    Random random(2);
    for (int group = 0; group < 1500; ++group) {
        // Drawn one after the other: the order in which arguments are worked out differs between
        // compilers.
        const size_t states = 1 + below(random, 4);
        const size_t statements = 2 + below(random, 9);
        const World world = randomWorld(random, states, statements);
        Lists lists(world);
        Books books(world);
        std::vector<size_t> order(world.states.size() + world.sent.size());
        std::iota(order.begin(), order.end(), size_t(0));
        for (int times = 0; times < 3; ++times) {
            shuffle(random, order);
            follow(world, lists, books, order, group);
        }
    }
}
