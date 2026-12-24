// The lines about what happened to a group (bmc/group_lines.h). The books are built by hand and
// settled as a program settles them, with people called by their names and every time in seconds.
#include "group_world.h"
#include <bmc/group_lines.h>
#include <initializer_list>

using namespace bmc;
using namespace bmc::group;
using fake::told;

namespace {
// A group that "owner" owns and where "ben" is an admin. The first state, at 1000, has these two
// and `others`. What a test writes into `book.state` is what the next publish() says.
struct Made {
    Book book;

    explicit Made(std::initializer_list<const char *> others = {}) {
        book.coordinator = "coordinator";
        book.state.owner = "owner";
        book.state.admins = {"ben"};
        book.state.banned.emplace();
        for (const char *name : {"owner", "ben"})
            letIn(name);
        for (const char *name : others)
            letIn(name);
        publish(1000);
    }
    void letIn(const std::string &name, const std::string &by = "owner") {
        book.state.members[name] = {0, by, {}};
    }
    void putOut(const std::string &name) {
        book.state.members.erase(name);
        std::erase(book.state.admins, name);
    }
    // The box of the states from now on is closed to this program: it cannot tell who let whom in,
    // or who is banned.
    void closeBox() {
        book.state.banned.reset();
        for (auto &[name, member] : book.state.members)
            member.by.clear();
    }
    // And now it is open: who let each member in, and who is banned.
    void openBox(const std::map<std::string, std::string> &banned = {}) {
        book.state.banned = banned;
        for (auto &[name, member] : book.state.members)
            member.by = "owner";
    }
    SeenState &publish(int64_t published) {
        const int64_t rev = int64_t(book.states.size()) + 1;
        for (const auto &[name, member] : book.state.members)
            book.once[name] = book.states.size(); // the newest state that had each
        book.states.push_back(
            {{1, rev, Bytes(32, 0)}, 1, "chan1", true, false, published, published});
        return book.states.back();
    }
    // A statement from the chan, made at `time`, which arrived then. Its tag.
    Tag say(Cmd act, const std::string &author, const std::string &about, int64_t time) {
        const Tag tag = Tag(book.statements.size() + 1);
        book.statements.push_back(
            {{act, author, about, tag, time * 1000, time, {}}, time + lifeOf(act), "chan1"});
        return tag;
    }
    // An admin besides ben. They have to be a member.
    void appoint(const std::string &name) {
        book.state.admins.push_back(name);
    }
    Settled settled() const {
        return settle(book);
    }
    // What there is to say about what has come since `was`.
    std::string since(const Settled &was) const {
        return told(linesBetween(was, book, settle(book)));
    }
};
} // namespace

TEST(group_lines_cases) {
    { // ben's add of dave counts
        Made g;
        const Settled was = g.settled();
        g.say(Cmd::Add, "ben", "dave", 2000);
        CHECK_EQ(g.since(was), std::string("added dave by ben 2000"));
    }
    { // of several adds by one author the last one says when
        Made g;
        const Settled was = g.settled();
        g.say(Cmd::Add, "ben", "dave", 2000);
        g.say(Cmd::Add, "ben", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("added dave by ben 2100"));
    }
    { // of the adds of two, that of the one whom the list names says it
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Add, "carol", "dave", 2000);
        g.say(Cmd::Add, "ben", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("added dave by carol 2000"));
    }
    { // only an add dates a joining: what else ben said about dave later does not
        Made g;
        const Settled was = g.settled();
        g.say(Cmd::Add, "ben", "dave", 2000);
        g.say(Cmd::Unban, "ben", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("added dave by ben 2000"));
    }
    { // a state brings dave, `by` says carol, no statement is known
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.letIn("dave", "carol");
        g.publish(5000).last = 9000; // said again: the first time counts
        CHECK_EQ(g.since(was), std::string("added dave by carol 5000"));
        // Only ben's add is known: with none of carol's it is the one that is told.
        const Tag tag = g.say(Cmd::Add, "ben", "dave", 4000);
        g.book.state.applied = {tag};
        g.publish(5500);
        CHECK_EQ(g.since(was), std::string("added dave by ben 4000"));
    }
    { // the same for somebody who cannot open the box
        Made g({"carol"});
        g.closeBox();
        g.publish(1500);
        const Settled was = g.settled();
        g.letIn("dave", "");
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("added dave by nobody 5000"));
        // An add that the state has taken in says who it was.
        const Tag tag = g.say(Cmd::Add, "ben", "dave", 4000);
        g.book.state.applied = {tag};
        g.publish(6000);
        CHECK_EQ(g.since(was), std::string("added dave by ben 4000"));
    }
    { // ben's remove counts, and in the next state it is done
        Made g({"dave"});
        const Settled was = g.settled();
        const Tag tag = g.say(Cmd::Remove, "ben", "dave", 2000);
        CHECK_EQ(g.since(was), std::string("removed dave by ben 2000"));
        const Settled removed = g.settled();
        g.putOut("dave");
        g.book.state.applied = {tag};
        g.publish(5000);
        CHECK_EQ(g.since(removed), std::string()); // once
    }
    { // a state is without dave, nothing is known
        Made g({"dave"});
        const Settled was = g.settled();
        g.putOut("dave");
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("removed dave by nobody 5000"));
    }
    { // dave's leave
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Leave, "dave", "dave", 2000);
        CHECK_EQ(g.since(was), std::string("left dave by nobody 2000"));
    }
    { // ben's ban of dave, a member: no line about the removal
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Ban, "ben", "dave", 2000);
        CHECK_EQ(g.since(was), std::string("banned dave by ben 2000"));
    }
    { // the ban of zoe, no member
        Made g;
        const Settled was = g.settled();
        g.say(Cmd::Ban, "ben", "zoe", 2000);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 2000"));
    }
    { // the unban
        Made g;
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Unban, "owner", "zoe", 2000);
        CHECK_EQ(g.since(was), std::string("unbanned zoe by owner 2000"));
    }
    { // a list without `banned` after one with it
        Made g;
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.closeBox();
        g.publish(3000);
        CHECK_EQ(g.since(was), std::string());
    }
    { // a state with carol as an admin, then without
        Made g({"carol"});
        const Settled was = g.settled();
        g.appoint("carol");
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("appointed carol by owner 5000"));
        const Settled appointed = g.settled();
        g.book.state.admins = {"ben"};
        g.publish(6000);
        CHECK_EQ(g.since(appointed), std::string("dismissed carol by owner 6000"));
    }
    { // an admin who is put out: no line about the dismissal
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Remove, "owner", "carol", 2000);
        CHECK_EQ(g.since(was), std::string("removed carol by owner 2000"));
        g.putOut("carol");
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("removed carol by owner 2000"));
    }
    { // other limits
        Made g;
        const Settled was = g.settled();
        g.book.state.limits.chat.hour = 60;
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("limits by owner 5000"));
    }
    { // the other kind, and back
        Made g;
        const Settled was = g.settled();
        g.book.state.kind = Kind::Public;
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("public by owner 5000"));
        const Settled open = g.settled();
        g.book.state.kind = Kind::Private;
        g.publish(6000);
        CHECK_EQ(g.since(open), std::string("private by owner 6000"));
    }
    { // an admin who is put out and let in again, while the state still has them as one, is
      // appointed when they are let in and not before
        Made g({"dave"});
        g.appoint("dave");
        g.publish(1500);
        g.say(Cmd::Remove, "owner", "dave", 2000);
        const Settled was = g.settled();
        g.say(Cmd::Add, "owner", "dave", 2100);
        CHECK_EQ(g.since(was),
                 std::string("added dave by owner 2100; appointed dave by owner 2100"));
    }
    { // closed is told at the closing, also to who cannot open the box of that state
        Made g;
        const Settled was = g.settled();
        g.publish(3000);
        SeenState &closing = g.publish(5000);
        closing.closed = true;
        closing.listed = false;
        CHECK_EQ(g.since(was), std::string("closed by owner 5000"));
    }
    { // closed; a group that is open again makes no line
        Made g;
        const Settled was = g.settled();
        SeenState &closing = g.publish(5000);
        closing.closed = true;
        closing.last = 9000;
        CHECK_EQ(g.since(was), std::string("closed by owner 5000"));
        const Settled closed = g.settled();
        g.publish(7000);
        CHECK_EQ(g.since(closed), std::string());
    }
}

TEST(group_lines_none) {
    Made g({"dave"});
    g.book.state.banned->emplace("zoe", "ben");
    g.publish(1500);
    g.say(Cmd::Add, "ben", "erin", 2000);
    const Settled was = g.settled();
    CHECK_EQ(g.since(was), std::string());
    // Neither the day of somebody, nor who let them in or banned them, nor their key, nor the tags,
    // nor whether newcomers may read what was before is news.
    g.book.state.members["dave"] = {5, "ben", Bytes(33, 1)};
    g.book.state.banned->at("zoe") = "owner";
    g.book.state.applied = {77};
    g.book.state.held = {78};
    g.book.state.history = true;
    g.publish(3000);
    CHECK_EQ(g.since(was), std::string());
}

// Who lets somebody in again does so with an add of theirs, although the list still has them by
// whoever let them in first.
TEST(group_lines_again) {
    for (const bool left : {false, true}) { // carol removes dave, or dave leaves
        Made g({"carol", "dave"});
        g.appoint("carol");
        g.publish(1500);
        g.say(left ? Cmd::Leave : Cmd::Remove, left ? "dave" : "carol", "dave", 2000);
        const Settled was = g.settled();
        g.say(Cmd::Add, "carol", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("added dave by carol 2100"));
    }
    { // also with an add that a state has taken in
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        const Tag tag = g.say(Cmd::Add, "carol", "dave", 1600);
        g.letIn("dave"); // by the owner, as this state says
        g.book.state.applied = {tag};
        g.publish(2000);
        CHECK_EQ(g.since(was), std::string("added dave by carol 1600"));
    }
}

// Whose doing it was that somebody went out.
TEST(group_lines_out) {
    { // an old remove that the state has taken in, let in again, and then gone on their own
        Made g({"dave"});
        const Tag removed = g.say(Cmd::Remove, "ben", "dave", 1500);
        const Tag added = g.say(Cmd::Add, "ben", "dave", 1600);
        g.book.state.applied = {removed, added};
        g.publish(2000);
        const Settled was = g.settled();
        g.say(Cmd::Leave, "dave", "dave", 3000);
        CHECK_EQ(g.since(was), std::string("left dave by nobody 3000"));
    }
    { // what put them out says it, not a later remove that the state has taken in
        Made g({"carol", "dave"});
        g.appoint("carol");
        const Tag taken = g.say(Cmd::Remove, "carol", "dave", 2600);
        g.book.state.applied = {taken};
        g.publish(3000);
        const Settled was = g.settled();
        g.say(Cmd::Remove, "ben", "dave", 2500);
        CHECK_EQ(g.since(was), std::string("removed dave by ben 2500"));
    }
    { // a remove that counts although somebody else's add is later, also in the same second
        Made g({"carol", "dave"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Remove, "carol", "dave", 2000);
        g.say(Cmd::Add, "ben", "dave", 2000);
        g.book.statements.back().statement.time += 250;
        g.say(Cmd::Add, "ben", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("removed dave by carol 2000"));
    }
    { // of two that the state has taken in, they went with the first
        Made g({"carol", "dave"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        const Tag first = g.say(Cmd::Remove, "carol", "dave", 1700);
        const Tag second = g.say(Cmd::Remove, "ben", "dave", 1800);
        g.putOut("dave");
        g.book.state.applied = {first, second};
        g.publish(2000);
        CHECK_EQ(g.since(was), std::string("removed dave by carol 1700"));
    }
    { // who has left is not removed by what comes after
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Leave, "dave", "dave", 2000);
        g.say(Cmd::Remove, "ben", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("left dave by nobody 2000"));
    }
    { // and who was removed does not leave
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Remove, "ben", "dave", 2000);
        g.say(Cmd::Leave, "dave", "dave", 2100);
        CHECK_EQ(g.since(was), std::string("removed dave by ben 2000"));
    }
    { // of two said in the second in which they went, the later one says it
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Leave, "dave", "dave", 2000);
        g.say(Cmd::Remove, "ben", "dave", 2000);
        g.book.statements.back().statement.time += 250;
        CHECK_EQ(g.since(was), std::string("removed dave by ben 2000.250"));
    }
    {
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Remove, "ben", "dave", 2000);
        g.say(Cmd::Leave, "dave", "dave", 2000);
        g.book.statements.back().statement.time += 250;
        CHECK_EQ(g.since(was), std::string("left dave by nobody 2000.250"));
    }
    { // removed, let in again, and this time put out by a state alone: nobody's doing, not ben's
        Made g({"dave"});
        const Tag removed = g.say(Cmd::Remove, "ben", "dave", 1500);
        g.book.state.applied = {removed};
        g.putOut("dave");
        g.publish(2000);
        g.letIn("dave");
        g.publish(3000);
        const Settled was = g.settled();
        g.putOut("dave");
        g.publish(4000);
        CHECK_EQ(g.since(was), std::string("removed dave by nobody 4000"));
    }
    { // who was put out by a state went with the first state without them, not with a later one
        Made g({"dave"});
        const Settled was = g.settled();
        g.putOut("dave");
        g.publish(4000);
        g.book.state.limits.chat.hour = 60;
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("removed dave by nobody 4000; limits by owner 5000"));
    }
    { // carol let dave in and is put out: what carol said has no say, and nobody removed dave
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        g.say(Cmd::Add, "carol", "dave", 1600);
        const Settled was = g.settled();
        g.say(Cmd::Remove, "owner", "carol", 2000);
        CHECK_EQ(g.since(was),
                 std::string("removed dave by nobody 1500; removed carol by owner 2000"));
    }
    { // the time is that of the statement, with its milliseconds
        Made g({"dave"});
        const Settled was = g.settled();
        g.say(Cmd::Remove, "ben", "dave", 2000);
        g.book.statements.back().statement.time += 250;
        CHECK_EQ(g.since(was), std::string("removed dave by ben 2000.250"));
    }
    { // a state that is without them makes their leave count for nothing, and it is still why they
      // went: it must not matter whether the two were read together
        Made g({"dave"});
        const Settled was = g.settled();
        const Tag left = g.say(Cmd::Leave, "dave", "dave", 2000);
        g.putOut("dave");
        g.book.state.applied = {left};
        g.publish(5000);
        CHECK(settle(g.book).fates == std::vector<Fate>{Fate::Ignored});
        CHECK_EQ(g.since(was), std::string("left dave by nobody 2000"));
    }
    { // a leave from before they were let in again says nothing of a later going
        Made g({"dave"});
        const Tag left = g.say(Cmd::Leave, "dave", "dave", 2000);
        g.book.state.applied = {left};
        g.publish(3000); // taken in, and they are a member as before
        const Settled was = g.settled();
        g.putOut("dave");
        g.publish(3'000'000); // more than 28 days later
        CHECK_EQ(g.since(was), std::string("removed dave by nobody 3000000"));
    }
    { // nor does a leave that is said after they are out
        Made g({"dave"});
        const Settled was = g.settled();
        g.putOut("dave");
        g.publish(2000);
        g.say(Cmd::Leave, "dave", "dave", 3000);
        CHECK_EQ(g.since(was), std::string("removed dave by nobody 2000"));
    }
    { // what nobody listens to says nothing about who it was, nor when
        Made g({"dave"});
        g.book.state.banned->emplace("yan", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Remove, "zoe", "dave", 4000);
        g.say(Cmd::Unban, "zoe", "yan", 4100);
        g.say(Cmd::Add, "zoe", "erin", 4200);
        g.putOut("dave");
        g.book.state.banned->clear();
        g.letIn("erin", ""); // no `by`, so an add could name one
        g.publish(5000);
        CHECK_EQ(g.since(was),
                 std::string("added erin by nobody 5000; removed dave by nobody 5000; "
                             "unbanned yan by nobody 5000"));
    }
}

// A statement explains a joining, a ban or an unban only if nobody has said the contrary after it.
// Each time a state does it without a statement.
TEST(group_lines_taken_back) {
    for (const bool open : {true, false}) { // an add, taken back by a remove
        Made g;
        if (!open)
            g.closeBox();
        const Tag added = g.say(Cmd::Add, "ben", "dave", 1500);
        const Tag removed = g.say(Cmd::Remove, "owner", "dave", 1600);
        g.book.state.applied = {added, removed};
        g.publish(2000);
        const Settled was = g.settled();
        g.letIn("dave", open ? "ben" : "");
        g.publish(3000);
        CHECK_EQ(g.since(was),
                 std::string(open ? "added dave by ben 3000" : "added dave by nobody 3000"));
        // An add that comes after the remove explains it.
        g.say(Cmd::Add, "ben", "dave", 1700);
        CHECK_EQ(g.since(was), std::string("added dave by ben 1700"));
    }
    { // taken back by a ban, although the ban was lifted again
        Made g;
        const Tag added = g.say(Cmd::Add, "ben", "dave", 1500);
        const Tag banned = g.say(Cmd::Ban, "owner", "dave", 1600);
        const Tag lifted = g.say(Cmd::Unban, "owner", "dave", 1700);
        g.book.state.applied = {added, banned, lifted};
        g.publish(2000);
        const Settled was = g.settled();
        g.letIn("dave", "ben");
        g.publish(3000);
        CHECK_EQ(g.since(was), std::string("added dave by ben 3000"));
    }
    { // taken back by their leave, also by one that counts for nothing
        Made g;
        const Tag added = g.say(Cmd::Add, "ben", "dave", 1500);
        g.say(Cmd::Leave, "dave", "dave", 1600);
        g.book.statements.back().expires = 0; // said long after its object: judge() drops it
        g.book.state.applied = {added};
        g.publish(2000);
        const Settled was = g.settled();
        g.letIn("dave", "ben");
        g.publish(3000);
        CHECK(settle(g.book).fates.back() == Fate::Ignored);
        CHECK_EQ(g.since(was), std::string("added dave by ben 3000"));
    }
    { // a ban, taken back by an unban
        Made g;
        const Tag banned = g.say(Cmd::Ban, "ben", "zoe", 1500);
        const Tag lifted = g.say(Cmd::Unban, "owner", "zoe", 1600);
        g.book.state.applied = {banned, lifted};
        g.publish(2000);
        const Settled was = g.settled();
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(3000);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 3000"));
        g.say(Cmd::Ban, "ben", "zoe", 1700);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 1700"));
    }
    { // to a program that did not know the banned, a ban that counts is news although an unban has
      // come since, and it is told by that ban
        Made g;
        g.closeBox();
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Ban, "ben", "zoe", 2000);
        g.say(Cmd::Unban, "owner", "zoe", 2100);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 2000"));
    }
    { // an unban, taken back by a ban
        Made g;
        const Tag lifted = g.say(Cmd::Unban, "owner", "zoe", 1500);
        const Tag banned = g.say(Cmd::Ban, "ben", "zoe", 1600);
        g.book.state.banned->emplace("zoe", "ben");
        g.book.state.applied = {lifted, banned};
        g.publish(2000);
        const Settled was = g.settled();
        g.book.state.banned->erase("zoe");
        g.publish(3000);
        CHECK_EQ(g.since(was), std::string("unbanned zoe by nobody 3000"));
        g.say(Cmd::Unban, "owner", "zoe", 1700);
        CHECK_EQ(g.since(was), std::string("unbanned zoe by owner 1700"));
    }
}

TEST(group_lines_banned) {
    { // by whom the list says, at the last ban of theirs
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Ban, "ben", "zoe", 2000);
        g.say(Cmd::Ban, "ben", "zoe", 2100);
        g.say(Cmd::Ban, "carol", "zoe", 2200);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 2100"));
        g.say(Cmd::Ban, "owner", "zoe", 1900); // the owner's ban is the owner's
        CHECK_EQ(g.since(was), std::string("banned zoe by owner 1900"));
    }
    { // a state brings it, no statement is known
        Made g({"dave"});
        const Settled was = g.settled();
        g.putOut("dave");
        g.book.state.banned->emplace("dave", "ben");
        g.book.state.banned->emplace("zoe", "owner");
        g.publish(5000);
        CHECK_EQ(g.since(was), std::string("banned dave by ben 5000; banned zoe by owner 5000"));
    }
    { // the first list that knows the banned: only what still counts is news, and who went out is
      // still told
        Made g({"dave"});
        g.closeBox();
        g.publish(1500);
        const Settled was = g.settled();
        const Tag yan = g.say(Cmd::Ban, "ben", "yan", 1800);
        const Tag dave = g.say(Cmd::Ban, "ben", "dave", 1900);
        g.putOut("dave");
        g.openBox({{"dave", "ben"}, {"yan", "ben"}, {"zoe", "ben"}});
        g.book.state.applied = {yan, dave};
        g.publish(2000);
        g.say(Cmd::Ban, "ben", "xavi", 2100);
        CHECK_EQ(g.since(was), std::string("removed dave by ben 1900; banned xavi by ben 2100"));
    }
    { // a ban that counts says it, whatever unbans follow: it holds
        Made g({"carol"});
        g.appoint("carol");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Ban, "carol", "zoe", 2000);
        g.say(Cmd::Unban, "ben", "zoe", 2100);
        CHECK_EQ(g.since(was), std::string("banned zoe by carol 2000"));
    }
    { // the ban of another that counts does not date that of the one whom the list names
        Made g({"carol"});
        g.appoint("carol");
        const Tag banned = g.say(Cmd::Ban, "ben", "zoe", 1500);
        const Tag lifted = g.say(Cmd::Unban, "owner", "zoe", 1600);
        g.book.state.applied = {banned, lifted};
        g.publish(2000);
        const Settled was = g.settled();
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(3000);
        g.say(Cmd::Ban, "carol", "zoe", 3500);
        CHECK_EQ(g.since(was), std::string("banned zoe by ben 3000"));
    }
    { // a list of a closed box holds the bans that it has heard of: the box that opens tells no
      // more of them
        Made g;
        g.closeBox();
        g.publish(1500);
        const Tag xavi = g.say(Cmd::Ban, "ben", "xavi", 1600);
        const Settled was = g.settled();
        g.openBox({{"xavi", "ben"}, {"zoe", "ben"}});
        g.book.state.applied = {xavi};
        g.publish(2000);
        CHECK_EQ(g.since(was), std::string());
    }
    { // and it says nothing about who is not banned any more
        Made g;
        g.closeBox();
        g.publish(1500);
        const Tag zoe = g.say(Cmd::Ban, "ben", "zoe", 1600);
        g.say(Cmd::Ban, "ben", "xavi", 2100); // after the next state, so it goes on counting
        const Settled was = g.settled();
        g.book.state.applied = {zoe};
        g.publish(2000);
        CHECK_EQ(g.since(was), std::string());
    }
    { // a box that closes leaves a list of the bans that count, which says nothing about the others
        Made g;
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.closeBox();
        g.publish(2000);
        g.say(Cmd::Ban, "ben", "xavi", 2100);
        CHECK_EQ(g.since(was), std::string("banned xavi by ben 2100"));
    }
    { // a ban that counts is told by somebody who cannot open the box, and once
        Made g({"dave"});
        g.closeBox();
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Ban, "ben", "dave", 2000);
        CHECK_EQ(g.since(was), std::string("banned dave by ben 2000"));
        const Settled banned = g.settled();
        g.say(Cmd::Ban, "ben", "zoe", 2100);
        CHECK_EQ(g.since(banned), std::string("banned zoe by ben 2100"));
    }
    { // who unbanned, the last of them; nobody where no statement is known
        Made g;
        g.book.state.banned->emplace("yan", "ben");
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Unban, "ben", "zoe", 2000);
        g.say(Cmd::Unban, "owner", "zoe", 2100);
        g.say(Cmd::Remove, "owner", "zoe", 2200); // no unban, whatever its time
        CHECK_EQ(g.since(was), std::string("unbanned zoe by owner 2100"));
        g.book.state.banned->erase("yan");
        g.publish(3000);
        CHECK_EQ(g.since(was),
                 std::string("unbanned zoe by owner 2100; unbanned yan by nobody 3000"));
    }
    { // somebody banned who is let in: the line about that says it all
        Made g;
        g.book.state.banned->emplace("zoe", "ben");
        g.publish(1500);
        const Settled was = g.settled();
        g.say(Cmd::Unban, "ben", "zoe", 2000);
        g.say(Cmd::Add, "ben", "zoe", 2100);
        CHECK_EQ(g.since(was), std::string("added zoe by ben 2100"));
        g.book.state.banned->clear();
        g.letIn("zoe", "owner");
        g.publish(3000);
        CHECK_EQ(g.since(was), std::string("added zoe by ben 2100"));
    }
}

TEST(group_lines_order) {
    Made g({"carol", "erin", "frank", "gina"});
    const Settled was = g.settled();
    g.letIn("kim");
    g.letIn("lee");
    g.putOut("gina");
    g.book.state.admins = {"ben", "frank", "erin"};
    g.book.state.limits.chat.hour = 60;
    g.book.state.kind = Kind::Public;
    g.publish(5000);
    g.say(Cmd::Add, "ben", "hana", 1500);
    g.say(Cmd::Add, "ben", "ian", 6000);
    CHECK_EQ(g.since(was),
             std::string("added hana by ben 1500; added kim by owner 5000; "
                         "added lee by owner 5000; removed gina by nobody 5000; "
                         "appointed erin by owner 5000; appointed frank by owner 5000; "
                         "limits by owner 5000; public by owner 5000; added ian by ben 6000"));
}
