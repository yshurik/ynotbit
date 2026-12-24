// The book of a group and the list that follows from it (bmc/group_book.h). The books are built by
// hand, with people called by their names and every time in seconds.
#include <algorithm>
#include <bmc/group_book.h>
#include <bmc/test.h>
#include <cstddef>
#include <cstdint>
#include <optional>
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
    answers.allow = {held};
    const Settled allowed = settle(b.book, answers);
    CHECK_EQ(allowed.fates[waiting], Fate::Counts);
    CHECK_EQ(members(allowed.list), "ben frank gina owner");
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
        b.say(Cmd::Remove, "owner", "dave", 4000);
        b.say(Cmd::Add, "carol", "dave", 5000);
        b.book.state.applied = {b.book.statements[1].statement.tag};
        CHECK(settle(b.book).fates ==
              (std::vector<Fate>{Fate::Counts, Fate::Done, Fate::Counts, Fate::Counts}));
        CHECK_EQ(daveWentOut(b), 4000);
    }
}

TEST(group_book_place) {
    Builder b;
    b.book.requests = true;
    b.state(1, 1000, {"dave", "erin"}, "a");
    b.state(2, 2000, {}, "b");
    b.state(3, 3000, {}, "b").closed = true;
    b.say(Cmd::Add, "owner", "dave", 2500, "b"); // back in, before any state says so
    const Settled settled = settle(b.book);
    CHECK_EQ(members(settled.list), "ben dave owner");

    const Place erin = placeOf(b.book, settled, "a", "erin", true);
    CHECK(&erin.list == &settled.list);
    CHECK(&erin.state == &b.book.state);
    CHECK_EQ(erin.coordinator, "coordinator");
    CHECK_EQ(erin.chan, "a");
    CHECK(erin.requests);
    CHECK(erin.boss);
    CHECK_EQ(when(erin.left), 2000);
    CHECK_EQ(when(erin.closed), 3000);
    CHECK_EQ(when(erin.wentOut), 2000);

    // dave is a member, although two states were without them.
    const Place dave = placeOf(b.book, settled, "b", "dave", false);
    CHECK_EQ(when(dave.left), -1);
    CHECK(!dave.boss);
    CHECK_EQ(when(dave.wentOut), -1);
    CHECK_EQ(when(placeOf(b.book, settled, "b", "zoe", false).wentOut), -1); // a stranger
}
