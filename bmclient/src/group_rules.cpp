// docs/groups.md, "The list" and "The next state", in three steps: what becomes of each statement,
// the list that follows from them, and what the next state lists.
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_rules.h>
#include <bmc/hash.h>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace bmc::group {
namespace {
constexpr int64_t kDay = 86400;      // in seconds
constexpr int64_t kLife = 28 * kDay; // of a statement, and of an order in `applied`
constexpr size_t kMaxHeld = 100;     // tags in `held` for each author

using Addresses = std::set<std::string_view>;
Addresses adminsOf(const List &list) {
    return {list.admins.begin(), list.admins.end()};
}
// "Where a time in milliseconds meets one in seconds, the milliseconds are cut off."
int64_t inSeconds(int64_t milliseconds) {
    return milliseconds / 1000;
}
bool letsInOrPutsOut(Cmd act) {
    return act == Cmd::Add || act == Cmd::Remove || act == Cmd::Ban;
}

// --- what becomes of a statement ----------------------------------------------------------------

// One statement, however many copies of it came.
struct Said {
    const Statement *statement; // the first copy given
    int64_t arrived;            // of the copy that arrived first
    Fate fate = Fate::Counts;
};
struct Merged {
    std::vector<Said> said;
    std::vector<size_t> of; // for each statement given, which of `said` it is
};
// Copies have the same author, tag, time, act and address: the tag stands for the id, and the key
// of an add is that of its address. Statements of two authors are never one.
Merged mergeCopies(const std::vector<Statement> &statements) {
    Merged merged;
    std::map<std::tuple<std::string_view, Tag, int64_t, Cmd, std::string_view>, size_t> places;
    for (const Statement &s : statements) {
        const auto [place, fresh] =
            places.try_emplace({s.author, s.tag, s.time, s.act, s.address}, merged.said.size());
        if (fresh)
            merged.said.push_back({&s, s.arrived});
        int64_t &arrived = merged.said[place->second].arrived;
        arrived = std::min(arrived, s.arrived);
        merged.of.push_back(place->second);
    }
    return merged;
}
bool doneOrCounts(const Said &one) {
    return one.fate == Fate::Done || one.fate == Fate::Counts;
}
// "The one that arrived first, and among those that arrived together the earlier one."
bool arrivedFirst(const Said &a, const Said &b) {
    return a.arrived != b.arrived ? a.arrived < b.arrived : later(*b.statement, *a.statement);
}

// "A list allows a statement unless ..."
bool allows(const List &list, const Addresses &admins, const Statement &s) {
    if (s.address == list.owner)
        return false;
    if (!admins.count(s.author))
        return true; // the rest is about what an admin asks
    if (s.act == Cmd::Remove || s.act == Cmd::Ban)
        return !admins.count(s.address);
    if (s.act == Cmd::Unban && list.banned) {
        const auto ban = list.banned->find(s.address);
        return ban == list.banned->end() || ban->second != list.owner;
    }
    return true;
}
// Whether the owner has allowed it: an answer is for what had arrived when it was given.
bool allowed(const Answers &answers, const Said &one) {
    const auto at = answers.allow.find(one.statement->tag);
    return at != answers.allow.end() && one.arrived <= at->second;
}
// The lines of "What becomes of a statement". Of line 6 this is the part about `held`: the limits
// need all of an admin's statements at once (holdOverLimits).
void decide(std::vector<Said> &said, const List &state, const Addresses &admins, int64_t published,
            const Answers &answers) {
    const std::set<Tag> applied(state.applied.begin(), state.applied.end());
    const std::set<Tag> held(state.held.begin(), state.held.end());
    const auto mayAsk = [&](const std::string &author) {
        return author == state.owner || admins.count(author) > 0;
    };
    Addresses added; // whom an add of the owner or of an admin is about
    for (const Said &one : said)
        if (one.statement->act == Cmd::Add && mayAsk(one.statement->author))
            added.insert(one.statement->address);

    const auto fateOf = [&](const Said &one) {
        const Statement &s = *one.statement;
        // 1. Nobody to listen to. A leave is heard from a member, and from one an add is about.
        if (s.act == Cmd::Leave ? !state.members.count(s.author) && !added.count(s.author)
                                : !mayAsk(s.author))
            return Fate::Ignored;
        // 2. Too old.
        if (inSeconds(s.time) < published - kLife)
            return Fate::Ignored;
        // 3. The state has taken it in.
        if (applied.count(s.tag))
            return Fate::Done;
        // 4. The list or the owner is against it.
        if (!allows(state, admins, s) || answers.refuse.count(s.tag))
            return Fate::Refused;
        // 5. The state has what it asks for.
        if (inSeconds(s.time) <= published && shows(state, s))
            return Fate::Done;
        // 6. The state holds it back.
        if (admins.count(s.author) && letsInOrPutsOut(s.act) && held.count(s.tag) &&
            !allowed(answers, one))
            return Fate::Waits;
        // 7.
        return Fate::Counts;
    };
    for (Said &one : said)
        one.fate = fateOf(one);
}

// "Limits of an admin": for each admin, each day on which statements arrived and each of the two
// kinds, the people get numbers, and what is about somebody beyond the limit waits. Only what would
// count can be made to wait.
void holdOverLimits(std::vector<Said> &said, const List &state, const Addresses &admins,
                    const Answers &answers) {
    // What the state has taken in: what is done, and of the old and the refused ones those that
    // ask for what its list shows.
    const auto takenIn = [&state](const Said &one) {
        return one.fate == Fate::Done ||
               ((one.fate == Fate::Ignored || one.fate == Fate::Refused) &&
                shows(state, *one.statement));
    };
    // By the admin, the day and the kind: true for letting in, false for putting out.
    std::map<std::tuple<std::string_view, int64_t, bool>, std::vector<Said *>> batches;
    for (Said &one : said) {
        const Statement &s = *one.statement;
        // Old ones have a place too: a state may have taken them in a minute ago, and without that
        // an admin would have the whole limit again with every state, by dating words back. Of an
        // admin's add, remove and ban, decide() ignores only the old ones.
        if (admins.count(s.author) && letsInOrPutsOut(s.act) &&
            (takenIn(one) || one.fate == Fate::Ignored || one.fate == Fate::Counts))
            batches[{s.author, one.arrived / kDay, s.act == Cmd::Add}].push_back(&one);
    }
    const int64_t share = int64_t(state.members.size()) * state.limits.removePercent / 100;
    const int64_t mayPutOut = std::max(state.limits.removeMin, share);
    for (auto &[batch, theirs] : batches) {
        const int64_t most = std::get<bool>(batch) ? state.limits.add : mayPutOut;
        // What was taken in goes first: the others may have waited until they were too old, and
        // with their places one more could go out, or come in, for each of them.
        std::sort(theirs.begin(), theirs.end(), [&takenIn](const Said *a, const Said *b) {
            const bool aTaken = takenIn(*a), bTaken = takenIn(*b);
            return aTaken != bTaken ? aTaken : arrivedFirst(*a, *b);
        });
        std::map<std::string_view, int64_t> numbers; // of the people, from 1
        for (Said *one : theirs) {
            const Statement &s = *one->statement;
            const auto next = int64_t(numbers.size()) + 1;
            const int64_t number = numbers.try_emplace(s.address, next).first->second;
            if (number > most && one->fate == Fate::Counts && !allowed(answers, *one))
                one->fate = Fate::Waits;
        }
    }
}

// "An admin whom the owner is putting out has no more say."
void ignoreOutgoing(std::vector<Said> &said, const List &state, const Addresses &admins) {
    std::map<std::string_view, const Said *> last; // the owner's last word about each admin
    for (const Said &one : said) {
        const Statement &s = *one.statement;
        if (s.author != state.owner || !admins.count(s.address) || !letsInOrPutsOut(s.act) ||
            !doneOrCounts(one))
            continue;
        const auto [word, fresh] = last.try_emplace(s.address, &one);
        if (!fresh && later(s, *word->second->statement))
            word->second = &one;
    }
    Addresses going;
    for (const auto &[admin, word] : last)
        if (word->fate == Fate::Counts && word->statement->act != Cmd::Add)
            going.insert(admin);
    for (Said &one : said)
        if (going.count(one.statement->author) && one.statement->act != Cmd::Leave &&
            (one.fate == Fate::Counts || one.fate == Fate::Waits))
            one.fate = Fate::Ignored;
}

// --- the new list -------------------------------------------------------------------------------

// What the statements that are done or count say about one person.
struct PersonVerdict {
    bool out = false;               // no member, and no admin
    bool lifted = false;            // banned no longer
    const Statement *add = nullptr; // the earliest add that lets the person in
    const Statement *ban = nullptr; // the earliest ban that bans them
    std::string banner;             // whose ban that is
};
// Of the statements that ask for one of these, the last of each author.
std::vector<const Said *> lastOfEach(const std::vector<const Said *> &theirs,
                                     std::initializer_list<Cmd> acts) {
    std::map<std::string_view, const Said *> last;
    for (const Said *one : theirs) {
        const Statement &s = *one->statement;
        if (std::find(acts.begin(), acts.end(), s.act) == acts.end())
            continue;
        const auto [word, fresh] = last.try_emplace(s.author, one);
        if (!fresh && later(s, *word->second->statement))
            word->second = one;
    }
    std::vector<const Said *> words;
    for (const auto &[author, word] : last)
        words.push_back(word);
    return words;
}
// The latest of the statements that ask for one of these and are done.
const Statement *latestDone(const std::vector<const Said *> &theirs,
                            std::initializer_list<Cmd> acts) {
    const Statement *latest = nullptr;
    for (const Said *one : theirs) {
        const Statement &s = *one->statement;
        if (one->fate == Fate::Done && std::find(acts.begin(), acts.end(), s.act) != acts.end() &&
            (!latest || later(s, *latest)))
            latest = &s;
    }
    return latest;
}
PersonVerdict verdictOn(const std::string &person, const std::vector<const Said *> &theirs,
                        const List &state) {
    PersonVerdict verdict;
    // In or out. A leave puts out if it is later than every add, also than one that is done. An add
    // that counts and is not later than what is done against the person has no say, here or below.
    const Statement *against = latestDone(theirs, {Cmd::Remove, Cmd::Ban, Cmd::Leave});
    const Statement *lastAdd = nullptr, *leave = nullptr;
    for (const Said *one : lastOfEach(theirs, {Cmd::Add, Cmd::Remove, Cmd::Ban, Cmd::Leave})) {
        const Statement &s = *one->statement;
        const bool counts = one->fate == Fate::Counts;
        if (s.act == Cmd::Add) {
            if (counts) {
                if (against && !later(s, *against))
                    continue; // it has no say
                if (!verdict.add || later(*verdict.add, s))
                    verdict.add = &s;
            }
            if (!lastAdd || later(s, *lastAdd))
                lastAdd = &s;
        } else if (counts) {
            if (s.act == Cmd::Leave)
                leave = &s;
            else
                verdict.out = true;
        }
    }
    if (leave && (!lastAdd || later(*leave, *lastAdd)))
        verdict.out = true;

    // Bans.
    const Statement *doneBan = latestDone(theirs, {Cmd::Ban});
    bool unbanned = false, owners = false;
    for (const Said *one : lastOfEach(theirs, {Cmd::Ban, Cmd::Unban})) {
        const Statement &s = *one->statement;
        if (one->fate != Fate::Counts)
            continue;
        if (s.act == Cmd::Unban) {
            unbanned |= !doneBan || later(s, *doneBan);
        } else {
            owners |= s.author == state.owner;
            if (!verdict.ban || later(*verdict.ban, s))
                verdict.ban = &s;
        }
    }
    if (!verdict.ban) {
        verdict.lifted = unbanned;
        return verdict;
    }
    verdict.out = true;
    // A ban of the owner is the owner's. Else one that was there keeps its author, and a new one is
    // that of the earliest.
    verdict.banner = verdict.ban->author;
    if (state.banned)
        if (const auto was = state.banned->find(person); was != state.banned->end())
            verdict.banner = was->second;
    if (owners)
        verdict.banner = state.owner;
    return verdict;
}

// The people whose verdict has such a statement, the one with the earliest first.
std::vector<std::pair<const std::string *, const PersonVerdict *>>
inOrderOfTime(const std::map<std::string, PersonVerdict> &verdicts,
              const Statement *PersonVerdict::*which) {
    std::vector<std::pair<const std::string *, const PersonVerdict *>> people;
    for (const auto &[person, verdict] : verdicts)
        if (verdict.*which)
            people.emplace_back(&person, &verdict);
    std::sort(people.begin(), people.end(), [which](const auto &a, const auto &b) {
        return later(*(b.second->*which), *(a.second->*which));
    });
    return people;
}
// "The new list": the state's, changed by what the statements that are done or count say.
List listOf(const List &state, const std::vector<Said> &said) {
    std::map<std::string, std::vector<const Said *>> about;
    for (const Said &one : said)
        if (doneOrCounts(one))
            about[one.statement->address].push_back(&one);
    std::map<std::string, PersonVerdict> verdicts;
    for (const auto &[person, theirs] : about)
        verdicts.emplace(person, verdictOn(person, theirs, state));

    List list = state;
    // Those who are out go first, and so do the bans that are lifted.
    for (const auto &[person, verdict] : verdicts) {
        if (verdict.out)
            list.members.erase(person);
        if (verdict.lifted && list.banned)
            list.banned->erase(person);
    }
    std::erase_if(list.admins, [&verdicts](const std::string &admin) {
        const auto verdict = verdicts.find(admin);
        return verdict != verdicts.end() && verdict->second.out;
    });
    // The others take their places in order of time, while there is room.
    for (const auto &[person, verdict] : inOrderOfTime(verdicts, &PersonVerdict::ban)) {
        // A closed box gets its list with the first ban entered: that of the bans known here.
        if (!list.banned)
            list.banned.emplace();
        if (const auto was = list.banned->find(*person); was != list.banned->end())
            was->second = verdict->banner;
        else if (list.banned->size() < kMaxBanned)
            list.banned->emplace(*person, verdict->banner);
    }
    const size_t room = state.kind == Kind::Private ? kMaxPrivateMembers : kMaxPublicMembers;
    for (const auto &[person, verdict] : inOrderOfTime(verdicts, &PersonVerdict::add)) {
        const bool banned = list.banned && list.banned->count(*person);
        if (verdict->out || banned || list.members.size() >= room)
            continue;
        const Statement &add = *verdict->add;
        // Who is a member already keeps the entry.
        list.members.try_emplace(*person,
                                 Member{int(inSeconds(add.time) / kDay), add.author, add.key});
    }
    return list;
}

// --- the next state -----------------------------------------------------------------------------

using Entry = std::pair<int64_t, Tag>; // of `applied` and `held`: the time in ms and the tag

// A list of tags of the next state: in front those of the old one that belong to nothing known,
// then the others, the earlier first. No tag stands in it twice.
std::vector<Tag> listed(const std::vector<Tag> &old, const std::set<Tag> &known,
                        std::vector<Entry> entries) {
    std::sort(entries.begin(), entries.end());
    std::vector<Tag> tags;
    std::set<Tag> seen;
    for (const Tag tag : old)
        if (!known.count(tag) && seen.insert(tag).second)
            tags.push_back(tag);
    for (const auto &[time, tag] : entries)
        if (seen.insert(tag).second)
            tags.push_back(tag);
    return tags;
}
// Whether `tags` has one that was not there.
bool gets(const std::vector<Tag> &tags, const std::vector<Tag> &had) {
    const std::set<Tag> old(had.begin(), had.end());
    return std::any_of(tags.begin(), tags.end(), [&old](Tag tag) { return !old.count(tag); });
}
// Whether somebody is on only one of two lists, or has another day, or another who let them in or
// banned them. The key does not count, as a public state does not tell it.
bool differ(const List &a, const List &b) {
    const auto same = [](const auto &x, const auto &y) {
        return x.first == y.first && x.second.day == y.second.day && x.second.by == y.second.by;
    };
    static const std::map<std::string, std::string> none;
    return !std::equal(a.members.begin(), a.members.end(), b.members.begin(), b.members.end(),
                       same) ||
           adminsOf(a) != adminsOf(b) ||
           (a.banned ? *a.banned : none) != (b.banned ? *b.banned : none);
}
// Whether somebody who is a member on `from` is none on `to`.
bool lacks(const List &to, const List &from) {
    return std::any_of(from.members.begin(), from.members.end(),
                       [&to](const auto &member) { return !to.members.count(member.first); });
}
} // namespace

Tag tagOf(std::string_view author, ByteView id) {
    return getBE(ByteView(hash(Digest::Sha256, concat({view(author), id}))).first(8));
}

// The later of two statements: by the time, and at the same time by the tag. With both the same,
// the command decides, in the order add, remove, ban, unban, leave, which is the order of Cmd, then
// the address of the person, and then that of the author. So of two that are no copies
// (mergeCopies) one is always the later.
bool later(const Statement &a, const Statement &b) {
    return std::tie(a.time, a.tag, a.act, a.address, a.author) >
           std::tie(b.time, b.tag, b.act, b.address, b.author);
}

std::string hiddenBy(const std::vector<Hiding> &said, std::string_view author,
                     std::string_view owner) {
    // Of all that counts the last one: by time, then by tag, and of two with both the same the
    // `unhide`.
    const auto rank = [](const Hiding &one) { return std::tuple(one.time, one.tag, !one.hides); };
    const Hiding *last = nullptr;
    for (const Hiding &one : said) {
        // An admin cannot hide what the owner wrote.
        if (one.hides && author == owner && one.author != owner)
            continue;
        if (!last || rank(*last) < rank(one))
            last = &one;
    }
    return last && last->hides ? last->author : std::string();
}

std::optional<Statement> statementOf(const Message &message, std::string_view author,
                                     int64_t arrived) {
    Statement statement;
    switch (message.cmd) {
    case Cmd::Add:
        statement.key = message.keys.encryption;
        [[fallthrough]];
    case Cmd::Remove:
    case Cmd::Ban:
    case Cmd::Unban:
        statement.address = message.address;
        break;
    case Cmd::Leave:
        statement.address = author;
        break;
    default:
        return {};
    }
    statement.act = message.cmd;
    statement.author = author;
    statement.tag = tagOf(author, message.id);
    statement.time = message.time;
    statement.arrived = arrived;
    return statement;
}

// "A list shows what a statement asks for". Where the box is closed nobody is known to be banned.
bool shows(const List &list, const Statement &s) {
    const bool member = list.members.count(s.address) > 0;
    const bool banned = list.banned && list.banned->count(s.address) > 0;
    switch (s.act) {
    case Cmd::Add:
        return member;
    case Cmd::Remove:
    case Cmd::Leave:
        return !member;
    case Cmd::Ban:
        return !member && (banned || !list.banned);
    case Cmd::Unban:
        return !banned;
    default:
        return false; // no statement
    }
}

Outcome listAfter(const List &state, int64_t published, const std::vector<Statement> &statements,
                  const Answers &answers) {
    auto [said, of] = mergeCopies(statements);
    const Addresses admins = adminsOf(state);
    decide(said, state, admins, published, answers);
    holdOverLimits(said, state, admins, answers);
    ignoreOutgoing(said, state, admins);
    Outcome outcome{listOf(state, said), {}};
    for (const size_t at : of)
        outcome.fates.push_back(said[at].fate);
    return outcome;
}

namespace {
// An `add` may hand the key over at once: the history may have been open then, whatever it is
// now. Whom it let in and who is out again before a state had them may have it still, also when the
// owner has refused it since.
std::set<std::string> outAgain(const List &state, const List &draft,
                               const std::vector<Said> &said) {
    std::set<std::string> who;
    for (const Said &one : said) {
        const Statement &s = *one.statement;
        if (s.act == Cmd::Add && (one.fate == Fate::Counts || one.fate == Fate::Refused) &&
            !state.members.count(s.address) && !draft.members.count(s.address))
            who.insert(s.address);
    }
    return who;
}
} // namespace

Next nextState(const List &state, const List &draft, const std::vector<Statement> &statements,
               const std::vector<Fate> &fates, int64_t now, const std::vector<OrderMade> &orders) {
    // A fate that is missing would pass for Counts.
    if (fates.size() != statements.size())
        throw Error(Code::Argument, "nextState() wants one fate for each statement");
    auto [said, of] = mergeCopies(statements);
    for (size_t i = 0; i < statements.size(); ++i)
        said[of[i]].fate = fates[i]; // copies share one

    const Addresses admins = adminsOf(draft);
    const int64_t oldest = now - kLife;
    std::vector<Entry> applied, held;
    std::map<std::string_view, std::vector<const Said *>> waiting; // by author
    for (const Said &one : said) {
        const Statement &s = *one.statement;
        // Left out: the old ones, an ignored leave of one who is not in, and whoever may not ask
        // any more. A leave of one whom the owner puts back is listed: it would count next time.
        if (inSeconds(s.time) < oldest)
            continue;
        if (s.act == Cmd::Leave ? one.fate == Fate::Ignored && !draft.members.count(s.author)
                                : s.author != draft.owner && !admins.count(s.author))
            continue;
        if (inSeconds(s.time) <= now && shows(draft, s))
            continue; // 1.
        if (one.fate == Fate::Waits && allows(draft, admins, s))
            waiting[s.author].push_back(&one); // 2.
        else
            applied.emplace_back(s.time, s.tag); // 3.
    }
    for (auto &[author, theirs] : waiting) {
        std::sort(theirs.begin(), theirs.end(),
                  [](const Said *a, const Said *b) { return arrivedFirst(*a, *b); });
        for (size_t i = 0; i < theirs.size(); ++i) {
            const Statement &s = *theirs[i]->statement;
            (i < kMaxHeld ? held : applied).emplace_back(s.time, s.tag);
        }
    }
    for (const OrderMade &order : orders)
        if (inSeconds(order.time) >= oldest)
            applied.emplace_back(order.time, order.tag);

    std::set<Tag> known; // of every statement and order that the program has, listed or not
    for (const Statement &s : statements)
        known.insert(s.tag);
    for (const OrderMade &order : orders)
        known.insert(order.tag);
    Next next;
    next.applied = listed(state.applied, known, std::move(applied));
    next.held = listed(state.held, known, std::move(held));
    if (next.applied.size() > kMaxApplied) { // the first give way
        next.applied.erase(next.applied.begin(), next.applied.end() - std::ptrdiff_t(kMaxApplied));
        next.full = true;
    }
    next.outAgain = outAgain(state, draft, said);
    next.moves = draft.kind != state.kind ||
                 (draft.kind == Kind::Private && (lacks(draft, state) || !next.outAgain.empty() ||
                                                  (!draft.history && lacks(state, draft))));
    next.due = next.moves || differ(state, draft) || gets(next.applied, state.applied) ||
               gets(next.held, state.held);
    return next;
}
} // namespace bmc::group
