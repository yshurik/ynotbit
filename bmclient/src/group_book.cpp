// settle() puts together the two steps of the rules: judge() says which statements are taken from
// where they came, listAfter() what becomes of them. The rest says since when something has been
// so, which judge() asks for.
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_book.h>
#include <limits>

namespace bmc::group {
namespace {
// The newest of the states that `fits`, or nullptr.
template <class Fits> const SeenState *newestWhere(const Book &book, Fits fits) {
    const SeenState *newest = nullptr;
    for (const SeenState &state : book.states)
        if (fits(state) && (!newest || newer(state.version, newest->version)))
            newest = &state;
    return newest;
}
// There is no list to go by in a book without a listed state.
const SeenState &needed(const SeenState *state) {
    if (!state)
        throw Error(Code::Argument, "a book without a listed state");
    return *state;
}
// The P of the first state that is newer than `last`, of all states when there is no `last`;
// nullopt when none is newer. A state that was said again has a later P, and the first that fits
// may have been missed, so the earliest P counts that the program has seen of any of them.
std::optional<int64_t> firstAfter(const Book &book, const SeenState *last) {
    std::optional<int64_t> earliest;
    for (const SeenState &state : book.states)
        if (!last || newer(state.version, last->version))
            earliest = std::min(state.first, earliest.value_or(state.first));
    return earliest;
}
// A statement about somebody, as it takes part in their history.
struct Word {
    const Statement *statement;
    bool counts; // no state has taken it in
};
// What stands about one person at one moment of their history (docs/groups.md, "The list").
struct Standing {
    bool had;                               // the last state had them
    bool banned = false;                    // by somebody
    std::optional<Word> leave;              // their own last one
    std::map<std::string_view, Word> words; // the last add, remove or ban of each author

    // Takes what was said. The statements have to come in the order of later().
    void hear(const Word &word) {
        const Statement &said = *word.statement;
        if (said.act == Cmd::Leave) {
            leave = word;
            return;
        }
        if (said.act == Cmd::Ban || said.act == Cmd::Unban)
            banned = said.act == Cmd::Ban; // an add does not lift it
        if (said.act != Cmd::Unban)
            words.insert_or_assign(said.author, word);
    }
    // Takes a state. What does not count has been taken in by it, or by a later one, and has no
    // say any more. A state that had them ends a ban.
    void see(bool has) {
        had = has;
        banned = banned && !has;
        if (leave && !leave->counts)
            leave.reset();
        std::erase_if(words, [](const auto &word) { return !word.second.counts; });
    }
    // In: no ban stands, nobody's last word puts them out, they have been let in again if they
    // have left, and else they were let in or the state had them.
    bool in() const {
        const auto adds = [](const auto &word) { return word.second.statement->act == Cmd::Add; };
        if (banned || !std::all_of(words.begin(), words.end(), adds))
            return false;
        if (!leave)
            return had || !words.empty();
        return std::any_of(words.begin(), words.end(), [this](const auto &word) {
            return later(*word.second.statement, *leave->statement);
        });
    }
};
} // namespace

const SeenState &newestOf(const Book &book) {
    return needed(newestWhere(book, [](const SeenState &) { return true; }));
}
const SeenState &currentOf(const Book &book) {
    return needed(newestWhere(book, [](const SeenState &state) { return state.listed; }));
}

std::optional<int64_t> leftAt(const Book &book, std::string_view chan) {
    if (chan.empty())
        return {}; // what was sent to the coordinator came from no chan
    return firstAfter(
        book, newestWhere(book, [chan](const SeenState &state) { return state.chan == chan; }));
}
std::optional<int64_t> closedAt(const Book &book) {
    return firstAfter(book,
                      newestWhere(book, [](const SeenState &state) { return !state.closed; }));
}

Settled settle(const Book &book, const Answers &answers) {
    const int64_t published = currentOf(book).last;
    // There can be thousands of statements: these are worked out once, and once for each chan.
    const auto closed = closedAt(book);
    std::map<std::string_view, std::optional<int64_t>> left;
    std::vector<Statement> taken;
    for (const SeenStatement &seen : book.statements) {
        const Statement &s = seen.statement;
        if (seen.chan.empty() && s.act != Cmd::Leave)
            continue; // sent to the coordinator: it is none there
        const auto [since, fresh] = left.try_emplace(seen.chan);
        if (fresh)
            since->second = leftAt(book, seen.chan);
        // About a statement judge() looks at nothing of the list that statements change, so the
        // state's list serves for both.
        Place place{.list = book.state,
                    .state = book.state,
                    .coordinator = book.coordinator,
                    .chan = seen.chan,
                    .left = since->second,
                    .closed = closed,
                    .wentOut = {}};
        // Whether the author of a leave was ever a member depends on what came, so say that they
        // were: listAfter() ignores the leave of a stranger itself.
        if (s.act == Cmd::Leave)
            place.wentOut = 0;
        const Arrival arrival{s.act, s.author, s.time, seen.expires, s.arrived, 0};
        if (judge(arrival, place, [](int64_t) { return Taken{}; }) == Verdict::Take)
            taken.push_back(s);
    }
    const Outcome outcome = listAfter(book.state, published, taken, answers);
    // A statement that comes again is still one (docs/groups.md), so its copies share one fate,
    // also a copy that judge() has not taken. later() ranks copies, and only them, as equal.
    const auto earlier = [](const Statement *a, const Statement *b) { return later(*b, *a); };
    std::map<const Statement *, Fate, decltype(earlier)> fates(earlier);
    for (size_t i = 0; i < taken.size(); ++i)
        fates.emplace(&taken[i], outcome.fates[i]);
    Settled settled{outcome.list, {}, closed.has_value()};
    for (const SeenStatement &seen : book.statements) {
        const auto fate = fates.find(&seen.statement);
        settled.fates.push_back(fate == fates.end() ? Fate::Ignored : fate->second);
    }
    return settled;
}

std::optional<int64_t> wentOutAt(const Book &book, const Settled &settled, const std::string &who) {
    if (settled.fates.size() != book.statements.size())
        throw Error(Code::Argument, "wentOutAt() wants one fate for each statement");
    if (settled.list.members.count(who))
        return {}; // they are in, whatever they were before

    // What there is of their history, each kind in its order: the states, and the add, remove, ban
    // and unban about them that are done or count, and every leave of theirs. A leave is heard
    // whatever became of it: once a state is without them, listAfter() hears them no more, although
    // the leave is when they went out. This includes one that judge() has dropped, which is meant:
    // it is their own word about themselves, and only what becomes of their own chats and posts
    // hangs on it.
    std::vector<const SeenState *> states;
    for (const SeenState &state : book.states)
        states.push_back(&state);
    std::sort(states.begin(), states.end(), [](const SeenState *a, const SeenState *b) {
        return a->first != b->first ? a->first < b->first : newer(b->version, a->version);
    });
    std::vector<Word> said;
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const Fate fate = settled.fates[i];
        if (s.address == who && (fate == Fate::Done || fate == Fate::Counts || s.act == Cmd::Leave))
            said.push_back({&s, fate == Fate::Counts});
    }
    std::sort(said.begin(), said.end(),
              [](const Word &a, const Word &b) { return later(*b.statement, *a.statement); });

    // One walk through it, noting the last time they went from in to out. If it ends with them in,
    // although the list says otherwise, that time stands. A state had them when it is not newer
    // than the newest that did. For the older ones that is an assumption: a book does not keep
    // their lists.
    const auto once = book.once.find(who);
    const SeenState *newest = once == book.once.end() ? nullptr : &book.states[once->second];
    // Before the first state that is known.
    Standing them{.had = newest != nullptr, .leave = {}, .words = {}};
    bool was = them.in();
    std::optional<int64_t> out;
    const auto note = [&](int64_t time) {
        const bool in = them.in();
        if (was && !in)
            out = time;
        was = in;
    };
    auto next = said.begin();
    const auto hearUntil = [&](int64_t time) { // times of statements are cut off to seconds
        for (; next != said.end() && next->statement->time / 1000 <= time; ++next) {
            them.hear(*next);
            note(next->statement->time / 1000);
        }
    };
    for (const SeenState *state : states) {
        hearUntil(state->first); // at the same second what was said comes before the state
        them.see(newest && !newer(state->version, newest->version));
        note(state->first);
    }
    hearUntil(std::numeric_limits<int64_t>::max());
    return out;
}

bool outSince(const Book &book, const Settled &settled, const std::string &who, int64_t put,
              int64_t went) {
    if (settled.fates.size() != book.statements.size())
        throw Error(Code::Argument, "outSince() wants one fate for each statement");
    // A word says when it was said. What the states say can be later than that: one that was made
    // before its program had heard the word brings them in once more. So the words come first,
    // unless somebody has let them in again after the last of them: how they went out then, none
    // may tell. An `add` that counts no more says that too, for an undo takes it back.
    std::optional<int64_t> lastOut, lastIn; // milliseconds
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const bool counted = settled.fates[i] == Fate::Done || settled.fates[i] == Fate::Counts;
        const bool leave = s.act == Cmd::Leave;
        if (s.address != who)
            continue;
        if (leave || (counted && (s.act == Cmd::Remove || s.act == Cmd::Ban))) {
            if (s.time / 1000 >= (leave ? went : put)) // cut off to seconds, as in wentOutAt()
                return true;
            lastOut = std::max(s.time, lastOut.value_or(s.time));
        } else if (s.act == Cmd::Add) {
            lastIn = std::max(s.time, lastIn.value_or(s.time));
        }
    }
    if (lastOut && !(lastIn && *lastIn > *lastOut))
        return false;
    const auto out = wentOutAt(book, settled, who);
    return out && *out >= put;
}

Place placeOf(const Book &book, const Settled &settled, std::string_view chan,
              const std::string &sender, bool boss) {
    return {.list = settled.list,
            .state = book.state,
            .coordinator = book.coordinator,
            .chan = chan,
            .requests = book.requests,
            .boss = boss,
            .left = leftAt(book, chan),
            .closed = closedAt(book),
            .wentOut = wentOutAt(book, settled, sender)};
}
} // namespace bmc::group
