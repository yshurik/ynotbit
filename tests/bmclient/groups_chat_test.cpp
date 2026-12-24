// The chat and the posts of a group (docs/groups.md, "Messages" and "What a program takes from the
// chan"): what is taken, what is folded and what is hidden. The coordinator of every group here is
// the test itself.
#include "group_world.h"
#include <algorithm>
#include <bmc/group_rules.h>
#include <map>
#include <random>
#include <set>
#include <tuple>

using bmc::group::Cmd;
using bmc::group::Kind;
using fake::admit;
using fake::chat;
using fake::droppedIn;
using fake::join;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::list;
using fake::makeAnew;
using fake::openGroup;
using fake::opens;
using fake::opensAt;
using fake::Reopen;
using fake::said;
using fake::settleOnce;
using fake::statementsOf;

namespace {
bmc::group::Message post(const std::string &subject, const std::string &body) {
    auto message = said(Cmd::Post);
    message.subject = subject;
    message.body = body;
    return message;
}
// A hide or an unhide of the messages with these ids.
bmc::group::Message naming(Cmd cmd, std::vector<bmc::Bytes> ids) {
    auto message = said(cmd);
    message.messages = std::move(ids);
    return message;
}
// The id of the message in an object of this chan.
bmc::Bytes idOf(const bmc::Bytes &object, const bmc::Identity &chan) {
    const auto read = bmc::Wire::decodeMessage(object, chan);
    CHECK(read);
    return read->id;
}
// The same message as another object: another nonce for each `bit`.
bmc::Bytes another(const bmc::Bytes &object, uint8_t bit) {
    bmc::Bytes other = object;
    other.at(7) ^= bit;
    return other;
}
// One scan, as Client::step() makes it, with no limit of time. The mailboxes here have no mail but
// that of groups, so what is counted is chats and posts.
int scanned(fake::Reader &reader) {
    return reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault,
                                          kNow, 512, 0, &reader.client->groups());
}
// Scans until nothing is left to read, and gives what was counted.
int countedAll(fake::Reader &reader) {
    int count = 0;
    for (int i = 0; i < 100; ++i) {
        count += scanned(reader);
        if (!reader.client->cache().hasAfter(reader.mailbox->checkpoint()) &&
            !reader.client->groups().catchingUp())
            return count;
    }
    CHECK(!"the reading does not end");
    return count;
}
std::vector<bmc::GroupMessage> messagesOf(fake::Reader &reader, const std::string &group,
                                          bool posts = false) {
    return bmc::GroupStore(*reader.mailbox).messages(group, posts);
}
// The chat or the posts that were taken, in their order: "ben hello", and "ben News: hello" for a
// post.
std::vector<std::string> shown(fake::Reader &reader, const std::string &group, bool posts = false) {
    std::vector<std::string> found;
    for (const auto &message : messagesOf(reader, group, posts))
        found.push_back(fake::nameOf(message.author) + " " + (posts ? message.subject + ": " : "") +
                        message.body);
    return found;
}
std::vector<std::string> sorted(std::vector<std::string> all) {
    std::sort(all.begin(), all.end());
    return all;
}
// The message with this body, of the chat or of the posts.
bmc::GroupMessage theOne(fake::Reader &reader, const std::string &group, const std::string &body,
                         bool posts = false) {
    for (auto &message : messagesOf(reader, group, posts))
        if (message.body == body)
            return message;
    CHECK(!"no message has this body");
    return {};
}
std::vector<bmc::GroupFold> foldsOf(fake::Reader &reader, const std::string &group) {
    return bmc::GroupStore(*reader.mailbox).folds(group);
}
// The lines about the group, their times in seconds after `base`.
std::string linesOf(fake::Reader &reader, const std::string &group, int64_t base = kCreated) {
    return fake::told(bmc::GroupStore(*reader.mailbox).lines(group), base);
}
// The last line about each person that does not say what the list says about them, one for each
// such person; nothing when all of them do.
std::string misfits(fake::Reader &reader, const std::string &group) {
    using bmc::group::Change;
    std::map<std::string, bmc::group::Line> last;
    for (const auto &line : bmc::GroupStore(*reader.mailbox).lines(group))
        if (!line.person.empty())
            last[line.person] = line;
    const auto &list = openGroup(reader, group).settled.list;
    std::string all;
    for (const auto &[person, line] : last) {
        const bool member = list.members.count(person);
        const bool admin = std::count(list.admins.begin(), list.admins.end(), person);
        const bool banned = list.banned && list.banned->count(person);
        bool fits = !member && !banned; // removed, left, unbanned
        if (line.change == Change::Added)
            fits = member;
        else if (line.change == Change::Appointed || line.change == Change::Dismissed)
            fits = member && admin == (line.change == Change::Appointed);
        else if (line.change == Change::Banned)
            fits = banned && !member;
        if (!fits)
            all += fake::told({line}, kCreated) + (member ? ", a member" : "") +
                   (admin ? ", an admin" : "") + (banned ? ", banned" : "") + "\n";
    }
    return all;
}
// The lines of what was folded, in their order: "ben chat over 2 day 0", the day counted from the
// one on which the group was made.
std::vector<std::string> folded(fake::Reader &reader, const std::string &group) {
    std::vector<std::string> found;
    for (const auto &fold : foldsOf(reader, group))
        found.push_back(fake::nameOf(fold.author) + (fold.post ? " post " : " chat ") +
                        (fold.former ? "former " : "over ") + std::to_string(fold.count) + " day " +
                        std::to_string(fold.day - kDayMade));
    return found;
}
int unread(fake::Reader &reader, const std::string &group, bool posts = false) {
    return bmc::GroupStore(*reader.mailbox).unread(group, posts);
}
std::vector<bmc::GroupMessage> unfold(fake::Reader &reader, const std::string &group,
                                      const bmc::GroupFold &fold) {
    return reader.client->groups().unfold(reader.client->cache(), *reader.mailbox, *reader.vault,
                                          group, fold);
}
// What stands behind a line, as shown() writes it.
std::vector<std::string> behind(fake::Reader &reader, const std::string &group,
                                const bmc::GroupFold &fold) {
    std::vector<std::string> found;
    for (const auto &message : unfold(reader, group, fold))
        found.push_back(fake::nameOf(message.author) + " " +
                        (message.post ? message.subject + ": " : "") + message.body);
    return found;
}
} // namespace

TEST(groups_chat_and_post) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends, kCreated);
    const int64_t at = kCreated + 2 * kHour;
    auto hello = chat("hello");
    hello.time = at * 1000 + 250; // the milliseconds stay
    const auto chatted = friends.say("ben", std::move(hello), at);
    carol.get(chatted, at + 5);
    carol.get(friends.say("ben", post("News", "a post"), at + 1), at + 6);
    CHECK_EQ(scanned(carol), 2);

    const auto chats = messagesOf(carol, friends.address());
    CHECK_EQ(chats.size(), size_t(1));
    CHECK(!chats[0].post && chats[0].subject.empty());
    CHECK_EQ(chats[0].author, fake::person("ben").address);
    CHECK_EQ(chats[0].body, "hello");
    CHECK_EQ(chats[0].time, at * 1000 + 250);
    CHECK_EQ(chats[0].arrived, at + 5);
    CHECK(chats[0].unread && chats[0].hiddenBy.empty());
    CHECK(chats[0].id == idOf(chatted, friends.chan(friends.draft.number)));
    CHECK_EQ(chats[0].object, bmc::Protocol::inventoryHash(chatted));
    const auto posts = messagesOf(carol, friends.address(), true);
    CHECK_EQ(posts.size(), size_t(1));
    CHECK(posts[0].post && posts[0].unread);
    CHECK_EQ(posts[0].subject, "News");
    CHECK_EQ(posts[0].body, "a post");
    CHECK_EQ(posts[0].time, (at + 1) * 1000);

    CHECK_EQ(unread(carol, friends.address()), 1);
    CHECK_EQ(unread(carol, friends.address(), true), 1);
    bmc::GroupStore(*carol.mailbox).markRead(friends.address(), false);
    CHECK_EQ(unread(carol, friends.address()), 0);
    CHECK_EQ(unread(carol, friends.address(), true), 1);
    CHECK(!messagesOf(carol, friends.address()).at(0).unread);
    CHECK(carol.mailbox->messages().empty()); // a message of a group is no letter
}

TEST(groups_own_is_read) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"uma", "victor"});
    // uma has victor's identity in the vault too. Nobody else in these tests is uma.
    fake::Reader uma(bmc::test::tempDir(), "uma");
    uma.vault->addIdentity(fake::person("victor"));
    const int64_t opened = kCreated + 3 * kHour;
    // Before the group is opened here: its state and a chat, which the pass of the chan finds.
    uma.get(friends.state(kCreated + kHour), kCreated + kHour);
    uma.get(friends.say("alice", chat("old"), kCreated + 2 * kHour), kCreated + 2 * kHour);
    uma.read(kNow);
    CHECK(opensAt(uma, friends, opened));
    uma.get(friends.say("alice", chat("at the opening"), opened), opened);
    // What uma wrote on another computer, and with the other identity.
    uma.get(friends.say("uma", chat("mine"), opened + 1), opened + 1);
    uma.get(friends.say("victor", chat("also mine"), opened + 2), opened + 2);
    uma.get(friends.say("alice", chat("after"), opened + 3), opened + 3);
    uma.readAll(kNow);
    CHECK(shown(uma, friends.address()) == list({"alice old", "alice at the opening", "uma mine",
                                                 "victor also mine", "alice after"}));
    std::vector<std::string> news;
    for (const auto &message : messagesOf(uma, friends.address()))
        if (message.unread)
            news.push_back(message.body);
    CHECK(news == list({"at the opening", "after"}));
    CHECK_EQ(unread(uma, friends.address()), 2);
}

TEST(groups_chat_of_a_day) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour; // all of it in one hour
    std::vector<bmc::Bytes> objects;
    for (int i = 0; i < 121; ++i)
        objects.push_back(friends.say("ben", chat("chat " + std::to_string(i)), at + i));
    for (int i = 0; i < 6; ++i)
        objects.push_back(friends.say("ben", post("p", std::to_string(i)), at + i));
    // carol is in the first week: 3 posts a day. The owner has no such limit.
    for (int i = 0; i < 4; ++i) {
        objects.push_back(friends.say("carol", post("p", std::to_string(i)), at + i));
        objects.push_back(friends.say("alice", post("p", std::to_string(i)), at + i));
    }
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(state, kCreated + kHour);
    carol.read(kNow);
    carol.get(objects, at + 200);
    CHECK_EQ(countedAll(carol), 120 + 5 + 3 + 4);

    const auto chats = shown(carol, friends.address());
    CHECK_EQ(chats.size(), size_t(120));
    CHECK_EQ(chats.front(), "ben chat 0");
    CHECK_EQ(chats.back(), "ben chat 119"); // of one hour, those that came last are folded
    CHECK(sorted(shown(carol, friends.address(), true)) ==
          list({"alice p: 0", "alice p: 1", "alice p: 2", "alice p: 3", "ben p: 0", "ben p: 1",
                "ben p: 2", "ben p: 3", "ben p: 4", "carol p: 0", "carol p: 1", "carol p: 2"}));
    CHECK(sorted(folded(carol, friends.address())) ==
          list({"ben chat over 1 day 0", "ben post over 1 day 0", "carol post over 1 day 0"}));
}

TEST(groups_same_on_every_computer) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {5, 8, 6, 4096};
    friends.draft.list.limits.post = {2, 3, 2, 261000};
    admit(friends, {"carol"});
    const auto state = friends.state(kCreated + kHour);
    // carol is new, so a day takes six chats and two posts of carol's, and an hour five and two.
    struct Hour {
        int hour, chats, posts; // the hour counted from the start of the day the group was made
    };
    const std::vector<Hour> hours{{1, 7, 3}, {2, 4, 0}, {27, 8, 1}, {29, 3, 2}};
    const auto received = [](const Hour &hour) { return kCreated + hour.hour * kHour + 100; };
    std::vector<std::vector<bmc::Bytes>> written;
    std::vector<bmc::Bytes> all;
    for (const auto &hour : hours) {
        std::vector<bmc::Bytes> objects;
        for (int i = 0; i < hour.chats; ++i)
            objects.push_back(friends.say("carol",
                                          chat(std::to_string(hour.hour) + " " + std::to_string(i)),
                                          kCreated + hour.hour * kHour + i));
        for (int i = 0; i < hour.posts; ++i)
            objects.push_back(
                friends.say("carol", post("p", std::to_string(hour.hour) + " " + std::to_string(i)),
                            kCreated + hour.hour * kHour + i));
        all.insert(all.end(), objects.begin(), objects.end());
        written.push_back(std::move(objects));
    }
    const auto expected = list({"carol chat over 5 day 0", "carol post over 1 day 0",
                                "carol chat over 5 day 1", "carol post over 1 day 1"});

    // One that reads each hour.
    fake::Reader every(bmc::test::tempDir(), "carol");
    CHECK(opens(every, friends, true));
    every.get(state, kCreated + kHour);
    every.read(kNow);
    for (size_t i = 0; i < hours.size(); ++i) {
        every.get(written[i], received(hours[i]));
        every.read(received(hours[i]));
    }
    CHECK(folded(every, friends.address()) == expected);

    // One whose program was off for a week, while its node got everything as it came.
    fake::Reader closed(bmc::test::tempDir(), "carol");
    CHECK(opens(closed, friends, true));
    closed.get(state, kCreated + kHour);
    for (size_t i = 0; i < hours.size(); ++i)
        closed.get(written[i], received(hours[i]));
    closed.readAll(kCreated + 8 * kDay);
    CHECK(folded(closed, friends.address()) == expected);
    CHECK(shown(closed, friends.address()) == shown(every, friends.address()));
    CHECK(shown(closed, friends.address(), true) == shown(every, friends.address(), true));

    // One whose node was off as well, and then got all at once, the last first.
    fake::Reader off(bmc::test::tempDir(), "carol");
    CHECK(opens(off, friends, true));
    off.get(state, kCreated + kHour);
    std::reverse(all.begin(), all.end());
    off.get(all, kCreated + 6 * kDay);
    off.readAll(kCreated + 8 * kDay);
    CHECK(folded(off, friends.address()) == expected);
    CHECK_EQ(shown(off, friends.address()).size(), size_t(12));
    CHECK_EQ(shown(off, friends.address(), true).size(), size_t(4));
}

TEST(groups_moment) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kDay;
    // Each object expires its life after `at`, and each arrives 5 s after `at`.
    const auto give = [&](bmc::group::Message message, int64_t sentMs) {
        message.time = sentMs;
        ben.get(friends.say("alice", std::move(message), at), at + 5);
    };
    give(chat("ahead"), (at + kDay) * 1000);
    give(chat("behind"), (at - 2 * kDay) * 1000);
    give(chat("exact"), at * 1000 + 123);
    give(post("p", "behind"), (at - 40 * kDay) * 1000); // a post lives longer than a chat
    CHECK_EQ(scanned(ben), 4);
    CHECK_EQ(theOne(ben, friends.address(), "ahead").time, (at + 5) * 1000);
    CHECK_EQ(theOne(ben, friends.address(), "behind").time, at * 1000);
    CHECK_EQ(theOne(ben, friends.address(), "exact").time, at * 1000 + 123);
    CHECK_EQ(theOne(ben, friends.address(), "behind", true).time, at * 1000);
    // They stand by their times, not as they came.
    CHECK(shown(ben, friends.address()) == list({"alice behind", "alice exact", "alice ahead"}));
}

TEST(groups_too_big) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.post.bytes = 10;
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends);
    const int64_t at = kCreated + 2 * kHour;
    const auto large = friends.say("ben", chat(std::string(4097, 'a')), at);
    carol.get(large, at);
    carol.get(friends.say("ben", chat(std::string(4096, 'b')), at + 1), at + 1);
    // A post counts its subject and its body together.
    carol.get(friends.say("ben", post("abcd", "efghij"), at + 2), at + 2);
    carol.get(friends.say("ben", post("abcd", "efghijk"), at + 3), at + 3);
    CHECK_EQ(scanned(carol), 2);
    CHECK(shown(carol, friends.address()) ==
          std::vector<std::string>{"ben " + std::string(4096, 'b')});
    CHECK(shown(carol, friends.address(), true) == list({"ben abcd: efghij"}));
    const auto lines = list({"ben chat over 1 day 0", "ben post over 1 day 0"});
    CHECK(folded(carol, friends.address()) == lines);

    friends.draft.list.limits.chat.bytes = 5000;
    carol.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    carol.read(kNow);
    carol.get(friends.say("ben", chat(std::string(4097, 'c')), at + 4), at + 4);
    CHECK_EQ(scanned(carol), 1);
    // What was folded stays folded, also when another copy of it comes.
    carol.get(friends.copy(large), at + 5);
    CHECK_EQ(scanned(carol), 0);
    CHECK_EQ(shown(carol, friends.address()).size(), size_t(2));
    CHECK(folded(carol, friends.address()) == lines);
}

TEST(groups_former) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"dave"});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    // zoe was never a member: what is known of one sender says nothing of another.
    const std::vector<bmc::Bytes> before{
        friends.say("dave", chat("one"), at + 1), friends.say("zoe", chat("buy"), at + 1),
        friends.say("dave", chat("two"), at + 2), friends.say("dave", post("p", "three"), at + 3)};
    ben.get(friends.say("ben", said(Cmd::Remove, "dave"), at + 10), at + 10);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben"));
    ben.get(before, at + 20);
    CHECK_EQ(scanned(ben), 0);
    CHECK(shown(ben, friends.address()).empty() && shown(ben, friends.address(), true).empty());
    const auto lines = list({"dave chat former 2 day 0", "dave post former 1 day 0"});
    CHECK(folded(ben, friends.address()) == lines);
    CHECK(droppedIn(ben, friends.address()) == list({"zoe chat"}));
    CHECK(behind(ben, friends.address(), foldsOf(ben, friends.address()).at(0)) ==
          list({"dave one", "dave two"}));

    // What dave writes after the remove is no former member's chat: it is set aside.
    ben.get(friends.say("dave", chat("later"), at + 30), at + 30);
    ben.read(kNow);
    CHECK(droppedIn(ben, friends.address()) == list({"dave chat", "zoe chat"}));
    CHECK(folded(ben, friends.address()) == lines);
    CHECK(shown(ben, friends.address()).empty());
    // Let in again: what was set aside is judged again, and is taken.
    ben.get(friends.say("ben", said(Cmd::Add, "dave"), at + 40), at + 40);
    CHECK_EQ(scanned(ben), 1);
    CHECK(shown(ben, friends.address()) == list({"dave later"}));
    CHECK(droppedIn(ben, friends.address()) == list({"zoe chat"}));
    ben.get(friends.say("dave", chat("again"), at + 50), at + 50);
    CHECK_EQ(scanned(ben), 1);
    CHECK(folded(ben, friends.address()) == lines);
}

TEST(groups_chat_before_add) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    const auto early = friends.say("dave", chat("early"), at + 1);
    const auto add = friends.say("ben", said(Cmd::Add, "dave"), at + 2);
    // In two scans, and in one with the chat in front.
    for (const bool oneScan : {false, true}) {
        fake::Reader ben(bmc::test::tempDir(), "ben");
        CHECK(opens(ben, friends, true));
        ben.get(state, kCreated + kHour);
        ben.read(kNow);
        ben.get(early, at + 1);
        if (!oneScan) {
            CHECK_EQ(scanned(ben), 0);
            CHECK(droppedIn(ben, friends.address()) == list({"dave chat"}));
            CHECK(shown(ben, friends.address()).empty() && folded(ben, friends.address()).empty());
        }
        ben.get(add, at + 2);
        CHECK_EQ(scanned(ben), 1);
        CHECK(shown(ben, friends.address()) == list({"dave early"}));
        CHECK(droppedIn(ben, friends.address()).empty());
    }
}

// What is read back is judged with what has just come, in the order in which the node got them.
TEST(groups_chat_in_order_of_objects) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1, 1000, 100, 4096};
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    ben.get(friends.say("dave", chat("first"), at + 1), at + 1);
    CHECK_EQ(scanned(ben), 0);
    ben.get(friends.say("ben", said(Cmd::Add, "dave"), at + 2), at + 2);
    ben.get(friends.say("dave", chat("second"), at + 3), at + 3);
    CHECK_EQ(scanned(ben), 1);
    CHECK(shown(ben, friends.address()) == list({"dave first"}));
    CHECK(folded(ben, friends.address()) == list({"dave chat over 1 day 0"}));
}

// A chat that comes with the news that lets earlier statements count is judged by the list with
// them: what an add has let in is taken, and what a remove has put out is not.
TEST(groups_chat_after_the_statements) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"erin"});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    // zoe is no admin yet.
    ben.get({friends.say("zoe", said(Cmd::Add, "dave"), at),
             friends.say("zoe", said(Cmd::Remove, "erin"), at)},
            at);
    CHECK_EQ(scanned(ben), 0);
    CHECK(droppedIn(ben, friends.address()) == list({"zoe add", "zoe remove"}));
    friends.letIn("zoe", kDayMade);
    friends.draft.list.admins.push_back(fake::person("zoe").address);
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    ben.get({friends.say("dave", chat("hello"), at + 1), friends.say("erin", chat("bye"), at + 1)},
            at + 1);
    CHECK_EQ(settleOnce(ben), 1);
    CHECK(shown(ben, friends.address()) == list({"dave hello"}));
    CHECK(droppedIn(ben, friends.address()) == list({"erin chat"}));
}

// The limits are for all chans of a group together, and what is hidden counts for them too.
TEST(groups_limits_over_all_chans) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1, 1000, 100, 4096};
    admit(friends, {"carol"});
    const int64_t earlier = friends.draft.number;
    const auto first = friends.state(kCreated + kHour);
    friends.nextChan();
    const int64_t left = kCreated + 2 * kHour;
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends);
    carol.get(first, kCreated + kHour);
    carol.read(kNow);
    const auto old = friends.sayIn(earlier, "ben", chat("old"), left + 60);
    carol.get(old, left + 60);
    carol.get(
        friends.say("alice", naming(Cmd::Hide, {idOf(old, friends.chan(earlier))}), left + 90),
        left + 90);
    carol.get(friends.say("ben", chat("new"), left + 120), left + 120);
    CHECK_EQ(scanned(carol), 1);
    CHECK(shown(carol, friends.address()) == list({"ben old"}));
    CHECK(folded(carol, friends.address()) == list({"ben chat over 1 day 0"}));
}

// Of the rows of hides whose message is not here a group keeps the 20,000 newest, by time and then
// in the order in which they were added. A row of a message that is here, taken or folded, is
// neither counted nor touched, and the rows of another group are its own.
TEST(groups_hides_of_nothing) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1, 1000, 100, 4096};
    admit(friends, {"carol", "ola"});
    fake::HandmadeGroup others("alice", "Others", Kind::Private, kCreated);
    admit(others, {"ola"});
    fake::Reader ola(bmc::test::tempDir(), "ola");
    join(ola, friends);
    join(ola, others);
    const int64_t at = kCreated + 2 * kHour;
    const auto &chan = friends.chan(friends.draft.number);
    const auto taken = friends.say("ben", chat("taken"), at);
    const auto folded = friends.say("ben", chat("folded"), at + 1);
    const auto there = others.say("ben", chat("there"), at);
    const auto thereId = idOf(there, others.chan(others.draft.number));
    const bmc::Bytes elsewhere(32, 1), fresh(32, 2);
    ola.get({taken, folded, there,
             friends.say("ben", naming(Cmd::Hide, {idOf(taken, chan)}), at + 2),
             friends.say("ben", naming(Cmd::Hide, {idOf(folded, chan)}), at + 2),
             others.say("ben", naming(Cmd::Hide, {elsewhere}), at + 2)},
            at + 2);
    ola.read(kNow);
    const auto rows = [&](const fake::HandmadeGroup &group, const bmc::Bytes &id) {
        return bmc::GroupStore(*ola.mailbox).hidings(group.address(), id).size();
    };
    const auto numbered = [](uint8_t kind, int i) { // an id that no message has
        bmc::Bytes id(32, kind);
        id[0] = uint8_t(i >> 8);
        id[1] = uint8_t(i);
        return id;
    };
    // As many rows of messages that are not here as are kept, the newest added first. The two
    // oldest have one time, and the first of them names what is here in the other group alone. Then
    // one of a message that is here, newer than all.
    {
        bmc::GroupStore store(*ola.mailbox);
        bmc::Mailbox::Batch batch(*ola.mailbox);
        const auto ben = fake::person("ben").address;
        for (int i = 19999; i >= 0; --i)
            store.addHide(friends.address(), numbered(7, i),
                          {true, ben, (at + 10) * 1000 + std::max(i, 1), 0},
                          {i == 1 ? thereId : numbered(8, i)});
        store.addHide(friends.address(), numbered(6, 0), {false, ben, (at + 1000) * 1000, 0},
                      {idOf(taken, chan)});
        batch.commit();
    }
    ola.get(friends.say("ben", naming(Cmd::Hide, {fresh}), at + 100), at + 100);
    ola.read(kNow);
    CHECK_EQ(rows(friends, thereId), size_t(0)); // the oldest, added before the other of its time
    CHECK_EQ(rows(friends, numbered(8, 0)), size_t(1));
    CHECK_EQ(rows(friends, numbered(8, 19999)), size_t(1));
    CHECK_EQ(rows(friends, fresh), size_t(1));
    CHECK_EQ(rows(friends, idOf(taken, chan)), size_t(2));
    CHECK_EQ(rows(friends, idOf(folded, chan)), size_t(1));
    CHECK_EQ(rows(others, elsewhere), size_t(1));
    // A message that comes after its hide, in the same step, is here when the rows are counted, so
    // its hide stays, though it is older than every row of a message that is not here.
    const auto spam = friends.say("carol", chat("spam"), at + 3);
    ola.get({friends.say("ben", naming(Cmd::Hide, {idOf(spam, chan)}), at + 4), spam}, at + 4);
    ola.read(kNow);
    CHECK_EQ(fake::nameOf(theOne(ola, friends.address(), "spam").hiddenBy), "ben");
    CHECK_EQ(rows(friends, idOf(spam, chan)), size_t(1));
    CHECK_EQ(rows(friends, numbered(8, 0)), size_t(1));
}

// A message can come long after its `hide`: the node keeps objects for months, and a program can
// read its store late. It is hidden then too.
TEST(groups_hidden_long_before) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"ola"});
    fake::Reader ola(bmc::test::tempDir(), "ola");
    join(ola, friends);
    const int64_t at = kCreated + 2 * kHour, later = kCreated + 40 * kDay;
    const auto late = friends.say("ben", chat("late"), at);
    const auto id = idOf(late, friends.chan(friends.draft.number));
    ola.get(friends.say("alice", naming(Cmd::Hide, {id}), at + 1), at + 1);
    ola.read(kNow);
    ola.get(friends.state(later), later);
    ola.read(later);
    ola.get(late, later + 1);
    ola.read(later + 1);
    const auto hiddenBy = [&] {
        return fake::nameOf(theOne(ola, friends.address(), "late").hiddenBy);
    };
    CHECK_EQ(hiddenBy(), "alice");
    ola.restart();
    CHECK_EQ(hiddenBy(), "alice");
}

TEST(groups_outsider) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    // The owner's program, which also opens what is sent to the coordinator.
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    const int64_t at = kCreated + 2 * kHour;
    const auto &chan = friends.chan(friends.draft.number);
    alice.get(friends.say("zoe", chat("hi"), at), at);
    alice.get(friends.say("zoe", post("p", "hi"), at), at);
    // Nobody writes anonymously.
    alice.get(friends.send(chan, chan, chat("anonymous"), at), at);
    alice.get(friends.send(chan, chan, post("p", "anonymous"), at), at);
    // At the coordinator nothing but a leave means anything, and a request to get into a private
    // group.
    alice.get(friends.tell("zoe", chat("to the coordinator"), at), at);
    alice.get(friends.tell("ben", chat("to the coordinator too"), at), at);
    CHECK_EQ(scanned(alice), 0);
    CHECK(shown(alice, friends.address()).empty() && shown(alice, friends.address(), true).empty());
    CHECK(folded(alice, friends.address()).empty());
    CHECK(droppedIn(alice, friends.address()) == list({"zoe chat", "zoe post"}));
    CHECK(alice.mailbox->messages().empty());
}

TEST(groups_after_the_change) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const int64_t earlier = friends.draft.number;
    const auto first = friends.state(kCreated + kHour);
    friends.nextChan();
    const int64_t left = kCreated + 2 * kHour; // the P of the state that leaves the first chan
    const auto second = friends.state(left);
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(first, kCreated + kHour);
    carol.get(second, left);
    carol.read(kNow);
    // A chat may expire 14 days after the change and a post 35: its life and 7 days.
    const auto say = [&](bmc::group::Message message, int64_t time) {
        carol.get(friends.sayIn(earlier, "ben", std::move(message), time), time);
    };
    say(chat("in"), left + 7 * kDay);
    say(chat("late"), left + 7 * kDay + 1);
    say(post("p", "in"), left + 7 * kDay);
    say(post("p", "late"), left + 7 * kDay + 1);
    const int64_t after = left + 20 * kDay;
    carol.get(friends.say("ben", chat("in the new chan"), after), after);
    carol.readAll(after + kHour);
    CHECK(shown(carol, friends.address()) == list({"ben in", "ben in the new chan"}));
    CHECK(shown(carol, friends.address(), true) == list({"ben p: in"}));
    CHECK(folded(carol, friends.address()).empty());
    // ben may say it, so it is not set aside: another rule is against it.
    CHECK(droppedIn(carol, friends.address()).empty());
}

TEST(groups_three_weeks) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const auto first = friends.state(kCreated + kHour);
    std::vector<std::pair<bmc::Bytes, int64_t>> away; // what the node gets while the program is off
    std::vector<std::string> expected;
    const auto write = [&](const std::string &body, int64_t time) {
        away.emplace_back(friends.say("ben", post("p", body), time), time);
        expected.push_back("ben p: " + body);
    };
    write("two a", kCreated + kDay);
    write("two b", kCreated + 2 * kDay);
    // Of each new number a post comes ahead of the state that gives its key.
    for (const std::string number : {"three", "four"}) {
        const int64_t change = kCreated + (number == "three" ? 7 : 14) * kDay;
        friends.nextChan();
        const auto state = friends.state(change);
        write(number + " a", change + kHour);
        away.emplace_back(state, change);
        write(number + " b", change + kDay);
    }
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(first, kCreated + kHour);
    carol.read(kNow);
    for (const auto &[object, time] : away)
        carol.get(object, time);
    carol.restart();
    CHECK_EQ(countedAll(carol), 6);
    CHECK(shown(carol, friends.address(), true) == expected);
    CHECK(folded(carol, friends.address()).empty());
    CHECK(droppedIn(carol, friends.address()).empty());
}

TEST(groups_chat_copy) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"dave", "rosa"});
    // rosa's vault gets another identity below. Nobody else in these tests is rosa.
    fake::Reader rosa(bmc::test::tempDir(), "rosa");
    join(rosa, friends);
    const int64_t at = kCreated + 2 * kHour;
    const auto kept = friends.say("dave", chat("kept"), at);
    const auto large = friends.say("dave", chat(std::string(4097, 'x')), at + 1);
    const auto hide = friends.say(
        "ben", naming(Cmd::Hide, {idOf(kept, friends.chan(friends.draft.number))}), at + 2);
    rosa.get({kept, large, hide}, at + 3);
    CHECK_EQ(scanned(rosa), 1);
    const auto once = [&] {
        CHECK(shown(rosa, friends.address()) == list({"dave kept"}));
        CHECK_EQ(fake::nameOf(theOne(rosa, friends.address(), "kept").hiddenBy), "ben");
        CHECK(folded(rosa, friends.address()) == list({"dave chat over 1 day 0"}));
        CHECK(droppedIn(rosa, friends.address()).empty());
    };
    once();
    const auto again = [&](uint8_t bit) {
        rosa.get({another(kept, bit), another(large, bit), another(hide, bit)}, at + 20 + bit);
        CHECK_EQ(scanned(rosa), 0);
        once();
    };
    again(1);
    // Also when the sender may not say it any more: the id is asked ahead of all else.
    auto removal = said(Cmd::Remove, "dave");
    removal.time = (at - 100) * 1000; // made before what dave wrote, and it comes now
    rosa.get(friends.say("alice", std::move(removal), at + 10), at + 10);
    friends.draft.list.admins.clear();
    rosa.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    rosa.read(kNow);
    CHECK_EQ(rosa.members(friends.address()), std::string("alice ben rosa"));
    again(2);
    // A rescan of all that the node has, as another identity in the vault brings it.
    rosa.vault->addIdentity("another of rosa's");
    CHECK_EQ(countedAll(rosa), 0);
    once();
}

TEST(groups_closed) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const auto open = friends.state(kCreated + kHour);
    friends.draft.closed = true;
    const int64_t closing = kCreated + 10 * kHour;
    const auto closed = friends.state(closing);
    fake::Reader carol(bmc::test::tempDir(), "carol");
    CHECK(opens(carol, friends, true));
    carol.get(open, kCreated + kHour);
    carol.get(closed, closing);
    carol.read(kNow);
    CHECK(openGroup(carol, friends.address()).settled.closed);
    const auto say = [&](bmc::group::Message message, int64_t time) {
        carol.get(friends.say("ben", std::move(message), time), closing + kHour);
    };
    say(chat("before"), closing - kHour);
    say(chat("at"), closing);
    say(chat("after"), closing + 1);
    say(post("p", "after"), closing + 2);
    CHECK_EQ(scanned(carol), 2);
    CHECK(shown(carol, friends.address()) == list({"ben before", "ben at"}));
    CHECK(shown(carol, friends.address(), true).empty());
    CHECK(folded(carol, friends.address()).empty());
    CHECK(droppedIn(carol, friends.address()).empty()); // ben may say it
}

TEST(groups_hide) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends, kCreated); // what comes is unread
    const auto &chan = friends.chan(friends.draft.number);
    const int64_t at = kCreated + 2 * kHour;
    const auto give = [&](const bmc::Bytes &object) {
        carol.get(object, at + 100);
        carol.read(kNow);
    };
    const auto by = [&](const std::string &body, bool posts = false) {
        return fake::nameOf(theOne(carol, friends.address(), body, posts).hiddenBy);
    };
    // A chat of erin's, and its id.
    const auto written = [&](const std::string &body) {
        const auto object = friends.say("erin", chat(body), at);
        return std::pair{object, idOf(object, chan)};
    };
    const auto [a, idA] = written("a");
    const auto [b, idB] = written("b");
    const auto [c, idC] = written("c");

    // A hide after its message, and one before it.
    give(a);
    give(b);
    CHECK_EQ(unread(carol, friends.address()), 2);
    give(friends.say("alice", naming(Cmd::Hide, {idA}), at + 1));
    CHECK_EQ(by("a"), "alice");
    CHECK_EQ(by("b"), "");
    CHECK_EQ(unread(carol, friends.address()), 1);
    CHECK_EQ(shown(carol, friends.address()).size(), size_t(2)); // it stays in its place
    give(friends.say("ben", naming(Cmd::Hide, {idC}), at + 2));
    give(c);
    CHECK_EQ(by("c"), "ben");
    CHECK_EQ(unread(carol, friends.address()), 1);
    // One unhide for two of them.
    give(friends.say("ben", naming(Cmd::Unhide, {idA, idC}), at + 3));
    CHECK_EQ(by("a"), "");
    CHECK_EQ(by("c"), "");
    CHECK_EQ(unread(carol, friends.address()), 3);
    // A post is hidden the same way, and is counted on its own.
    const auto news = friends.say("erin", post("News", "p"), at);
    give(news);
    CHECK_EQ(unread(carol, friends.address(), true), 1);
    give(friends.say("alice", naming(Cmd::Hide, {idOf(news, chan)}), at + 4));
    CHECK_EQ(by("p", true), "alice");
    CHECK_EQ(unread(carol, friends.address(), true), 0);
    CHECK_EQ(unread(carol, friends.address()), 3);

    // A hide or an unhide that says `time` and has `id`.
    const auto word = [&](const char *who, Cmd cmd, const bmc::Bytes &named, int64_t time,
                          bmc::Bytes id = fake::newId()) {
        auto message = naming(cmd, {named});
        message.time = time * 1000;
        message.id = std::move(id);
        return friends.say(who, std::move(message), time);
    };
    // Of two about one message the later one counts, in whatever order they come.
    const auto [d, idD] = written("d");
    const auto [e, idE] = written("e");
    give(d);
    give(e);
    give(word("alice", Cmd::Hide, idD, at + 20));
    give(word("ben", Cmd::Unhide, idD, at + 10));
    CHECK_EQ(by("d"), "alice");
    give(word("alice", Cmd::Unhide, idE, at + 20));
    give(word("ben", Cmd::Hide, idE, at + 10));
    CHECK_EQ(by("e"), "");
    // At one time the one with the higher tag counts. Ids are drawn until the tags stand so.
    const auto drawn = [&](bool hideHigher) {
        for (;;) {
            const auto hide = fake::newId(), unhide = fake::newId();
            if ((bmc::group::tagOf(fake::person("alice").address, hide) >
                 bmc::group::tagOf(fake::person("ben").address, unhide)) == hideHigher)
                return std::pair{hide, unhide};
        }
    };
    const auto [f, idF] = written("f");
    const auto [g, idG] = written("g");
    give(f);
    give(g);
    const auto higherHide = drawn(true), higherUnhide = drawn(false);
    give(word("alice", Cmd::Hide, idF, at + 30, higherHide.first));
    give(word("ben", Cmd::Unhide, idF, at + 30, higherHide.second));
    CHECK_EQ(by("f"), "alice");
    give(word("ben", Cmd::Unhide, idG, at + 30, higherUnhide.second));
    give(word("alice", Cmd::Hide, idG, at + 30, higherUnhide.first));
    CHECK_EQ(by("g"), "");
    // At one time and with one tag, so of one author and id, the unhide counts.
    const auto [h, idH] = written("h");
    const auto [i, idI] = written("i");
    give(h);
    give(i);
    const auto one = fake::newId(), two = fake::newId();
    give(word("alice", Cmd::Hide, idH, at + 40, one));
    CHECK_EQ(by("h"), "alice");
    give(word("alice", Cmd::Unhide, idH, at + 40, one));
    CHECK_EQ(by("h"), "");
    give(word("alice", Cmd::Unhide, idI, at + 40, two));
    give(word("alice", Cmd::Hide, idI, at + 40, two));
    CHECK_EQ(by("i"), "");
}

TEST(groups_hide_who) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"});
    fake::Reader erin(bmc::test::tempDir(), "erin");
    join(erin, friends);
    const auto &chan = friends.chan(friends.draft.number);
    const int64_t at = kCreated + 2 * kHour;
    const auto ownerSays = friends.say("alice", chat("o1"), at);
    const auto ownerSaysLater = friends.say("alice", chat("o2"), at);
    const auto bens = friends.say("ben", chat("b"), at);
    const auto carols = friends.say("carol", chat("c1"), at);
    const auto carolsLater = friends.say("carol", chat("c2"), at);
    const auto give = [&](const bmc::Bytes &object) {
        erin.get(object, at + 100);
        erin.read(kNow);
    };
    const auto hide = [&](const char *who, const bmc::Bytes &object) {
        give(friends.say(who, naming(Cmd::Hide, {idOf(object, chan)}), at + 1));
    };
    const auto by = [&](const std::string &body) {
        return fake::nameOf(theOne(erin, friends.address(), body).hiddenBy);
    };
    give(ownerSays);
    give(bens);
    give(carols);
    // An admin cannot hide what the owner wrote, also when the hide comes first.
    hide("ben", ownerSays);
    hide("ben", ownerSaysLater);
    give(ownerSaysLater);
    CHECK_EQ(by("o1"), "");
    CHECK_EQ(by("o2"), "");
    CHECK(droppedIn(erin, friends.address()).empty()); // he may hide, though not this
    hide("alice", ownerSays);
    CHECK_EQ(by("o1"), "alice");
    hide("carol", bens); // a member
    CHECK_EQ(by("b"), "");
    CHECK(droppedIn(erin, friends.address()) == list({"carol hide"}));
    // What an admin has hidden stays hidden when he is none any more, also what comes then.
    hide("ben", carols);
    hide("ben", carolsLater);
    CHECK_EQ(by("c1"), "ben");
    friends.draft.list.admins.clear();
    erin.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    erin.read(kNow);
    give(carolsLater);
    CHECK_EQ(by("c1"), "ben");
    CHECK_EQ(by("c2"), "ben");
    hide("ben", bens);
    CHECK_EQ(by("b"), "");
    CHECK(droppedIn(erin, friends.address()) == list({"ben hide", "carol hide"}));
    // A hide of a time that its object does not fit counts for nothing, and nothing is kept of
    // it: of the owner no more than of somebody who may not say it.
    for (const char *who : {"alice", "carol"}) {
        auto message = naming(Cmd::Hide, {idOf(bens, chan)});
        message.time = (at + 4 * kHour) * 1000;
        give(friends.say(who, std::move(message), at));
    }
    CHECK_EQ(by("b"), "");
    CHECK(droppedIn(erin, friends.address()) == list({"ben hide", "carol hide"}));
}

// The news that somebody is an admin can come after what they hid or showed: it is read back then.
TEST(groups_hide_read_back) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends);
    const auto &chan = friends.chan(friends.draft.number);
    const int64_t at = kCreated + 2 * kHour;
    const auto a = friends.say("erin", chat("a"), at), b = friends.say("erin", chat("b"), at);
    carol.get({a, b, friends.say("alice", naming(Cmd::Hide, {idOf(b, chan)}), at + 1)}, at + 1);
    CHECK_EQ(scanned(carol), 2);
    // zoe is no admin yet.
    carol.get({friends.say("zoe", naming(Cmd::Hide, {idOf(a, chan)}), at + 2),
               friends.say("zoe", naming(Cmd::Unhide, {idOf(b, chan)}), at + 2)},
              at + 2);
    CHECK_EQ(scanned(carol), 0);
    CHECK(droppedIn(carol, friends.address()) == list({"zoe hide", "zoe unhide"}));
    const auto by = [&](const std::string &body) {
        return fake::nameOf(theOne(carol, friends.address(), body).hiddenBy);
    };
    CHECK_EQ(by("a"), "");
    CHECK_EQ(by("b"), "alice");
    friends.letIn("zoe", kDayMade);
    friends.draft.list.admins.push_back(fake::person("zoe").address);
    carol.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    carol.read(kNow);
    CHECK_EQ(by("a"), "zoe");
    CHECK_EQ(by("b"), "");
    CHECK(droppedIn(carol, friends.address()).empty());
}

// Hides and unhides of one call, ahead of their message, around it or after it: the last one
// counts, and unread() says the same.
TEST(groups_hides_in_one_call) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends, kCreated); // what comes is unread
    const auto &chan = friends.chan(friends.draft.number);
    const int64_t at = kCreated + 2 * kHour;
    const auto message = [&](const std::string &body) {
        return friends.say("erin", chat(body), at);
    };
    // By `who`, made at `time`.
    const auto word = [&](const char *who, Cmd cmd, const bmc::Bytes &object, int64_t time) {
        return friends.say(who, naming(cmd, {idOf(object, chan)}), time);
    };
    const auto first = message("first"), middle = message("middle"), last = message("last"),
               often = message("often");
    carol.get({first, word("alice", Cmd::Hide, first, at + 30),
               word("ben", Cmd::Unhide, first, at + 10), word("ben", Cmd::Hide, first, at + 20),
               word("ben", Cmd::Hide, middle, at + 10), word("alice", Cmd::Unhide, middle, at + 30),
               middle, word("ben", Cmd::Hide, middle, at + 20),
               word("alice", Cmd::Unhide, middle, at + 5), word("alice", Cmd::Hide, last, at + 10),
               word("ben", Cmd::Hide, last, at + 30), word("alice", Cmd::Unhide, last, at + 20),
               last},
              at + 100);
    const auto by = [&](const std::string &body) {
        return fake::nameOf(theOne(carol, friends.address(), body).hiddenBy);
    };
    CHECK_EQ(scanned(carol), 3);
    CHECK_EQ(by("first"), "alice");
    CHECK_EQ(by("middle"), "");
    CHECK_EQ(by("last"), "ben");
    CHECK_EQ(unread(carol, friends.address()), 1);
    // An `unhide` that names one message a hundred times says it once.
    carol.get(
        {often,
         friends.say("ben", naming(Cmd::Unhide, std::vector<bmc::Bytes>(100, idOf(often, chan))),
                     at + 1)},
        at + 101);
    CHECK_EQ(scanned(carol), 1);
    CHECK_EQ(bmc::GroupStore(*carol.mailbox).hidings(friends.address(), idOf(often, chan)).size(),
             size_t(1));
    CHECK_EQ(by("often"), "");
}

TEST(groups_unfold) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1, 1000, 100, 4096};
    friends.draft.list.limits.post = {1, 20, 3, 261000};
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends);
    const auto &chan = friends.chan(friends.draft.number);
    const int64_t at = kCreated + 2 * kHour, next = at + kDay;
    // One of each sender, day and kind takes the only place of its hour. The node gets those of
    // ben that are folded in another order than their times.
    const auto a = friends.say("ben", chat("a"), at + 10);
    const auto b = friends.say("ben", chat("b"), at + 20);
    carol.get({friends.say("ben", chat("taken"), at), friends.say("ben", chat("c"), at + 30), a, b,
               friends.say("ben", post("p", "taken"), at),
               friends.say("ben", post("Subject", "folded post"), at + 1),
               friends.say("carol", chat("hers"), at),
               friends.say("carol", chat("folded of hers"), at + 1),
               friends.say("ben", chat("taken too"), next),
               friends.say("ben", chat("of another day"), next + 1)},
              next + 2);
    CHECK_EQ(scanned(carol), 4);
    const auto lines = foldsOf(carol, friends.address());
    const auto line = [&](const char *who, bool posts, int day) {
        for (const auto &fold : lines)
            if (fold.author == fake::person(who).address && fold.post == posts &&
                fold.day == kDayMade + day)
                return fold;
        CHECK(!"no such line");
        return bmc::GroupFold{};
    };
    CHECK_EQ(lines.size(), size_t(4));
    CHECK_EQ(line("ben", false, 0).count, 3);
    CHECK(behind(carol, friends.address(), line("ben", false, 0)) ==
          list({"ben a", "ben b", "ben c"}));
    CHECK(behind(carol, friends.address(), line("ben", true, 0)) ==
          list({"ben Subject: folded post"}));
    CHECK(behind(carol, friends.address(), line("ben", false, 1)) == list({"ben of another day"}));
    CHECK(behind(carol, friends.address(), line("carol", false, 0)) ==
          list({"carol folded of hers"}));
    const auto three = unfold(carol, friends.address(), line("ben", false, 0));
    CHECK_EQ(three.at(0).time, (at + 10) * 1000);
    CHECK_EQ(three.at(0).arrived, next + 2);
    CHECK(three.at(0).id == idOf(a, chan));
    CHECK_EQ(three.at(0).object, bmc::Protocol::inventoryHash(a));
    CHECK(!three.at(0).post && !three.at(0).unread && three.at(0).hiddenBy.empty());

    // A hidden one says so also behind a line.
    carol.get(friends.say("alice", naming(Cmd::Hide, {idOf(b, chan)}), at + 60), at + 60);
    carol.read(kNow);
    CHECK_EQ(fake::nameOf(unfold(carol, friends.address(), line("ben", false, 0)).at(1).hiddenBy),
             "alice");
    // Nothing is stored by reading it.
    CHECK(shown(carol, friends.address()) == list({"ben taken", "carol hers", "ben taken too"}));
    CHECK_EQ(foldsOf(carol, friends.address()).size(), size_t(4));
    CHECK(droppedIn(carol, friends.address()).empty());
    carol.restart(); // the key of the chan comes from the rows
    CHECK_EQ(unfold(carol, friends.address(), line("ben", false, 0)).size(), size_t(3));

    // No group is open with this address.
    CHECK(unfold(carol, fake::person("zoe").address, line("ben", false, 0)).empty());
    {
        const Reopen reopen{carol};
        carol.vault->lock();
        CHECK(unfold(carol, friends.address(), line("ben", false, 0)).empty());
    }
    carol.mailbox->close();
    CHECK(unfold(carol, friends.address(), line("ben", false, 0)).empty());
    carol.restart();
    CHECK_EQ(unfold(carol, friends.address(), line("ben", false, 0)).size(), size_t(3));
    makeAnew(carol.folder);
    CHECK(unfold(carol, friends.address(), line("ben", false, 0)).empty());
    CHECK_EQ(foldsOf(carol, friends.address()).size(), size_t(4));
}

// The lines stand by day, then author, the chat ahead of the posts and over a limit ahead of
// former, however their messages were stored.
TEST(groups_fold_lines_in_order) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    std::vector<std::string> authors{fake::person("ben").address, fake::person("dave").address};
    std::sort(authors.begin(), authors.end());
    bmc::GroupStore store(*ben.mailbox);
    const auto fold = [&](int day, int author, bool post, bool former) {
        const auto id = fake::newId();
        store.addFold(friends.address(), id, "object", "chan", authors[author], day, post, former,
                      0);
    };
    fold(2, 0, false, false);
    fold(1, 1, true, true);
    fold(1, 1, true, false);
    fold(1, 1, false, true);
    fold(1, 0, true, false);
    std::vector<std::string> lines;
    for (const auto &one : store.folds(friends.address()))
        lines.push_back(std::to_string(one.day) + (one.author == authors[0] ? " a" : " b") +
                        (one.post ? " post" : " chat") + (one.former ? " former" : " over"));
    CHECK(lines == list({"1 a post over", "1 b chat former", "1 b post over", "1 b post former",
                         "2 a chat over"}));
}

// The time of a folded message is the one it was folded with, whenever the node got its object.
TEST(groups_unfold_after_the_store_was_made_anew) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1, 1000, 100, 4096};
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, friends);
    const int64_t at = kCreated + 2 * kHour;
    // Its sender's clock is a day ahead, so it counts for the moment of its arrival.
    auto ahead = chat("ahead");
    ahead.time = (at + kDay) * 1000;
    const auto object = friends.say("ben", std::move(ahead), at);
    carol.get({friends.say("ben", chat("taken"), at), object}, at + 5);
    CHECK_EQ(scanned(carol), 1);
    const auto lines = foldsOf(carol, friends.address());
    CHECK_EQ(lines.size(), size_t(1));
    CHECK_EQ(unfold(carol, friends.address(), lines[0]).at(0).time, (at + 5) * 1000);
    // The store is made anew, and the node gets the object again two days later.
    makeAnew(carol.folder);
    carol.get(object, at + 2 * kDay);
    const auto again = unfold(carol, friends.address(), lines[0]);
    CHECK_EQ(again.size(), size_t(1));
    CHECK_EQ(again[0].time, (at + 5) * 1000);
}

// When more than 4 MB of messages wait, they are judged and stored in the middle of the scan.
TEST(groups_many_chats_at_once) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.post = {25, 200, 30, 261000};
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    std::vector<bmc::Bytes> objects{friends.say("ben", chat("first"), at)};
    for (int i = 0; i < 30; ++i)
        objects.push_back(
            friends.say("alice", post(std::to_string(i), std::string(200000, 'x')), at + i));
    // A copy of one that is stored by then, and a chat.
    objects.push_back(friends.copy(objects[1]));
    objects.push_back(friends.say("ben", chat("last"), at + 100));
    ben.get(objects, at + 200);
    // The objects up to the one with which more than 4 MB wait.
    size_t bytes = 0, stored = 0;
    while (bytes <= 4 * 1024 * 1024)
        bytes += objects.at(stored++).size();
    CHECK(stored < 26); // they are all within the limits

    bmc::Groups::Reading reading(ben.client->groups(), ben.client->cache(), *ben.mailbox,
                                 *ben.vault, kNow);
    bmc::Mailbox::Batch batch(*ben.mailbox);
    for (const auto &object : ben.client->cache().after(ben.mailbox->checkpoint(), 100))
        CHECK(reading.message(object, *bmc::Wire::header(object.payload)));
    CHECK_EQ(messagesOf(ben, friends.address()).size() +
                 messagesOf(ben, friends.address(), true).size(),
             stored);
    CHECK_EQ(reading.settle(), 27); // the two chats and 25 posts, those of the run before included
    batch.commit();
    CHECK(shown(ben, friends.address()) == list({"ben first", "ben last"}));
    const auto posts = messagesOf(ben, friends.address(), true);
    CHECK_EQ(posts.size(), size_t(25));
    for (size_t i = 0; i < posts.size(); ++i)
        CHECK_EQ(posts[i].subject, std::to_string(i));
    CHECK(folded(ben, friends.address()) == list({"alice post over 5 day 0"}));
    CHECK_EQ(reading.settle(), 0); // each is counted once
}

// What is read back is judged before more than 4 MB of it wait.
TEST(groups_read_back_four_megabytes) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.post = {50, 200, 30, 261000};
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    std::vector<bmc::Bytes> posts;
    for (int i = 0; i < 30; ++i)
        posts.push_back(
            friends.say("zoe", post(std::to_string(i), std::string(200000, 'x')), at + i));
    ben.get(posts, at + 100);
    ben.readAll(kNow);
    CHECK_EQ(droppedIn(ben, friends.address()).size(), size_t(30));
    friends.letIn("zoe", kDayMade);
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    size_t bytes = 0, fit = 0;
    while (bytes <= 4 * 1024 * 1024)
        bytes += posts.at(fit++).size();
    CHECK(fit < 30);
    settleOnce(ben);
    CHECK_EQ(messagesOf(ben, friends.address(), true).size(), fit);
    CHECK_EQ(droppedIn(ben, friends.address()).size(), 30 - fit);
    CHECK(openGroup(ben, friends.address()).catchingUp);
    CHECK_EQ(countedAll(ben), int(30 - fit));
    CHECK(droppedIn(ben, friends.address()).empty());
}

// The statements that may be said now come back first, round after round, and only then the chats
// of those whom they let in.
TEST(groups_read_back_statements_first) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {1200, 10000, 1000, 16384};
    admit(friends, {});
    const auto state = friends.state(kCreated + kHour);
    const int64_t at = kCreated + 2 * kHour;
    std::vector<bmc::Bytes> objects;
    for (int i = 0; i < 260; ++i)
        objects.push_back(friends.say("zoe", chat(std::to_string(i)), at + i));
    objects.push_back(friends.say("zoe", said(Cmd::Add, "dave"), at));
    objects.push_back(friends.say("zoe", said(Cmd::Add, "erin"), at));
    objects.push_back(friends.say("erin", said(Cmd::Leave), at + 1)); // after the adds are read
    objects.push_back(friends.say("dave", chat("dave's"), at + 1));
    // zoe says more statements than a slice takes, and some chats.
    std::vector<bmc::Bytes> many;
    for (int i = 0; i < 300; ++i)
        many.push_back(friends.say("zoe", fake::newcomer(i), at));
    for (int i = 0; i < 10; ++i)
        many.push_back(friends.say("zoe", chat(std::to_string(i)), at + i));
    friends.letIn("zoe", kDayMade);
    friends.draft.list.admins = {fake::person("ben").address, fake::person("zoe").address};
    const auto admitted = friends.state(kCreated + 3 * kHour);

    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opens(ben, friends, true));
    ben.get(state, kCreated + kHour);
    ben.read(kNow);
    ben.get(objects, at + 300);
    ben.readAll(kNow);
    CHECK_EQ(droppedIn(ben, friends.address()).size(), size_t(264));
    ben.get(admitted, kCreated + 3 * kHour);
    settleOnce(ben);
    CHECK_EQ(statementsOf(ben, friends.address()).size(), size_t(3));
    CHECK_EQ(messagesOf(ben, friends.address()).size(), size_t(253)); // what is left of 256
    CHECK_EQ(droppedIn(ben, friends.address()).size(), size_t(8));
    CHECK(openGroup(ben, friends.address()).catchingUp);
    ben.readAll(kNow);
    CHECK_EQ(messagesOf(ben, friends.address()).size(), size_t(261));
    CHECK_EQ(theOne(ben, friends.address(), "dave's").author, fake::person("dave").address);
    CHECK(droppedIn(ben, friends.address()).empty());

    fake::Reader other(bmc::test::tempDir(), "ben");
    CHECK(opens(other, friends, true));
    other.get(state, kCreated + kHour);
    other.read(kNow);
    other.get(many, at + 300);
    other.readAll(kNow);
    other.get(admitted, kCreated + 3 * kHour);
    settleOnce(other);
    CHECK_EQ(statementsOf(other, friends.address()).size(), size_t(256));
    CHECK(messagesOf(other, friends.address()).empty());
    CHECK(openGroup(other, friends.address()).catchingUp);
    other.readAll(kNow);
    CHECK_EQ(statementsOf(other, friends.address()).size(), size_t(300));
    CHECK_EQ(messagesOf(other, friends.address()).size(), size_t(10));
}

// Statements come back a slice at a time. Until all of a group's are read, nothing else of that
// group is judged; another group is.
TEST(groups_nothing_judged_before_the_statements) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    fake::HandmadeGroup square("alice", "Square", Kind::Private, kCreated);
    admit(friends, {"carol", "erin"});
    admit(square, {});
    const int64_t at = kCreated + 2 * kHour;
    // zoe is no admin yet: more statements than one slice takes, the last one against erin.
    std::vector<bmc::Bytes> early;
    for (int i = 0; i < 300; ++i)
        early.push_back(friends.say("zoe", fake::newcomer(i), at));
    early.push_back(friends.say("zoe", said(Cmd::Remove, "erin"), at + 1));
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    join(ben, square);
    ben.get(early, at + 10);
    ben.readAll(kNow);
    CHECK_EQ(droppedIn(ben, friends.address()).size(), size_t(301));

    friends.letIn("zoe", kDayMade);
    friends.draft.list.admins.push_back(fake::person("zoe").address);
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    ben.get({friends.say("erin", chat("after the remove"), at + 100),
             friends.say("carol", chat("hello"), at + 100),
             square.say("ben", chat("on the square"), at + 100)},
            at + 100);
    CHECK_EQ(settleOnce(ben), 1);
    CHECK(shown(ben, square.address()) == list({"ben on the square"}));
    CHECK(shown(ben, friends.address()).empty());
    const auto set = droppedIn(ben, friends.address());
    CHECK_EQ(set.size(), size_t(47)); // the statements that are left, and the two chats
    CHECK_EQ(std::count(set.begin(), set.end(), "erin chat"), 1);
    CHECK_EQ(std::count(set.begin(), set.end(), "carol chat"), 1);
    CHECK(openGroup(ben, friends.address()).catchingUp);

    CHECK_EQ(countedAll(ben), 1);
    CHECK(!openGroup(ben, friends.address())
               .settled.list.members.count(fake::person("erin").address));
    CHECK(shown(ben, friends.address()) == list({"carol hello"}));
    CHECK(droppedIn(ben, friends.address()) == list({"erin chat"}));
}

// What a stranger has lying set aside changes nothing about that: while a statement waits, the rest
// of the group is set aside.
TEST(groups_nothing_judged_beside_a_stranger) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.letIn("ben", kDayMade);
    friends.letIn("carol", kDayMade);
    friends.letIn("ola", kDayMade);
    friends.nextChan();
    const int64_t at = kCreated + 2 * kHour;
    fake::Reader ola(bmc::test::tempDir(), "ola");
    join(ola, friends);
    // ben is no admin yet: more adds than one slice takes, and then carol put out, which comes back
    // after them. zoe is nobody.
    std::vector<bmc::Bytes> early{friends.say("zoe", chat("buy"), at)};
    for (int i = 0; i < 256; ++i)
        early.push_back(friends.say("ben", fake::newcomer(i), at));
    early.push_back(friends.say("ben", said(Cmd::Remove, "carol"), at + 1));
    ola.get(early, at + 10);
    ola.readAll(kNow);
    CHECK_EQ(droppedIn(ola, friends.address()).size(), size_t(258));

    friends.draft.list.admins = {fake::person("ben").address};
    ola.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    ola.get(friends.say("carol", chat("after the remove"), at + 100), at + 100);
    settleOnce(ola);
    CHECK(shown(ola, friends.address()).empty());
    CHECK(droppedIn(ola, friends.address()) == list({"ben remove", "carol chat", "zoe chat"}));
    countedAll(ola);
    CHECK_EQ(ola.members(friends.address()).find("carol"), std::string::npos);
    CHECK(shown(ola, friends.address()).empty());
}

// A private group becomes public and private again. Who reads as it comes and who comes late end up
// with the same list and with all that was said in the chans of both kinds, also in one that the
// group had already left.
TEST(groups_kind_changes) {
    for (const char *name : {"alice", "ben"}) {
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        admit(friends, {"carol"});
        const int64_t first = friends.draft.number;
        fake::Reader live(bmc::test::tempDir(), name), late(bmc::test::tempDir(), name);
        CHECK(opensAt(live, friends, kCreated));
        CHECK(opensAt(late, friends, kCreated));
        std::vector<bmc::Bytes> all;
        const auto say = [&](const bmc::Bytes &object, int64_t time) {
            all.push_back(object);
            live.get(object, time);
            live.readAll(kNow);
        };
        int64_t t = kCreated + kHour;
        say(friends.state(t), t);
        say(friends.say("carol", chat("in the private chan"), t + 60), t + 60);
        say(friends.say("ben", said(Cmd::Add, "dave"), t + 120), t + 120);
        friends.draft.list.kind = Kind::Public;
        ++friends.draft.number;
        t += kHour;
        say(friends.state(t), t);
        say(friends.say("carol", chat("in the public chan"), t + 60), t + 60);
        say(friends.sayIn(first, "carol", chat("late in the private chan"), t + 90), t + 90);
        say(friends.say("dave", chat("here by the add"), t + 120), t + 120);
        friends.letIn("dave", kDayMade);
        friends.draft.list.kind = Kind::Private;
        friends.nextChan();
        t += kHour;
        say(friends.state(t), t);
        say(friends.say("ben", chat("private again"), t + 60), t + 60);
        late.get(all, t + 600);
        late.readAll(kNow);
        for (auto *reader : {&live, &late}) {
            CHECK(shown(*reader, friends.address()) ==
                  list({"carol in the private chan", "carol in the public chan",
                        "carol late in the private chan", "dave here by the add",
                        "ben private again"}));
            CHECK_EQ(reader->members(friends.address()), std::string("alice ben carol dave"));
            const auto &settled = openGroup(*reader, friends.address()).settled.list;
            CHECK(settled.kind == Kind::Private);
            CHECK(settled.admins == std::vector<std::string>{fake::person("ben").address});
            CHECK(droppedIn(*reader, friends.address()).empty());
            CHECK(folded(*reader, friends.address()).empty());
        }
        live.restart();
        CHECK_EQ(live.members(friends.address()), std::string("alice ben carol dave"));
        CHECK_EQ(shown(live, friends.address()).size(), size_t(5));
    }
}

// A statement that its sender may not say holds nothing up, also while the rest that was set aside
// takes more than one slice.
TEST(groups_refused_statement_holds_nothing_up) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    const int64_t at = kCreated + 2 * kHour;
    // dave is nobody here. zoe is not yet a member.
    std::vector<bmc::Bytes> early{friends.say("dave", fake::newcomer(0), at)};
    for (int i = 0; i < 300; ++i)
        early.push_back(friends.say("zoe", chat(std::to_string(i)), at + i));
    ben.get(early, at + 400);
    ben.readAll(kNow);
    CHECK_EQ(droppedIn(ben, friends.address()).size(), size_t(301));

    friends.letIn("zoe", kDayMade);
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    countedAll(ben);
    CHECK(droppedIn(ben, friends.address()) == list({"dave add"}));
}

// The rows are read again after a restart, and say the same.
TEST(groups_chat_restart) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {3, 1000, 100, 4096};
    admit(friends, {"carol"});
    fake::Reader carol(bmc::test::tempDir(), "carol");
    const int64_t opened = kCreated + 3 * kHour;
    join(carol, friends, opened);
    const int64_t at = kCreated + 4 * kHour;
    const auto one = friends.say("ben", chat("one"), at);
    carol.get(
        {one, friends.say("ben", chat("two"), at + 1), friends.say("ben", chat("three"), at + 2),
         friends.say("ben", chat("four"), at + 3), friends.say("ben", post("p", "post"), at + 4),
         friends.say("alice", naming(Cmd::Hide, {idOf(one, friends.chan(friends.draft.number))}),
                     at + 5)},
        at + 10);
    carol.read(kNow);
    const auto rows = [&] {
        return std::tuple(shown(carol, friends.address()), shown(carol, friends.address(), true),
                          folded(carol, friends.address()), unread(carol, friends.address()),
                          unread(carol, friends.address(), true),
                          theOne(carol, friends.address(), "one").hiddenBy);
    };
    const auto before = rows();
    CHECK(std::get<2>(before) == list({"ben chat over 1 day 0"}));
    CHECK_EQ(std::get<3>(before), 2);
    CHECK_EQ(std::get<4>(before), 1);
    carol.restart();
    CHECK(rows() == before);
    carol.readAll(kNow);
    CHECK(rows() == before);
    // The rows say what counts for the limits and when the group was opened here.
    carol.get(friends.say("ben", chat("five"), at + 6), at + 10);
    carol.get(friends.say("ben", chat("early"), kCreated + 2 * kHour), kCreated + 2 * kHour);
    carol.get(friends.say("ben", chat("new"), at + 2 * kHour), at + 2 * kHour);
    CHECK_EQ(scanned(carol), 2);
    CHECK(folded(carol, friends.address()) == list({"ben chat over 2 day 0"}));
    CHECK(shown(carol, friends.address()) ==
          list({"ben early", "ben one", "ben two", "ben three", "ben new"}));
    CHECK(!theOne(carol, friends.address(), "early").unread);
    CHECK_EQ(unread(carol, friends.address()), 3);
}

// A rescan of the whole store, which another identity in the vault brings, changes nothing.
TEST(groups_chat_rescan) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.chat = {2, 1000, 100, 4096};
    admit(friends, {"tess"});
    // Nobody else in these tests is tess.
    fake::Reader tess(bmc::test::tempDir(), "tess");
    join(tess, friends, kCreated);
    const int64_t at = kCreated + 2 * kHour;
    const auto one = friends.say("ben", chat("one"), at);
    tess.get({one, friends.say("ben", chat("two"), at + 1),
              friends.say("ben", chat("three"), at + 2), friends.say("zoe", chat("buy"), at + 3),
              friends.say("ben", post("p", "post"), at + 4),
              friends.say("ben", naming(Cmd::Hide, {idOf(one, friends.chan(friends.draft.number))}),
                          at + 5)},
             at + 10);
    CHECK_EQ(countedAll(tess), 3);
    bmc::GroupStore(*tess.mailbox).markRead(friends.address(), false);
    const auto rows = [&] {
        return std::tuple(shown(tess, friends.address()), shown(tess, friends.address(), true),
                          folded(tess, friends.address()), unread(tess, friends.address()),
                          unread(tess, friends.address(), true),
                          theOne(tess, friends.address(), "one").hiddenBy,
                          droppedIn(tess, friends.address()));
    };
    const auto before = rows();
    CHECK(std::get<2>(before) == list({"ben chat over 1 day 0"}));
    CHECK_EQ(std::get<3>(before), 0);
    CHECK_EQ(std::get<4>(before), 1);
    CHECK(std::get<6>(before) == list({"zoe chat"}));
    tess.vault->addIdentity("another of tess's");
    CHECK_EQ(countedAll(tess), 0);
    CHECK(rows() == before);
}

// The rows are those of one group, although the same people write in two.
TEST(groups_chat_two_groups) {
    fake::HandmadeGroup club("alice", "Club", Kind::Private, kCreated);
    fake::HandmadeGroup square("alice", "Square", Kind::Private, kCreated);
    for (auto *group : {&club, &square}) {
        group->draft.list.limits.chat = {1, 1000, 100, 4096};
        admit(*group, {"carol"});
    }
    fake::Reader carol(bmc::test::tempDir(), "carol");
    join(carol, club, kCreated);
    join(carol, square, kCreated);
    const int64_t at = kCreated + 2 * kHour;
    const auto inClub = club.say("ben", chat("in the club"), at);
    carol.get(
        {inClub, square.say("ben", chat("on the square"), at),
         square.say("ben", chat("once more"), at + 1),
         club.say("ben", post("p", "a club post"), at),
         // A hide in the other group does nothing here.
         square.say("alice", naming(Cmd::Hide, {idOf(inClub, club.chan(club.draft.number))}), at)},
        at + 5);
    CHECK_EQ(scanned(carol), 3);
    CHECK(shown(carol, club.address()) == list({"ben in the club"}));
    CHECK(shown(carol, square.address()) == list({"ben on the square"}));
    CHECK(theOne(carol, club.address(), "in the club").hiddenBy.empty());
    CHECK(folded(carol, club.address()).empty());
    CHECK(folded(carol, square.address()) == list({"ben chat over 1 day 0"}));
    CHECK_EQ(unread(carol, club.address()), 1);
    CHECK_EQ(unread(carol, club.address(), true), 1);
    CHECK_EQ(unread(carol, square.address(), true), 0);
    bmc::GroupStore(*carol.mailbox).markRead(square.address(), false);
    CHECK_EQ(unread(carol, square.address()), 0);
    CHECK_EQ(unread(carol, club.address()), 1);
}

TEST(groups_lines) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const int64_t opened = kCreated + kDay;
    // Five states from before the group is opened here, each of which lets somebody else in.
    std::vector<std::pair<bmc::Bytes, int64_t>> states;
    for (const char *name : {"dave", "erin", "frank", "gina", "hana"}) {
        friends.letIn(name, kDayMade);
        const int64_t published = kCreated + int64_t(states.size() + 1) * kHour;
        states.emplace_back(friends.state(published), published);
    }
    const std::string all = "alice ben carol dave erin frank gina hana";
    // In one step, and one state at a time.
    fake::Reader once(bmc::test::tempDir(), "ben");
    for (const auto &[state, published] : states)
        once.get(state, published);
    CHECK(opensAt(once, friends, opened));
    once.readAll(kNow);
    CHECK_EQ(once.members(friends.address()), all);
    CHECK_EQ(linesOf(once, friends.address()), std::string());

    fake::Reader ben(bmc::test::tempDir(), "ben");
    CHECK(opensAt(ben, friends, opened));
    for (const auto &[state, published] : states) {
        ben.get(state, published);
        ben.read(kNow);
    }
    CHECK_EQ(ben.members(friends.address()), all);
    CHECK_EQ(linesOf(ben, friends.address()), std::string());

    // ben lets ivan in and puts carol out, and then a state takes both in: two lines.
    const int64_t at = kCreated + 2 * kDay;
    const auto admin = fake::person("ben").address;
    const bmc::Bytes addId = fake::newId(), removeId = fake::newId();
    auto add = said(Cmd::Add, "ivan");
    add.id = addId;
    auto remove = said(Cmd::Remove, "carol");
    remove.id = removeId;
    ben.get(friends.say("ben", std::move(add), at), at);
    ben.read(kNow);
    ben.get(friends.say("ben", std::move(remove), at + 60), at + 60);
    ben.read(kNow);
    const std::string two = "added ivan by ben 0; removed carol by ben 60";
    CHECK_EQ(linesOf(ben, friends.address(), at), two);
    friends.draft.list.members[fake::person("ivan").address] = {
        int(at / kDay), admin, bmc::group::publicKeys(fake::person("ivan")).encryption};
    friends.putOut("carol");
    friends.draft.list.applied = {bmc::group::tagOf(admin, addId),
                                  bmc::group::tagOf(admin, removeId)};
    friends.nextChan();
    ben.get(friends.state(at + kHour), at + kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()),
             std::string("alice ben dave erin frank gina hana ivan"));
    CHECK_EQ(linesOf(ben, friends.address(), at), two);
    ben.restart();
    ben.readAll(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), at), two);

    // What is said in a new chan ahead of its state is found by the pass of that chan, after the
    // scan has told of the state: both are told, each once, and they stand by their time.
    friends.nextChan();
    const auto ahead = friends.say("ben", said(Cmd::Add, "jane"), at + 30);
    friends.putOut("dave");
    ben.get({ahead, friends.state(at + 2 * kHour)}, at + 2 * kHour);
    scanned(ben);
    const std::string four = "added ivan by ben 0; added jane by ben 30; removed carol by ben 60; "
                             "removed dave by nobody 7200";
    CHECK_EQ(linesOf(ben, friends.address(), at), four);

    // What was said before the group was opened here is not told, although the list takes it. What
    // was said in the second in which it was opened is told.
    ben.get({friends.say("ben", said(Cmd::Remove, "erin"), opened - 1),
             friends.say("ben", said(Cmd::Remove, "frank"), opened)},
            at + 3 * kHour);
    ben.read(kNow);
    CHECK_EQ(ben.members(friends.address()), std::string("alice ben gina hana ivan jane"));
    const std::string more = "removed frank by ben " + std::to_string(opened - at) + "; " + four;
    CHECK_EQ(linesOf(ben, friends.address(), at), more);

    // What a state alone changes is told at the time of that state.
    friends.draft.list.limits.chat.hour = 60;
    ben.get(friends.state(at + 4 * kHour), at + 4 * kHour);
    ben.read(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), at), more + "; limits by alice 14400");
    ben.restart();
    ben.readAll(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), at), more + "; limits by alice 14400");
}

// A line tells what has changed since before the call, also when part of the call was worked in on
// the way through. A group that had no state before the call gets none.
TEST(groups_lines_on_the_way) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    fake::HandmadeGroup square("alice", "Square", Kind::Private, kCreated);
    admit(friends, {"carol"});
    admit(square, {"carol"});
    const int64_t opened = kCreated + 2 * kHour, at = opened + kHour;
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends, opened);
    CHECK(opensAt(ben, square, opened));
    // The first state of Square and a remove, then more than 4 MB of posts, so that the scan works
    // in what waits before the second state of Square comes.
    std::vector<bmc::Bytes> objects{square.state(opened + 1),
                                    friends.say("ben", said(Cmd::Remove, "carol"), at)};
    for (int i = 0; i < 22; ++i)
        objects.push_back(
            friends.say("alice", post(std::to_string(i), std::string(200000, 'x')), at + i));
    square.letIn("dave", kDayMade);
    objects.push_back(square.state(opened + 2));
    ben.get(objects, at + 100);
    scanned(ben);
    CHECK_EQ(ben.members(square.address()), std::string("alice ben carol dave"));
    CHECK_EQ(linesOf(ben, friends.address(), at), std::string("removed carol by ben 0"));
    CHECK_EQ(linesOf(ben, square.address(), at), std::string());
    // Once it has a state it tells.
    square.letIn("erin", kDayMade);
    ben.get(square.state(at + kHour), at + kHour);
    ben.read(kNow);
    CHECK_EQ(linesOf(ben, square.address(), at), std::string("added erin by alice 3600"));
}

// Who leaves has left, whether their leave is read before the state that is without them or in one
// call with it, where that state makes the leave count for nothing.
TEST(groups_lines_of_a_leave) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol", "dave"});
    const int64_t opened = kCreated + 2 * kHour, at = opened + kHour;
    for (const bool together : {false, true}) {
        friends.letIn("dave", kDayMade);
        friends.draft.list.applied.clear();
        fake::Reader ben(bmc::test::tempDir(), "ben");
        join(ben, friends, opened);
        auto leave = said(Cmd::Leave);
        const bmc::Bytes id = fake::newId();
        leave.id = id;
        const auto object = friends.say("dave", std::move(leave), at);
        friends.putOut("dave");
        friends.draft.list.applied = {bmc::group::tagOf(fake::person("dave").address, id)};
        const auto state = friends.state(at + kHour);
        ben.get(object, at);
        if (!together)
            ben.read(kNow);
        ben.get(state, at + kHour);
        ben.read(kNow);
        CHECK_EQ(linesOf(ben, friends.address(), at), std::string("left dave by nobody 0"));
    }
}

// A ban that a state alone makes is told, and so is its end. This reads real states: who can open
// the box of one knows the banned from it.
TEST(groups_lines_of_a_ban) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    const int64_t opened = kCreated + 2 * kHour, at = opened + kHour;
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends, opened);
    const auto yan = fake::person("yan").address;
    friends.draft.list.banned->emplace(yan, fake::person("alice").address);
    ben.get(friends.state(at), at);
    ben.read(kNow);
    const std::string banned = "banned yan by alice 0";
    CHECK_EQ(linesOf(ben, friends.address(), at), banned);
    friends.draft.list.banned->erase(yan);
    ben.get(friends.state(at + kHour), at + kHour);
    ben.read(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), at), banned + "; unbanned yan by nobody 3600");
}

// Whoever lets somebody in again before the next state is named for it, although the state still
// has them by who let them in first.
TEST(groups_lines_let_in_again) {
    const int64_t published = kCreated + kHour, at = published + 2 * kHour;
    for (const int64_t opened : {published - kHour, published + kHour})
        for (const bool left : {false, true}) { // carol removes dave, or dave leaves
            fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
            admit(friends, {"carol", "dave"});
            friends.draft.list.admins = {fake::person("ben").address,
                                         fake::person("carol").address};
            fake::Reader ben(bmc::test::tempDir(), "ben");
            CHECK(opensAt(ben, friends, opened));
            ben.get(friends.state(published), published);
            ben.read(kNow);
            ben.get(left ? friends.say("dave", said(Cmd::Leave), at)
                         : friends.say("carol", said(Cmd::Remove, "dave"), at),
                    at);
            ben.read(kNow);
            ben.get(friends.say("carol", said(Cmd::Add, "dave"), at + 30), at + 30);
            ben.read(kNow);
            CHECK_EQ(ben.members(friends.address()), std::string("alice ben carol dave"));
            CHECK_EQ(linesOf(ben, friends.address(), at),
                     std::string(left ? "left dave by nobody 0" : "removed dave by carol 0") +
                         "; added dave by carol 30");
        }
}

// An admin who is let in again while the state still has them as one is appointed once they are in,
// and both lines name who did it.
TEST(groups_lines_appointed_again) {
    const int64_t at = kCreated + 3 * kHour;
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    friends.draft.list.admins = {fake::person("ben").address, fake::person("carol").address};
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends, kCreated);
    ben.get(friends.say("alice", said(Cmd::Remove, "carol"), at), at);
    ben.read(kNow);
    ben.get(friends.say("alice", said(Cmd::Add, "carol"), at + 30), at + 30);
    ben.read(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), at),
             std::string("removed carol by alice 0; added carol by alice 30; "
                         "appointed carol by alice 30"));
}

// A line about the group itself is not kept from before the group was opened here, however much has
// been told already.
TEST(groups_lines_of_the_group_itself) {
    const int64_t published = kCreated + kHour, opened = published + 2 * kHour;
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends, opened);
    friends.draft.list.limits.chat.hour = 60;
    ben.get(friends.state(opened + kHour), opened + kHour);
    ben.read(kNow);
    friends.draft.list.limits.chat.hour = 30;
    // The next state says an hour before the opening.
    ben.get(friends.state(published + kHour), opened + 2 * kHour);
    ben.read(kNow);
    CHECK_EQ(linesOf(ben, friends.address(), opened), std::string("limits by alice 3600"));
}

// The owner removes an admin, and what the admin did that no state has taken in falls away. No
// statement says so: the line about it stands after what it undoes, and names nobody.
TEST(groups_lines_of_what_is_undone) {
    const int64_t published = kCreated + kHour, at = published + 2 * kHour;
    struct Case {
        Cmd act;
        const char *about, *lines;
    };
    const Case cases[] = {
        {Cmd::Remove, "dave", "removed dave by carol 0; added dave by nobody 0"},
        {Cmd::Add, "zoe", "added zoe by carol 0; removed zoe by nobody 0"},
        {Cmd::Ban, "yan", "banned yan by carol 0; unbanned yan by nobody 0"},
    };
    // Opened before the state, and after it: its time is then before the group was opened.
    for (const int64_t opened : {published - kHour, published + kHour})
        for (const auto &c : cases) {
            fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
            admit(friends, {"carol", "dave"});
            friends.draft.list.admins = {fake::person("ben").address,
                                         fake::person("carol").address};
            fake::Reader ben(bmc::test::tempDir(), "ben");
            CHECK(opensAt(ben, friends, opened));
            ben.get(friends.state(published), published);
            ben.read(kNow);
            ben.get(friends.say("carol", said(c.act, c.about), at), at);
            ben.read(kNow);
            ben.get(friends.say("alice", said(Cmd::Remove, "carol"), at + 60), at + 60);
            ben.read(kNow);
            CHECK_EQ(linesOf(ben, friends.address(), at),
                     std::string(c.lines) + "; removed carol by alice 60");
        }
}

// Who cannot open the box of the state that closes a group knows all the same when it was closed.
TEST(groups_lines_of_a_closing) {
    const int64_t published = kCreated + kHour;
    for (const int64_t opened : {published - kHour, published + kHour}) {
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        admit(friends, {"carol", "dave"});
        fake::Reader dave(bmc::test::tempDir(), "dave");
        CHECK(opensAt(dave, friends, opened));
        dave.get(friends.state(published), published);
        dave.read(kNow);
        friends.putOut("dave");
        friends.nextChan();
        dave.get(friends.state(published + 2 * kHour), published + 2 * kHour);
        dave.read(kNow);
        friends.draft.closed = true;
        dave.get(friends.state(published + 3 * kHour), published + 3 * kHour);
        dave.read(kNow);
        CHECK_EQ(linesOf(dave, friends.address(), published), std::string("closed by alice 10800"));
    }
}

// After every call the last line about somebody says what the list says about them, whatever is
// said and in whatever portions it is read. The test is the coordinator: it makes a new state now
// and then from all that was said.
TEST(groups_lines_fit_the_list) {
    const std::vector<std::string> admins{"carol", "dave", "erin"};
    const std::vector<std::string> people{"carol", "dave", "erin", "frank", "gina", "yan"};
    // The owner more often than the others: what the owner does undoes what admins did.
    const std::vector<std::string> authors{"alice", "alice", "alice", "carol",
                                           "dave",  "erin",  "frank", "zoe"};
    std::mt19937 random(7); // as in groups_any_order: the same numbers on every platform
    const auto below = [&](size_t n) { return size_t(random() % n); };
    std::set<bmc::group::Change> told;
    for (int group = 0; group < 4; ++group) {
        fake::HandmadeGroup friends("alice", "Fit " + std::to_string(group), Kind::Private,
                                    kCreated);
        for (const char *name : {"ben", "carol", "dave", "erin", "frank"})
            friends.letIn(name, kDayMade);
        for (const auto &name : admins)
            friends.draft.list.admins.push_back(fake::person(name).address);
        friends.nextChan();
        // ben only reads: a member throughout, so the box of every state is open to ben. Opened
        // before the first state, or after it.
        fake::Reader ben(bmc::test::tempDir(), "ben");
        join(ben, friends, group % 2 ? kCreated + 2 * kHour : kCreated);
        std::vector<bmc::group::Statement> known; // what the coordinator has
        int64_t at = kCreated + 3 * kHour;
        for (int i = 0; i < 50; ++i, at += 60) {
            if (below(7) == 0) {
                const auto outcome = bmc::group::listAfter(friends.draft.list, at, known);
                auto next = outcome.list;
                for (const auto &name : admins) {
                    const auto address = fake::person(name).address;
                    if (next.members.count(address) && !below(3) &&
                        !std::count(next.admins.begin(), next.admins.end(), address))
                        next.admins.push_back(address);
                }
                if (!next.admins.empty() && !below(5))
                    next.admins.erase(next.admins.begin() + long(below(next.admins.size())));
                const auto listed =
                    bmc::group::nextState(friends.draft.list, next, known, outcome.fates, at);
                next.applied = listed.applied;
                next.held = listed.held;
                friends.draft.list = std::move(next);
                ben.get(friends.state(at), at);
            } else {
                auto author = authors[below(authors.size())];
                const auto about = people[below(people.size())];
                const size_t kind = below(10);
                auto message = kind < 3   ? said(Cmd::Add, about)
                               : kind < 5 ? said(Cmd::Remove, about)
                               : kind < 7 ? said(Cmd::Ban, about)
                               : kind < 9 ? said(Cmd::Unban, about)
                                          : said(Cmd::Leave);
                if (message.cmd == Cmd::Leave)
                    author = about;
                message.time = at * 1000;
                message.id = fake::newId();
                known.push_back(
                    *bmc::group::statementOf(message, fake::person(author).address, at));
                ben.get(friends.say(author, std::move(message), at), at);
            }
            if (below(2)) { // read now, or with what comes next
                ben.read(kNow, 1);
                CHECK_EQ(misfits(ben, friends.address()), std::string());
            }
        }
        ben.readAll(kNow);
        CHECK_EQ(misfits(ben, friends.address()), std::string());
        for (const auto &line : bmc::GroupStore(*ben.mailbox).lines(friends.address()))
            told.insert(line.change);
    }
    // Added, removed, left, banned, unbanned, appointed and dismissed all take part.
    CHECK(told.size() >= 7);
}
