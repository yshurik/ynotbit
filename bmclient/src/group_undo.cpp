// What an `undo` of the owner does (docs/groups.md, "The next state"): the list becomes what it
// would be had the admin said nothing since a time. What they have said since has no say, and what
// that has done to the list of the state is taken back here.
#include "group_undo.h"
#include <algorithm>
#include <limits>

namespace bmc::group {
namespace {
constexpr int64_t kDay = 86400;       // in seconds
constexpr int64_t kLife = 28 * kDay;  // how long a statement stays known
constexpr int64_t kClocks = 3 * 3600; // what is allowed for clocks that go wrong

// One `undo` of these orders. One that is done goes only until its own time, or the day of that.
struct Taking {
    const Undo *undo;
    std::optional<int64_t> until; // the P of the state that carried it out; none: not done yet

    bool spares(const std::string &person) const {
        return std::count(undo->except.begin(), undo->except.end(), person) != 0;
    }
    // Whether it takes the statement back.
    bool takes(const Statement &s) const {
        const int64_t time = s.time / 1000;
        return s.author == undo->admin && s.act != Cmd::Leave && !spares(s.address) &&
               time >= undo->since && (!until || time <= *until);
    }
    // Whether its admin has let in somebody with this entry of a list.
    bool letIn(const std::string &person, const Member &member) const {
        return member.by == undo->admin && !spares(person) && member.day >= undo->since / kDay &&
               (!until || member.day <= *until / kDay);
    }
};
using Takings = std::vector<Taking>;

bool takes(const Takings &undos, const Statement &s) {
    return std::any_of(undos.begin(), undos.end(), [&s](const Taking &u) { return u.takes(s); });
}
bool letIn(const Takings &undos, const std::string &person, const Member &member) {
    return std::any_of(undos.begin(), undos.end(),
                       [&](const Taking &u) { return u.letIn(person, member); });
}

// --- what is left --------------------------------------------------------------------------------

// A statement that is left, once however often it came: it arrived when its first copy did.
struct Word {
    const Statement *statement;
    int64_t arrived;
};
// By whom they are about, the earliest first.
using Words = std::map<std::string, std::vector<Word>>;

bool earlier(const Word &a, const Word &b) {
    return later(*b.statement, *a.statement);
}
// "What is left": the statements that are not taken back and that a settle() of the whole book
// finds done, or ignores although they are the person's own leave, were said by an admin then, or
// have grown old. What the owner has refused had no say, whatever has become of it since. Nor had a
// word other than a leave that was more than 28 days old already when it came: it has never counted
// and nobody has seen it, and an admin could plant such words for an undo to go by. Nor has an add
// or an unban that is older than what the store keeps: the word that has taken its force may be
// forgotten by now. No state tells which words had no effect when it took them in: they count like
// the others.
Words leftOf(const Book &book, const std::vector<Fate> &whole, const Takings &undos,
             const std::set<Tag> &refused) {
    const List &state = book.state;
    const auto mayAsk = [&state](const std::string &name) {
        return name == state.owner ||
               std::count(state.admins.begin(), state.admins.end(), name) != 0;
    };
    const int64_t published = currentOf(book).last;
    Words words;
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const bool old = s.time / 1000 < published - kLife;
        const bool late = s.time / 1000 < s.arrived - kLife;
        const bool stale = (s.act == Cmd::Add || s.act == Cmd::Unban) &&
                           s.time / 1000 < published - kKept; // it lets somebody in
        const bool stands = whole[i] == Fate::Done ||
                            (whole[i] == Fate::Ignored &&
                             (s.act == Cmd::Leave || (!late && (!mayAsk(s.author) || old))));
        if (stands && !stale && !takes(undos, s) && !refused.count(s.tag))
            words[s.address].push_back({&s, s.arrived});
    }
    for (auto &[person, said] : words) {
        std::sort(said.begin(), said.end(), earlier);
        size_t last = 0; // of those that stay: of copies neither is the earlier
        for (size_t i = 1; i < said.size(); ++i)
            if (earlier(said[last], said[i]))
                said[++last] = said[i];
            else
                said[last].arrived = std::min(said[last].arrived, said[i].arrived);
        said.resize(last + 1);
    }
    return words;
}
// The last add, remove, ban or leave among these words that had arrived before `before`; nullptr:
// there is none.
const Statement *lastInOrOut(const std::vector<Word> &words,
                             int64_t before = std::numeric_limits<int64_t>::max()) {
    const auto last = std::find_if(words.rbegin(), words.rend(), [before](const Word &word) {
        return word.statement->act != Cmd::Unban && word.arrived < before;
    });
    return last == words.rend() ? nullptr : last->statement;
}

// --- the list of the state -----------------------------------------------------------------------

// What there is to go by while the undos change the list of the state.
struct Undoing {
    const Book &book;
    const Known &known;
    Takings all, fresh; // every undo of these orders, and those that are not done
    Words left;
};

// The admins that these orders make, or else those of the state.
const std::vector<std::string> &newAdmins(const Book &book, const std::vector<Given> &orders) {
    const std::vector<std::string> *admins = &book.state.admins;
    for (const Given &given : orders)
        if (!given.done && given.order.admins)
            admins = &*given.order.admins;
    return *admins;
}
// 1. Whom an undone admin has let in goes, but for the admins of the new list. Who they are.
std::set<std::string> putOutLetIn(List &list, const Takings &fresh,
                                  const std::vector<std::string> &admins) {
    std::set<std::string> gone;
    for (const auto &[person, member] : list.members)
        if (person != list.owner && letIn(fresh, person, member) &&
            !std::count(admins.begin(), admins.end(), person))
            gone.insert(person);
    for (const auto &person : gone)
        list.members.erase(person);
    return gone;
}
// 1, the rest. Who is on the list only because of an `add` that is taken back goes as well, but for
// the admins of the new list: the last word that is left about them is their own `leave` or a
// `remove` by the author of that `add`, and the `add` is later. A `remove` by somebody else has
// lost no force by that `add`: who is in against one is in because the owner has refused it.
// Nothing brings these back, as a word against them is the last one.
void putOutAddedBack(List &list, const Undoing &it, const std::vector<std::string> &admins) {
    // The undos that are not done alone say who is looked at: those about whom they take a word
    // back.
    std::set<std::string> looked;
    for (const SeenStatement &seen : it.book.statements)
        if (takes(it.fresh, seen.statement))
            looked.insert(seen.statement.address);
    for (const SeenStatement &seen : it.book.statements) {
        const Statement &add = seen.statement;
        // The `add` in question can be one that an earlier undo has taken back.
        if (add.act != Cmd::Add || !takes(it.all, add) || !looked.count(add.address) ||
            add.address == list.owner || std::count(admins.begin(), admins.end(), add.address))
            continue;
        const auto words = it.left.find(add.address);
        if (words == it.left.end())
            continue;
        const Statement *last = lastInOrOut(words->second);
        if (last && later(add, *last) &&
            (last->act == Cmd::Leave || (last->act == Cmd::Remove && last->author == add.author)))
            list.members.erase(add.address);
    }
}
// Whether a ban that this admin said about the person is known: one that is left, for a planted one
// has never counted and says nothing about why the list has the ban.
bool knownBan(const Words &left, const std::string &admin, const std::string &person) {
    const auto words = left.find(person);
    return words != left.end() &&
           std::any_of(words->second.begin(), words->second.end(), [&admin](const Word &word) {
               return word.statement->act == Cmd::Ban && word.statement->author == admin;
           });
}
// 2. The bans of everybody about whom a `ban` or an `unban` is taken back, those in `about`,
// follow from the last of what is left. Who is put out by one joins `gone`.
void banAgain(List &list, const Undoing &it, std::set<std::string> about, int64_t now,
              std::set<std::string> &gone) {
    // Whether an admin whose ban about the person is in the list is being undone.
    const auto undone = [&it](const std::string &admin, const std::string &person) {
        return std::any_of(it.fresh.begin(), it.fresh.end(), [&](const Taking &u) {
            return u.undo->admin == admin && !u.spares(person);
        });
    };
    // Since long ago: a ban of such an admin may be older than all that is left.
    for (const auto &[person, admin] : *list.banned)
        for (const Taking &u : it.fresh)
            if (u.undo->admin == admin && !u.spares(person) && u.undo->since < now - kLife &&
                !knownBan(it.left, admin, person))
                about.insert(person);
    about.erase(list.owner); // whom nobody bans

    std::map<std::string, std::string> again; // who is banned, and by whom
    for (const auto &person : about) {
        const auto ban = list.banned->find(person);
        // Whether the ban in force is the owner's. At first it is that of the list, whose statement
        // may be forgotten.
        bool owners = ban != list.banned->end() && ban->second == list.owner;
        const Statement *first = nullptr; // the earliest ban since the last unban
        bool said = false;
        if (const auto words = it.left.find(person); words != it.left.end())
            for (const Word &word : words->second) {
                const Statement &s = *word.statement;
                if (s.act != Cmd::Ban && s.act != Cmd::Unban)
                    continue;
                if (s.act == Cmd::Unban && s.author != list.owner && owners)
                    continue; // an admin's `unban` has no say after a ban by the owner
                said = true;
                if (s.act == Cmd::Unban) {
                    first = nullptr;
                    owners = false;
                } else {
                    first = first ? first : &s;
                    owners |= s.author == list.owner;
                }
            }
        if (first)
            again[person] = owners ? list.owner : first->author;
        else if (ban != list.banned->end() && (said || undone(ban->second, person)))
            list.banned->erase(ban);
    }
    // Who is banned is no member. The lifted bans have gone first, for with 500 of them a new one
    // only puts out.
    for (const auto &[person, admin] : again) {
        if (list.banned->count(person) || list.banned->size() < kMaxBanned)
            (*list.banned)[person] = admin;
        if (list.members.erase(person))
            gone.insert(person);
    }
}
// Whether the states without them may go by a removal or a ban that is taken back: one said before
// the first of these states, or at most 3 hours after it, for clocks that go wrong. Not when they
// went so long ago that the word because of which they did is forgotten: who is undone can have
// said since, with a time before that, that it was them.
bool goneByWord(const std::string &person, const SeenState &had, const Undoing &it) {
    std::optional<int64_t> went; // the first P of a state without them
    for (const SeenState &state : it.book.states)
        if (newer(state.version, had.version))
            went = std::min(state.first, went.value_or(state.first));
    return went && *went >= currentOf(it.book).last - kKept &&
           std::any_of(it.book.statements.begin(), it.book.statements.end(), [&](const auto &seen) {
               const Statement &s = seen.statement;
               return s.address == person && (s.act == Cmd::Remove || s.act == Cmd::Ban) &&
                      s.time / 1000 <= *went + kClocks && takes(it.all, s);
           });
}
// Whether the maker of the newest state that had them had heard of what had come about them before
// its first P. Not when the last add, remove, ban or leave among that is against them: then another
// computer of the owner may have made that state without having heard of it.
bool makerHeard(const SeenState &had, const std::vector<Word> &words) {
    const Statement *last = lastInOrOut(words, had.first);
    return !last || last->act == Cmd::Add;
}
// 3. Somebody who is not on the list as they come back; nullopt: they stay out.
std::optional<Member> cameBack(const std::string &person, const Undoing &it) {
    // The old entry: what a state had of them, unless an undone admin let them in.
    std::optional<Member> old;
    const SeenState *had = nullptr; // the newest state that had them, when there is an old entry
    if (const auto once = it.book.once.find(person); once != it.book.once.end())
        if (const auto kept = it.known.people.find(person);
            kept != it.known.people.end() && !letIn(it.all, person, kept->second)) {
            old = kept->second;
            had = &it.book.states[once->second];
        }
    const Statement *add = nullptr; // the earliest since the last word against them
    bool against = false;
    if (const auto words = it.left.find(person); words != it.left.end()) {
        const bool heard = had && makerHeard(*had, words->second);
        for (const Word &word : words->second) {
            const Statement &s = *word.statement;
            if (s.act == Cmd::Unban || (heard && word.arrived < had->first))
                continue; // the maker of that state knew it
            if (s.act != Cmd::Add) {
                against = true;
                add = nullptr;
            } else if (!add) {
                add = &s;
            }
        }
    }
    if (add) {
        if (old && !against)
            return old;
        return Member{int(add->time / 1000 / kDay), add->author, add->key};
    }
    if (!against && old && goneByWord(person, *had, it))
        return old;
    return {};
}
// 4. Those of `who` come back that may, in the order of their addresses, while there is room.
void letBack(List &list, const std::set<std::string> &who, const Undoing &it) {
    const size_t room = list.kind == Kind::Private ? kMaxPrivateMembers : kMaxPublicMembers;
    for (const auto &person : who) {
        if (list.members.count(person) || (list.banned && list.banned->count(person)) ||
            list.members.size() >= room)
            continue;
        if (const auto member = cameBack(person, it))
            list.members.emplace(person, *member);
    }
}
// What the undos that are not done do to the list of the state.
void changeList(List &list, const Undoing &it, const std::vector<std::string> &admins,
                int64_t now) {
    std::set<std::string> gone = putOutLetIn(list, it.fresh, admins);
    putOutAddedBack(list, it, admins);
    // About whom they take something back that is no `add`, and whose bans are looked at: of an
    // `unban` that is taken back, and of a `ban` where the state bans them. Where another computer
    // of the owner has undone more already, an older word bans nobody again and lets nobody in.
    std::set<std::string> spoken, bans;
    for (const SeenStatement &seen : it.book.statements) {
        const Statement &s = seen.statement;
        if (!takes(it.fresh, s))
            continue;
        if (s.act != Cmd::Add)
            spoken.insert(s.address);
        if (s.act == Cmd::Unban ||
            (s.act == Cmd::Ban && list.banned && list.banned->count(s.address)))
            bans.insert(s.address);
    }
    if (list.banned)
        banAgain(list, it, std::move(bans), now, gone);
    spoken.insert(gone.begin(), gone.end());
    letBack(list, spoken, it);
    std::erase_if(list.admins, [&list](const auto &admin) { return !list.members.count(admin); });
}
} // namespace

Settled settleUndone(const Book &book, const std::vector<Given> &orders, const Known &known,
                     int64_t now) {
    const Answers answers = answersOf(orders);
    Settled whole = settle(book, answers);
    Undoing it{book, known, {}, {}, {}};
    for (const Given &given : orders) {
        if (!given.order.undo)
            continue;
        std::optional<int64_t> until;
        if (given.done)
            until = given.made.time / 1000;
        it.all.push_back({&*given.order.undo, until});
        if (!given.done)
            it.fresh.push_back(it.all.back());
    }
    if (it.all.empty())
        return whole;

    // The settle() of what is not taken back, from the list as the undos have made it.
    Book rest = book;
    if (!it.fresh.empty()) {
        it.left = leftOf(book, whole.fates, it.all, answers.refuse);
        changeList(rest.state, it, newAdmins(book, orders), now);
    }
    rest.statements.clear();
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        // Nothing that a state has taken in counts a second time: what is done, and a leave that is
        // ignored, which would count for one who comes back.
        if (whole.fates[i] == Fate::Done ||
            (whole.fates[i] == Fate::Ignored && s.act == Cmd::Leave))
            rest.state.applied.push_back(s.tag);
        if (!takes(it.all, s))
            rest.statements.push_back(book.statements[i]);
    }
    Settled settled = settle(rest, answers);
    std::vector<Fate> fates;
    size_t next = 0; // in the fates of `settled`
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Fate was = whole.fates[i];
        if (takes(it.all, book.statements[i].statement)) {
            fates.push_back(was == Fate::Waits ? Fate::Refused : was);
            continue;
        }
        const Fate is = settled.fates[next++];
        fates.push_back(was == Fate::Done || was == Fate::Ignored ? was : is);
    }
    settled.fates = std::move(fates);
    return settled;
}
} // namespace bmc::group
