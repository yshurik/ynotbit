// Who asks to get into a group (docs/groups.md, "Messages" and "What a program takes from the
// chan"), and whether the key of its chan has got out (section 10 of
// docs/superpowers/specs/2026-12-18-group-chats-design.md). The coordinator of every group here is
// the test itself.
#include "group_world.h"
#include "pow_guards.h"
#include <algorithm>
#include <cstring>
#include <set>

using bmc::Code;
using bmc::group::Cmd;
using bmc::group::Kind;
using fake::admit;
using fake::arrived;
using fake::cancel;
using fake::chat;
using fake::droppedIn;
using fake::EasyWork;
using fake::goOn;
using fake::groupJobs;
using fake::handOut;
using fake::join;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::lettersIn;
using fake::list;
using fake::makeAnew;
using fake::opened;
using fake::openGroup;
using fake::opens;
using fake::opensAt;
using fake::opensWith;
using fake::outbox;
using fake::pass;
using fake::Reopen;
using fake::rowAt;
using fake::rowsOf;
using fake::said;
using fake::scanned;
using fake::settleOnce;
using fake::spooled;
using fake::statementsOf;
using fake::tick;

namespace {
constexpr int64_t kAt = kCreated + 2 * kDay; // when most requests of these tests are made

// What somebody writes to get in.
bmc::group::Message request(const std::string &words) {
    auto message = said(Cmd::Request);
    message.words = words;
    return message;
}
// What the coordinator, or the owner, passes on to the members about somebody who asks.
bmc::group::Message asks(const std::string &about, const std::string &words, int64_t until) {
    auto message = said(Cmd::Asks, about);
    message.words = words;
    message.until = until;
    return message;
}
// The reader's node gets these at `arrived`, and the reader reads all of it.
void give(fake::Reader &reader, const std::vector<bmc::Bytes> &objects, int64_t arrived) {
    reader.get(objects, arrived);
    reader.readAll(kNow);
}

std::vector<bmc::GroupRequest> requestsOf(fake::Reader &reader, const std::string &group,
                                          int64_t now = kNow) {
    return reader.client->groups().waiting(*reader.mailbox, *reader.vault, group, now);
}
// Those who wait, "zoe yan", the ones that run out first in front.
std::string waiting(fake::Reader &reader, const std::string &group, int64_t now = kNow) {
    std::string all;
    for (const auto &one : requestsOf(reader, group, now))
        all += (all.empty() ? "" : " ") + fake::nameOf(one.person);
    return all;
}
std::string wordsOf(fake::Reader &reader, const std::string &group, const bmc::GroupRequest &one) {
    return reader.client->groups().words(reader.client->cache(), *reader.mailbox, *reader.vault,
                                         group, one);
}
// Those who wait with what they have written, "zoe: let me in; yan: me too".
std::string words(fake::Reader &reader, const std::string &group, int64_t now = kNow) {
    std::string all;
    for (const auto &one : requestsOf(reader, group, now))
        all += (all.empty() ? "" : "; ") + fake::nameOf(one.person) + ": " +
               wordsOf(reader, group, one);
    return all;
}
// Everybody of whom a row is kept, whether they wait or not, "zoe yan".
std::string kept(fake::Reader &reader, const std::string &group) {
    std::string all;
    for (const auto &row : bmc::GroupStore(*reader.mailbox).requests(group))
        all += (all.empty() ? "" : " ") + fake::nameOf(row.person);
    return all;
}
int64_t leaked(fake::Reader &reader, const std::string &group, int64_t now) {
    return reader.client->groups().leaked(*reader.mailbox, *reader.vault, group, now);
}
// The same message as another object: another nonce for each `bit`.
bmc::Bytes another(const bmc::Bytes &object, uint8_t bit) {
    bmc::Bytes other = object;
    other.at(7) ^= bit;
    return other;
}
// Somebody of a crowd, whose keys are made in no time, where person() makes a search.
bmc::Identity stranger(int number) {
    const auto made =
        bmc::hash(bmc::Digest::Sha512, bmc::view("stranger " + std::to_string(number)));
    bmc::Identity identity;
    std::memcpy(identity.keys.data(), made.data(), identity.keys.size());
    identity.address = bmc::group::addressOf(bmc::group::publicKeys(identity));
    return identity;
}
} // namespace

TEST(groups_request_public) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {"dave"});
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        dave(bmc::test::tempDir(), "dave");
    const auto asked = square.say("zoe", request("Let me in"), kAt);
    for (fake::Reader *reader : {&alice, &ben, &dave}) {
        join(*reader, square);
        give(*reader, {asked}, kAt);
    }
    for (fake::Reader *reader : {&alice, &ben}) {
        CHECK_EQ(words(*reader, square.address()), std::string("zoe: Let me in"));
        const auto one = requestsOf(*reader, square.address()).at(0);
        CHECK_EQ(one.person, fake::person("zoe").address);
        CHECK_EQ(one.until, kAt + 7 * kDay);
        CHECK_EQ(one.object, bmc::Protocol::inventoryHash(asked));
    }
    // A member's program shows nobody. It sets the request aside for the day when its owner helps
    // to run the group.
    CHECK_EQ(waiting(dave, square.address()), std::string());
    CHECK(droppedIn(dave, square.address()) == list({"zoe request"}));
    square.draft.list.admins.push_back(fake::person("dave").address);
    give(dave, {square.state(kCreated + 3 * kHour)}, kCreated + 3 * kHour);
    CHECK_EQ(words(dave, square.address()), std::string("zoe: Let me in"));
    CHECK(droppedIn(dave, square.address()).empty());
}

TEST(groups_request_private) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    const auto asked = friends.tell("zoe", request("Let me in"), kAt);
    for (fake::Reader *reader : {&alice, &ben}) {
        join(*reader, friends);
        give(*reader, {asked}, kAt);
    }
    CHECK_EQ(words(alice, friends.address()), std::string("zoe: Let me in"));
    CHECK_EQ(requestsOf(alice, friends.address()).at(0).until, kAt + 7 * kDay);
    // Only the owner's program opens what is sent to the coordinator. The others hear of it in the
    // chan.
    CHECK_EQ(waiting(ben, friends.address()), std::string());
    CHECK(kept(ben, friends.address()).empty());
}

TEST(groups_request_passed_on) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {"dave"});
    const int64_t until = kAt + 5 * kDay;
    const std::vector<bmc::Bytes> objects{
        friends.send(friends.coordinator, friends.chan(friends.draft.number),
                     asks("zoe", "I know ben", until), kAt),
        friends.say("alice", asks("yan", "I know alice", until + 1), kAt),
        friends.say("dave", asks("xin", "I know dave", until), kAt),
        // Of who has nothing to ask for, nothing is kept: a member, and somebody who is banned.
        friends.say("alice", asks("ben", "I am ben", until), kAt),
        friends.say("alice", said(Cmd::Ban, "uma"), kAt),
        friends.say("alice", asks("uma", "I am uma", until), kAt)};
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        dave(bmc::test::tempDir(), "dave");
    for (fake::Reader *reader : {&alice, &ben, &dave}) {
        join(*reader, friends);
        give(*reader, objects, kAt);
    }
    for (fake::Reader *reader : {&alice, &ben}) {
        CHECK_EQ(words(*reader, friends.address(), until - 1),
                 std::string("zoe: I know ben; yan: I know alice"));
        CHECK_EQ(waiting(*reader, friends.address(), until), std::string("yan"));
        CHECK_EQ(waiting(*reader, friends.address(), until + 1), std::string());
        CHECK_EQ(kept(*reader, friends.address()), std::string("zoe yan"));
        CHECK(droppedIn(*reader, friends.address()) == list({"dave asks"}));
    }
    // A member's program keeps what is passed on, and shows it once its owner helps to run the
    // group.
    CHECK_EQ(kept(dave, friends.address()), std::string("zoe yan"));
    CHECK_EQ(waiting(dave, friends.address()), std::string());
    friends.draft.list.admins.push_back(fake::person("dave").address);
    give(dave, {friends.state(kCreated + 3 * kHour)}, kCreated + 3 * kHour);
    CHECK_EQ(waiting(dave, friends.address()), std::string("zoe yan"));
}

// While statements of a group still wait to be read, what is passed on is set aside, and read when
// they are. Also what the coordinator passes on.
TEST(groups_request_passed_on_later) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {});
    std::vector<bmc::Bytes> early;
    for (int i = 0; i < 300; ++i)
        early.push_back(friends.say("zoe", fake::newcomer(i), kAt));
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, friends);
    give(ben, early, kAt);
    // With zoe an admin the statements come back, more of them than one call reads.
    friends.letIn("zoe", kDayMade);
    friends.draft.list.admins.push_back(fake::person("zoe").address);
    ben.get(friends.state(kCreated + 3 * kHour), kCreated + 3 * kHour);
    ben.get(friends.send(friends.coordinator, friends.chan(friends.draft.number),
                         asks("yan", "I know ben", kAt + 5 * kDay), kAt),
            kAt);
    settleOnce(ben);
    CHECK(kept(ben, friends.address()).empty());
    ben.readAll(kNow);
    CHECK_EQ(waiting(ben, friends.address()), std::string("yan"));
}

// None of these waits, and nothing is kept of them.
TEST(groups_request_rules) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    admit(square, {"carol"}); // nobody may ask to get in yet
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    const auto ask = [&](const std::string &who, int64_t time, int64_t arrived) {
        give(alice, {square.say(who, request("Let me in"), time)}, arrived);
    };
    const auto turn = [&](bool requests, int64_t published) {
        square.draft.requests = requests;
        give(alice, {square.state(published)}, published);
    };
    // What came while requests were off stays away when they are on.
    ask("yan", kAt, kAt);
    turn(true, kCreated + 3 * kHour);
    CHECK(kept(alice, square.address()).empty() && droppedIn(alice, square.address()).empty());
    // Who waits goes on waiting when they are turned off again, and nobody else is taken.
    ask("zoe", kAt, kAt);
    turn(false, kCreated + 4 * kHour);
    ask("uma", kAt, kAt);
    CHECK_EQ(waiting(alice, square.address()), std::string("zoe"));
    turn(true, kCreated + 5 * kHour);
    // From a member.
    ask("carol", kAt, kAt);
    // From somebody who is banned: the ban comes with the request.
    give(alice,
         {square.say("alice", said(Cmd::Ban, "xin"), kAt),
          square.say("xin", request("Please"), kAt)},
         kAt);
    // An object that expires more than 7 days and 3 hours after it has arrived.
    ask("vic", kAt, kAt - 4 * kHour);
    CHECK_EQ(waiting(alice, square.address()), std::string("zoe"));
    CHECK_EQ(kept(alice, square.address()), std::string("zoe"));
    CHECK(droppedIn(alice, square.address()).empty());
    // 7 days and 3 hours are within.
    ask("walter", kAt + 1, kAt + 1 - 3 * kHour);
    CHECK_EQ(waiting(alice, square.address()), std::string("zoe walter"));
}

TEST(groups_request_again) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    const auto ask = [&](const std::string &who, const std::string &words, int64_t time) {
        return square.say(who, request(words), time);
    };
    const auto older = ask("zoe", "older", kAt - kHour), first = ask("zoe", "first", kAt),
               second = ask("zoe", "second", kAt + kHour),
               third = ask("zoe", "third", kAt + 2 * kHour);
    const int64_t arrived = kAt + 3 * kHour;
    give(alice, {first, ask("yan", "me too", kAt + kHour / 2)}, arrived);
    CHECK_EQ(words(alice, square.address()), std::string("zoe: first; yan: me too"));
    // The later one stands for zoe now, and runs out later than that of yan.
    give(alice, {second}, arrived);
    CHECK_EQ(words(alice, square.address()), std::string("yan: me too; zoe: second"));
    CHECK_EQ(requestsOf(alice, square.address()).at(1).until, kAt + kHour + 7 * kDay);
    // An older one and a copy change nothing.
    give(alice, {older, square.copy(second)}, arrived);
    CHECK_EQ(words(alice, square.address()), std::string("yan: me too; zoe: second"));
    CHECK_EQ(requestsOf(alice, square.address()).at(1).object,
             bmc::Protocol::inventoryHash(second));
    // Refused, zoe does not come back with what has been seen.
    alice.client->groups().refuse(*alice.mailbox, square.address(), fake::person("zoe").address);
    CHECK_EQ(waiting(alice, square.address()), std::string("yan"));
    give(alice, {another(second, 2), another(older, 2)}, arrived);
    CHECK_EQ(waiting(alice, square.address()), std::string("yan"));
    // A newer one is heard again.
    give(alice, {third}, arrived);
    CHECK_EQ(words(alice, square.address()), std::string("yan: me too; zoe: third"));
}

TEST(groups_request_200) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    // The strangers `from` to `to` ask, each a second after the one before.
    const auto ask = [&](int from, int to, int64_t time) {
        std::vector<bmc::Bytes> objects;
        for (int i = from; i <= to; ++i)
            objects.push_back(square.send(stranger(i), square.chan(square.draft.number),
                                          request("me too"), time + i));
        give(alice, objects, time + 300);
    };
    const auto count = [&] { return requestsOf(alice, square.address()).size(); };
    const auto untilOf = [&](int number) -> int64_t {
        for (const auto &one : requestsOf(alice, square.address()))
            if (one.person == stranger(number).address)
                return one.until;
        return 0; // does not wait
    };
    ask(1, 199, kAt);
    CHECK_EQ(count(), size_t(199));
    // In one call one more is taken, and those after it are not. One that has run out before it is
    // read takes no place.
    alice.get(square.send(stranger(300), square.chan(square.draft.number), request("late"),
                          kNow - 8 * kDay),
              kNow - 8 * kDay);
    ask(200, 202, kAt);
    CHECK_EQ(count(), size_t(200));
    CHECK(untilOf(200) && !untilOf(201) && !untilOf(202));
    CHECK(droppedIn(alice, square.address()).empty()); // and they are gone
    // While 200 wait, one who does may ask again.
    ask(1, 1, kAt + kHour);
    CHECK_EQ(count(), size_t(200));
    CHECK_EQ(untilOf(1), kAt + kHour + 1 + 7 * kDay);
    // Who has been let in or banned since takes no place: three new ones come in, and not a fourth.
    const auto byOwner = [&](Cmd cmd, int number) {
        auto message = said(cmd);
        const auto who = stranger(number);
        message.address = who.address;
        message.keys = bmc::group::publicKeys(who);
        return square.say("alice", std::move(message), kAt + 2 * kHour);
    };
    give(alice, {byOwner(Cmd::Add, 2), byOwner(Cmd::Add, 3), byOwner(Cmd::Ban, 4)},
         kAt + 2 * kHour);
    CHECK_EQ(count(), size_t(197));
    ask(201, 204, kAt + 2 * kHour);
    CHECK_EQ(count(), size_t(200));
    CHECK(untilOf(201) && untilOf(203) && !untilOf(204));
    // With all of them refused there is room again.
    alice.client->groups().refuseAll(*alice.mailbox, square.address());
    CHECK_EQ(count(), size_t(0));
    ask(204, 205, kAt + 3 * kHour);
    CHECK_EQ(count(), size_t(2));
}

// While 200 wait, who was refused, or whose request has run out, gets no place by asking again.
TEST(groups_request_200_and_again) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    {
        bmc::GroupStore store(*alice.mailbox);
        bmc::Mailbox::Batch batch(*alice.mailbox);
        const auto wait = [&](int number, int64_t until) {
            store.addRequest(square.address(),
                             {stranger(number).address, "x" + std::to_string(number), until});
        };
        for (int i = 1; i <= 200; ++i)
            wait(i, kNow + 5 * kDay);
        // After the 200: one who is refused and one whose request has run out.
        wait(201, kNow + kDay);
        wait(202, kNow - kDay);
        store.refuseRequest(square.address(), stranger(201).address);
        batch.commit();
    }
    CHECK_EQ(requestsOf(alice, square.address()).size(), size_t(200));
    std::vector<bmc::Bytes> objects;
    for (const int i : {202, 201}) // one that has run out goes once somebody else is taken
        objects.push_back(
            square.send(stranger(i), square.chan(square.draft.number), request("again"), kAt));
    give(alice, objects, kAt);
    const auto now = requestsOf(alice, square.address());
    CHECK_EQ(now.size(), size_t(200));
    CHECK(std::none_of(now.begin(), now.end(), [](const auto &one) {
        return one.person == stranger(201).address || one.person == stranger(202).address;
    }));
}

TEST(groups_request_ends) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    give(alice,
         {square.say("zoe", request("zoe"), kAt), square.say("yan", request("yan"), kAt + 1),
          square.say("xin", request("xin"), kAt + 2)},
         kAt + 10);
    CHECK_EQ(waiting(alice, square.address(), kAt + 7 * kDay - 1), std::string("zoe yan xin"));
    CHECK_EQ(waiting(alice, square.address(), kAt + 7 * kDay), std::string("yan xin"));
    // Let in by the owner, banned, and let in by a state.
    give(alice, {square.say("alice", said(Cmd::Add, "zoe"), kAt + 20)}, kAt + 20);
    CHECK_EQ(waiting(alice, square.address()), std::string("yan xin"));
    give(alice, {square.say("alice", said(Cmd::Ban, "yan"), kAt + 30)}, kAt + 30);
    CHECK_EQ(waiting(alice, square.address()), std::string("xin"));
    square.letIn("xin", kDayMade);
    give(alice, {square.state(kCreated + 3 * kHour)}, kCreated + 3 * kHour);
    CHECK_EQ(waiting(alice, square.address()), std::string());
    // Nothing had to be done about the rows for that.
    CHECK_EQ(kept(alice, square.address()), std::string("zoe yan xin"));
    // Rows whose time is over go when one is added.
    const int64_t later = kAt + 8 * kDay;
    alice.get(square.say("uma", request("uma"), later), later);
    alice.readAll(later);
    CHECK_EQ(kept(alice, square.address()), std::string("uma"));
    CHECK_EQ(waiting(alice, square.address(), later), std::string("uma"));
}

TEST(groups_request_no_words) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    give(alice, {square.say("zoe", request("Let me in"), kAt)}, kAt);
    CHECK_EQ(words(alice, square.address()), std::string("zoe: Let me in"));
    makeAnew(alice.folder);
    CHECK_EQ(words(alice, square.address()), std::string("zoe: "));
    alice.readAll(kNow);
    CHECK_EQ(words(alice, square.address()), std::string("zoe: "));
}

// words() believes only the request that its person has signed, and what is passed on about them.
TEST(groups_request_words_of_others) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    const auto asked = friends.tell("zoe", request("I am zoe"), kAt);
    const auto passed = friends.say("alice", asks("yan", "I am yan", kAt + 6 * kDay), kAt);
    const auto chatted = friends.say("alice", chat("no request"), kAt);
    give(alice, {asked, passed, chatted}, kAt);
    CHECK_EQ(waiting(alice, friends.address()), std::string("yan zoe"));
    const auto of = [&](const char *who, const bmc::Bytes &object) {
        return wordsOf(alice, friends.address(),
                       {fake::person(who).address, 0, bmc::Protocol::inventoryHash(object)});
    };
    CHECK_EQ(of("zoe", asked), std::string("I am zoe"));
    CHECK_EQ(of("yan", passed), std::string("I am yan"));
    CHECK_EQ(of("yan", asked), std::string());
    CHECK_EQ(of("zoe", passed), std::string());
    CHECK_EQ(of("alice", chatted), std::string());
    // No group is open with this address, and no object has this hash.
    CHECK_EQ(wordsOf(alice, fake::person("zoe").address,
                     {fake::person("zoe").address, 0, bmc::Protocol::inventoryHash(asked)}),
             std::string());
    CHECK_EQ(wordsOf(alice, friends.address(), {fake::person("zoe").address, 0, "no hash"}),
             std::string());
}

// A request goes into the chan of a public group and to the coordinator of a private one. Sent the
// other way, none waits.
TEST(groups_request_elsewhere) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    square.draft.requests = friends.draft.requests = true;
    admit(square, {});
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    for (fake::Reader *reader : {&alice, &ben}) {
        join(*reader, square);
        join(*reader, friends);
        give(*reader,
             {square.tell("zoe", request("hi"), kAt), friends.say("zoe", request("hi"), kAt)}, kAt);
        for (const auto &address : {square.address(), friends.address()}) {
            CHECK(kept(*reader, address).empty());
            CHECK(droppedIn(*reader, address).empty());
        }
    }
    // What is passed on has its place in a private group. In a public one it is set aside.
    give(alice, {square.say("alice", asks("zoe", "hi", kAt + 5 * kDay), kAt)}, kAt);
    CHECK(kept(alice, square.address()).empty());
    CHECK(droppedIn(alice, square.address()) == list({"alice asks"}));
    // The right way round they are taken.
    give(alice, {square.say("yan", request("hi"), kAt), friends.tell("yan", request("hi"), kAt)},
         kAt);
    CHECK_EQ(waiting(alice, square.address()), std::string("yan"));
    CHECK_EQ(waiting(alice, friends.address()), std::string("yan"));
}

TEST(groups_request_closed) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    give(alice, {square.say("zoe", request("hi"), kAt)}, kAt);
    const auto close = [&](bool closed, int64_t published) {
        square.draft.closed = closed;
        give(alice, {square.state(published)}, published);
    };
    close(true, kCreated + 3 * kHour);
    CHECK_EQ(waiting(alice, square.address()), std::string());
    give(alice, {square.say("yan", request("hi"), kAt)}, kAt);
    CHECK_EQ(kept(alice, square.address()), std::string("zoe"));
    CHECK(droppedIn(alice, square.address()).empty());
    // Open again, the one who was there waits on.
    close(false, kCreated + 4 * kHour);
    CHECK_EQ(waiting(alice, square.address()), std::string("zoe"));
}

// Who has been let in since they asked does not wait again when they leave. With a new request they
// do.
TEST(groups_request_after_leaving) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {});
    const int64_t until = kAt + 7 * kDay, leaving = kAt + 2 * kHour;
    const auto asked = friends.tell("zoe", request("first"), kAt);
    const auto passed = friends.say("alice", asks("zoe", "first", until), kAt);
    const auto added = friends.say("alice", said(Cmd::Add, "zoe"), kAt + kHour);
    const auto left = friends.say("zoe", said(Cmd::Leave), leaving);
    // The owner's program has the request itself, that of ben what is passed on.
    for (const std::string name : {"alice", "ben"})
        for (const bool atOnce : {false, true}) {
            fake::Reader reader(bmc::test::tempDir(), name);
            join(reader, friends);
            const auto &first = name == "alice" ? asked : passed;
            if (atOnce) {
                give(reader, {first, added, left}, leaving);
            } else {
                give(reader, {first}, kAt);
                CHECK_EQ(words(reader, friends.address()), std::string("zoe: first"));
                give(reader, {added}, kAt + kHour);
                CHECK_EQ(waiting(reader, friends.address()), std::string());
                give(reader, {left}, leaving);
            }
            CHECK_EQ(reader.members(friends.address()), std::string("alice ben"));
            CHECK_EQ(waiting(reader, friends.address()), std::string());
            CHECK_EQ(kept(reader, friends.address()), std::string("zoe"));
            // A request of the very second in which they left is taken as answered, a later one
            // is not.
            const auto again = [&](const std::string &words, int64_t time) {
                return name == "alice"
                           ? friends.tell("zoe", request(words), time)
                           : friends.say("alice", asks("zoe", words, time + 7 * kDay), time);
            };
            give(reader, {again("then", leaving)}, leaving);
            CHECK_EQ(waiting(reader, friends.address()), std::string());
            give(reader, {again("again", leaving + 1)}, leaving + 1);
            CHECK_EQ(words(reader, friends.address()), std::string("zoe: again"));
        }
}

// Who has left and asks again still waits when a state that was made before its program had heard
// the `leave` comes after all of it, and the next one puts them out: the `leave` says when they
// went.
TEST(groups_request_state_from_before) {
    const int64_t leaving = kAt + 2 * kHour, asking = leaving + 1;
    for (const std::string name : {"alice", "ben"}) {
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        friends.draft.requests = true;
        admit(friends, {});
        fake::Reader reader(bmc::test::tempDir(), name);
        join(reader, friends);
        const auto again = [&](const std::string &about, const std::string &words, int64_t time) {
            return name == "alice"
                       ? friends.tell(about, request(words), time)
                       : friends.say("alice", asks(about, words, time + 7 * kDay), time);
        };
        give(reader,
             {friends.say("alice", said(Cmd::Add, "zoe"), kAt + kHour),
              friends.say("zoe", said(Cmd::Leave), leaving), again("zoe", "again", asking)},
             asking);
        CHECK_EQ(words(reader, friends.address()), std::string("zoe: again"));
        friends.letIn("zoe", kDayMade);
        give(reader, {friends.state(leaving + kHour)}, leaving + kHour);
        friends.putOut("zoe");
        for (const auto &seen : openGroup(reader, friends.address()).book.statements)
            friends.draft.list.applied.push_back(seen.statement.tag); // the `add` and the `leave`
        give(reader, {friends.state(leaving + 2 * kHour)}, leaving + 2 * kHour);
        CHECK_EQ(reader.members(friends.address()), std::string("alice ben"));
        CHECK_EQ(words(reader, friends.address()), std::string("zoe: again"));

        // yan has never been in a state of the group: the `remove` answers the request all the
        // same.
        give(reader,
             {again("yan", "me too", asking + kHour),
              friends.say("alice", said(Cmd::Remove, "yan"), asking + 3 * kHour)},
             asking + 3 * kHour);
        CHECK_EQ(waiting(reader, friends.address()), std::string("zoe"));
    }
}

// Who was a member and was put out before they asked waits like anybody else.
TEST(groups_request_former) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.requests = true;
    admit(friends, {"dave", "erin"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    give(alice, {friends.say("alice", said(Cmd::Remove, "dave"), kAt)}, kAt); // by a statement
    friends.putOut("erin");                                                   // and by a state
    give(alice, {friends.state(kAt + kHour)}, kAt + kHour);
    give(alice,
         {friends.tell("dave", request("me"), kAt + 2 * kHour),
          friends.tell("erin", request("and me"), kAt + 2 * kHour + 1)},
         kAt + 2 * kHour + 1);
    CHECK_EQ(words(alice, friends.address()), std::string("dave: me; erin: and me"));
}

TEST(groups_request_admin_dismissed) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.draft.requests = true;
    admit(square, {});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    join(ben, square);
    give(ben, {square.say("zoe", request("hi"), kAt)}, kAt);
    CHECK_EQ(waiting(ben, square.address()), std::string("zoe"));
    const auto next = [&](int64_t published) { give(ben, {square.state(published)}, published); };
    square.draft.list.admins.clear();
    next(kCreated + 3 * kHour);
    CHECK_EQ(waiting(ben, square.address()), std::string());
    give(ben, {square.say("yan", request("hi"), kAt + 1)}, kAt + 1);
    CHECK_EQ(waiting(ben, square.address()), std::string());
    square.draft.list.admins = {fake::person("ben").address};
    next(kCreated + 4 * kHour);
    CHECK_EQ(waiting(ben, square.address()), std::string("zoe yan"));
}

TEST(groups_request_restart) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    square.draft.requests = friends.draft.requests = true;
    admit(square, {});
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    join(alice, square);
    const auto yans = square.say("yan", request("yan here"), kAt + 1);
    give(alice, {square.say("zoe", request("zoe here"), kAt), yans}, kAt + 1);
    alice.client->groups().refuse(*alice.mailbox, square.address(), fake::person("yan").address);
    join(ben, friends);
    give(ben,
         {friends.say("alice", asks("xin", "xin here", kAt + 7 * kDay), kAt),
          friends.say("uma", chat("hi"), kAt)},
         kAt);
    const auto one = requestsOf(alice, square.address()).at(0);
    for (int times = 0; times < 2; ++times) {
        alice.restart();
        ben.restart();
        CHECK_EQ(words(alice, square.address()), std::string("zoe: zoe here"));
        CHECK_EQ(words(ben, friends.address()), std::string("xin: xin here"));
        CHECK_EQ(leaked(ben, friends.address(), kAt + kDay), 2);
        CHECK_EQ(kept(alice, square.address()), std::string("zoe yan"));
        // A copy of what was refused stays refused.
        give(alice, {another(yans, uint8_t(2 << times))}, kAt + 2);
        CHECK_EQ(waiting(alice, square.address()), std::string("zoe"));
    }
    // Without the keys and the lists there is nothing to tell.
    const Reopen reopenAlice{alice}, reopenBen{ben};
    alice.vault->lock();
    ben.vault->lock();
    CHECK(requestsOf(alice, square.address()).empty());
    CHECK_EQ(wordsOf(alice, square.address(), one), std::string());
    CHECK_EQ(leaked(ben, friends.address(), kAt + kDay), 0);
}

// A request that was sent to the coordinator of a private group is set aside while statements wait,
// as all else is, and read back with the coordinator's keys, also after a restart.
TEST(groups_request_set_aside) {
    for (const bool restarted : {false, true}) {
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        friends.draft.requests = true;
        friends.letIn("ben", kDayMade);
        friends.nextChan();
        fake::Reader alice(bmc::test::tempDir(), "alice");
        join(alice, friends);
        // ben is no admin yet, and says more than one slice takes.
        std::vector<bmc::Bytes> early;
        for (int i = 0; i < 300; ++i)
            early.push_back(friends.say("ben", fake::newcomer(i), kAt));
        give(alice, early, kAt);
        CHECK_EQ(droppedIn(alice, friends.address()).size(), size_t(300));
        friends.draft.list.admins = {fake::person("ben").address};
        alice.get(friends.state(kAt + kHour), kAt + kHour);
        alice.get(friends.tell("zoe", request("let me in"), kAt + 2 * kHour), kAt + 2 * kHour);
        settleOnce(alice);
        const auto set = droppedIn(alice, friends.address());
        CHECK_EQ(set.size(), size_t(45)); // the statements that are left, and the request
        CHECK_EQ(std::count(set.begin(), set.end(), "zoe request"), 1);
        CHECK_EQ(waiting(alice, friends.address()), std::string());
        if (restarted)
            alice.restart();
        alice.readAll(kNow);
        CHECK(droppedIn(alice, friends.address()).empty());
        CHECK_EQ(words(alice, friends.address()), std::string("zoe: let me in"));
    }
}

// A request that the node has before the state that gives the key is found when the state comes.
TEST(groups_request_before_state) {
    for (const bool atOnce : {false, true})
        for (const Kind kind : {Kind::Public, Kind::Private}) {
            const bool isPublic = kind == Kind::Public;
            fake::HandmadeGroup group("alice", isPublic ? "Square" : "Friends", kind, kCreated);
            group.draft.requests = true;
            admit(group, {});
            fake::Reader alice(bmc::test::tempDir(), "alice");
            CHECK(opens(alice, group, true));
            const auto asked = isPublic ? group.say("zoe", request("early"), kAt)
                                        : group.tell("zoe", request("early"), kAt);
            const auto state = group.state(kCreated + kHour);
            if (atOnce) {
                give(alice, {asked, state}, kAt);
            } else {
                give(alice, {asked}, kAt);
                CHECK_EQ(waiting(alice, group.address()), std::string());
                give(alice, {state}, kAt);
            }
            CHECK_EQ(words(alice, group.address()), std::string("zoe: early"));
        }
}

TEST(groups_leaked) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {"carol"});
    // zoe writes into the chan of a private group, the key of which zoe has no business to hold.
    const auto hello = friends.say("zoe", chat("hello"), kAt);
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    CHECK_EQ(leaked(alice, friends.address(), kNow), 0);
    give(alice, {hello}, kAt);
    CHECK_EQ(leaked(alice, friends.address(), kAt), 0);
    CHECK_EQ(leaked(alice, friends.address(), kAt + kDay - 1), 0);
    CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 2);
    // Let in meanwhile.
    give(alice, {friends.say("alice", said(Cmd::Add, "zoe"), kAt + kHour)}, kAt + kHour);
    CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 0);
}

// Who has or had the key by right is no outsider, whatever of theirs was set aside.
TEST(groups_leaked_whom_it_leaves_out) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    friends.draft.list.limits.add = 0; // what an admin adds waits for the owner
    admit(friends, {"carol", "dave"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    give(alice,
         {// carol is a member: an add of carol's is not for carol to say, so it is set aside.
          friends.say("carol", said(Cmd::Add, "yan"), kAt),
          // dave was a member under this number.
          friends.say("alice", said(Cmd::Remove, "dave"), kAt),
          friends.say("dave", chat("still here"), kAt + 1),
          // ben let xin in, which waits, and gave xin the key.
          friends.say("ben", said(Cmd::Add, "xin"), kAt), friends.say("xin", chat("hi"), kAt + 1)},
         kAt + 1);
    CHECK(droppedIn(alice, friends.address()) == list({"carol add", "dave chat", "xin chat"}));
    CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kDay), 0);
    // What somebody says about themselves lets nobody in.
    give(alice, {friends.say("zoe", said(Cmd::Add, "zoe"), kAt)}, kAt);
    CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 2);
}

// Who is on the list is no outsider, also with an `add` that came from an earlier chan and no state
// with them yet.
TEST(groups_leaked_on_the_list) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    friends.nextChan();
    give(alice, {friends.state(kAt)}, kAt);
    // ben has not seen the new state yet, and adds yan in the old chan.
    give(alice,
         {friends.sayIn(2, "ben", said(Cmd::Add, "yan"), kAt + kHour),
          friends.say("yan", said(Cmd::Add, "zoe"), kAt + 2 * kHour)}, // not for yan to say
         kAt + 2 * kHour);
    CHECK_EQ(alice.members(friends.address()), std::string("alice ben yan"));
    CHECK(droppedIn(alice, friends.address()) == list({"yan add"}));
    CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kDay), 0);
}

// Who was added from an earlier chan, or was a member under an earlier number only, has no business
// with the key of this one.
TEST(groups_leaked_after_the_change) {
    for (const char *who : {"yan", "erin", "zoe"}) {
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        friends.draft.list.limits.add = 0;
        admit(friends, {"erin"});
        fake::Reader alice(bmc::test::tempDir(), "alice");
        join(alice, friends);
        give(alice,
             {friends.say("ben", said(Cmd::Add, "yan"), kAt),
              friends.say("zoe", chat("in the old chan"), kAt)},
             kAt);
        CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 2);
        // The next number, without erin. What came into the chan before is a thing of the past.
        friends.putOut("erin");
        friends.nextChan();
        give(alice, {friends.state(kAt + kHour)}, kAt + kHour);
        CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 0);
        give(alice, {friends.say(who, chat("in the new one"), kAt + 2 * kHour)}, kAt + 2 * kHour);
        CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kHour + kDay), 3);
    }
}

// A group that is made anew with the same title has the same coordinator, and its numbers begin at
// 1 again: who was in the old one under a number has no key of the chan with that number now.
TEST(groups_leaked_made_anew) {
    for (const bool wasInIt : {false, true}) {
        fake::HandmadeGroup before("alice", "Friends", Kind::Private, kCreated - 20 * kDay);
        fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
        before.letIn("ben", kDayMade - 20);
        if (wasInIt)
            before.letIn("dave", kDayMade - 20);
        friends.letIn("ben", kDayMade);
        fake::Reader alice(bmc::test::tempDir(), "alice");
        CHECK(opensAt(alice, friends, kCreated - 20 * kDay));
        give(alice, {before.state(kCreated - 19 * kDay)}, kCreated - 19 * kDay);
        give(alice, {friends.state(kCreated + kHour)}, kCreated + kHour);
        give(alice, {friends.say("dave", chat("I have the key"), kAt)}, kAt);
        CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 1);
    }
}

// The first message of a day ago counts, however new the others are.
TEST(groups_leaked_yesterday) {
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, friends);
    give(alice, {friends.say("zoe", chat("yesterday"), kAt)}, kAt);
    give(alice, {friends.say("zoe", chat("today"), kAt + kDay - 60)}, kAt + kDay - 60);
    CHECK_EQ(leaked(alice, friends.address(), kAt + kDay), 2);
}

TEST(groups_leaked_not_there) {
    fake::HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    fake::HandmadeGroup friends("alice", "Friends", Kind::Private, kCreated);
    admit(square, {});
    admit(friends, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    join(alice, square);
    join(alice, friends);
    // In a public group anybody has the key. What a stranger sends the coordinator is not in the
    // chan.
    give(alice, {square.say("zoe", chat("hi"), kAt), friends.tell("zoe", said(Cmd::Leave), kAt)},
         kAt);
    CHECK(droppedIn(alice, square.address()) == list({"zoe chat"}));
    CHECK(droppedIn(alice, friends.address()) == list({"zoe leave"}));
    CHECK_EQ(leaked(alice, square.address(), kAt + 2 * kDay), 0);
    CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kDay), 0);
    // In a closed group nobody writes, whatever was set aside before.
    give(alice, {friends.say("zoe", chat("hi"), kAt)}, kAt);
    CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kDay), 2);
    friends.draft.closed = true;
    give(alice, {friends.state(kCreated + 3 * kHour)}, kCreated + 3 * kHour);
    CHECK_EQ(leaked(alice, friends.address(), kAt + 2 * kDay), 0);
    // No group is open with this address.
    CHECK_EQ(leaked(alice, fake::person("zoe").address, kAt + 2 * kDay), 0);
}

// --- somebody asks to get in, and is let in ---

namespace {
// The code that a call refuses with; the code 0 when it does what it is asked.
template <class Call> Code refused(Call call) {
    try {
        call();
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
// Somebody who has the address of a group: their program shows groups and has read its state.
void finds(fake::Reader &reader, const fake::HandmadeGroup &group, const bmc::Bytes &state) {
    reader.takeLetters();
    reader.get(state, kCreated + kHour);
    CHECK(opens(reader, group));
    reader.read(kNow);
}
// The same, and they take part: the owner's program, or an admin's. The owner's other computers
// know of the group, so that no `owner` message stands among what these tests look at.
void takesPart(fake::Reader &reader, const fake::HandmadeGroup &group, const bmc::Bytes &state) {
    reader.takeLetters();
    CHECK(opensAt(reader, group, kNow));
    bmc::GroupStore(*reader.mailbox).setOwnerHeard(group.address(), kNow);
    reader.get(state, kCreated + kHour);
    reader.read(kNow);
}
// A group with requests on and history, so that who is let in gets a key, with these admins.
fake::HandmadeGroup welcoming(Kind kind, std::initializer_list<const char *> admins) {
    fake::HandmadeGroup group("alice", kind == Kind::Private ? "Friends" : "Square", kind,
                              kCreated);
    group.draft.requests = true;
    group.draft.list.history = kind == Kind::Private;
    for (const char *name : admins) {
        group.letIn(name, kDayMade);
        group.draft.list.admins.push_back(fake::person(name).address);
    }
    group.nextChan();
    return group;
}
int64_t asksAs(fake::Reader &reader, const fake::HandmadeGroup &group, const std::string &me,
               const std::string &words = "Let me in", int64_t now = kNow) {
    return reader.client->groups().ask(*reader.mailbox, *reader.vault, group.address(), me, words,
                                       now * 1000);
}
int64_t asksToJoin(fake::Reader &reader, const fake::HandmadeGroup &group,
                   const std::string &words = "Let me in", int64_t now = kNow) {
    return asksAs(reader, group, reader.me, words, now);
}
Code askRefusal(fake::Reader &reader, const fake::HandmadeGroup &group,
                const std::string &words = "Let me in") {
    return refused([&] { asksToJoin(reader, group, words); });
}
void allows(fake::Reader &reader, const fake::HandmadeGroup &group, const std::string &name,
            int64_t now = kNow) {
    reader.client->groups().allow(reader.client->cache(), *reader.mailbox, *reader.vault,
                                  group.address(), fake::person(name).address, now * 1000);
}
int64_t askedAgain(fake::Reader &reader, int64_t row, int64_t now) {
    return reader.client->groups().again(*reader.mailbox, *reader.vault, row, now * 1000);
}
void refuses(fake::Reader &reader, const fake::HandmadeGroup &group, const std::string &name) {
    reader.client->groups().refuse(*reader.mailbox, group.address(), fake::person(name).address);
}
// Turns of a program that is online and has not caught up with the network.
void turnsBehind(fake::Reader &reader) {
    for (int i = 0; i < 20; ++i)
        reader.client->step(kNow, true, false);
}
// The `asks` that the node has in the chan of the group: whom each is about.
std::vector<std::string> asksIn(fake::Reader &reader, fake::HandmadeGroup &group) {
    std::vector<std::string> found;
    for (const auto &object : fake::arrived(reader))
        if (const auto read = bmc::Wire::decodeMessage(object, group.chan(group.draft.number)))
            if (const auto said = bmc::group::readMessage(read->message.body);
                said && said->cmd == Cmd::Asks)
                found.push_back(fake::nameOf(said->address));
    return found;
}
std::string keyLetters(fake::Reader &reader, const fake::HandmadeGroup &group) {
    std::string all;
    for (const auto &letter : bmc::GroupStore(*reader.mailbox).letters(group.address()))
        if (letter.what == bmc::GroupStore::Letter::What::Key)
            all += (all.empty() ? "" : " ") + fake::nameOf(letter.to) + ":" + letter.state;
    return all;
}
// Another identity in the vault of a reader for as long as this lives.
struct Another {
    fake::Reader &reader;
    const std::string address;
    Another(fake::Reader &reader, const std::string &name)
        : reader(reader), address(fake::person(name).address) {
        reader.vault->addIdentity(fake::person(name));
    }
    ~Another() {
        reader.vault->deleteIdentity(address);
    }
};
} // namespace

// erin opens the address of a private group and asks. Her request goes to the coordinator while she
// has not caught up, and nobody else can open it. alice sees her and her words and lets her in:
// erin gets the key and is in, and the row is gone.
TEST(groups_asking_private) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), erin(bmc::test::tempDir(), "erin");
    takesPart(alice, friends, first);
    finds(erin, friends, first);
    CHECK(!openGroup(erin, friends.address()).state);

    asksToJoin(erin, friends);
    CHECK_EQ(openGroup(erin, friends.address()).me, erin.me);
    CHECK(rowAt(erin, rowsOf(erin, friends.address()).at(0).row).kind == Kind::Private);
    turnsBehind(erin);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    const auto sent = spooled(erin);
    CHECK_EQ(sent.size(), size_t(1));
    CHECK(opensWith(friends.coordinator, sent.at(0)));
    CHECK(!opensWith(fake::person("alice"), sent.at(0)));
    CHECK(!opensWith(friends.chan(friends.draft.number), sent.at(0)));
    CHECK_EQ(opened(friends.coordinator, sent.at(0)).words, std::string("Let me in"));

    pass({&erin, &alice}, kNow);
    alice.readAll(kNow);
    CHECK_EQ(words(alice, friends.address()), std::string("erin: Let me in"));
    allows(alice, friends, "erin");
    CHECK_EQ(waiting(alice, friends.address()), std::string());
    CHECK_EQ(outbox(alice, friends.address()).substr(0, 3), std::string("add"));
    goOn({&alice, &erin}, kNow);
    CHECK_EQ(keyLetters(alice, friends), std::string("erin:acknowledged"));
    CHECK_EQ(erin.members(friends.address()), std::string("alice erin"));
    CHECK_EQ(outbox(erin, friends.address()), std::string());
    CHECK_EQ(lettersIn(erin, "Inbox"), 0);
}

// A request of a public group goes into its chan once the program has caught up. The owner and the
// admins see it, and two of them may let erin in at once: she is one member.
TEST(groups_asking_public) {
    const EasyWork easy;
    auto square = welcoming(Kind::Public, {"ben"});
    const auto first = square.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        erin(bmc::test::tempDir(), "erin");
    takesPart(alice, square, first);
    takesPart(ben, square, first);
    finds(erin, square, first);
    asksToJoin(erin, square);
    turnsBehind(erin);
    CHECK_EQ(outbox(erin, square.address()), std::string("request waits network"));
    CHECK(spooled(erin).empty());
    handOut(erin, kNow);
    const auto sent = spooled(erin);
    CHECK_EQ(sent.size(), size_t(1));
    CHECK(opensWith(square.chan(square.draft.number), sent.at(0)));
    pass({&erin, &alice, &ben}, kNow);
    for (fake::Reader *one : {&alice, &ben}) {
        one->readAll(kNow);
        CHECK_EQ(words(*one, square.address()), std::string("erin: Let me in"));
    }
    allows(ben, square, "erin");
    allows(alice, square, "erin");
    goOn({&alice, &ben, &erin}, kNow);
    for (fake::Reader *one : {&alice, &ben, &erin})
        CHECK_EQ(one->members(square.address()), std::string("alice ben erin"));
    CHECK_EQ(outbox(erin, square.address()), std::string());
    CHECK_EQ(waiting(alice, square.address()), std::string());
}

TEST(groups_asking_refused) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader erin(bmc::test::tempDir(), "erin");
    erin.takeLetters();
    // Not open here, then open with no state.
    CHECK_EQ(askRefusal(erin, friends), Code::State);
    CHECK(opens(erin, friends));
    CHECK_EQ(askRefusal(erin, friends), Code::State);
    erin.get(first, kCreated + kHour);
    erin.read(kNow);
    // Words that no program takes: none, blank, too long, and no UTF-8.
    for (const std::string &bad :
         {std::string(), std::string(" \n\t"), std::string(501, 'a'), std::string("\xff\xfe")})
        CHECK_EQ(askRefusal(erin, friends, bad), Code::Argument);
    // An identity that the vault does not have, and a chan.
    CHECK_EQ(refused([&] { asksAs(erin, friends, fake::person("dave").address); }), Code::Argument);
    const std::string chan = erin.vault->addChannel("the chan of the asking test", "", "");
    CHECK_EQ(refused([&] { asksAs(erin, friends, chan); }), Code::Argument);
    erin.vault->deleteIdentity(chan);
    CHECK(rowsOf(erin, friends.address()).empty());
    CHECK(openGroup(erin, friends.address()).me.empty());

    // 500 code points go, however many bytes they are.
    std::string long500;
    for (int i = 0; i < 500; ++i)
        long500 += "\xc3\xa9";
    const int64_t row = asksToJoin(erin, friends, long500);
    {
        const Another second(erin, "erin2");
        // While one waits, is in work or is out, there is no second, from either identity.
        const auto none = [&] {
            CHECK_EQ(askRefusal(erin, friends), Code::State);
            CHECK_EQ(refused([&] { asksAs(erin, friends, second.address); }), Code::State);
        };
        // It waits until what the scan has passed is read again with her key.
        tick(erin, kNow);
        CHECK_EQ(outbox(erin, friends.address()), std::string("request waits network"));
        none();
        scanned(erin, kNow);
        tick(erin, kNow);
        CHECK_EQ(outbox(erin, friends.address()), std::string("request works"));
        none();
        // One that has not gone out can be taken back.
        CHECK(cancel(erin, row));
        CHECK(rowsOf(erin, friends.address()).empty());
        CHECK(groupJobs(erin).empty());
        const int64_t next = asksToJoin(erin, friends);
        handOut(erin, kNow);
        CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
        none();
        CHECK(!cancel(erin, next));
        // The identity that asked is gone from the vault: the other one may ask.
        const fake::Without gone(erin, "erin");
        asksAs(erin, friends, second.address);
        tick(erin, kNow);
        CHECK_EQ(outbox(erin, friends.address()), std::string("request waits network"));
        CHECK_EQ(openGroup(erin, friends.address()).me, second.address);
    }

    // A group that takes no requests, a closed one, and one that the identity is in.
    const auto refusal = [](fake::HandmadeGroup &group, const std::string &me) {
        fake::Reader reader(bmc::test::tempDir(), "erin");
        reader.takeLetters();
        CHECK(reader.client->groups().open(*reader.mailbox, group.address(), me, kNow));
        reader.get(group.state(kCreated + kHour), kCreated + kHour);
        reader.read(kNow);
        return askRefusal(reader, group);
    };
    auto quiet = welcoming(Kind::Private, {});
    quiet.draft.requests = false;
    CHECK_EQ(refusal(quiet, ""), Code::State);
    auto over = welcoming(Kind::Public, {});
    over.draft.closed = true;
    CHECK_EQ(refusal(over, ""), Code::State);
    auto mine = welcoming(Kind::Private, {});
    mine.letIn("erin", kDayMade);
    mine.nextChan();
    CHECK_EQ(refusal(mine, erin.me), Code::State);
    // Another identity of the vault is on the list.
    const Another third(erin, "erin3");
    auto theirs = welcoming(Kind::Private, {});
    theirs.letIn("erin3", kDayMade);
    theirs.nextChan();
    CHECK_EQ(refusal(theirs, third.address), Code::State);
}

// erin is on the list, on a new computer: she asks before the state was read with her key. The
// group opens, and nothing goes out.
TEST(groups_asking_member) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    friends.letIn("erin", kDayMade);
    friends.nextChan();
    const auto first = friends.state(kCreated + kHour);
    fake::Reader erin(bmc::test::tempDir(), "erin");
    finds(erin, friends, first);
    CHECK(!openGroup(erin, friends.address()).state);
    asksToJoin(erin, friends);
    goOn({&erin}, kNow);
    CHECK_EQ(erin.members(friends.address()), std::string("alice erin"));
    CHECK(rowsOf(erin, friends.address()).empty());
    CHECK(spooled(erin).empty()); // nothing was said to anybody
    CHECK(arrived(erin).empty());
}

// After 7 days there is no answer. Asked again, a new request goes with the same words.
TEST(groups_asking_no_answer) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    fake::Reader erin(bmc::test::tempDir(), "erin");
    finds(erin, friends, friends.state(kCreated + kHour));
    const int64_t row = asksToJoin(erin, friends);
    turnsBehind(erin);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    CHECK_EQ(askedAgain(erin, row, kNow), 0); // it has not failed
    tick(erin, kNow + 7 * kDay - 1);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    tick(erin, kNow + 7 * kDay);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request failed noanswer"));
    CHECK(spooled(erin).empty());
    const int64_t next = askedAgain(erin, row, kNow + 7 * kDay);
    CHECK(next > row);
    CHECK_EQ(rowsOf(erin, friends.address()).size(), size_t(1));
    handOut(erin, kNow + 7 * kDay);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    CHECK_EQ(opened(friends.coordinator, spooled(erin).at(0)).words, std::string("Let me in"));
}

// The group changes while a request waits for its answer, or has not gone out yet.
TEST(groups_asking_switch) {
    const EasyWork easy;
    const auto after = [](bool out, auto change) {
        auto friends = welcoming(Kind::Private, {});
        fake::Reader erin(bmc::test::tempDir(), "erin");
        finds(erin, friends, friends.state(kCreated + kHour));
        asksToJoin(erin, friends);
        if (out)
            turnsBehind(erin);
        change(friends.draft);
        erin.get(friends.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
        turnsBehind(erin);
        handOut(erin, kNow);
        CHECK(spooled(erin).empty());
        return outbox(erin, friends.address());
    };
    for (const bool out : {false, true}) {
        CHECK_EQ(after(out,
                       [](bmc::group::State &draft) {
                           draft.list.kind = Kind::Public;
                           draft.list.history = false;
                           draft.chan.reset();
                       }),
                 std::string("request failed public"));
        CHECK_EQ(after(out, [](bmc::group::State &draft) { draft.requests = false; }),
                 std::string("request failed gone"));
        CHECK_EQ(after(out, [](bmc::group::State &draft) { draft.closed = true; }),
                 std::string("request failed closed"));
    }
}

// ben and carol are admins: alice passes erin's request on once, with her words and her `until`.
// ben lets erin in while alice is off: erin gets the key from ben and is in.
TEST(groups_asking_passed_on) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben", "carol"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        carol(bmc::test::tempDir(), "carol"), erin(bmc::test::tempDir(), "erin");
    for (fake::Reader *one : {&alice, &ben, &carol})
        takesPart(*one, friends, first);
    finds(erin, friends, first);
    asksToJoin(erin, friends);
    goOn({&alice, &ben, &carol, &erin}, kNow);
    CHECK(asksIn(ben, friends) == std::vector<std::string>{"erin"});
    CHECK_EQ(outbox(alice, friends.address()), std::string());
    for (fake::Reader *one : {&ben, &carol}) {
        CHECK_EQ(words(*one, friends.address()), std::string("erin: Let me in"));
        CHECK_EQ(requestsOf(*one, friends.address()).at(0).until,
                 requestsOf(alice, friends.address()).at(0).until);
    }
    allows(ben, friends, "erin");
    goOn({&ben, &carol, &erin}, kNow);
    CHECK_EQ(keyLetters(ben, friends), std::string("erin:acknowledged"));
    CHECK_EQ(erin.members(friends.address()), std::string("alice ben carol erin"));
    CHECK_EQ(outbox(erin, friends.address()), std::string());
    CHECK_EQ(waiting(carol, friends.address()), std::string());
}

// 25 ask on one day: 20 are passed on, and the other 5 the next day. An owner without admins
// passes nothing on, and nobody does in a public group.
TEST(groups_asking_twenty) {
    const EasyWork easy;
    const auto passed = [](fake::HandmadeGroup &group, fake::Reader &alice) {
        takesPart(alice, group, group.state(kCreated + kHour));
        std::vector<bmc::Bytes> many;
        for (int i = 0; i < 25; ++i)
            many.push_back(group.send(stranger(i),
                                      group.draft.list.kind == Kind::Private
                                          ? group.coordinator
                                          : group.chan(group.draft.number),
                                      request("Let me in"), kNow - kHour));
        give(alice, many, kNow);
        CHECK_EQ(requestsOf(alice, group.address()).size(), size_t(25));
        goOn({&alice}, kNow);
    };
    {
        auto friends = welcoming(Kind::Private, {"ben"});
        fake::Reader alice(bmc::test::tempDir(), "alice");
        passed(friends, alice);
        CHECK_EQ(asksIn(alice, friends).size(), size_t(20));
        goOn({&alice}, kNow + kDay - 1); // the same day still
        CHECK_EQ(asksIn(alice, friends).size(), size_t(20));
        goOn({&alice}, kNow + kDay);
        const auto all = asksIn(alice, friends);
        CHECK_EQ(all.size(), size_t(25));
        CHECK_EQ(std::set<std::string>(all.begin(), all.end()).size(), size_t(25));
    }
    for (const Kind kind : {Kind::Private, Kind::Public}) {
        auto group = welcoming(kind, {});
        if (kind == Kind::Public) // an admin there is not enough
            group = welcoming(kind, {"ben"});
        fake::Reader alice(bmc::test::tempDir(), "alice");
        passed(group, alice);
        CHECK(rowsOf(alice, group.address()).empty());
        CHECK(arrived(alice).size() == 25);
    }
}

// erin asks every hour, each time with a later end: one `asks` until the first request has run out.
TEST(groups_asking_again) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    for (int hour = 0; hour < 7 * 24; ++hour) {
        const int64_t now = kNow + hour * kHour;
        alice.get(friends.tell("erin", request("Let me in"), now), now);
        goOn({&alice}, now);
    }
    CHECK_EQ(asksIn(alice, friends).size(), size_t(1));
    goOn({&alice}, kNow + 7 * kDay);
    CHECK_EQ(asksIn(alice, friends).size(), size_t(2));
}

// Both computers of alice's have the request before either hears the other: two `asks` at the most,
// and no third one in the days after.
TEST(groups_asking_two) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader one(bmc::test::tempDir(), "alice"), two(bmc::test::tempDir(), "alice");
    const auto asked = friends.tell("erin", request("Let me in"), kNow);
    for (fake::Reader *computer : {&one, &two}) {
        takesPart(*computer, friends, first);
        give(*computer, {asked}, kNow);
        handOut(*computer, kNow);
    }
    goOn({&one, &two}, kNow);
    CHECK_EQ(asksIn(one, friends).size(), size_t(2));
    for (int day = 1; day < 7; ++day)
        goOn({&one, &two}, kNow + day * kDay - 1);
    CHECK_EQ(asksIn(one, friends).size(), size_t(2));
    for (fake::Reader *computer : {&one, &two})
        CHECK_EQ(outbox(*computer, friends.address()), std::string());
}

// An `asks` that never comes back: another one after an hour. Refused in between: none.
TEST(groups_asking_lost) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    give(alice, {friends.tell("erin", request("Let me in"), kNow)}, kNow);
    handOut(alice, kNow);
    CHECK_EQ(outbox(alice, friends.address()), std::string("asks out"));
    const int64_t row = rowsOf(alice, friends.address()).at(0).row;
    handOut(alice, kNow + kHour - 1);
    CHECK_EQ(rowsOf(alice, friends.address()).at(0).row, row);
    handOut(alice, kNow + kHour);
    CHECK_EQ(outbox(alice, friends.address()), std::string("asks out"));
    CHECK(rowsOf(alice, friends.address()).at(0).row > row);
    CHECK_EQ(spooled(alice).size(), size_t(1));
    refuses(alice, friends, "erin");
    handOut(alice, kNow + 2 * kHour);
    CHECK(rowsOf(alice, friends.address()).empty());
    CHECK(spooled(alice).empty());
}

// A request that ends in 2 days: its `asks` says so, and after that day nobody waits anywhere,
// although the `asks` is still on the network.
TEST(groups_asking_ends) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    takesPart(alice, friends, first);
    takesPart(ben, friends, first);
    give(alice, {friends.tell("erin", request("Let me in"), kNow - 5 * kDay)}, kNow);
    goOn({&alice, &ben}, kNow);
    CHECK_EQ(requestsOf(ben, friends.address()).at(0).until, kNow + 2 * kDay);
    goOn({&alice, &ben}, kNow + 2 * kDay);
    for (fake::Reader *one : {&alice, &ben})
        CHECK_EQ(waiting(*one, friends.address(), kNow + 2 * kDay), std::string());
    CHECK_EQ(asksIn(ben, friends).size(), size_t(1));
}

// allow() for who does not wait any more, whose words the node has no more, or who is banned by
// now: State, and nothing changes. Beyond ben's limit the add waits for alice.
TEST(groups_asking_late) {
    const EasyWork easy;
    auto square = welcoming(Kind::Public, {"ben"});
    square.draft.list.limits.add = 1;
    fake::Reader ben(bmc::test::tempDir(), "ben");
    takesPart(ben, square, square.state(kCreated + kHour));
    give(ben,
         {square.say("erin", request("me"), kNow - 2),
          square.say("yan", request("me too"), kNow - 1),
          square.say("zoe", request("and me"), kNow)},
         kNow);
    CHECK_EQ(waiting(ben, square.address()), std::string("erin yan zoe"));
    const auto same = [&](const std::string &name, int64_t now) {
        const auto before = fake::standing(ben);
        CHECK_EQ(refused([&] { allows(ben, square, name, now); }), Code::State);
        CHECK_EQ(fake::standing(ben), before);
        CHECK(rowsOf(ben, square.address()).empty());
    };
    same("carol", kNow); // never asked
    refuses(ben, square, "zoe");
    same("zoe", kNow);
    same("erin", kNow + 7 * kDay); // it has run out
    bmc::GroupStore(*ben.mailbox)
        .addRequest(square.address(),
                    {fake::person("dave").address, std::string(64, '0'), kNow + kDay});
    CHECK_EQ(waiting(ben, square.address()), std::string("dave erin yan"));
    same("dave", kNow); // the node has no words of his
    give(ben, {square.say("alice", said(Cmd::Ban, "yan"), kNow)}, kNow);
    same("yan", kNow);

    // One add is what ben may say on a day: the next one waits for alice.
    give(ben,
         {square.say("yvonne", request("us too"), kNow),
          square.say("victor", request("and us"), kNow)},
         kNow);
    allows(ben, square, "yvonne");
    allows(ben, square, "victor");
    CHECK_EQ(ben.members(square.address()), std::string("alice ben yvonne"));
    CHECK_EQ(waiting(ben, square.address()), std::string("dave erin"));
    CHECK_EQ(rowsOf(ben, square.address()).size(), size_t(2));
}

// Stopped after every step: erin's one request, one `asks` and one add.
TEST(groups_asking_stopped) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), erin(bmc::test::tempDir(), "erin");
    takesPart(alice, friends, first);
    finds(erin, friends, first);
    const auto stop = [](fake::Reader &reader, const std::string &at, auto step) {
        fake::damage(reader, "CREATE TRIGGER stop_here " + at +
                                 " BEGIN SELECT RAISE(ABORT,'stopped'); END");
        CHECK_THROWS(step());
        fake::damage(reader, "DROP TRIGGER stop_here");
        reader.restart();
    };
    // Asking is one commit: the identity takes part with its row, or not at all.
    for (const std::string at : {"BEFORE UPDATE ON group_list", "BEFORE INSERT ON group_outbox"}) {
        stop(erin, at, [&] { asksToJoin(erin, friends); });
        CHECK(rowsOf(erin, friends.address()).empty());
        CHECK(openGroup(erin, friends.address()).me.empty());
    }
    asksToJoin(erin, friends);
    erin.restart();
    scanned(erin, kNow);
    stop(erin, "BEFORE INSERT ON network_jobs", [&] { tick(erin, kNow); });
    tick(erin, kNow);
    stop(erin, "BEFORE UPDATE ON group_outbox", [&] {
        for (int i = 0; i < 5; ++i)
            deliver(erin, kNow);
    });
    handOut(erin, kNow);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    pass({&erin, &alice}, kNow);

    // alice passes it on once, however often she is stopped.
    scanned(alice, kNow);
    for (const std::string at :
         {"BEFORE INSERT ON group_outbox", "BEFORE INSERT ON group_asks_made",
          "BEFORE INSERT ON network_jobs"}) {
        stop(alice, at, [&] { tick(alice, kNow); });
        CHECK(rowsOf(alice, friends.address()).empty());
    }
    goOn({&alice}, kNow);
    CHECK(asksIn(alice, friends) == std::vector<std::string>{"erin"});

    // The add and the mark on the request are one commit.
    for (const std::string at :
         {"BEFORE INSERT ON group_outbox", "BEFORE UPDATE ON group_requests"}) {
        stop(alice, at, [&] { allows(alice, friends, "erin"); });
        CHECK(rowsOf(alice, friends.address()).empty());
        CHECK_EQ(waiting(alice, friends.address()), std::string("erin"));
    }
    allows(alice, friends, "erin");
    alice.restart();
    for (int round = 0; round < 5; ++round) {
        goOn({&alice, &erin}, kNow);
        alice.restart();
        erin.restart();
    }
    CHECK_EQ(erin.members(friends.address()), std::string("alice ben erin"));
    CHECK_EQ(outbox(erin, friends.address()), std::string());
    CHECK(asksIn(alice, friends) == std::vector<std::string>{"erin"});
    int adds = 0;
    for (const auto &seen : statementsOf(alice, friends.address()))
        adds += seen.statement.act == Cmd::Add;
    CHECK_EQ(adds, 1);
}

// Nothing goes into the chan of a group that has been silent for 28 days: no `asks` is made until a
// newer state has come.
TEST(groups_asking_silent) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    const int64_t late = kCreated + 40 * kDay;
    alice.get(friends.tell("erin", request("Let me in"), late), late);
    alice.readAll(late);
    goOn({&alice}, late);
    CHECK_EQ(waiting(alice, friends.address(), late), std::string("erin"));
    CHECK_EQ(outbox(alice, friends.address()), std::string("question out"));
    CHECK(asksIn(alice, friends).empty());
    alice.get(friends.state(late), late);
    alice.readAll(late);
    goOn({&alice}, late);
    CHECK(asksIn(alice, friends) == std::vector<std::string>{"erin"});
}

// The identity that has asked is gone from the vault, and the user joins with another one: what the
// gone one asked is no request of the new one.
TEST(groups_asking_gone) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    fake::Reader erin(bmc::test::tempDir(), "erin");
    finds(erin, friends, friends.state(kCreated + kHour));
    asksToJoin(erin, friends);
    turnsBehind(erin);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request out"));
    const Another second(erin, "erin2");
    const fake::Without gone(erin, "erin");
    bmc::group::Invite line;
    line.group = friends.address();
    line.title = friends.draft.title;
    line.kind = friends.draft.list.kind;
    line.token.assign(16, 7);
    erin.get(fake::mail(bmc::Wire::publicIdentity(fake::person("erin2")), "Friends",
                        bmc::group::writeInvite(line)),
             kNow);
    scanned(erin, kNow);
    const auto invitations = erin.client->groups().invitations(*erin.mailbox, *erin.vault);
    CHECK_EQ(invitations.size(), size_t(1));
    erin.client->groups().join(*erin.mailbox, *erin.vault, invitations.at(0), kNow * 1000);
    CHECK_EQ(outbox(erin, friends.address()), std::string());
}

// The owner refuses while the `asks` is in work: it does not go.
TEST(groups_asking_refusing) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    give(alice, {friends.tell("erin", request("Let me in"), kNow)}, kNow);
    tick(alice, kNow);
    CHECK_EQ(outbox(alice, friends.address()), std::string("asks works"));
    refuses(alice, friends, "erin");
    handOut(alice, kNow);
    CHECK(rowsOf(alice, friends.address()).empty());
    CHECK(groupJobs(alice).empty());
    CHECK(spooled(alice).empty());
}

// A request to the coordinator waits for the passes of its group and for nothing else: it goes as
// soon as they are through, also while the program has not caught up with the network.
TEST(groups_asking_passes) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    fake::Reader erin(bmc::test::tempDir(), "erin");
    finds(erin, friends, friends.state(kCreated + kHour));
    asksToJoin(erin, friends);
    const auto behind = [&] {
        erin.client->groups().tick(erin.client->cache(), *erin.mailbox, *erin.vault, kNow, false);
    };
    behind();
    CHECK_EQ(outbox(erin, friends.address()), std::string("request waits network"));
    scanned(erin, kNow);
    behind();
    CHECK_EQ(outbox(erin, friends.address()), std::string("request works"));
}

// An `asks` says nothing about the work that its person wants, so no key is saved by it. One that
// the node has already is found all the same, so that the `key` does not wait for them.
TEST(groups_asking_kept_key) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader ben(bmc::test::tempDir(), "ben");
    takesPart(ben, friends, friends.state(kCreated + kHour));
    const auto erin = fake::person("erin").address;
    // erin's key came long ago, when nothing of ben's wanted it.
    ben.get(bmc::Wire::encodePubkey(fake::person("erin"), kNow + 28 * kDay), kNow);
    give(ben, {friends.say("alice", asks("erin", "Let me in", kNow + 7 * kDay), kNow)}, kNow);
    CHECK(!ben.mailbox->publicKey(erin, kNow));
    allows(ben, friends, "erin");
    for (int i = 0; i < 5; ++i)
        ben.client->step(kNow, true, true); // caught up, and nobody is there who could answer
    CHECK(ben.mailbox->publicKey(erin, kNow).has_value());
    // The letter has gone on: it does not wait for the key of somebody who is not there.
    CHECK(!keyLetters(ben, friends).empty());
    CHECK(keyLetters(ben, friends) != "erin:awaiting_pubkey");
}

// erin asks once more while the `asks` about her first request has not gone out. The row is made
// anew in the same look, so the admins get what she says now and until when she waits now.
TEST(groups_asking_anew) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    takesPart(alice, friends, first);
    takesPart(ben, friends, first);
    give(alice, {friends.tell("erin", request("first"), kNow)}, kNow);
    tick(alice, kNow);
    CHECK_EQ(outbox(alice, friends.address()), std::string("asks works"));
    const int64_t later = kNow + kHour;
    alice.get(friends.tell("erin", request("second"), later), later);
    scanned(alice, later);
    tick(alice, later);
    const auto rows = rowsOf(alice, friends.address());
    CHECK_EQ(rows.size(), size_t(1));
    CHECK_EQ(bmc::group::readMessage(rows.at(0).body)->words, std::string("second"));
    goOn({&alice, &ben}, later);
    CHECK(asksIn(ben, friends) == std::vector<std::string>{"erin"});
    CHECK_EQ(words(ben, friends.address(), later), std::string("erin: second"));
    CHECK_EQ(requestsOf(ben, friends.address(), later).at(0).until, later + 7 * kDay);
}

// The object of an `asks` outlives a request that ends sooner. The next request of the same person
// is passed on when the first has run out, not when the object has.
TEST(groups_asking_next) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    const auto first = friends.state(kCreated + kHour);
    fake::Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    takesPart(alice, friends, first);
    takesPart(ben, friends, first);
    // Made 5 days ago, so it ends in 2 days.
    give(alice, {friends.tell("erin", request("first"), kNow - 5 * kDay)}, kNow);
    goOn({&alice, &ben}, kNow);
    CHECK_EQ(asksIn(ben, friends).size(), size_t(1));
    alice.get(friends.tell("erin", request("second"), kNow + kDay), kNow + kDay);
    goOn({&alice, &ben}, kNow + kDay);
    CHECK_EQ(asksIn(ben, friends).size(), size_t(1)); // the first still waits
    goOn({&alice, &ben}, kNow + 2 * kDay);
    CHECK_EQ(asksIn(ben, friends).size(), size_t(2));
    CHECK_EQ(words(ben, friends.address(), kNow + 2 * kDay), std::string("erin: second"));
}

// The owner switches requests off while an `asks` has not gone out: it goes, and nothing is passed
// on until they are on again.
TEST(groups_asking_off) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    give(alice, {friends.tell("erin", request("Let me in"), kNow)}, kNow);
    tick(alice, kNow);
    CHECK_EQ(outbox(alice, friends.address()), std::string("asks works"));
    const auto turned = [&](bool on, int64_t published) {
        friends.draft.requests = on;
        alice.get(friends.state(published), kNow);
        scanned(alice, kNow);
    };
    turned(false, kCreated + 2 * kHour);
    handOut(alice, kNow);
    CHECK(rowsOf(alice, friends.address()).empty());
    CHECK(groupJobs(alice).empty());
    CHECK(spooled(alice).empty());
    turned(true, kCreated + 3 * kHour);
    goOn({&alice}, kNow);
    CHECK(asksIn(alice, friends) == std::vector<std::string>{"erin"});
}

// No identity opens a request, so the scan keeps no key of who asks. allow() keeps the one that
// came with it: the `key` goes out at once, and nobody is asked for a public key.
TEST(groups_asking_key) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {});
    fake::Reader alice(bmc::test::tempDir(), "alice");
    takesPart(alice, friends, friends.state(kCreated + kHour));
    const auto erin = fake::person("erin");
    give(alice, {friends.tell("erin", request("Let me in"), kNow)}, kNow);
    CHECK(!alice.mailbox->publicKey(erin.address, kNow));
    allows(alice, friends, "erin");
    goOn({&alice}, kNow);
    int asked = 0;
    for (const auto &object : alice.client->cache().after(0, 2000))
        asked += bmc::Wire::header(object.payload)->type == 0;
    CHECK_EQ(asked, 0); // no getpubkey
    std::vector<Cmd> hers;
    for (const auto &object : arrived(alice))
        if (opensWith(erin, object))
            hers.push_back(opened(erin, object).cmd);
    CHECK(hers == std::vector<Cmd>{Cmd::Key});
}

// erin's request has failed, and erin2, who is invited, takes part: erin's words stay in the row,
// and again() does not ask them under the other name.
TEST(groups_asking_other) {
    const EasyWork easy;
    auto friends = welcoming(Kind::Private, {"ben"});
    fake::Reader erin(bmc::test::tempDir(), "erin");
    finds(erin, friends, friends.state(kCreated + kHour));
    const int64_t row = asksToJoin(erin, friends);
    turnsBehind(erin);
    const int64_t later = kNow + 7 * kDay;
    tick(erin, later);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request failed noanswer"));
    const Another second(erin, "erin2");
    bmc::group::Invite line;
    line.group = friends.address();
    line.title = friends.draft.title;
    line.kind = friends.draft.list.kind;
    line.token.assign(16, 7);
    erin.get(fake::mail(bmc::Wire::publicIdentity(fake::person("erin2")), "Friends",
                        bmc::group::writeInvite(line), later + kDay, "ben"),
             later);
    scanned(erin, later);
    const auto invitations = erin.client->groups().invitations(*erin.mailbox, *erin.vault);
    erin.client->groups().join(*erin.mailbox, *erin.vault, invitations.at(0), later * 1000);
    CHECK_EQ(openGroup(erin, friends.address()).me, second.address);
    const auto before = rowAt(erin, row);
    CHECK_EQ(refused([&] { askedAgain(erin, row, later); }), Code::State);
    CHECK_EQ(outbox(erin, friends.address()), std::string("request failed noanswer"));
    CHECK_EQ(rowAt(erin, row).body, before.body);
}
