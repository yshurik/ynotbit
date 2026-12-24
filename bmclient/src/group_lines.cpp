// The difference between two lists of a group, said in lines. A change that a statement asked for
// is told with who made the statement and when. For the rest the newer list says who, if it can,
// and the current state says when. The book says when somebody went (wentOutAt) and when the group
// closed (closedAt).
#include <algorithm>
#include <bmc/group_lines.h>
#include <map>
#include <set>
#include <string_view>
#include <tuple>

namespace bmc::group {
namespace {
// A statement that counts or is done, or a leave: no other says anything about anybody.
struct Word {
    const Statement *statement;
    Fate fate;
};
using Words = std::vector<Word>;

// The last by later() of those that `wanted` takes; nullptr when it takes none.
template <class Wanted> const Statement *lastOf(const Words &words, Wanted wanted) {
    const Statement *last = nullptr;
    for (const Word &word : words)
        if (wanted(word) && (!last || later(*word.statement, *last)))
            last = word.statement;
    return last;
}
// The last of those that `wanted` takes, unless one that `contrary` takes is later: what has been
// taken back since explains nothing.
template <class Wanted, class Contrary>
const Statement *lastStanding(const Words &words, Wanted wanted, Contrary contrary) {
    const Statement *last = lastOf(words, wanted);
    const Statement *against = lastOf(words, contrary);
    return last && against && !later(*last, *against) ? nullptr : last;
}
bool asksOut(const Word &word) {
    const Cmd act = word.statement->act;
    return act == Cmd::Remove || act == Cmd::Ban || act == Cmd::Leave;
}
auto saying(Cmd act) {
    return [act](const Word &word) { return word.statement->act == act; };
}
// Whether the box of the list's state was open, so that the list has all the banned. The list of a
// closed box has only those whose bans still count, and there the owner, whom no statement touches,
// has no `by`.
bool knowsBanned(const List &list) {
    const auto owner = list.members.find(list.owner);
    return list.banned && owner != list.members.end() && !owner->second.by.empty();
}
bool among(const std::vector<std::string> &admins, const std::string &who) {
    return std::find(admins.begin(), admins.end(), who) != admins.end();
}
} // namespace

std::vector<Line> linesBetween(const Settled &was, const Book &book, const Settled &is) {
    const List &before = was.list, &after = is.list;
    // What no statement says is as old as the current state.
    const int64_t ofState = currentOf(book).first * 1000;
    // By whom they are about. There can be thousands: they are gone through once. Every leave is
    // taken, whatever became of it: a state that is without its author makes it count for nothing,
    // although it is when they went.
    std::map<std::string_view, Words> about;
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const Fate fate = is.fates[i];
        if (fate == Fate::Counts || fate == Fate::Done || s.act == Cmd::Leave)
            about[s.address].push_back({&s, fate});
    }
    const auto wordsOn = [&about](const std::string &person) -> const Words & {
        static const Words none;
        const auto found = about.find(person);
        return found == about.end() ? none : found->second;
    };

    std::vector<Line> lines;
    const auto line = [&](Change change, const std::string &person, const std::string &by,
                          const Statement *from) {
        lines.push_back({change, person, by, from ? from->time : ofState});
    };
    // Who is banned now. Nothing is said about their going out as well.
    std::set<std::string_view> banned;
    const bool knew = knowsBanned(before);
    if (after.banned)
        for (const auto &[person, by] : *after.banned) {
            if (before.banned && before.banned->count(person))
                continue;
            const Words &words = wordsOn(person);
            // To a program that did not know the banned every old ban would be news: only one that
            // still counts is.
            if (!knew && !lastOf(words, [](const Word &word) {
                    return word.statement->act == Cmd::Ban && word.fate == Fate::Counts;
                }))
                continue;
            const auto theirs = [&by](const Word &word) {
                return word.statement->act == Cmd::Ban && word.statement->author == by;
            };
            // A ban of theirs that counts says it, whatever unbans follow: it holds. One that a
            // state has taken in does not outlast them.
            const Statement *ban = lastStanding(words, theirs, saying(Cmd::Unban));
            if (!ban)
                ban = lastOf(words, [&theirs](const Word &word) {
                    return theirs(word) && word.fate == Fate::Counts;
                });
            line(Change::Banned, person, by, ban);
            banned.insert(person);
        }
    if (knew && knowsBanned(after))
        for (const auto &[person, by] : *before.banned) {
            // For somebody who is a member now the line about that says it.
            if (after.banned->count(person) || after.members.count(person))
                continue;
            const Statement *unban =
                lastStanding(wordsOn(person), saying(Cmd::Unban), saying(Cmd::Ban));
            line(Change::Unbanned, person, unban ? unban->author : std::string(), unban);
        }
    for (const auto &[person, member] : after.members) {
        if (before.members.count(person))
            continue;
        // Who let them in did so with an add that still stands. The list need not name them: it
        // keeps what the state says of somebody, however often they have gone and come back since,
        // and it names nobody where the box is closed and the state had them.
        const Words &words = wordsOn(person);
        const auto theirs = [&member](const Word &word) {
            return word.statement->act == Cmd::Add && word.statement->author == member.by;
        };
        const Statement *add = lastStanding(words, theirs, asksOut);
        if (!add)
            add = lastStanding(words, saying(Cmd::Add), asksOut);
        line(Change::Added, person, add ? add->author : member.by, add);
    }
    for (const auto &[person, member] : before.members) {
        if (after.members.count(person) || banned.count(person))
            continue;
        // When they went is what the book says (wentOutAt), and why is what was said about them in
        // that second. Where nothing was, a state put them out.
        const std::optional<int64_t> went = wentOutAt(book, is, person);
        const Statement *out = lastOf(wordsOn(person), [&went](const Word &word) {
            return asksOut(word) && word.statement->time / 1000 == went;
        });
        if (out && out->act == Cmd::Leave)
            line(Change::Left, person, {}, out);
        else if (out)
            line(Change::Removed, person, out->author, out);
        else // as old as the current state where the book does not know when they went
            lines.push_back({Change::Removed, person, {}, went ? *went * 1000 : ofState});
    }
    // The rest is the owner's doing.
    const auto byOwner = [&](Change change, const std::string &person) {
        line(change, person, after.owner, nullptr);
    };
    for (const auto &admin : after.admins)
        if (!among(before.admins, admin)) {
            // Who is let in only now is appointed no earlier.
            const auto added =
                std::find_if(lines.begin(), lines.end(), [&admin](const Line &other) {
                    return other.change == Change::Added && other.person == admin;
                });
            lines.push_back({Change::Appointed, admin, after.owner,
                             added == lines.end() ? ofState : added->time});
        }
    for (const auto &admin : before.admins)
        // Who is no member any more is told as gone and as nothing else.
        if (!among(after.admins, admin) && after.members.count(admin))
            byOwner(Change::Dismissed, admin);
    if (before.limits != after.limits)
        byOwner(Change::Limits, {});
    if (before.kind != after.kind)
        byOwner(after.kind == Kind::Public ? Change::Public : Change::Private, {});
    // Also who cannot open the box of the state that closed the group knows when that was.
    if (!was.closed && is.closed)
        lines.push_back({Change::Closed,
                         {},
                         after.owner,
                         closedAt(book).value_or(currentOf(book).first) * 1000});

    std::sort(lines.begin(), lines.end(), [](const Line &a, const Line &b) {
        return std::tie(a.time, a.change, a.person) < std::tie(b.time, b.change, b.person);
    });
    return lines;
}
} // namespace bmc::group
