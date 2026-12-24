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
// A statement about somebody that says when they were in or out.
struct Word {
    const Statement *statement;
    bool counts; // else it is done, or an ignored leave
};
using ByAuthor = std::map<std::string_view, const Word *>;
// Keeps for the author of the word the later of it and the one kept before.
void keepLater(ByAuthor &latest, const Word &word) {
    const auto [kept, fresh] = latest.try_emplace(word.statement->author, &word);
    if (!fresh && later(*word.statement, *kept->second->statement))
        kept->second = &word;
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
    // The add, remove, ban and leave about them that are done or count, and every leave of theirs
    // that is ignored: once a state is without them, listAfter() hears them no more, although the
    // leave is when they went out. This includes a leave that judge() has dropped, which is meant:
    // it is their own word about themselves, and only what becomes of their own chats and posts
    // hangs on it.
    std::vector<Word> words;
    for (size_t i = 0; i < book.statements.size(); ++i) {
        const Statement &s = book.statements[i].statement;
        const Fate fate = settled.fates[i];
        const bool heard = fate == Fate::Done || fate == Fate::Counts ||
                           (s.act == Cmd::Leave && fate == Fate::Ignored);
        if (s.address == who && s.act != Cmd::Unban && heard)
            words.push_back({&s, fate == Fate::Counts});
    }
    // Of each author their last add, and their last word of add, remove and ban.
    ByAuthor lastAdd, lastWord;
    for (const Word &word : words) {
        if (word.statement->act == Cmd::Add)
            keepLater(lastAdd, word);
        if (word.statement->act != Cmd::Leave)
            keepLater(lastWord, word);
    }
    const auto had = book.once.find(who);
    if (had == book.once.end() && lastAdd.empty())
        return {}; // never a member

    // `in`, when they were last in: `first` of the newest state that had them, or the latest add if
    // that is later. Times of statements are cut off to seconds; 0 is before every time.
    int64_t in = had == book.once.end() ? 0 : book.states[had->second].first;
    for (const Word &word : words)
        if (word.statement->act == Cmd::Add)
            in = std::max(in, word.statement->time / 1000);

    // The latest add that is the last word of its author: a leave has to be later to put out.
    const Statement *standing = nullptr;
    for (const auto &[author, word] : lastWord)
        if (word->statement->act == Cmd::Add && (!standing || later(*word->statement, *standing)))
            standing = word->statement;
    // Whether the author of the remove or ban `s` keeps them out, whatever others have added since:
    // their last word is a remove or a ban that counts, and `s` is after their own last add.
    const auto keptOutBy = [&](const Statement &s) {
        const Word &last = *lastWord.at(s.author);
        const auto add = lastAdd.find(s.author);
        return last.counts && last.statement->act != Cmd::Add &&
               (add == lastAdd.end() || later(s, *add->second->statement));
    };

    // They went out at the earliest of these.
    std::optional<int64_t> out;
    const auto candidate = [&out](int64_t time) { out = std::min(time, out.value_or(time)); };
    // a. `first` of every state newer than the newest that had them.
    if (had != book.once.end())
        if (const auto first = firstAfter(book, &book.states[had->second]))
            candidate(*first);
    for (const Word &word : words) {
        const Statement &s = *word.statement;
        if (s.act == Cmd::Add)
            continue;
        const int64_t time = s.time / 1000;
        // b. A remove, ban or leave that is later than they were last in.
        const bool afterIn = time > in;
        // c. A remove or ban that counts, by somebody who keeps them out with it.
        const bool keptOut = word.counts && s.act != Cmd::Leave && keptOutBy(s);
        // d. A leave that counts and is later than every add that is the last word of its author.
        const bool left = word.counts && s.act == Cmd::Leave && (!standing || later(s, *standing));
        if (afterIn || keptOut || left)
            candidate(time);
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
