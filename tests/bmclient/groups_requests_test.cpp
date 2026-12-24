// Who asks to get into a group (docs/groups.md, "Messages" and "What a program takes from the
// chan"), and whether the key of its chan has got out (section 10 of
// docs/superpowers/specs/2026-12-18-group-chats-design.md). The coordinator of every group here is
// the test itself.
#include "group_world.h"
#include <algorithm>
#include <cstring>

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
using fake::opens;
using fake::opensAt;
using fake::Reopen;
using fake::said;
using fake::settleOnce;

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
