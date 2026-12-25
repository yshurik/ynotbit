// What an `undo` of the owner does to a list (docs/groups.md, "The next state"): whom the admin has
// let in goes, whom nobody but the admin has put out comes back, and the admin's bans are lifted.
#include <algorithm>
#include <bmc/group_next.h>

namespace bmc::group {
namespace {
constexpr int64_t kDay = 86400;      // in seconds
constexpr int64_t kKept = 28 * kDay; // how long a statement stays known

bool spares(const Undo &undo, const std::string &person) {
    return std::count(undo.except.begin(), undo.except.end(), person) != 0;
}
bool doneOrCounts(Fate fate) {
    return fate == Fate::Done || fate == Fate::Counts;
}

// A statement as an undo sees it: once, however many copies of it came.
struct Heard {
    const Statement *statement;
    Fate fate;
    int64_t arrived; // of the copy that arrived first
};
// By whom they are about.
using Words = std::map<std::string, std::vector<Heard>>;
Words wordsOf(const Book &book, const std::vector<Fate> &fates) {
    // later() ranks copies, and only them, as equal.
    const auto earlier = [](const Statement *a, const Statement *b) { return later(*b, *a); };
    std::map<const Statement *, Heard, decltype(earlier)> once(earlier);
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const auto [found, fresh] = once.try_emplace(&s, Heard{&s, fates[i], s.arrived});
        if (!fresh)
            found->second.arrived = std::min(found->second.arrived, s.arrived);
    }
    Words words;
    for (const auto &[statement, heard] : once)
        words[statement->address].push_back(heard);
    return words;
}
// The fates of the statements of the book. An admin who has been dismissed is looked at as if they
// were one still, so the owner can dismiss first and see the damage then.
std::vector<Fate> fatesFor(const Undo &undo, const Book &book, const Answers &answers) {
    std::vector<Fate> fates = settle(book, answers).fates;
    const auto &admins = book.state.admins;
    if (std::count(admins.begin(), admins.end(), undo.admin))
        return fates;
    Book withAdmin = book;
    withAdmin.state.admins.push_back(undo.admin);
    const std::vector<Fate> asAdmin = settle(withAdmin, answers).fates;
    for (size_t i = 0; i < fates.size(); ++i)
        if (book.statements[i].statement.author == undo.admin)
            fates[i] = asAdmin[i];
    return fates;
}

// Whether `undo`, or another undo of these orders, takes this back. One that is done has taken back
// what was said until its time.
bool takenBack(const Statement &statement, const Undo &undo, const std::vector<Given> &orders) {
    return takesBack(undo, statement) ||
           std::any_of(orders.begin(), orders.end(), [&statement](const Given &given) {
               return given.order.undo && takesBack(*given.order.undo, statement) &&
                      (!given.done || statement.time / 1000 <= given.made.time / 1000);
           });
}

// --- bans ----------------------------------------------------------------------------------------

// Whether `undo` lifts a ban of its admin about somebody: one of their bans is taken back, or it
// reaches so far back that there need not be one any more.
bool liftsBan(const Undo &undo, const std::string &person, const std::vector<Heard> &about,
              int64_t now) {
    if (spares(undo, person))
        return false;
    bool known = false;
    for (const Heard &one : about) {
        const Statement &s = *one.statement;
        if (s.act != Cmd::Ban || s.author != undo.admin)
            continue;
        if (takesBack(undo, s))
            return true;
        known = true;
    }
    return !known && undo.since < now - kKept;
}
bool unbannedLater(const std::vector<Heard> &about, const Statement &ban) {
    return std::any_of(about.begin(), about.end(), [&ban](const Heard &one) {
        return one.statement->act == Cmd::Unban && later(*one.statement, ban);
    });
}
// Whose the ban is when the admin's goes: somebody else's that stands, the owner's before the
// earliest. "": nobody's, it is lifted.
std::string banAfter(const std::vector<Heard> &about, const Undo &undo,
                     const std::vector<Given> &orders, const std::string &owner) {
    const Statement *first = nullptr;
    for (const Heard &one : about) {
        const Statement &s = *one.statement;
        if (s.act != Cmd::Ban || s.author == undo.admin || !doneOrCounts(one.fate) ||
            takenBack(s, undo, orders) || unbannedLater(about, s))
            continue;
        if (s.author == owner)
            return owner;
        if (!first || later(*first, s))
            first = &s;
    }
    return first ? first->author : std::string();
}

// --- who comes back ------------------------------------------------------------------------------

// The latest `add` about somebody that is done or counts, or nullptr.
const Statement *lastAdd(const std::vector<Heard> &about) {
    const Statement *last = nullptr;
    for (const Heard &one : about)
        if (one.statement->act == Cmd::Add && doneOrCounts(one.fate) &&
            (!last || later(*one.statement, *last)))
            last = one.statement;
    return last;
}
// Whether this speaks against them: a removal or a ban, or their leave whatever has become of it,
// which the last add has not overtaken. `had`: the first P of the newest state that had them. What
// its maker knew has no say any more.
bool speaksAgainst(const Heard &one, const Statement *add, const std::optional<int64_t> &had) {
    const Statement &s = *one.statement;
    const bool against = s.act == Cmd::Leave ||
                         ((s.act == Cmd::Remove || s.act == Cmd::Ban) && doneOrCounts(one.fate));
    return against && (!add || later(s, *add)) && !(had && one.arrived < *had);
}
// Whether the admin's words alone keep them out: one of them speaks against, and all that do are
// taken back.
bool keptOutByAdmin(const std::vector<Heard> &about, const std::optional<int64_t> &had,
                    const Undo &undo, const std::vector<Given> &orders) {
    const Statement *add = lastAdd(about);
    bool admins = false;
    for (const Heard &one : about) {
        if (!speaksAgainst(one, add, had))
            continue;
        if (!takenBack(*one.statement, undo, orders))
            return false;
        admins |= takesBack(undo, *one.statement);
    }
    return admins;
}
// Whose ban is still on somebody when the other undos of these orders are through too: each that
// is to be carried out lifts a ban of its admin, and somebody else's may stand then. "": nobody's.
std::string banLeft(std::string whose, const std::string &person, const std::vector<Heard> &about,
                    const std::vector<Given> &orders, const std::string &owner, int64_t now) {
    for (const Given &given : orders)
        if (!given.done && given.order.undo && given.order.undo->admin == whose &&
            liftsBan(*given.order.undo, person, about, now))
            whose = banAfter(about, *given.order.undo, orders, owner);
    return whose;
}
// Somebody as they were: as the store has them if a state had them, else as the last add says.
std::optional<Member> asBefore(const std::string &person, const std::vector<Heard> &about, bool had,
                               const Known &known) {
    if (had)
        if (const auto member = known.people.find(person); member != known.people.end())
            return member->second;
    if (const Statement *add = lastAdd(about))
        return Member{int(add->time / 1000 / kDay), add->author, add->key};
    return {};
}
} // namespace

bool takesBack(const Undo &undo, const Statement &statement) {
    return statement.author == undo.admin && statement.time / 1000 >= undo.since &&
           !spares(undo, statement.address);
}

Undone undoneBy(const Undo &undo, const std::vector<Given> &orders, const List &list,
                const Book &book, const Known &known, int64_t now) {
    Words words = wordsOf(book, fatesFor(undo, book, answersOf(orders)));
    const int since = int(undo.since / kDay);
    const auto letIn = [&undo, since](const Member &member) {
        return member.by == undo.admin && member.day >= since;
    };
    Undone undone;
    for (const auto &[person, member] : list.members)
        if (letIn(member) && person != list.owner && !spares(undo, person) &&
            !std::count(list.admins.begin(), list.admins.end(), person))
            undone.out.push_back(person);
    // The bans that change, and then who comes back.
    if (list.banned)
        for (const auto &[person, whose] : *list.banned)
            if (whose == undo.admin && liftsBan(undo, person, words[person], now))
                undone.bans[person] = banAfter(words[person], undo, orders, list.owner);
    for (const auto &[person, about] : words) {
        if (list.members.count(person) || spares(undo, person))
            continue;
        const auto had = book.once.find(person);
        std::optional<int64_t> firstP;
        if (had != book.once.end())
            firstP = book.states[had->second].first;
        if (!keptOutByAdmin(about, firstP, undo, orders))
            continue;
        const auto member = asBefore(person, about, firstP.has_value(), known);
        if (!member || letIn(*member) || (list.kind == Kind::Private && member->key.empty()))
            continue;
        // A ban that stays keeps them out, whatever their words are.
        std::string banner;
        if (list.banned)
            if (const auto ban = list.banned->find(person); ban != list.banned->end())
                banner = ban->second;
        if (const auto changed = undone.bans.find(person); changed != undone.bans.end())
            banner = changed->second;
        if (!banLeft(banner, person, about, orders, list.owner, now).empty())
            continue;
        undone.back.emplace(person, *member);
        if (list.banned && list.banned->count(person))
            undone.bans[person] = "";
    }
    return undone;
}
} // namespace bmc::group
