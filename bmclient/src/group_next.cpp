// docs/groups.md, "The next state". The list is that of settle(), with what the `undo`s of the
// owner take back (group_undo.cpp) and what their other orders change. nextState() says what it
// lists, and the rest here says when it is due.
#include "group_undo.h"
#include <algorithm>
#include <bmc/group_keys.h>
#include <cstring>

namespace bmc::group {
namespace {
constexpr int64_t kDay = 86400; // in seconds
constexpr int64_t kSoon = 60;   // the chan moves this long after somebody was put out
constexpr int64_t kHour = 3600;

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
    std::vector<Fate> fates; // of the statements of the book
    std::string name, about;
    std::string doorCard, doorChecker;
    bool requests = false, closed = false, changeKey = false;
    bool ordered = false;            // an order is carried out
    std::optional<size_t> kindPlace; // of the last order that says the kind
};

// `admins` are all of them. Who is no member is passed over, and the owner is none of them.
void appoint(const std::vector<std::string> &admins, List &list) {
    list.admins.clear();
    for (const auto &admin : admins)
        if (admin != list.owner && list.members.count(admin) &&
            !std::count(list.admins.begin(), list.admins.end(), admin))
            list.admins.push_back(admin);
}
// One order on top of what those before it have made, but for its `undo`, which is in the list
// that they start from.
void carryOut(const Order &order, Draft &draft) {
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
    if (order.doorCard)
        draft.doorCard = *order.doorCard;
    if (order.doorChecker)
        draft.doorChecker = *order.doorChecker;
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
// Whether somebody who stands in the state of a private group without a key has one on the list.
bool keyFound(const List &state, const List &list) {
    return std::any_of(list.members.begin(), list.members.end(), [&state](const auto &one) {
        const auto had = state.members.find(one.first);
        return !one.second.key.empty() && had != state.members.end() && had->second.key.empty();
    });
}

Draft draftOf(const State &current, const Book &book, const std::vector<Given> &orders,
              const std::set<size_t> &crowded, const Known &known, int64_t now) {
    const Settled settled = settleUndone(book, without(orders, crowded), known, now);
    Draft draft{.list = settled.list,
                .fates = settled.fates,
                .name = current.name,
                .about = current.about,
                .doorCard = current.doorCard,
                .doorChecker = current.doorChecker,
                .requests = current.requests,
                .closed = current.closed};
    for (size_t i = 0; i < orders.size(); ++i) {
        if (orders[i].done || crowded.count(i))
            continue;
        draft.ordered = true;
        carryOut(orders[i].order, draft);
        if (orders[i].order.kind)
            draft.kindPlace = i;
    }
    if (draft.kindPlace) // behind all the others
        draft.list.kind = *orders[*draft.kindPlace].order.kind;
    giveKeys(draft.list, known, current.owner);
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
// waited for weeks has to stand in `applied` too. A done takeOver whose tag is not in `applied`
// was satisfied by another computer's state and must not be added now, or a state would be due a
// day later for nothing.
std::vector<OrderMade> madeBy(const List &state, const std::vector<Given> &orders,
                              const std::set<size_t> &crowded, int64_t now) {
    std::vector<OrderMade> made;
    for (size_t i = 0; i < orders.size(); ++i)
        if (!crowded.count(i) &&
            !(orders[i].done && !orders[i].order.takeOver.empty() &&
              !std::count(state.applied.begin(), state.applied.end(), orders[i].made.tag)))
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
                     madeBy(book.state, orders, crowded, now));
}

// --- when ----------------------------------------------------------------------------------------

// The earliest arrival among the statements of the book that `takes` wants, none later than now.
template <class Takes>
std::optional<int64_t> earliestArrival(const Book &book, const std::vector<Fate> &fates,
                                       int64_t now, const Takes &takes) {
    const int64_t published = currentOf(book).last;
    std::optional<int64_t> earliest;
    for (size_t i = 0; i < fates.size(); ++i) {
        const Statement &statement = book.statements[i].statement;
        if (!takes(statement, fates[i]))
            continue;
        // An arrival later than now is that of a clock that was ahead: it says nothing.
        const int64_t arrived = statement.arrived > now ? published : statement.arrived;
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
// only so often a day. `outAgain`: as Next has it.
int64_t movingAt(const Book &book, const List &list, const std::vector<Fate> &fates,
                 const std::set<std::string> &outAgain, int64_t now) {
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
        return !is && (was || outAgain.count(statement.address));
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

// --- a state that turns up late ------------------------------------------------------------------

// Where a list has somebody.
enum class Where { Nowhere, Member, Banned };
Where whereIs(const List &list, const std::string &person) {
    if (list.banned && list.banned->count(person))
        return Where::Banned;
    return list.members.count(person) ? Where::Member : Where::Nowhere;
}
// Who has banned somebody; empty for who is not banned.
std::string bannedBy(const List &list, const std::string &person) {
    if (list.banned)
        if (const auto ban = list.banned->find(person); ban != list.banned->end())
            return ban->second;
    return {};
}
bool isAdmin(const List &list, const std::string &person) {
    return std::count(list.admins.begin(), list.admins.end(), person) != 0;
}
// What the group has of one thing: what it has made of it since `base`, or else what `sent` says.
template <class T> const T &taken(const T &sent, const T &base, const T &current) {
    return current != base ? current : sent;
}
// The people of the three lists: each is where `current` has them if that has changed, else where
// `sent` has them, with what that list says of them. Who has banned them is part of where they are:
// no admin can lift what the owner has made their own ban.
void takePeople(const List &sent, const List &base, const List &current, List &list) {
    std::set<std::string> people;
    for (const List *one : {&sent, &base, &current}) {
        for (const auto &[person, member] : one->members)
            people.insert(person);
        if (one->banned)
            for (const auto &[person, who] : *one->banned)
                people.insert(person);
    }
    list.banned.emplace();
    for (const auto &person : people) {
        const bool moved = whereIs(current, person) != whereIs(base, person) ||
                           bannedBy(current, person) != bannedBy(base, person);
        const List &from = moved ? current : sent;
        const Where there = whereIs(from, person);
        if (there == Where::Banned && person != list.owner)
            list.banned->emplace(person, from.banned->at(person));
        if (there != Where::Member && person != list.owner) // the owner is always one
            continue;
        Member member;
        if (const auto had = from.members.find(person); had != from.members.end())
            member = had->second;
        for (const List *other : {&current, &sent, &base}) {
            const auto known = other->members.find(person);
            if (member.key.empty() && known != other->members.end())
                member.key = known->second.key;
        }
        list.members.emplace(person, std::move(member));
    }
    // Too many bans: those that `current` has not go, from the end.
    for (auto ban = list.banned->end();
         list.banned->size() > kMaxBanned && ban != list.banned->begin();) {
        --ban;
        if (!current.banned || !current.banned->count(ban->first))
            ban = list.banned->erase(ban);
    }
}
// Who of them is an admin goes the same way: those of `current` first, then the others.
void takeAdmins(const List &sent, const List &base, const List &current, List &list) {
    for (const List *from : {&current, &sent})
        for (const auto &person : from->admins) {
            if (list.admins.size() >= kMaxAdmins || isAdmin(list, person) || person == list.owner ||
                !list.members.count(person))
                continue;
            const bool now = isAdmin(current, person);
            if (now != isAdmin(base, person) ? now : isAdmin(sent, person))
                list.admins.push_back(person);
        }
}
// The tags of both, those of `sent` first: what one of the two has applied is applied.
void takeTags(const List &sent, const List &current, List &list) {
    std::set<Tag> seen;
    for (const auto *tags : {&sent.applied, &current.applied})
        for (const Tag tag : *tags)
            if (seen.insert(tag).second)
                list.applied.push_back(tag);
    for (const auto *tags : {&sent.held, &current.held})
        for (const Tag tag : *tags)
            if (seen.insert(tag).second)
                list.held.push_back(tag);
    if (list.applied.size() > kMaxApplied) // the first stand for the oldest statements
        list.applied.erase(list.applied.begin(), list.applied.end() - std::ptrdiff_t(kMaxApplied));
}
} // namespace

Answers answersOf(const std::vector<Given> &orders) {
    Answers answers;
    // In the order in which they were given, so the later word stays. A refusal of the same order
    // comes last: what is refused and allowed at once stays refused.
    for (const Given &given : orders) {
        for (const Tag tag : given.order.allow) {
            answers.refuse.erase(tag);
            answers.allow[tag] = given.given;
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
    planned.doorCard = draft.doorCard;
    planned.doorChecker = draft.doorChecker;
    planned.requests = draft.requests;
    planned.closed = draft.closed;
    planned.moves = next.moves || (draft.changeKey && draft.list.kind == Kind::Private);
    planned.full = next.full;
    planned.crowded.assign(crowded.begin(), crowded.end());
    if (current.closed)
        return planned;
    if (draft.ordered)
        planned.at = now;
    else if (next.due)
        planned.at = planned.moves ? movingAt(book, planned.list, draft.fates, next.outAgain, now)
                                   : stayingAt(book, draft.fates, now);
    // A key that has come is reason for a state of its own, an hour after the last.
    if (book.state.kind == Kind::Private && planned.list.kind == Kind::Private &&
        keyFound(book.state, planned.list)) {
        const int64_t soon = currentOf(book).last + kHour;
        planned.at = std::min(soon, planned.at.value_or(soon));
    }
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
    state.doorCard = planned.doorCard;
    state.doorChecker = planned.doorChecker;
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

State goingOn(State next, const State &from) {
    next.rev = from.rev + kGap;
    next.restored = Restored{from.rev, from.sha256, next.rev};
    return next;
}

bool wentOnFrom(const State &state, const Version &from) {
    const auto &gap = state.restored;
    return gap && state.created == from.created && gap->rev == from.rev &&
           gap->sha256 == from.sha256 && gap->next == from.rev + kGap;
}

State takenOver(const State &sent, const State &base, const State &current) {
    State made;
    made.created = current.created;
    made.rev = current.rev;
    made.title = current.title;
    made.owner = current.owner;
    made.restored = current.restored;
    made.server = current.server;
    made.name = taken(sent.name, base.name, current.name);
    made.about = taken(sent.about, base.about, current.about);
    made.doorCard = taken(sent.doorCard, base.doorCard, current.doorCard);
    made.doorChecker = taken(sent.doorChecker, base.doorChecker, current.doorChecker);
    made.requests = taken(sent.requests, base.requests, current.requests);
    made.closed = taken(sent.closed, base.closed, current.closed);
    List &list = made.list;
    list.owner = current.list.owner;
    list.kind = taken(sent.list.kind, base.list.kind, current.list.kind);
    list.history = taken(sent.list.history, base.list.history, current.list.history);
    list.limits = taken(sent.list.limits, base.list.limits, current.list.limits);
    takePeople(sent.list, base.list, current.list, list);
    takeAdmins(sent.list, base.list, current.list, list);
    takeTags(sent.list, current.list, list);
    // A number that neither of the two has had for a private chan: stateFrom() makes its keys.
    made.number = std::max(sent.number, current.number);
    made.number += list.kind == Kind::Private || sent.number != current.number ||
                   sent.list.kind != current.list.kind;
    return made;
}

bool sayTheSame(const State &a, const State &b) {
    // Who is in a list, and who banned whom.
    const auto names = [](const auto &map) {
        std::set<std::string> found;
        for (const auto &[name, entry] : map)
            found.insert(name);
        return found;
    };
    const auto banned = [](const List &list) {
        return list.banned ? *list.banned : std::map<std::string, std::string>();
    };
    const auto admins = [](const List &list) {
        return std::set<std::string>(list.admins.begin(), list.admins.end());
    };
    const List &x = a.list, &y = b.list;
    return x.kind == y.kind && x.history == y.history && x.limits == y.limits && a.name == b.name &&
           a.about == b.about && a.doorCard == b.doorCard && a.doorChecker == b.doorChecker &&
           a.requests == b.requests && a.closed == b.closed &&
           names(x.members) == names(y.members) && admins(x) == admins(y) && banned(x) == banned(y);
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
