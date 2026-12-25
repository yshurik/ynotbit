// docs/groups.md, "The next state". The list is that of settle() with what the owner's orders have
// changed, nextState() says what it lists, and the rest here says when it is due. What an `undo`
// does is in group_undo.cpp.
#include <algorithm>
#include <bmc/group_keys.h>
#include <bmc/group_next.h>
#include <cstring>

namespace bmc::group {
namespace {
constexpr int64_t kDay = 86400; // in seconds
constexpr int64_t kSoon = 60;   // the chan moves this long after somebody was put out

// --- the orders ----------------------------------------------------------------------------------

std::vector<Given> without(const std::vector<Given> &orders, const std::set<size_t> &crowded) {
    std::vector<Given> left;
    for (size_t i = 0; i < orders.size(); ++i)
        if (!crowded.count(i))
            left.push_back(orders[i]);
    return left;
}

// The list and the rest of a state with the orders that are not done carried out, but for those in
// `crowded`.
struct Draft {
    List list;
    std::vector<Fate> fates; // of the statements of the book, with what an undo refuses
    std::string name, about;
    bool requests = false, closed = false, changeKey = false;
    bool ordered = false;            // an order is carried out
    std::optional<size_t> kindPlace; // of the last order that says the kind
    std::vector<std::string> keyless;
};

// What waits of what the undo takes back is refused with it.
void refuseWaiting(const Undo &undo, const Book &book, std::vector<Fate> &fates) {
    for (size_t i = 0; i < fates.size(); ++i)
        if (fates[i] == Fate::Waits && takesBack(undo, book.statements[i].statement))
            fates[i] = Fate::Refused;
}
// Whom the admin has let in goes. Then those come back for whom there is room, in the order of
// their addresses.
void applyUndo(const Undone &undone, List &list) {
    for (const auto &person : undone.out)
        list.members.erase(person);
    const size_t room = list.kind == Kind::Private ? kMaxPrivateMembers : kMaxPublicMembers;
    for (const auto &[person, member] : undone.back)
        if (list.members.size() < room)
            list.members.emplace(person, member);
    for (const auto &[person, whose] : undone.bans) // none where the box stayed closed
        if (whose.empty())
            list.banned->erase(person);
        else
            (*list.banned)[person] = whose;
}
// `admins` are all of them. Who is no member is passed over, and the owner is none of them.
void appoint(const std::vector<std::string> &admins, List &list) {
    list.admins.clear();
    for (const auto &admin : admins)
        if (admin != list.owner && list.members.count(admin) &&
            !std::count(list.admins.begin(), list.admins.end(), admin))
            list.admins.push_back(admin);
}
// One order on top of what those before it have made, `undo` first.
void carryOut(const Order &order, Draft &draft, const Book &book, const std::vector<Given> &left,
              const Known &known, int64_t now) {
    if (order.undo) {
        applyUndo(undoneBy(*order.undo, left, draft.list, book, known, now), draft.list);
        refuseWaiting(*order.undo, book, draft.fates);
    }
    if (order.admins)
        appoint(*order.admins, draft.list);
    if (order.name)
        draft.name = *order.name;
    if (order.about)
        draft.about = *order.about;
    if (order.requests)
        draft.requests = *order.requests;
    if (order.history)
        draft.list.history = *order.history;
    if (order.limits)
        draft.list.limits = *order.limits;
    draft.closed |= order.close;
    draft.changeKey |= order.changeKey;
}

// --- the keys ------------------------------------------------------------------------------------

// Whoever has no key on the list gets the one that the store has. The owner's stands in their
// record too.
void giveKeys(List &list, const Known &known, const OwnerRecord &owner) {
    for (auto &[person, member] : list.members) {
        if (!member.key.empty())
            continue;
        if (const auto had = known.people.find(person); had != known.people.end())
            member.key = had->second.key;
        if (member.key.empty() && person == list.owner)
            member.key = owner.keys.encryption;
    }
}
// A private group holds nobody without a key, an admin neither. Those left out.
std::vector<std::string> leaveOutKeyless(List &list) {
    std::vector<std::string> keyless;
    for (const auto &[person, member] : list.members)
        if (member.key.empty())
            keyless.push_back(person);
    for (const auto &person : keyless)
        list.members.erase(person);
    std::erase_if(list.admins, [&list](const auto &admin) { return !list.members.count(admin); });
    return keyless;
}

Draft draftOf(const State &current, const Book &book, const std::vector<Given> &orders,
              const std::set<size_t> &crowded, const Known &known, int64_t now) {
    const std::vector<Given> left = without(orders, crowded);
    const Settled settled = settle(book, answersOf(left));
    Draft draft{.list = settled.list,
                .fates = settled.fates,
                .name = current.name,
                .about = current.about,
                .requests = current.requests,
                .closed = current.closed};
    for (size_t i = 0; i < orders.size(); ++i) {
        if (orders[i].done || crowded.count(i))
            continue;
        draft.ordered = true;
        carryOut(orders[i].order, draft, book, left, known, now);
        if (orders[i].order.kind)
            draft.kindPlace = i;
    }
    if (draft.kindPlace) // behind all the others
        draft.list.kind = *orders[*draft.kindPlace].order.kind;
    giveKeys(draft.list, known, current.owner);
    if (draft.list.kind == Kind::Private && book.state.kind == Kind::Public)
        draft.keyless = leaveOutKeyless(draft.list);
    return draft;
}

// --- what the next state lists -------------------------------------------------------------------

// The state's list without the tags that have stood there for 28 days and belong to nothing that is
// known.
List withoutOldTags(const Book &book, const std::vector<Given> &orders, const Known &known) {
    std::set<Tag> ours;
    for (const auto &seen : book.statements)
        ours.insert(seen.statement.tag);
    for (const auto &statement : known.dropped)
        ours.insert(statement.tag);
    for (const auto &given : orders)
        ours.insert(given.made.tag);
    List list = book.state;
    const auto forgotten = [&](Tag tag) { return known.old.count(tag) && !ours.count(tag); };
    std::erase_if(list.applied, forgotten);
    std::erase_if(list.held, forgotten);
    return list;
}
// The orders that are done, and those that are carried out now with the time of now: one that has
// waited for weeks has to stand in `applied` too.
std::vector<OrderMade> madeBy(const std::vector<Given> &orders, const std::set<size_t> &crowded,
                              int64_t now) {
    std::vector<OrderMade> made;
    for (size_t i = 0; i < orders.size(); ++i)
        if (!crowded.count(i))
            made.push_back({orders[i].done ? orders[i].made.time : now * 1000, orders[i].made.tag});
    return made;
}
// nextState() of the statements of the book and of what was dropped, which counts as ignored. A
// copy of what the book has is left to the book.
Next nextOf(const Book &book, const List &draft, const std::vector<Fate> &fates,
            const std::vector<Given> &orders, const std::set<size_t> &crowded, const Known &known,
            int64_t now) {
    std::vector<Statement> statements;
    std::vector<Fate> theirs = fates;
    const auto earlier = [](const Statement *a, const Statement *b) { return later(*b, *a); };
    std::set<const Statement *, decltype(earlier)> inBook(earlier);
    for (const auto &seen : book.statements) {
        statements.push_back(seen.statement);
        inBook.insert(&seen.statement);
    }
    for (const auto &statement : known.dropped)
        if (!inBook.count(&statement)) {
            statements.push_back(statement);
            theirs.push_back(Fate::Ignored);
        }
    return nextState(withoutOldTags(book, orders, known), draft, statements, theirs, now,
                     madeBy(orders, crowded, now));
}

// --- when ----------------------------------------------------------------------------------------

// The earliest arrival among the statements of the book that `takes` wants, none later than now.
template <class Takes>
std::optional<int64_t> earliestArrival(const Book &book, const std::vector<Fate> &fates,
                                       int64_t now, const Takes &takes) {
    std::optional<int64_t> earliest;
    for (size_t i = 0; i < fates.size(); ++i) {
        const Statement &statement = book.statements[i].statement;
        if (!takes(statement, fates[i]))
            continue;
        const int64_t arrived = std::min(statement.arrived, now);
        earliest = std::min(arrived, earliest.value_or(arrived));
    }
    return earliest;
}
// How often the group has taken a new number on this day: each state against the next older one, by
// the P with which it was first seen.
int64_t newNumbers(const Book &book, int64_t day) {
    std::vector<const SeenState *> states;
    for (const SeenState &state : book.states)
        states.push_back(&state);
    std::sort(states.begin(), states.end(),
              [](const SeenState *a, const SeenState *b) { return newer(a->version, b->version); });
    int64_t count = 0;
    for (size_t i = 0; i + 1 < states.size(); ++i)
        count += states[i]->first / kDay == day && states[i]->number != states[i + 1]->number;
    return count;
}
// The chan moves soon after somebody is put out, or comes where newcomers may not read back, but
// only so often a day.
int64_t movingAt(const Book &book, const List &list, const std::vector<Fate> &fates, int64_t now) {
    const int64_t published = currentOf(book).last;
    const int64_t often = book.state.limits.keyChanges;
    // Never by itself: it goes with the state that would be said again anyway, so that no removal
    // grows so old that it is forgotten.
    if (often == 0)
        return published + kStateAgain;
    if (newNumbers(book, now / kDay) >= often)
        return (now / kDay + 1) * kDay;
    const auto moves = [&](const Statement &statement, Fate fate) {
        if (fate != Fate::Counts || statement.act == Cmd::Unban)
            return false;
        const bool was = book.state.members.count(statement.address) != 0;
        const bool is = list.members.count(statement.address) != 0;
        if (statement.act == Cmd::Add)
            return !list.history && !was && is;
        return was && !is;
    };
    const auto first = earliestArrival(book, fates, now, moves);
    return first ? *first + kSoon : published + kDay;
}
// A day after the first of what the state does not have yet.
int64_t stayingAt(const Book &book, const std::vector<Fate> &fates, int64_t now) {
    std::set<Tag> had(book.state.applied.begin(), book.state.applied.end());
    had.insert(book.state.held.begin(), book.state.held.end());
    const auto news = [&had](const Statement &statement, Fate fate) {
        return (fate == Fate::Counts || fate == Fate::Waits || fate == Fate::Refused) &&
               !had.count(statement.tag);
    };
    const auto first = earliestArrival(book, fates, now, news);
    // A day after the last P, so that no reason this does not know of makes states without end.
    return first ? *first + kDay : currentOf(book).last + kDay;
}

// --- the keys of a chan --------------------------------------------------------------------------

ChanKeys keysOf(const Identity &chan) {
    ChanKeys keys;
    std::memcpy(keys.key.data(), chan.keys.data() + 32, 32);
    keys.signing = publicKeys(chan).signing;
    return keys;
}
ChanKeys copyOf(const ChanKeys &from) {
    ChanKeys keys;
    std::memcpy(keys.key.data(), from.key.data(), 32);
    keys.signing = from.signing;
    return keys;
}
} // namespace

Answers answersOf(const std::vector<Given> &orders) {
    Answers answers;
    // In the order in which they were given, so the later word stays. A refusal of the same order
    // comes last: what is refused and allowed at once stays refused.
    for (const Given &given : orders) {
        for (const Tag tag : given.order.allow) {
            answers.refuse.erase(tag);
            answers.allow.insert(tag);
        }
        for (const Tag tag : given.order.refuse) {
            answers.allow.erase(tag);
            answers.refuse.insert(tag);
        }
    }
    return answers;
}

Planned planNext(const State &current, const Book &book, const std::vector<Given> &orders,
                 const Known &known, int64_t now) {
    std::set<size_t> crowded;
    Draft draft = draftOf(current, book, orders, crowded, known, now);
    // An order that would make a private group of too many is not carried out at all, and
    // everything is worked out without it.
    while (book.state.kind == Kind::Public && draft.list.kind == Kind::Private &&
           draft.list.members.size() > kMaxPrivateMembers) {
        crowded.insert(*draft.kindPlace);
        draft = draftOf(current, book, orders, crowded, known, now);
    }
    const Next next = nextOf(book, draft.list, draft.fates, orders, crowded, known, now);

    Planned planned;
    planned.list = draft.list;
    planned.list.applied = next.applied;
    planned.list.held = next.held;
    planned.name = draft.name;
    planned.about = draft.about;
    planned.requests = draft.requests;
    planned.closed = draft.closed;
    planned.moves = next.moves || (draft.changeKey && draft.list.kind == Kind::Private);
    planned.full = next.full;
    planned.crowded.assign(crowded.begin(), crowded.end());
    planned.keyless = draft.keyless;
    if (current.closed)
        return planned;
    if (draft.ordered)
        planned.at = now;
    else if (next.due)
        planned.at = planned.moves ? movingAt(book, planned.list, draft.fates, now)
                                   : stayingAt(book, draft.fates, now);
    return planned;
}

State stateFrom(const State &current, const Planned &planned, IdentityRef coordinator) {
    State state;
    state.created = current.created;
    state.rev = current.rev + 1;
    state.number = current.number + planned.moves;
    state.closed = planned.closed;
    state.requests = planned.requests;
    state.name = planned.name;
    state.title = current.title;
    state.about = planned.about;
    state.restored = current.restored;
    state.owner = current.owner;
    state.list = planned.list;
    state.server = current.server;
    if (state.list.kind == Kind::Public)
        return state;
    // The chan's key stays as long as its number does.
    if (!planned.moves && current.chan) {
        state.chan = copyOf(*current.chan);
        return state;
    }
    std::vector<std::string> members;
    for (const auto &[person, member] : state.list.members)
        members.push_back(person);
    state.chan = keysOf(privateChan(coordinator, state.created, state.number, std::move(members)));
    return state;
}

State newGroup(IdentityRef owner, IdentityRef coordinator, const std::string &title, Kind kind,
               int64_t created) {
    State state;
    state.created = created;
    state.number = 1;
    state.title = title;
    state.owner = signOwner(owner, coordinator.address, created);
    state.list.kind = kind;
    state.list.owner = state.owner.address;
    state.list.members[state.list.owner] = {int(created / kDay), state.list.owner,
                                            state.owner.keys.encryption};
    state.list.banned.emplace();
    return state;
}

Book newBook(const State &first, const std::string &coordinator, int64_t now) {
    Book book;
    book.coordinator = coordinator;
    book.state = first.list;
    book.requests = first.requests;
    // Anybody can work out the chan of a public group. That of a private one takes the
    // coordinator's keys.
    const std::string chan = first.list.kind == Kind::Public
                                 ? publicChan(coordinator, first.created, first.number).address
                                 : std::string();
    book.states.push_back({versionOf(first), first.number, chan, true, first.closed, now, now});
    for (const auto &[person, member] : first.list.members)
        book.once[person] = 0;
    return book;
}
} // namespace bmc::group
