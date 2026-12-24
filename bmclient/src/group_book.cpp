// settle() puts together the two steps of the rules: judge() says which statements are taken from
// where they came, listAfter() what becomes of them. The rest says since when something has been
// so, which judge() asks for.
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_book.h>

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
    std::vector<size_t> places; // of the taken ones in the book
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const SeenStatement &seen = book.statements[i];
        const Statement &s = seen.statement;
        const auto [since, fresh] = left.try_emplace(seen.chan);
        if (fresh)
            since->second = leftAt(book, seen.chan);
        // About a statement judge() looks at nothing of the list that statements change, so the
        // state's list serves for both.
        Place place{book.state, book.state, book.coordinator, seen.chan};
        place.left = since->second;
        place.closed = closed;
        // Whether the author of a leave was ever a member depends on what came, so say that they
        // were: listAfter() ignores the leave of a stranger itself.
        if (s.act == Cmd::Leave)
            place.wentOut = 0;
        const Arrival arrival{s.act, s.author, s.time, seen.expires, s.arrived, 0};
        if (judge(arrival, place, [](int64_t) { return Taken{}; }) == Verdict::Take) {
            taken.push_back(s);
            places.push_back(i);
        }
    }
    const Outcome outcome = listAfter(book.state, published, taken, answers);
    Settled settled{outcome.list, std::vector<Fate>(book.statements.size(), Fate::Ignored),
                    closed.has_value()};
    for (size_t i = 0; i < places.size(); ++i)
        settled.fates[places[i]] = outcome.fates[i];
    return settled;
}

std::optional<int64_t> wentOutAt(const Book &book, const Settled &settled, const std::string &who) {
    if (settled.list.members.count(who))
        return {}; // they are in, whatever they were before
    // Of what was asked about them and is done or counts, the last of each author. Their own leave
    // counts here also when it is ignored: once a state is without them, listAfter() hears them no
    // more, although the leave is when they went out. This includes a leave that judge() has
    // dropped, which is meant: it is their own word about themselves, and only what becomes of
    // their own chats and posts hangs on it.
    std::map<std::string_view, size_t> last;
    bool added = false;
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const Fate fate = settled.fates[i];
        const bool heard = fate == Fate::Done || fate == Fate::Counts ||
                           (s.act == Cmd::Leave && fate == Fate::Ignored);
        if (s.address != who || s.act == Cmd::Unban || !heard)
            continue;
        added |= s.act == Cmd::Add;
        const auto [word, fresh] = last.try_emplace(s.author, i);
        if (!fresh && later(s, book.statements[word->second].statement))
            word->second = i;
    }
    const auto had = book.once.find(who);
    if (had == book.once.end() && !added)
        return {}; // never a member

    // Times of statements are cut off to seconds. `in` is when they were last in: the newest state
    // that had them, or an add that is later; 0 is before every time.
    int64_t in = 0;
    std::optional<int64_t> out;
    if (had != book.once.end()) {
        const SeenState &state = book.states[had->second];
        in = state.first;
        out = firstAfter(book, &state);
    }
    const Statement *lastAdd = nullptr;
    for (const auto &[author, i] : last) {
        const Statement &s = book.statements[i].statement;
        if (s.act == Cmd::Add && (!lastAdd || later(s, *lastAdd)))
            lastAdd = &s;
    }
    if (lastAdd)
        in = std::max(in, lastAdd->time / 1000);
    for (const auto &[author, i] : last) {
        const Statement &s = book.statements[i].statement;
        if (s.act == Cmd::Add)
            continue;
        // As for the list, a remove or a ban that counts puts out, and a leave that counts does
        // when it is later than every add. Anything else has to be later than they were last in.
        const bool putsOut = settled.fates[i] == Fate::Counts &&
                             (s.act != Cmd::Leave || !lastAdd || later(s, *lastAdd));
        const int64_t time = s.time / 1000;
        if (putsOut || time > in)
            out = std::min(time, out.value_or(time));
    }
    return out;
}

Place placeOf(const Book &book, const Settled &settled, std::string_view chan,
              const std::string &sender, bool boss) {
    return {settled.list,
            book.state,
            book.coordinator,
            chan,
            book.requests,
            boss,
            leftAt(book, chan),
            closedAt(book),
            wentOutAt(book, settled, sender)};
}
} // namespace bmc::group
