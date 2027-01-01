// The book of a group and the list that follows from it (bmc/group_book.h). The books are built by
// hand, with people called by their names and every time in seconds.
#include <algorithm>
#include <bmc/group_book.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace bmc;
using namespace bmc::group;

namespace {
constexpr int64_t kDay = 86400; // in seconds

// A book of a group that "owner" owns and where "ben" is an admin. Both are in every list.
struct Builder {
    Book book;

    Builder() {
        book.coordinator = "coordinator";
        book.state.owner = "owner";
        book.state.admins = {"ben"};
        book.state.banned.emplace();
    }
    // A listed state with `others` besides those two. The states may be given in any order: the
    // book takes its list from the newest one, and `once` says the newest that had each person.
    SeenState &state(int64_t rev, int64_t published, std::vector<std::string> others = {},
                     const std::string &chan = "chan1") {
        const Version version{1, rev, Bytes(32, 0)};
        const bool current =
            std::none_of(book.states.begin(), book.states.end(), [&](const SeenState &other) {
                return other.listed && newer(other.version, version);
            });
        others.insert(others.end(), {"owner", "ben"});
        std::sort(others.begin(), others.end()); // each name once
        others.erase(std::unique(others.begin(), others.end()), others.end());
        for (const auto &name : others) {
            const auto had = book.once.find(name);
            if (had == book.once.end() || newer(version, book.states[had->second].version))
                book.once[name] = book.states.size();
        }
        if (current) {
            book.state.members.clear();
            for (const auto &name : others)
                book.state.members[name] = {0, "owner", {}};
        }
        book.states.push_back({version, rev, chan, true, false, published, published});
        return book.states.back();
    }
    // A state whose box stayed closed: no chan and no list.
    SeenState &unlisted(int64_t rev, int64_t published) {
        book.states.push_back(
            {{1, rev, Bytes(32, 0)}, rev, "", false, false, published, published});
        return book.states.back();
    }
    // A statement from `chan`, made at `time`, which arrived then. Its place in the book.
    size_t say(Cmd act, const std::string &author, const std::string &about, int64_t time,
               const std::string &chan = "chan1") {
        const Statement statement{act,         author, about, Tag(book.statements.size() + 1),
                                  time * 1000, time,   {}};
        book.statements.push_back({statement, time + lifeOf(act), chan});
        return book.statements.size() - 1;
    }
};

std::string members(const List &list) {
    std::string out;
    for (const auto &[name, member] : list.members)
        out += (out.empty() ? "" : " ") + name;
    return out;
}
// -1 where there is no time.
int64_t when(const std::optional<int64_t> &time) {
    return time.value_or(-1);
}
int64_t daveWentOut(const Builder &b) {
    return when(wentOutAt(b.book, settle(b.book), "dave"));
}
} // namespace

TEST(group_book_newest) {
    const auto version = [](int64_t created, int64_t rev, uint8_t hash) {
        return Version{created, rev, Bytes(32, hash)};
    };
    const auto firstIsNewer = [](const Version &a, const Version &b) {
        return newer(a, b) && !newer(b, a);
    };
    CHECK(firstIsNewer(version(2, 1, 9), version(1, 9, 0))); // `created` before all
    CHECK(firstIsNewer(version(1, 2, 9), version(1, 1, 0))); // then `rev`
    CHECK(firstIsNewer(version(1, 1, 1), version(1, 1, 2))); // then the lower SHA-256
    CHECK(!newer(version(1, 1, 1), version(1, 1, 1)));
    State state;
    state.created = 3;
    state.rev = 4;
    state.sha256 = Bytes(32, 5);
    CHECK(versionOf(state) == version(3, 4, 5));

    std::vector<int> order{1, 2, 3};
    do {
        Builder b;
        for (const int rev : order) {
            if (rev == 3)
                b.unlisted(3, 9000);
            else
                b.state(rev, rev == 1 ? 500 : 1000);
        }
        CHECK_EQ(newestOf(b.book).version.rev, 3);
        CHECK_EQ(currentOf(b.book).version.rev, 2);
    } while (std::next_permutation(order.begin(), order.end()));

    // The newest one is not listed, so the list is that of the one before it, and P is the latest
    // P of that one: it was said again.
    Builder b;
    b.state(1, 500);
    b.state(2, 1000).last = 5000;
    b.unlisted(3, 9000);
    const size_t before = b.say(Cmd::Remove, "owner", "erin", 3000); // not after P: done
    const size_t after = b.say(Cmd::Remove, "owner", "frank", 7000); // after P: counts
    const Settled settled = settle(b.book);
    CHECK_EQ(settled.fates[before], Fate::Done);
    CHECK_EQ(settled.fates[after], Fate::Counts);

    Builder closedOnly;
    closedOnly.unlisted(1, 1000);
    CHECK_THROWS(currentOf(closedOnly.book));
}

TEST(group_book_left) {
    for (const bool thirdEarlier : {false, true}) {
        Builder b;
        b.state(1, 1000, {}, "a");
        b.state(2, thirdEarlier ? 3000 : 2000, {}, "b");
        b.state(3, thirdEarlier ? 2000 : 3000, {}, "b");
        CHECK_EQ(when(leftAt(b.book, "a")), 2000);
        CHECK_EQ(when(leftAt(b.book, "b")), -1);
        b.unlisted(4, 4000);
        CHECK_EQ(when(leftAt(b.book, "b")), 4000);
        CHECK_EQ(when(leftAt(b.book, "a")), 2000);
        CHECK_EQ(when(leftAt(b.book, "")), -1); // what was sent to the coordinator had no chan
    }
}

TEST(group_book_closed) {
    Builder b;
    b.state(1, 1000);
    CHECK_EQ(when(closedAt(b.book)), -1);
    CHECK(!settle(b.book).closed);
    b.state(2, 5000).closed = true;
    b.state(3, 4000).closed = true;
    CHECK_EQ(when(closedAt(b.book)), 4000);
    CHECK(settle(b.book).closed);
    // What is said after the closing is not taken.
    const size_t before = b.say(Cmd::Add, "owner", "erin", 3999);
    const size_t after = b.say(Cmd::Add, "owner", "frank", 4001);
    const Settled settled = settle(b.book);
    CHECK_EQ(settled.fates[before], Fate::Counts);
    CHECK_EQ(settled.fates[after], Fate::Ignored);
    b.state(4, 6000);
    CHECK_EQ(when(closedAt(b.book)), -1);

    // No state in which it was open has come.
    Builder late;
    late.state(2, 5000).closed = true;
    late.state(3, 4000).closed = true;
    CHECK_EQ(when(closedAt(late.book)), 4000);
}

TEST(group_book_old_chan) {
    Builder b;
    b.state(1, 1000, {}, "a");
    b.state(2, 5000, {}, "b");
    b.state(3, 7000, {}, "b");
    const int64_t left = when(leftAt(b.book, "a"));
    CHECK_EQ(left, 5000);
    // One from the chan the group is in comes first: the chan of each statement is looked at.
    const size_t here = b.say(Cmd::Add, "owner", "gina", 6000, "b");
    const size_t inTime = b.say(Cmd::Add, "owner", "erin", 6000, "a");
    const size_t late = b.say(Cmd::Add, "owner", "frank", 6000, "a");
    b.book.statements[here].expires = left + 100 * kDay;
    b.book.statements[inTime].expires = left + 35 * kDay;
    b.book.statements[late].expires = left + 35 * kDay + 1;
    const Settled settled = settle(b.book);
    CHECK_EQ(settled.fates[here], Fate::Counts);
    CHECK_EQ(settled.fates[inTime], Fate::Counts);
    CHECK_EQ(settled.fates[late], Fate::Ignored);
    CHECK_EQ(members(settled.list), "ben erin gina owner");
}

TEST(group_book_fates) {
    Builder b;
    b.state(1, 1000);
    const size_t stranger = b.say(Cmd::Add, "zoe", "erin", 2000);
    b.say(Cmd::Add, "owner", "frank", 2000);
    const size_t waiting = b.say(Cmd::Add, "ben", "gina", 2000);
    b.say(Cmd::Remove, "ben", "hana", 500); // the state shows it
    const Tag held = b.book.statements[waiting].statement.tag;
    b.book.state.held = {held};

    const Settled settled = settle(b.book);
    CHECK(settled.fates ==
          (std::vector<Fate>{Fate::Ignored, Fate::Counts, Fate::Waits, Fate::Done}));
    CHECK_EQ(settled.fates[stranger], Fate::Ignored);
    CHECK_EQ(members(settled.list), "ben frank owner");
    Answers answers;
    answers.allow = {{held, 2000}}; // the second in which gina's add arrived
    const Settled allowed = settle(b.book, answers);
    CHECK_EQ(allowed.fates[waiting], Fate::Counts);
    CHECK_EQ(members(allowed.list), "ben frank gina owner");
}

TEST(group_book_copies) {
    // A statement that comes again is still one, also when judge() takes only one of its copies.
    Builder b;
    b.state(1, 1000, {}, "a");
    b.state(2, 5000, {}, "b");
    const size_t late = b.say(Cmd::Add, "owner", "erin", 6000, "a");
    b.book.statements[late].expires = 5000 + 35 * kDay + 1;
    CHECK(settle(b.book).fates == std::vector<Fate>{Fate::Ignored}); // too late for the old chan
    SeenStatement copy = b.book.statements[late];
    copy.chan = "b";
    b.book.statements.push_back(copy);
    for (int order = 0; order < 2; ++order) {
        const Settled settled = settle(b.book);
        CHECK(settled.fates == std::vector<Fate>(2, Fate::Counts));
        CHECK_EQ(members(settled.list), "ben erin owner");
        std::swap(b.book.statements[0], b.book.statements[1]);
    }
}

TEST(group_book_leave_first) {
    Builder b;
    b.book.state.kind = Kind::Public;
    b.state(1, 1000, {"dave"}, "open");
    b.state(2, 40 * kDay, {"dave"}, "open");
    // Sent long after the first state: a `leave` to the coordinator has no chan to be too old for.
    const size_t dave = b.say(Cmd::Leave, "dave", "dave", 41 * kDay, "");
    const size_t zoe = b.say(Cmd::Leave, "zoe", "zoe", 41 * kDay, "");
    const Settled settled = settle(b.book);
    CHECK_EQ(settled.fates[dave], Fate::Counts);
    CHECK_EQ(settled.fates[zoe], Fate::Ignored);
    CHECK_EQ(members(settled.list), "ben owner");
}

TEST(group_book_went_out) {
    { // nothing
        Builder b;
        b.state(1, 1000);
        CHECK_EQ(daveWentOut(b), -1);
    }
    { // only a ban by the owner
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Ban, "owner", "dave", 2000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Counts);
        CHECK_EQ(daveWentOut(b), -1);
    }
    { // in S1, not in S2 and S3
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.state(3, 4000);
        CHECK_EQ(daveWentOut(b), 4000);
    }
    { // in S1, a `remove` that counts
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Counts);
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // the same, and S2 without them, the `remove` in `applied`
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // in S3 again and not in S4: the `remove` is from before they were back
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.state(3, 6000, {"dave"});
        b.state(4, 9000);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK_EQ(daveWentOut(b), 9000);
        // the same, and a `remove` after they were back in `applied` of S4
        b.say(Cmd::Remove, "ben", "dave", 7000);
        b.book.state.applied = {b.book.statements[1].statement.tag};
        CHECK_EQ(settle(b.book).fates[1], Fate::Done);
        CHECK_EQ(daveWentOut(b), 7000);
    }
    { // in no state: added and removed by ben
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Add, "ben", "dave", 2000);
        b.say(Cmd::Remove, "ben", "dave", 3000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 3000);
    }
    { // ben removes and then adds, and dave leaves; the book has them the other way round
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Leave, "dave", "dave", 4000);
        b.say(Cmd::Add, "ben", "dave", 3000);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 4000);
    }
    { // what a stranger says and an unban put nobody out
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.say(Cmd::Remove, "zoe", "dave", 2000);
        b.say(Cmd::Unban, "owner", "dave", 3000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Ignored, Fate::Done}));
        CHECK_EQ(daveWentOut(b), 5000);
    }
    { // a `remove` in the very second of the state that had them is not later than that
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.say(Cmd::Remove, "ben", "dave", 1000);
        CHECK_EQ(daveWentOut(b), 5000);
    }
    { // left, let back in and then banned: the leave from before is not when they went out
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.say(Cmd::Add, "ben", "dave", 3000);
        b.say(Cmd::Ban, "owner", "dave", 5000);
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 5000);
    }
    { // a leave that a later state has taken in is still when they went out
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.state(2, 5000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Ignored);
        CHECK_EQ(daveWentOut(b), 2000);
        // once a state had them again it is not: they went out with the state after that one
        b.state(3, 6000, {"dave"});
        b.state(4, 9000);
        CHECK_EQ(daveWentOut(b), 9000);
    }
    { // a leave from before a state that still lists them, which the coordinator had not got
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Leave, "dave", "dave", 500);
        CHECK_EQ(settle(b.book).fates[0], Fate::Counts);
        CHECK_EQ(members(settle(b.book).list), "ben owner");
        CHECK_EQ(daveWentOut(b), 500);
        // an add after it that the state has done: the list keeps them, so there is no time
        b.say(Cmd::Add, "ben", "dave", 800);
        CHECK_EQ(settle(b.book).fates[1], Fate::Done);
        CHECK_EQ(members(settle(b.book).list), "ben dave owner");
        CHECK_EQ(daveWentOut(b), -1);
    }
    { // a leave and an add within one second: which is the later one decides, as for the list
        Builder b;
        b.state(1, 5000, {"dave"});
        b.say(Cmd::Add, "ben", "dave", 2000);
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.book.statements[0].statement.time += 100; // milliseconds
        b.book.statements[1].statement.time += 900;
        CHECK_EQ(members(settle(b.book).list), "ben owner");
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // a stranger's leave and nothing else: never a member
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Leave, "dave", "dave", 2000);
        CHECK_EQ(daveWentOut(b), -1);
    }
    { // removed twice by one admin: the first time is when they went out
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        b.state(1, 1000, {"carol", "dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.say(Cmd::Remove, "ben", "dave", 3000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 2000);
        // the same, and carol adds them afterwards: ben's word keeps them out
        b.say(Cmd::Add, "carol", "dave", 5000);
        CHECK_EQ(settle(b.book).fates[2], Fate::Counts);
        CHECK_EQ(members(settle(b.book).list), "ben carol owner");
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // left twice
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.say(Cmd::Leave, "dave", "dave", 3000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // removed, added and removed again by ben: their add is over the removal before it
        Builder b;
        b.state(1, 500);
        b.say(Cmd::Remove, "ben", "dave", 1000);
        b.say(Cmd::Add, "ben", "dave", 2000);
        b.say(Cmd::Remove, "ben", "dave", 3000);
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 3000);
    }
    { // left, let in again by ben and then removed by ben: the removal is when they went out
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.say(Cmd::Add, "ben", "dave", 3000);
        b.say(Cmd::Remove, "ben", "dave", 4000);
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 4000);
    }
    { // a removal that one state has taken in and the next undone, and then another
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        b.state(3, 6000, {"dave"});
        b.book.state.applied = {b.book.statements[0].statement.tag};
        b.say(Cmd::Remove, "ben", "dave", 7000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Done, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 7000);
    }
    for (const bool backwards : {false, true}) {
        // ben lets them in and puts them out twice over, and carol's add afterwards does nothing.
        // The order in which the book has ben's words plays no part.
        std::vector<std::pair<Cmd, int64_t>> bens{
            {Cmd::Add, 1000}, {Cmd::Remove, 2000}, {Cmd::Add, 3000}, {Cmd::Remove, 4000}};
        if (backwards)
            std::reverse(bens.begin(), bens.end());
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        b.state(1, 500, {"carol"});
        for (const auto &[act, time] : bens)
            b.say(act, "ben", "dave", time);
        b.say(Cmd::Add, "carol", "dave", 5000);
        CHECK_EQ(daveWentOut(b), 4000);
    }
    { // the coordinator has passed over ben's later removal, so neither of theirs keeps them out
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        b.state(1, 1000, {"carol", "dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.say(Cmd::Remove, "ben", "dave", 3000);
        b.state(2, 3500, {"carol", "dave"}); // the state that passes it over still has them
        b.say(Cmd::Remove, "owner", "dave", 4000);
        b.say(Cmd::Add, "carol", "dave", 5000);
        b.book.state.applied = {b.book.statements[1].statement.tag};
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Done, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 4000);
    }
    { // in no state: added, and a later state without them has taken the `add` in
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Add, "ben", "dave", 2000);
        b.state(2, 5000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK_EQ(daveWentOut(b), 5000);
    }
    { // taken out by a state, let in again, and taken out by a later one
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        b.say(Cmd::Add, "ben", "dave", 6000);
        b.state(3, 9000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK_EQ(daveWentOut(b), 9000);
    }
    { // banned and then added by the same admin: the ban stands, whoever else is unbanned
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Ban, "ben", "dave", 2000);
        b.say(Cmd::Add, "ben", "dave", 3000);
        b.say(Cmd::Unban, "owner", "erin", 2500);
        CHECK_EQ(daveWentOut(b), 2000);
        // an `add` lifts no ban, so removing them afterwards changes nothing
        b.say(Cmd::Remove, "owner", "dave", 4000);
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // banned and unbanned: the next `add` lets them in again
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Ban, "ben", "dave", 2000);
        b.say(Cmd::Unban, "ben", "dave", 3000);
        b.say(Cmd::Add, "ben", "dave", 4000);
        b.say(Cmd::Remove, "ben", "dave", 5000);
        CHECK_EQ(daveWentOut(b), 5000);
    }
    { // banned, back in a later state and out of the one after it: that state ended the ban
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Ban, "ben", "dave", 2000);
        b.state(2, 5000);
        b.state(3, 6000, {"dave"});
        b.state(4, 9000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK_EQ(daveWentOut(b), 9000);
    }
    { // a state that was said again is there since the first P it came with, not the last
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000).last = 9500;
        b.state(3, 9000);
        CHECK_EQ(daveWentOut(b), 5000);
        // what was said between its two P comes after it
        b.say(Cmd::Add, "ben", "dave", 6000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(daveWentOut(b), 9000);
    }
    for (const Cmd act : {Cmd::Remove, Cmd::Leave}) {
        // It counts still, so the state that has them changes nothing: they have been out since,
        // and the owner's later `remove` is not when they went out.
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(act, act == Cmd::Leave ? "dave" : "ben", "dave", 2000);
        b.state(2, 5000, {"dave"});
        b.say(Cmd::Remove, "owner", "dave", 6000);
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // carol's `add` is from before a removal that a state has taken in, so it has no say. By
      // itself it would let them in, but the time is still that of the removal.
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        b.state(1, 1000, {"carol", "dave"});
        b.say(Cmd::Add, "carol", "dave", 1500);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.state(2, 5000, {"carol"});
        b.book.state.applied = {b.book.statements[1].statement.tag};
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Counts, Fate::Done}));
        CHECK_EQ(members(settle(b.book).list), "ben carol owner");
        CHECK_EQ(daveWentOut(b), 2000);
    }
    { // what waits for the owner is not heard
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.say(Cmd::Remove, "owner", "dave", 3000);
        b.book.state.held = {b.book.statements[0].statement.tag};
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Waits, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 3000);
    }
    { // two states of one second: the newer one comes after the other, however the book has them
        Builder b;
        b.state(2, 1000);
        b.state(1, 1000, {"dave"});
        b.state(3, 5000);
        CHECK_EQ(daveWentOut(b), 1000);
    }
    { // two statements of one second: the later one by later() is the last word
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Add, "ben", "dave", 2000);
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.book.statements[0].statement.time += 900; // milliseconds
        b.book.statements[1].statement.time += 100;
        b.say(Cmd::Remove, "owner", "dave", 6000);
        CHECK_EQ(daveWentOut(b), 6000);
    }
    { // one leave, into the old chan too late for it and also to the coordinator: the copies
      // count as one, however the book has them
        Builder b;
        b.state(1, 1000, {"dave"}, "a");
        b.state(2, 5000, {"dave"}, "b");
        const size_t late = b.say(Cmd::Leave, "dave", "dave", 2000, "a");
        b.book.statements[late].expires = 5000 + 35 * kDay + 1;
        CHECK(settle(b.book).fates == std::vector<Fate>{Fate::Ignored});
        SeenStatement copy = b.book.statements[late];
        copy.chan = "";
        b.book.statements.push_back(copy);
        b.say(Cmd::Remove, "owner", "dave", 6000, "b");
        for (int order = 0; order < 2; ++order) {
            CHECK_EQ(daveWentOut(b), 2000);
            std::swap(b.book.statements[0], b.book.statements[1]);
        }
    }
    { // one fate for each statement, or it is the caller's mistake
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        Settled settled = settle(b.book);
        settled.fates.pop_back();
        CHECK_THROWS(wentOutAt(b.book, settled, "dave"));
        settled.fates.resize(2);
        CHECK_THROWS(wentOutAt(b.book, settled, "dave"));
    }
}

// wentOutAt() against a program that has been there all along and has seen everything at its
// time. dave and erin come and go, without bans. The coordinator makes its states from the same
// statements, and now and then takes somebody out or puts them back itself.
TEST(group_book_went_out_histories) {
    std::mt19937 random(1); // the distributions of the library differ between platforms
    const auto below = [&random](uint32_t n) { return random() % n; };
    const std::string people[] = {"dave", "erin"};
    const std::string bosses[] = {"owner", "ben", "carol"};
    for (int history = 0; history < 2000; ++history) {
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        std::vector<std::string> first{"carol"};
        for (const std::string &who : people)
            if (below(2))
                first.push_back(who);
        int64_t now = 1000, rev = 1;
        b.state(rev, now, first);
        std::set<std::string> in;
        std::map<std::string, int64_t> went; // when those who are out went out, the last time
        const auto look = [&] {
            const List list = settle(b.book).list;
            for (const std::string &who : people) {
                if (list.members.count(who)) {
                    in.insert(who);
                    went.erase(who);
                } else if (in.erase(who)) {
                    went[who] = now;
                }
            }
        };
        look();
        for (uint32_t events = 3 + below(6); events; --events) {
            now += 100;
            if (below(10) < 7) {
                // People act on what they see.
                const std::string &who = people[below(2)];
                Cmd act = Cmd::Add;
                if (in.count(who))
                    act = below(4) ? Cmd::Remove : Cmd::Leave;
                b.say(act, act == Cmd::Leave ? who : bosses[below(3)], who, now);
            } else {
                const Settled settled = settle(b.book);
                List draft = settled.list;
                if (below(3) == 0) { // the coordinator takes somebody out or puts them back
                    const std::string &who = people[below(2)];
                    if (!draft.members.erase(who))
                        draft.members[who] = {0, "owner", {}};
                }
                std::vector<Statement> said;
                for (const SeenStatement &one : b.book.statements)
                    said.push_back(one.statement);
                const Next next = nextState(b.book.state, draft, said, settled.fates, now);
                draft.applied = next.applied;
                draft.held = next.held;
                std::vector<std::string> names;
                for (const auto &[name, member] : draft.members)
                    names.push_back(name);
                b.state(++rev, now, names);
                b.book.state = draft;
            }
            look();
        }
        const Settled settled = settle(b.book);
        for (const std::string &who : people) {
            const auto out = went.find(who);
            const int64_t wanted = out == went.end() ? -1 : out->second;
            const int64_t got = when(wentOutAt(b.book, settled, who));
            if (got != wanted)
                bmc::test::fail(__FILE__, __LINE__,
                                "history " + std::to_string(history) + ", " + who + ": " +
                                    std::to_string(got) + " instead of " + std::to_string(wanted));
        }
    }
}

// By what was said, in seconds: a remove or a ban from `put` on, a leave from `went` on. By the
// states only while no such word is here, or an `add` came after the last.
TEST(group_book_out_since) {
    const int64_t never = 100000;
    const auto since = [](const Builder &b, int64_t put, int64_t went) {
        return outSince(b.book, settle(b.book), "dave", put, went);
    };
    { // nothing
        Builder b;
        b.state(1, 1000);
        CHECK(!since(b, 0, 0));
    }
    // A remove and a ban count, also of somebody whom no state has had.
    for (const Cmd act : {Cmd::Remove, Cmd::Ban}) {
        Builder b;
        b.state(1, 1000);
        b.say(act, "owner", "dave", 2000);
        CHECK_EQ(settle(b.book).fates[0], Fate::Counts);
        CHECK(since(b, 2000, never));
        CHECK(!since(b, 2001, 0));
    }
    { // the time of a statement is cut off to seconds
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Remove, "owner", "dave", 2000);
        b.book.statements[0].statement.time += 900;
        CHECK(since(b, 2000, never));
        CHECK(!since(b, 2001, never));
    }
    { // a leave goes by `went`
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Leave, "dave", "dave", 2000);
        CHECK(since(b, never, 2000));
        CHECK(!since(b, 0, 2001));
    }
    { // a ban that has been lifted counts, and the unban is no way out
        Builder b;
        b.state(1, 1000);
        b.say(Cmd::Ban, "owner", "dave", 2000);
        b.say(Cmd::Unban, "owner", "dave", 3000);
        CHECK(since(b, 1500, never));
        CHECK(!since(b, 2500, never));
    }
    { // a remove that a state has taken in
        Builder b;
        b.state(1, 1000);
        b.state(2, 5000);
        b.say(Cmd::Remove, "owner", "dave", 2000);
        b.book.state.applied = {b.book.statements[0].statement.tag};
        CHECK_EQ(settle(b.book).fates[0], Fate::Done);
        CHECK(since(b, 2000, never));
        CHECK(!since(b, 2001, never));
    }
    { // one that waits, one that is refused, one of a stranger and one about another say nothing
        Builder b;
        b.book.state.admins = {"ben", "carol"};
        b.state(1, 1000, {"carol", "dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        b.book.state.held = {b.book.statements[0].statement.tag};
        b.say(Cmd::Remove, "ben", "carol", 2000);
        b.say(Cmd::Remove, "erin", "dave", 2000);
        b.say(Cmd::Remove, "owner", "erin", 2000);
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Waits, Fate::Refused, Fate::Ignored, Fate::Counts}));
        CHECK(!since(b, 0, 0));
        CHECK(!outSince(b.book, settle(b.book), "carol", 0, 0));
    }
    { // only the states tell it, as after an undo: by `put`
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 5000);
        CHECK(since(b, 5000, never));
        CHECK(!since(b, 5001, 0));
    }
    { // a state that was made before its program had heard the leave brings them in once more, and
      // the next one puts them out: the leave says when they went
        Builder b;
        b.state(1, 1000, {"dave"});
        b.state(2, 3000, {"dave"});
        b.state(3, 4000);
        b.say(Cmd::Add, "ben", "dave", 1500);
        b.say(Cmd::Leave, "dave", "dave", 2000);
        b.book.state.applied = {b.book.statements[0].statement.tag,
                                b.book.statements[1].statement.tag};
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Done, Fate::Done}));
        CHECK_EQ(daveWentOut(b), 4000);
        CHECK(since(b, never, 2000));
        CHECK(!since(b, 2001, 2001));
    }
    { // let in again after the word, and put out by a state: the word tells nothing of that
        Builder b;
        b.state(1, 1000);
        b.state(2, 4000);
        b.say(Cmd::Remove, "owner", "dave", 2000);
        b.say(Cmd::Add, "owner", "dave", 3000);
        b.book.state.applied = {b.book.statements[0].statement.tag,
                                b.book.statements[1].statement.tag};
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Done, Fate::Done}));
        CHECK_EQ(daveWentOut(b), 4000);
        CHECK(since(b, 4000, never));
        CHECK(!since(b, 4001, 0));
    }
    { // the add of an admin who was undone and dismissed counts no more, and still says that
      // somebody let them in: what became of that, only the states tell
        Builder b;
        b.state(1, 1000);
        b.state(2, 4000, {"dave"});
        b.state(3, 5000);
        b.say(Cmd::Remove, "owner", "dave", 2000);
        b.say(Cmd::Add, "carol", "dave", 3000); // carol is no admin
        CHECK(settle(b.book).fates == (std::vector<Fate>{Fate::Done, Fate::Ignored}));
        CHECK_EQ(daveWentOut(b), 5000);
        CHECK(since(b, 5000, never));
        CHECK(!since(b, 5001, 0));
    }
    { // a leave that judge() has dropped is their own word all the same
        Builder b;
        b.state(1, 1000, {"dave"}, "a");
        b.state(2, 5000, {"dave"}, "b");
        const size_t late = b.say(Cmd::Leave, "dave", "dave", 2000, "a");
        b.book.statements[late].expires = 5000 + 35 * kDay + 1;
        CHECK(settle(b.book).fates == std::vector<Fate>{Fate::Ignored});
        CHECK(since(b, never, 2000));
        CHECK(!since(b, 0, 2001));
    }
    { // one fate for each statement, or it is the caller's mistake
        Builder b;
        b.state(1, 1000, {"dave"});
        b.say(Cmd::Remove, "ben", "dave", 2000);
        Settled settled = settle(b.book);
        settled.fates.pop_back();
        CHECK_THROWS(outSince(b.book, settled, "dave", 0, 0));
    }
}

TEST(group_book_sent_to_coordinator) {
    // Of what is sent to the coordinator only a `leave` is a statement.
    Builder b;
    b.state(1, 1000, {"dave"});
    b.say(Cmd::Add, "owner", "erin", 2000, "");
    b.say(Cmd::Remove, "owner", "dave", 2000, "");
    b.say(Cmd::Ban, "owner", "dave", 2000, "");
    b.say(Cmd::Unban, "owner", "frank", 2000, "");
    const Settled settled = settle(b.book);
    CHECK(settled.fates == std::vector<Fate>(4, Fate::Ignored));
    CHECK_EQ(members(settled.list), "ben dave owner");
    CHECK(settled.list.banned->empty());
}

TEST(group_book_place) {
    Builder b;
    b.book.requests = true;
    b.state(1, 1000, {"dave", "erin"}, "a");
    b.state(2, 2000, {}, "b");
    b.state(3, 3000, {}, "b").closed = true;
    b.say(Cmd::Add, "owner", "dave", 2500, "b"); // back in, before any state says so
    b.say(Cmd::Remove, "owner", "erin", 1500, "a");
    const Settled settled = settle(b.book);
    CHECK_EQ(members(settled.list), "ben dave owner");

    const Place erin = placeOf(b.book, settled, "a", "erin", true);
    CHECK(&erin.list == &settled.list);
    CHECK(&erin.state == &b.book.state);
    CHECK_EQ(erin.coordinator, "coordinator");
    CHECK_EQ(erin.chan, "a");
    CHECK(erin.requests);
    CHECK(erin.boss);
    // Three different times, so that none passes for another.
    CHECK_EQ(when(erin.left), 2000);
    CHECK_EQ(when(erin.closed), 3000);
    CHECK_EQ(when(erin.wentOut), 1500);

    // dave is a member, although two states were without them.
    const Place dave = placeOf(b.book, settled, "b", "dave", false);
    CHECK_EQ(when(dave.left), -1);
    CHECK(!dave.boss);
    CHECK_EQ(when(dave.wentOut), -1);
    CHECK_EQ(when(placeOf(b.book, settled, "b", "zoe", false).wentOut), -1); // a stranger
}
