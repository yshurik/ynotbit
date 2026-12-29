// What goes out to a group (bmc/groups.h): a chat and a post, from send() to the node and back. The
// coordinator is the test itself, and the relay of the nodes is pass() of group_world.h.
#include "group_world.h"
#include <algorithm>
#include <bmc/cache.h>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

using bmc::Code;
using bmc::GroupOut;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using fake::admit;
using fake::arrived;
using fake::cancel;
using fake::chat;
using fake::damage;
using fake::deliver;
using fake::EasyWork;
using fake::goOn;
using fake::groupJobs;
using fake::HeldWork;
using fake::jobOf;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::makeReady;
using fake::opened;
using fake::opens;
using fake::opensAt;
using fake::outbox;
using fake::pass;
using fake::post;
using fake::readAndLook;
using fake::refusal;
using fake::Reopen;
using fake::rowAt;
using fake::rowsOf;
using fake::said;
using fake::say;
using fake::setRow;
using fake::spooled;
using fake::tick;
using fake::Without;

namespace {
// A private group with ben as its admin and dave, in a chan of their own. Both take part and have
// read its state.
struct Circle {
    fake::HandmadeGroup group{"alice", "Friends", Kind::Private, kCreated};
    fake::Reader ben{bmc::test::tempDir(), "ben"}, dave{bmc::test::tempDir(), "dave"};
    Circle() {
        admit(group, {"dave"});
        publish(kCreated + kHour, true);
    }
    std::string address() const {
        return group.address();
    }
    // The next state, which both get, and read unless their programs are to do that later.
    void publish(int64_t at, bool open = false) {
        const auto state = group.state(at);
        for (fake::Reader *reader : {&ben, &dave}) {
            if (open)
                CHECK(opensAt(*reader, group, kNow));
            reader->get(state, at);
            reader->read(kNow);
        }
    }
};

// The chat of a group that a reader has, by time: "one two".
std::string chatOf(fake::Reader &reader, const std::string &group) {
    std::string all;
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        all += (all.empty() ? "" : " ") + message.body;
    return all;
}
// The same with the time of each, in milliseconds after `base`: "one 0; two 1".
std::string timesOf(fake::Reader &reader, const std::string &group, int64_t base) {
    std::string all;
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        all += (all.empty() ? "" : "; ") + message.body + " " + std::to_string(message.time - base);
    return all;
}
// A row as send() would not write it, straight into the outbox.
int64_t addRow(fake::Reader &reader, const std::string &group, std::optional<Cmd> cmd,
               GroupOut::State state, const std::string &body) {
    GroupOut out;
    out.group = group;
    out.cmd = cmd;
    out.kind = Kind::Private;
    out.state = state;
    out.body = body;
    out.time = kNow * 1000;
    if (cmd == Cmd::Chat || cmd == Cmd::Post)
        out.person = reader.me; // its writer
    return GroupStore(*reader.mailbox).addOut(out);
}
// The code that again() refuses with; the code 0 when it sends.
Code againRefusal(fake::Reader &reader, int64_t row, int64_t nowMs) {
    try {
        reader.client->groups().again(*reader.mailbox, *reader.vault, row, nowMs);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
// An identity that is in a vault, which other tests share, only for as long as this.
struct AlsoIn {
    bmc::Vault &vault;
    const std::string address;
    ~AlsoIn() {
        vault.deleteIdentity(address);
    }
};
// The body of a chat of this group as send() writes it.
std::string chatBody(const std::string &group, const std::string &text) {
    auto message = chat(text);
    message.group = group;
    message.time = kNow * 1000;
    return bmc::group::writeMessage(message);
}
// The chats of one author that a reader has, by time.
std::string chatBy(fake::Reader &reader, const std::string &group, const std::string &author) {
    std::string all;
    for (const auto &message : GroupStore(*reader.mailbox).messages(group, false))
        if (message.author == author)
            all += (all.empty() ? "" : " ") + message.body;
    return all;
}
// The `sent` of the object of a row, into the chan that the group has now.
int64_t sentOf(Circle &c, int64_t row) {
    return opened(c.group.chan(c.group.draft.number), jobOf(c.ben, row).payload).time;
}
// The owner sets the limits of chats (hour, day, first week, bytes), and both have read that.
void limit(Circle &c, int64_t at, bmc::group::Limits::Part chats) {
    c.group.draft.list.limits.chat = chats;
    c.publish(at);
}
int64_t again(fake::Reader &reader, int64_t row, int64_t nowMs) {
    return reader.client->groups().again(*reader.mailbox, *reader.vault, row, nowMs);
}
} // namespace

TEST(groups_send_chat) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, chat("hi all"), kNow * 1000);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits"));
    const auto rows = c.ben.client->groups().outgoing(*c.ben.mailbox, address);
    CHECK_EQ(rows.size(), size_t(1));
    CHECK_EQ(rows[0].row, row);
    CHECK(rows[0].kind == Kind::Private);
    CHECK_EQ(rows[0].time, kNow * 1000);
    const auto written = bmc::group::readMessage(rows[0].body);
    CHECK(written && written->cmd == Cmd::Chat);
    CHECK_EQ(written->body, std::string("hi all"));
    CHECK_EQ(written->group, address);
    CHECK_EQ(written->time, kNow * 1000);

    c.ben.client->step(kNow, true); // not told that it has caught up
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits network"));
    CHECK(groupJobs(c.ben).empty());
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
    CHECK_EQ(groupJobs(c.ben).size(), size_t(1));
    CHECK_EQ(groupJobs(c.ben)[0].address, std::to_string(row));
    CHECK(groupJobs(c.ben)[0].owner.empty());
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));

    // Into the chan, signed by ben, with no acknowledgment and with nothing that asks for one.
    const auto sent = spooled(c.ben);
    CHECK_EQ(sent.size(), size_t(1));
    const auto read = bmc::Wire::decodeMessage(sent[0], c.group.chan(c.group.draft.number));
    CHECK(read);
    CHECK_EQ(read->sender.address, c.ben.me);
    CHECK(read->acknowledgment.empty());
    CHECK(read->message.subject.empty());
    CHECK(bmc::Wire::acknowledgmentToken(sent[0]).empty());

    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("hi all"));
    CHECK_EQ(chatOf(c.ben, address), std::string("hi all"));
    CHECK_EQ(GroupStore(*c.dave.mailbox).unread(address, false), 1);
    CHECK_EQ(GroupStore(*c.ben.mailbox).unread(address, false), 0);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    CHECK(c.ben.client->groups().outgoing(*c.ben.mailbox, address).empty());
    CHECK(c.ben.mailbox->jobs().empty());
    CHECK(c.dave.mailbox->jobs().empty()); // nothing is published for it
    CHECK(spooled(c.ben).empty());
}

// A post lives as long as a post, a chat as long as a chat.
TEST(groups_send_post) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, post("News", "The body of it."), kNow * 1000);
    say(c.ben, c.group, chat("short"), kNow * 1000);
    goOn({&c.ben, &c.dave}, kNow);
    const auto posts = GroupStore(*c.dave.mailbox).messages(address, true);
    CHECK_EQ(posts.size(), size_t(1));
    CHECK_EQ(posts[0].subject, std::string("News"));
    CHECK_EQ(posts[0].body, std::string("The body of it."));
    CHECK_EQ(posts[0].author, c.ben.me);
    const auto chats = GroupStore(*c.dave.mailbox).messages(address, false);
    CHECK_EQ(chats.size(), size_t(1));
    const auto lived = [&](const bmc::GroupMessage &message) {
        const auto object = c.dave.client->cache().object(message.object);
        CHECK(object);
        return bmc::Wire::header(object->payload)->expires - message.time / 1000;
    };
    CHECK_EQ(lived(posts[0]), 28 * kDay);
    CHECK_EQ(lived(chats[0]), 7 * kDay);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// The time of a chat is that of its going out, later than every time that was given before.
TEST(groups_send_sent) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t ten = kNow + 10 * kHour, eleven = ten + kHour, noon = eleven + kHour;
    say(c.ben, c.group, chat("one"), ten * 1000 + 250);
    say(c.ben, c.group, chat("two"), ten * 1000 + 300);
    say(c.ben, c.group, chat("three"), ten * 1000 + 350);
    c.ben.client->step(ten, true);
    CHECK_EQ(outbox(c.ben, address),
             std::string("chat waits network; chat waits network; chat waits network"));
    goOn({&c.ben, &c.dave}, eleven);
    CHECK_EQ(timesOf(c.dave, address, eleven * 1000), std::string("one 0; two 1; three 2"));
    CHECK_EQ(timesOf(c.ben, address, eleven * 1000), std::string("one 0; two 1; three 2"));

    // The same second again, and memory dropped in between: the run of the program is the same.
    say(c.ben, c.group, chat("four"), noon * 1000);
    goOn({&c.ben, &c.dave}, noon);
    c.ben.client->groups().forget();
    say(c.ben, c.group, chat("five"), noon * 1000);
    goOn({&c.ben, &c.dave}, noon);
    CHECK_EQ(timesOf(c.dave, address, noon * 1000),
             std::string("one -3600000; two -3599999; three -3599998; four 0; five 1"));

    // The clock steps back. A time that was given less than 3 hours ahead still counts, one of 3
    // hours ahead or more does not.
    const int64_t base = noon + kDay;
    const auto given = [&](const std::string &body, int64_t now) {
        say(c.ben, c.group, chat(body), now * 1000);
        tick(c.ben, now);
        const auto jobs = groupJobs(c.ben);
        CHECK_EQ(jobs.size(), size_t(1));
        const int64_t sent = opened(c.group.chan(c.group.draft.number), jobs[0].payload).time;
        goOn({&c.ben, &c.dave}, now);
        CHECK_EQ(outbox(c.ben, address), std::string(""));
        return sent;
    };
    CHECK_EQ(given("six", base), base * 1000);
    CHECK_EQ(given("seven", base - 3 * kHour), (base - 3 * kHour) * 1000);
    CHECK_EQ(given("eight", base - 6 * kHour + 1), (base - 3 * kHour) * 1000 + 1);
}

// A public group: a member's post is read by somebody who only follows, and who cannot write.
TEST(groups_send_public) {
    const EasyWork easy;
    fake::HandmadeGroup friends("alice", "Friends", Kind::Public, kCreated);
    friends.letIn("ben", kDayMade);
    const std::string address = friends.address();
    fake::Reader ben(bmc::test::tempDir(), "ben"), zoe(bmc::test::tempDir(), "zoe");
    CHECK(opensAt(ben, friends, kNow));
    CHECK(opens(zoe, friends));
    const auto state = friends.state(kCreated + kHour);
    for (fake::Reader *reader : {&ben, &zoe}) {
        reader->get(state, kCreated + kHour);
        reader->read(kNow);
    }
    say(ben, friends, post("Open", "To all."), kNow * 1000);
    goOn({&ben, &zoe}, kNow);
    const auto posts = GroupStore(*zoe.mailbox).messages(address, true);
    CHECK_EQ(posts.size(), size_t(1));
    CHECK_EQ(posts[0].author, ben.me);
    CHECK_EQ(posts[0].subject, std::string("Open"));
    CHECK_EQ(posts[0].body, std::string("To all."));
    CHECK_EQ(outbox(ben, address), std::string(""));
    CHECK_EQ(refusal(zoe, address, chat("me too")), Code::State);
}

// The object is ready and is not handed over until the program has caught up in every way.
TEST(groups_send_not_yet) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    // Offline it has not caught up, whatever it is told.
    c.ben.client->step(kNow, false, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits network"));
    CHECK(groupJobs(c.ben).empty());
    c.ben.client->step(kNow, true, true); // made, and its proof of work starts

    const auto held = [&] {
        CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
        const auto jobs = groupJobs(c.ben);
        CHECK_EQ(jobs.size(), size_t(1));
        CHECK_EQ(jobs[0].state, std::string("ready"));
        CHECK(spooled(c.ben).empty());
    };
    // Not caught up.
    c.ben.client->step(kNow, true, false);
    held();
    // A delivery without the groups.
    tick(c.ben, kNow);
    deliver(c.ben, kNow, true, false);
    held();
    // A pass over what was passed is open.
    const int64_t read = c.ben.mailbox->checkpoint();
    GroupStore(*c.ben.mailbox).setPass(address, {read, read + 1});
    c.ben.client->groups().forget();
    tick(c.ben, kNow);
    deliver(c.ben, kNow);
    held();
    // The node's store has something that the scan has not read: more than one step takes.
    std::vector<bmc::Bytes> more;
    for (int i = 0; i < 600; ++i)
        more.push_back(bmc::Wire::getPubkey(c.ben.me, kCreated + i)); // run out long ago
    c.ben.get(more, kNow);
    c.ben.client->step(kNow, true, true);
    CHECK(c.ben.client->cache().hasAfter(c.ben.mailbox->checkpoint()));
    held();
    // A step that is not told.
    c.ben.readAll(kNow);
    c.ben.client->step(kNow, true);
    held();
    // Memory was dropped, and nobody has said since that the program has caught up.
    tick(c.ben, kNow);
    c.ben.client->groups().forget();
    deliver(c.ben, kNow);
    held();

    tick(c.ben, kNow);
    deliver(c.ben, kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    CHECK_EQ(spooled(c.ben).size(), size_t(1));
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("hi"));
}

// The chan takes a new number while the object waits: one object goes out, into the new chan.
TEST(groups_send_other_chan) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t former = c.group.draft.number;
    say(c.ben, c.group, post("Next", "Soon."), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    deliver(c.ben, kNow, true, false); // ready, and held
    CHECK_EQ(groupJobs(c.ben).size(), size_t(1));
    CHECK_EQ(groupJobs(c.ben)[0].state, std::string("ready"));

    c.group.nextChan();
    c.publish(kNow);
    goOn({&c.ben, &c.dave}, kNow);
    const auto went = arrived(c.dave);
    CHECK_EQ(went.size(), size_t(1));
    CHECK_EQ(opened(c.group.chan(c.group.draft.number), went[0]).body, std::string("Soon."));
    CHECK(!bmc::Wire::decodeMessage(went[0], c.group.chan(former)));
    CHECK_EQ(GroupStore(*c.dave.mailbox).messages(address, true).size(), size_t(1));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// The program is stopped and started again after every single step of a chat's way, and after
// handedOver() with no file written: the chat arrives once, also when the program was off for two
// hours each time. With another chan while it is stopped it arrives once: in that one, or in the
// former one where the node has it already.
TEST(groups_send_stopped) {
    const EasyWork easy;
    for (const int64_t off : {int64_t(0), 2 * kHour}) // how long the program is off at each stop
        for (int change = -1; change < 8; ++change) { // the stop with another chan; -1: none
            Circle c;
            const std::string address = c.address();
            const int64_t former = c.group.draft.number;
            int stops = 0;
            int64_t now = kNow;
            const auto stop = [&] {
                c.ben.restart();
                now += off;
                if (stops++ != change)
                    return;
                c.group.nextChan();
                const auto state = c.group.state(now);
                c.ben.get(state, now);
                c.dave.get(state, now);
            };
            say(c.ben, c.group, chat("hi"), now * 1000);
            stop(); // 0: written
            readAndLook(c.ben, now);
            stop(); // 1: the object is made
            readAndLook(c.ben, now);
            deliver(c.ben, now, false);
            stop(); // 2: its proof of work has started
            readAndLook(c.ben, now);
            deliver(c.ben, now, false);
            deliver(c.ben, now, false);
            stop(); // 3: and ended
            readAndLook(c.ben, now);
            // As a delivery does, up to the line before it writes the file.
            if (const auto jobs = groupJobs(c.ben);
                !jobs.empty() && jobs[0].state == "ready" &&
                c.ben.client->groups().mayGo(*c.ben.mailbox, jobs[0], now))
                c.ben.client->groups().handedOver(*c.ben.mailbox, jobs[0], now);
            stop(); // 4: the row says that it is out, and there is no file
            readAndLook(c.ben, now);
            deliver(c.ben, now);
            stop(); // 5: the file is there
            pass({&c.ben, &c.dave}, now);
            stop(); // 6: the node has offered it
            readAndLook(c.ben, now);
            stop(); // 7: it has come back
            CHECK_EQ(stops, 8);
            goOn({&c.ben, &c.dave}, now);

            CHECK_EQ(outbox(c.ben, address), std::string(""));
            CHECK_EQ(chatOf(c.dave, address), std::string("hi"));
            CHECK_EQ(chatOf(c.ben, address), std::string("hi"));
            CHECK(c.ben.mailbox->jobs().empty());
            CHECK(spooled(c.ben).empty());
            // One object, into the chan that was there when the node got it.
            const auto went = arrived(c.dave);
            CHECK_EQ(went.size(), size_t(1));
            CHECK_EQ(opened(c.group.chan(change < 0 || change > 4 ? former : c.group.draft.number),
                            went[0])
                         .body,
                     std::string("hi"));
        }
}

// The row is out before the file is there: where the file cannot be written the row says so
// already, and it is written the next time.
TEST(groups_send_out_first) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    bmc::test::writeFile(c.ben.folder + "/publish", bmc::view("in the way of the folder"));
    CHECK_THROWS(c.ben.client->step(kNow, true, true));
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    std::filesystem::remove(bmc::path(c.ben.folder + "/publish"));
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("hi"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// The message has come back and the program stops before its next look: started again, and without
// a network, it sees that all the same.
TEST(groups_send_back_offline) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(pass({&c.ben}, kNow), 1);
    c.ben.client->delivery().scan(c.ben.client->cache(), *c.ben.mailbox, *c.ben.vault, kNow, 512,
                                  150, &c.ben.client->groups());
    CHECK_EQ(chatOf(c.ben, address), std::string("hi"));
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    c.ben.restart();
    c.ben.client->step(kNow, false);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// What the node takes and never brings back is lost an hour later, and nothing of it is left for
// the node to send after all.
TEST(groups_send_never_back) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    const auto jobs = groupJobs(c.ben);
    CHECK_EQ(jobs.size(), size_t(1));
    std::filesystem::create_directories(bmc::path(c.ben.folder + "/receipts"));
    const auto receipt = c.ben.folder + "/receipts/" + jobs[0].id + ".json";
    bmc::test::writeFile(receipt, bmc::view("{\"state\":\"seen\"}"));
    const int64_t later = kNow + kHour / 2;
    say(c.ben, c.group, chat("again"), later * 1000);
    c.ben.client->step(later, true, true);
    c.ben.client->step(later, true, true);
    c.ben.client->step(kNow + kHour - 1, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat out"));
    c.ben.client->step(kNow + kHour, true, true); // the earlier time that the last look has noted
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost; chat out"));
    CHECK_EQ(groupJobs(c.ben).size(), size_t(1)); // that of the later one
    CHECK_EQ(spooled(c.ben).size(), size_t(1));
    CHECK(!std::filesystem::exists(bmc::path(receipt)));
    // While the program catches up, nothing is lost.
    c.ben.client->step(later + kHour, true, false);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost; chat out"));
    c.ben.client->step(later + kHour, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost; chat failed lost"));
    CHECK(c.ben.mailbox->jobs().empty());
    CHECK(spooled(c.ben).empty());
    CHECK_EQ(c.ben.client->groups().outgoing(*c.ben.mailbox, address).size(), size_t(2));

    // Going out is something that changes: nothing else needs to happen before the hour is over.
    const int64_t last = later + 2 * kHour;
    say(c.ben, c.group, chat("once more"), last * 1000);
    c.ben.client->step(last, true, true);
    c.ben.client->step(last, true, true);
    c.ben.client->step(last + kHour, true, true);
    CHECK_EQ(outbox(c.ben, address),
             std::string("chat failed lost; chat failed lost; chat failed lost"));
}

// News of the group that comes while the program has caught up is acted on at once.
TEST(groups_send_news) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
    c.ben.get(c.group.say("alice", said(Cmd::Remove, "ben"), kNow), kNow);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed gone"));
    CHECK(c.ben.mailbox->jobs().empty());

    // The group is closed, and a newer state that cannot be opened here.
    for (const bool closed : {true, false}) {
        Circle other;
        say(other.ben, other.group, chat("too late"), kNow * 1000);
        other.ben.client->step(kNow, true, true);
        if (closed) {
            other.group.draft.closed = true;
        } else {
            other.group.putOut("ben");
            other.group.nextChan();
        }
        other.ben.get(other.group.state(kNow), kNow);
        other.ben.client->step(kNow, true, true);
        CHECK_EQ(outbox(other.ben, other.address()),
                 std::string(closed ? "chat failed closed" : "chat failed gone"));
    }

    // The identity that takes part is not in the vault.
    fake::HandmadeGroup club("alice", "Club", Kind::Public, kCreated);
    club.letIn("dave", kDayMade);
    fake::Reader erin(bmc::test::tempDir(), "erin");
    CHECK(erin.client->groups().open(*erin.mailbox, club.address(), fake::person("dave").address,
                                     kNow));
    erin.get(club.state(kCreated + kHour), kCreated + kHour);
    erin.read(kNow);
    addRow(erin, club.address(), Cmd::Chat, GroupOut::State::Waits, chatBody(club.address(), "x"));
    erin.client->step(kNow, true, true);
    CHECK_EQ(outbox(erin, club.address()), std::string("chat failed gone"));
}

// What was written while the group was private does not go into a public chan.
TEST(groups_send_private_time) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("between us"), kNow * 1000);
    c.group.draft.list.kind = Kind::Public;
    ++c.group.draft.number;
    c.publish(kNow);
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed public"));
    CHECK(arrived(c.dave).empty());
    say(c.ben, c.group, chat("to all"), kNow * 1000);
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("to all"));
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed public"));
}

// The last look before the node gets an object, asked about rows by themselves.
TEST(groups_send_may_go) {
    Circle c;
    const std::string address = c.address();
    const auto rowWith = [&](GroupOut::State state, const std::string &chan) {
        auto row = rowAt(c.ben, addRow(c.ben, address, Cmd::Chat, state, "{}"));
        row.chan = chan;
        row.job = "job";
        setRow(c.ben, row);
        return row.row;
    };
    const auto jobFor = [](int64_t row, const std::string &id = "job") {
        bmc::NetworkJob job;
        job.id = id;
        job.kind = "group";
        job.address = std::to_string(row);
        return job;
    };
    const auto mayGo = [&](GroupOut::State state, const std::string &chan) {
        return c.ben.client->groups().mayGo(*c.ben.mailbox, jobFor(rowWith(state, chan)), kNow);
    };
    using State = GroupOut::State;
    const std::string chan = c.group.chanAddress();
    CHECK(!mayGo(State::Works, chan)); // nobody has said that the program has caught up
    tick(c.ben, kNow);
    CHECK(mayGo(State::Works, chan));
    CHECK(mayGo(State::Out, chan)); // as after a stop between the row and the file
    CHECK(!mayGo(State::Waits, chan));
    CHECK(!mayGo(State::Failed, chan));
    CHECK(!mayGo(State::Done, chan));
    CHECK(!mayGo(State::Works, c.ben.me)); // that is not where it goes now
    // Nor once the mailbox is opened anew: nothing has said so about that one.
    c.ben.mailbox->close();
    c.ben.mailbox->open(c.ben.mailPath, c.ben.vault->mailboxKey(c.ben.mailboxKey));
    CHECK(!mayGo(State::Works, chan));
    tick(c.ben, kNow);
    CHECK(!c.ben.client->groups().mayGo(*c.ben.mailbox, jobFor(1000000), kNow)); // no such row
    // Nor one of a group that memory does not have, whose rows were written past Groups.
    const std::string elsewhere = fake::person("zoe").address;
    CHECK(GroupStore(*c.ben.mailbox).add({elsewhere, c.ben.me, "", kNow, {}, {}}));
    auto stray = rowAt(c.ben, addRow(c.ben, elsewhere, Cmd::Chat, State::Works, "{}"));
    stray.chan = chan;
    stray.job = "job";
    setRow(c.ben, stray);
    CHECK(!c.ben.client->groups().mayGo(*c.ben.mailbox, jobFor(stray.row), kNow));
    // A job that is not the row's is no reason to do anything.
    const int64_t row = rowWith(State::Works, chan);
    const auto other = jobFor(row, "another");
    CHECK(!c.ben.client->groups().mayGo(*c.ben.mailbox, other, kNow));
    c.ben.client->groups().handedOver(*c.ben.mailbox, other, kNow);
    CHECK(rowAt(c.ben, row).state == State::Works);
    c.ben.client->groups().rejected(*c.ben.mailbox, other, kNow);
    CHECK(rowAt(c.ben, row).state == State::Works);
    c.ben.client->groups().rejected(*c.ben.mailbox, jobFor(row), kNow);
    CHECK(rowAt(c.ben, row).state == State::Waits && rowAt(c.ben, row).why == GroupOut::Why::Later);
    CHECK_EQ(rowAt(c.ben, row).next, kNow + kHour);
    // Nor is a chat handed over while the program has not caught up. A leave to the coordinator
    // is (groups_say_leave), so the row is read in any case.
    c.ben.client->groups().tick(c.ben.client->cache(), *c.ben.mailbox, *c.ben.vault, kNow, false);
    CHECK(!mayGo(State::Works, chan));
    // A closed mailbox has no row to read.
    c.ben.mailbox->close();
    CHECK(!c.ben.client->groups().mayGo(*c.ben.mailbox, jobFor(row), kNow));
}

// The computer was off, or its clock was wrong: what was made then is made anew.
TEST(groups_send_old_work) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    // Written three weeks ago, without a network since.
    const int64_t before = kNow - 21 * kDay;
    say(c.ben, c.group, chat("old"), before * 1000);
    c.ben.client->step(before, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits network"));
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(timesOf(c.dave, address, kNow * 1000), std::string("old 0"));

    say(c.ben, c.group, chat("slept on"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    deliver(c.ben, kNow, true, false); // ready, and held
    const auto job = [&] {
        const auto jobs = groupJobs(c.ben);
        CHECK_EQ(jobs.size(), size_t(1));
        return jobs[0];
    };
    const auto sent = [&] {
        return opened(c.group.chan(c.group.draft.number), job().payload).time;
    };
    const auto first = job();
    CHECK_EQ(first.state, std::string("ready"));
    // Under a day old it stays, and a day old it is made anew: the look has noted that time.
    c.ben.client->groups().forget();
    tick(c.ben, kNow + kDay - 1);
    CHECK_EQ(job().id, first.id);
    tick(c.ben, kNow + kDay);
    CHECK(job().id != first.id);
    CHECK_EQ(sent(), (kNow + kDay) * 1000);
    // The computer sleeps two days.
    goOn({&c.ben, &c.dave}, kNow + 3 * kDay);
    CHECK_EQ(timesOf(c.dave, address, kNow * 1000), std::string("old 0; slept on 259200000"));

    // The clock was ten days ahead when the object was made, and steps back before it goes. From 3
    // hours ahead on it is made anew.
    const int64_t later = kNow + 4 * kDay, ahead = later + 10 * kDay;
    say(c.ben, c.group, chat("ahead"), later * 1000);
    tick(c.ben, ahead);
    const auto early = job();
    tick(c.ben, ahead - 3 * kHour + 1);
    CHECK_EQ(job().id, early.id);
    tick(c.ben, ahead - 3 * kHour);
    CHECK(job().id != early.id);
    tick(c.ben, later);
    CHECK_EQ(sent(), later * 1000);

    // Its job has gone, as when a delivery without the groups let it run out: the next look makes
    // another.
    c.ben.mailbox->removeJob(job().id);
    c.ben.client->groups().forget();
    tick(c.ben, later);
    CHECK_EQ(job().state, std::string("queued"));
    goOn({&c.ben, &c.dave}, later);
    CHECK_EQ(chatOf(c.dave, address), std::string("old slept on ahead"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// What cannot be said, and nothing of it is written.
TEST(groups_send_refused) {
    Circle c;
    const std::string address = c.address();
    // Only a chat and a post are sent this way, and only what a reader would take.
    auto request = said(Cmd::Request);
    request.words = "let me in";
    CHECK_EQ(refusal(c.ben, address, std::move(request)), Code::Argument);
    CHECK_EQ(refusal(c.ben, address, chat(" \n")), Code::Argument);
    CHECK_EQ(refusal(c.ben, address, post("", " ")), Code::Argument);
    CHECK_EQ(refusal(c.ben, address, post("two\nlines", "x")), Code::Argument);
    // Longer than the group allows, or than a network object holds: a quotation mark is two bytes
    // of the text that goes into the object.
    CHECK_EQ(refusal(c.ben, address, post("", std::string(200000, '"'))), Code::Argument);
    CHECK_EQ(refusal(c.ben, address, chat(std::string(4097, 'x'))), Code::Argument);
    CHECK_EQ(refusal(c.ben, address, chat(std::string(4096, 'x'))), Code(0));
    c.group.draft.list.limits.post.bytes = 100;
    c.publish(kCreated + 2 * kHour);
    CHECK_EQ(refusal(c.ben, address, post(std::string(60, 's'), std::string(41, 'b'))),
             Code::Argument);
    CHECK_EQ(refusal(c.ben, address, post(std::string(60, 's'), std::string(40, 'b'))), Code(0));
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits network; post waits"));

    // Not open here, and open with no state yet.
    fake::HandmadeGroup other("alice", "Other", Kind::Public, kCreated);
    CHECK_EQ(refusal(c.ben, other.address(), chat("x")), Code::State);
    CHECK(opensAt(c.ben, other, kNow));
    CHECK_EQ(refusal(c.ben, other.address(), chat("x")), Code::State);

    // Without an identity, one that is no member, and a member whose identity the vault lacks.
    other.letIn("ben", kDayMade);
    other.letIn("dave", kDayMade);
    const auto state = other.state(kCreated + kHour);
    fake::Reader carol(bmc::test::tempDir(), "carol"), zoe(bmc::test::tempDir(), "zoe"),
        erin(bmc::test::tempDir(), "erin");
    CHECK(opens(carol, other));
    CHECK(opensAt(zoe, other, kNow));
    CHECK(erin.client->groups().open(*erin.mailbox, other.address(), fake::person("dave").address,
                                     kNow));
    for (fake::Reader *reader : {&carol, &zoe, &erin, &c.ben}) {
        reader->get(state, kCreated + kHour);
        reader->read(kNow);
    }
    for (fake::Reader *reader : {&carol, &zoe, &erin}) {
        CHECK(reader->group(other.address())->state);
        CHECK_EQ(refusal(*reader, other.address(), chat("x")), Code::State);
        CHECK_EQ(outbox(*reader, other.address()), std::string(""));
    }
    // A member until a statement puts them out, ahead of the next state.
    CHECK_EQ(refusal(c.ben, other.address(), chat("x")), Code(0));
    c.ben.get(other.say("alice", said(Cmd::Remove, "ben"), kNow), kNow);
    c.ben.read(kNow);
    CHECK_EQ(refusal(c.ben, other.address(), chat("x")), Code::State);

    // A locked vault, and a closed mailbox. The groups' turn does nothing then, and what waits is
    // not taken for gone.
    {
        const Reopen reopen{c.ben};
        c.ben.vault->lock();
        CHECK_EQ(refusal(c.ben, address, chat("x")), Code::State);
        c.ben.client->step(kNow, true, true);
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits network; post waits network"));
    }
    c.dave.mailbox->close();
    CHECK_EQ(refusal(c.dave, address, chat("x")), Code::State);
    tick(c.dave, kNow);
    CHECK(c.dave.client->groups().outgoing(*c.dave.mailbox, address).empty());

    // A newest state that cannot be read here.
    Circle removed;
    removed.group.putOut("ben");
    removed.group.nextChan();
    removed.publish(kCreated + 2 * kHour);
    CHECK_EQ(refusal(removed.ben, removed.address(), chat("x")), Code::State);
    CHECK_EQ(refusal(removed.dave, removed.address(), chat("x")), Code(0));

    // A closed group.
    Circle closed;
    closed.group.draft.closed = true;
    closed.publish(kCreated + 2 * kHour);
    CHECK_EQ(refusal(closed.ben, closed.address(), chat("x")), Code::State);
    CHECK_EQ(outbox(closed.ben, closed.address()), std::string(""));
}

// An idle step reads no row: what is written past Groups is noticed with the next thing that is
// said.
TEST(groups_send_idle) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    goOn({&c.ben}, kNow); // told that it has caught up
    addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, chatBody(address, "behind its back"));
    for (int i = 0; i < 10; ++i)
        c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits"));
    CHECK(groupJobs(c.ben).empty());
    say(c.ben, c.group, chat("and one more"), kNow * 1000);
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("behind its back and one more"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
}

// outgoing() gives what is to go out, with the bodies: not the coordinator's states, and not what
// a state has done already.
TEST(groups_send_outgoing) {
    Circle c;
    const std::string address = c.address();
    addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "one");
    addRow(c.ben, address, std::nullopt, GroupOut::State::Waits, "a state");
    addRow(c.ben, address, Cmd::Add, GroupOut::State::Done, "done");
    addRow(c.ben, address, Cmd::Post, GroupOut::State::Failed, "two");
    const auto rows = c.ben.client->groups().outgoing(*c.ben.mailbox, address);
    CHECK_EQ(rows.size(), size_t(2));
    CHECK_EQ(rows[0].body, std::string("one"));
    CHECK_EQ(rows[1].body, std::string("two"));
}

// A row that cannot be made, as only a damaged mailbox has it, stops nothing else and is tried
// again an hour later.
TEST(groups_send_cannot_be_made) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t broken = addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "{}");
    say(c.ben, c.group, chat("good"), kNow * 1000);
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("good"));
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    auto row = *GroupStore(*c.ben.mailbox).outAt(broken);
    CHECK_EQ(row.next, kNow + kHour);
    // It is mended, and not looked at before its time, also not when something else goes out.
    row.body = chatBody(address, "mended");
    GroupStore(*c.ben.mailbox).setOut(row);
    say(c.ben, c.group, chat("more"), (kNow + kHour - 1) * 1000);
    goOn({&c.ben, &c.dave}, kNow + kHour - 1);
    CHECK_EQ(chatOf(c.dave, address), std::string("good more"));
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    goOn({&c.ben, &c.dave}, kNow + kHour);
    CHECK_EQ(chatOf(c.dave, address), std::string("good more mended"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));

    // Nor does it hold back what stands behind it: that keeps its object while the broken one is
    // tried again.
    Circle d;
    const std::string there = d.address();
    addRow(d.ben, there, Cmd::Chat, GroupOut::State::Waits, "{}");
    const int64_t behind = say(d.ben, d.group, chat("behind"), kNow * 1000);
    makeReady(d.ben, kNow);
    const auto job = jobOf(d.ben, behind);
    tick(d.ben, kNow + kHour);
    CHECK_EQ(outbox(d.ben, there), std::string("chat waits later; chat works"));
    CHECK_EQ(jobOf(d.ben, behind).id, job.id);
}

// An error of the mailbox while an object is made comes out of the tick, and not into the row:
// only what cannot be made concerns the row alone.
TEST(groups_send_known_fails) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    say(c.ben, c.group, chat("hi"), kNow * 1000);
    // known() looks into the hides too, and nothing else does before an object is made.
    damage(c.ben, "ALTER TABLE group_hides RENAME TO gone");
    CHECK_THROWS(tick(c.ben, kNow));
    damage(c.ben, "ALTER TABLE gone RENAME TO group_hides");
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits"));
    CHECK(groupJobs(c.ben).empty());
    tick(c.ben, kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
}

// A write that the mailbox refuses rolls back all that the tick has written, and memory with it.
TEST(groups_send_mailbox_fails) {
    const EasyWork easy;
    Circle c;
    fake::HandmadeGroup club("alice", "Club", Kind::Public, kCreated);
    club.letIn("ben", kDayMade);
    CHECK(opensAt(c.ben, club, kNow));
    c.ben.get(club.state(kCreated + kHour), kCreated + kHour);
    c.ben.read(kNow);
    const int64_t friends = say(c.ben, c.group, chat("to the friends"), kNow * 1000);
    const int64_t members = say(c.ben, club, chat("to the club"), kNow * 1000);
    // The job of the group that is looked at second cannot be written.
    const int64_t second = c.group.address() < club.address() ? members : friends;
    damage(c.ben, "CREATE TRIGGER full BEFORE INSERT ON network_jobs WHEN NEW.address='" +
                      std::to_string(second) + "' BEGIN SELECT RAISE(ABORT, 'full'); END");
    CHECK_THROWS(c.ben.client->step(kNow, true, true));
    CHECK_EQ(outbox(c.ben, c.group.address()), std::string("chat waits"));
    CHECK_EQ(outbox(c.ben, club.address()), std::string("chat waits"));
    CHECK(groupJobs(c.ben).empty());
    damage(c.ben, "DROP TRIGGER full");
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(groupJobs(c.ben).size(), size_t(2));
}

// A tick makes ten objects at most, over all groups, and the next ones make the rest. So each
// computer does the same, however fast it is.
TEST(groups_send_many) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    constexpr size_t kMany = 25;
    for (size_t i = 0; i < kMany; ++i)
        say(c.ben, c.group, chat("number " + std::to_string(i)), kNow * 1000);
    c.ben.client->step(kNow, true); // every one waits for the network
    for (const size_t made : {size_t(10), size_t(20), kMany, kMany}) {
        tick(c.ben, kNow);
        CHECK_EQ(groupJobs(c.ben).size(), made);
        // What is not made yet waits for its turn, not for the network.
        for (const auto &row : GroupStore(*c.ben.mailbox).outs(address))
            CHECK(row.why == GroupOut::Why::None);
    }
    std::map<int64_t, int64_t> sent; // by row
    for (const auto &job : groupJobs(c.ben))
        sent[std::stoll(job.address)] =
            opened(c.group.chan(c.group.draft.number), job.payload).time;
    CHECK_EQ(sent.size(), kMany);
    int64_t last = 0;
    for (const auto &[row, time] : sent) {
        CHECK(time > last);
        last = time;
    }

    // The ten are of the tick and not of a group: six in each of two.
    Circle d;
    fake::HandmadeGroup other{"carol", "Others", Kind::Private, kCreated};
    admit(other, {});
    fake::join(d.ben, other);
    for (int i = 0; i < 6; ++i) {
        say(d.ben, d.group, chat("here " + std::to_string(i)), kNow * 1000);
        say(d.ben, other, chat("there " + std::to_string(i)), kNow * 1000);
    }
    tick(d.ben, kNow);
    CHECK_EQ(groupJobs(d.ben).size(), size_t(10));
    tick(d.ben, kNow);
    CHECK_EQ(groupJobs(d.ben).size(), size_t(12));
}

// What could be said when it was written and cannot when its turn comes fails with the reason,
// waiting or ready, and nothing of it goes out. When that is undone again() sends it.
TEST(groups_send_fails) {
    const EasyWork easy;
    const std::string body(200, 'x'); // more than the 100 bytes that are allowed later
    for (const std::string cause : {"gone", "closed", "long"})
        for (const bool ready : {false, true}) {
            Circle c;
            const std::string address = c.address();
            const int64_t row = say(c.ben, c.group, chat(body), kNow * 1000);
            if (ready)
                makeReady(c.ben, kNow);
            else
                c.ben.client->step(kNow, true); // it waits for the network
            CHECK_EQ(outbox(c.ben, address),
                     std::string(ready ? "chat works" : "chat waits network"));
            if (cause == "gone") {
                c.group.putOut("ben");
                c.group.nextChan();
            } else if (cause == "closed") {
                c.group.draft.closed = true;
            } else {
                c.group.draft.list.limits.chat.bytes = 100;
            }
            c.publish(kCreated + 2 * kHour);
            tick(c.ben, kNow);
            deliver(c.ben, kNow);
            CHECK_EQ(outbox(c.ben, address), "chat failed " + cause);
            CHECK(c.ben.mailbox->jobs().empty());
            CHECK(spooled(c.ben).empty());
            goOn({&c.ben, &c.dave}, kNow);
            CHECK(arrived(c.dave).empty());

            // It is undone, and the chat is sent again.
            if (cause == "gone") {
                c.group.letIn("ben", kDayMade);
                c.group.nextChan();
            } else if (cause == "closed") {
                c.group.draft.closed = false;
            } else {
                c.group.draft.list.limits.chat.bytes = 4096;
            }
            c.publish(kCreated + 3 * kHour);
            CHECK(again(c.ben, row, kNow * 1000));
            goOn({&c.ben, &c.dave}, kNow);
            CHECK_EQ(chatOf(c.dave, address), body);
            CHECK_EQ(outbox(c.ben, address), std::string(""));
        }

    // The identity that writes leaves the vault and nothing else happens in the group: the next
    // look sees it, for the chat that is ready and for the one that waits for room.
    Circle c;
    const std::string address = c.address();
    limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
    const int64_t one = say(c.ben, c.group, chat("one"), kNow * 1000);
    const int64_t two = say(c.ben, c.group, chat("two"), kNow * 1000);
    makeReady(c.ben, kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat waits room"));
    {
        const Without gone{c.ben, "ben"};
        tick(c.ben, kNow);
        deliver(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("chat failed gone; chat failed gone"));
        CHECK(c.ben.mailbox->jobs().empty());
        CHECK(spooled(c.ben).empty());
        // A row that is written past Groups is not looked at while nothing changes.
        addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, chatBody(address, "three"));
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address),
                 std::string("chat failed gone; chat failed gone; chat waits"));
    }
    // The identity is back: that is something that changes too.
    tick(c.ben, kNow);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed gone; chat failed gone; chat works"));
    // Sent again they are said now, behind what is there already.
    limit(c, kCreated + 3 * kHour, {120, 1000, 100, 4096});
    CHECK(again(c.ben, one, (kNow + 1) * 1000));
    CHECK(again(c.ben, two, (kNow + 1) * 1000));
    goOn({&c.ben, &c.dave}, kNow + 1);
    CHECK_EQ(chatOf(c.dave, address), std::string("three one two"));
}

// The limits of the group hold for what this program writes as they do for what it reads: a chat
// that the others would fold waits for the next hour or the next day of the clock.
TEST(groups_send_limits) {
    const EasyWork easy;
    const int64_t at = kNow + 10 * kHour + 20 * 60; // 10:20 (UTC)
    // 3 an hour and 4 a day.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {3, 4, 1000, 4096});
        for (const char *body : {"1", "2", "3", "4", "5"})
            say(c.ben, c.group, chat(body), at * 1000);
        // Already the look that makes them counts what it has made.
        tick(c.ben, at);
        CHECK_EQ(outbox(c.ben, address),
                 std::string("chat works; chat works; chat works; chat waits room; "
                             "chat waits room"));
        goOn({&c.ben, &c.dave}, at);
        CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3"));
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room; chat waits room"));
        // Ten minutes into the next hour: not at its turn, when a slow reader still counts them in
        // this one.
        CHECK_EQ(rowsOf(c.ben, address)[0].next, kNow + 11 * kHour + 600);
        for (const int64_t now : {kNow + 11 * kHour, kNow + 11 * kHour + 599}) {
            goOn({&c.ben, &c.dave}, now);
            CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3"));
        }
        // The new hour takes one more, and then the day is full.
        tick(c.ben, kNow + 11 * kHour + 600);
        CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat waits room"));
        CHECK_EQ(rowsOf(c.ben, address)[1].next, kNow + kDay + 600);
        goOn({&c.ben, &c.dave}, kNow + 11 * kHour + 600);
        CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3 4"));
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room"));
        CHECK_EQ(rowsOf(c.ben, address)[0].next, kNow + kDay + 600);
        for (const int64_t now : {kNow + kDay, kNow + kDay + 599}) {
            goOn({&c.ben, &c.dave}, now);
            CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3 4"));
        }
        goOn({&c.ben, &c.dave}, kNow + kDay + 600);
        CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3 4 5"));
        CHECK_EQ(outbox(c.ben, address), std::string(""));
        CHECK(GroupStore(*c.dave.mailbox).folds(address).empty());
    }
    // The first week, to the end of the 6th day after the day of joining, and not for an admin.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {100, 4, 2, 4096});
        const int64_t late = kNow + 3 * kDay + 23 * kHour; // day 6 after that of joining
        for (const char *body : {"1", "2", "3", "4", "5"}) {
            say(c.ben, c.group, chat(body), late * 1000);
            say(c.dave, c.group, chat(std::string("d") + body), late * 1000);
        }
        tick(c.dave, late);
        CHECK_EQ(outbox(c.dave, address),
                 std::string("chat works; chat works; chat waits room; chat waits room; "
                             "chat waits room"));
        goOn({&c.ben, &c.dave}, late);
        CHECK_EQ(chatBy(c.dave, address, c.ben.me), std::string("1 2 3 4"));
        CHECK_EQ(chatBy(c.dave, address, c.dave.me), std::string("d1 d2"));
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room"));
        CHECK_EQ(outbox(c.dave, address),
                 std::string("chat waits room; chat waits room; chat waits room"));
        CHECK_EQ(rowsOf(c.dave, address)[0].next, kNow + 4 * kDay + 600);
        goOn({&c.ben, &c.dave}, kNow + 4 * kDay);
        CHECK_EQ(chatBy(c.dave, address, c.dave.me), std::string("d1 d2"));
        goOn({&c.ben, &c.dave}, kNow + 4 * kDay + 600);
        CHECK_EQ(chatBy(c.dave, address, c.ben.me), std::string("1 2 3 4 5"));
        CHECK_EQ(chatBy(c.dave, address, c.dave.me), std::string("d1 d2 d3 d4 d5"));
        CHECK(GroupStore(*c.ben.mailbox).folds(address).empty());
    }
    // Posts are counted apart from chats.
    {
        Circle c;
        const std::string address = c.address();
        c.group.draft.list.limits.post = {1, 20, 20, 261000};
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        say(c.ben, c.group, chat("c1"), at * 1000);
        say(c.ben, c.group, post("p1", "x"), at * 1000);
        say(c.ben, c.group, chat("c2"), at * 1000);
        say(c.ben, c.group, post("p2", "x"), at * 1000);
        goOn({&c.ben, &c.dave}, at);
        CHECK_EQ(chatOf(c.dave, address), std::string("c1"));
        CHECK_EQ(GroupStore(*c.dave.mailbox).messages(address, true).size(), size_t(1));
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room; post waits room"));
    }
    // What ben wrote on another computer counts, and what is out and has not come back.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {3, 1000, 1000, 4096});
        fake::Reader laptop(bmc::test::tempDir(), "ben");
        CHECK(opensAt(laptop, c.group, kNow));
        laptop.get(c.group.again(kCreated + 2 * kHour), kCreated + 2 * kHour);
        laptop.read(kNow);
        say(laptop, c.group, chat("there"), at * 1000);
        goOn({&laptop, &c.ben, &c.dave}, at);
        say(c.ben, c.group, chat("1"), (at + 60) * 1000);
        say(c.ben, c.group, chat("2"), (at + 60) * 1000);
        for (int i = 0; i < 4; ++i)
            c.ben.client->step(at + 60, true, true); // made, and handed to the node
        CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat out"));
        say(c.ben, c.group, chat("3"), (at + 60) * 1000);
        tick(c.ben, at + 60);
        CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat out; chat waits room"));
        goOn({&laptop, &c.ben, &c.dave}, at + 60);
        CHECK_EQ(chatOf(c.dave, address), std::string("there 1 2"));
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room"));
    }
    // What has come back counts once, also when the look that sees it has an earlier row to make.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {2, 1000, 1000, 4096});
        const int64_t first =
            addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "{}"); // cannot be made
        say(c.ben, c.group, chat("second"), at * 1000);
        for (int i = 0; i < 3; ++i)
            c.ben.client->step(at, true, true);
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits later; chat out"));
        CHECK_EQ(pass({&c.ben, &c.dave}, at), 1);
        auto row = rowAt(c.ben, first);
        row.body = chatBody(address, "first");
        row.why = GroupOut::Why::None;
        row.next = 0;
        setRow(c.ben, row);
        c.ben.client->step(at, true, true); // the scan brings it, and the look makes the first
        CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
    }
    // One that keeps its object counts once, also for those behind it.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {2, 1000, 1000, 4096});
        say(c.ben, c.group, chat("first"), at * 1000);
        makeReady(c.ben, at);
        say(c.ben, c.group, chat("second"), at * 1000);
        tick(c.ben, at);
        CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat works"));
    }
    // What is in work behind a row does not count for it: a chat that is made anew takes the room
    // of a later one, which gives up its object and waits. What was said first goes first.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        const int64_t early = kNow + 30 * 60; // 00:30
        say(c.ben, c.group, chat("first"), early * 1000);
        makeReady(c.ben, early);
        // The second is made in the next day, while the first is still good.
        const int64_t next = kNow + kDay + 10 * 60; // 00:10
        say(c.ben, c.group, chat("second"), next * 1000);
        makeReady(c.ben, next);
        // Later in that hour the first is a day old.
        const int64_t then = next + 25 * 60;
        tick(c.ben, then);
        CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat waits room"));
        CHECK_EQ(rowsOf(c.ben, address)[1].next, kNow + kDay + kHour + 600);
        goOn({&c.ben, &c.dave}, then);
        CHECK_EQ(chatOf(c.dave, address), std::string("first"));
        goOn({&c.ben, &c.dave}, kNow + kDay + kHour);
        CHECK_EQ(chatOf(c.dave, address), std::string("first"));
        goOn({&c.ben, &c.dave}, kNow + kDay + kHour + 600);
        CHECK_EQ(chatOf(c.dave, address), std::string("first second"));
    }
    // What is out counts wherever it stands, also behind the row that is to be made.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        const int64_t first =
            addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "{}"); // cannot be made
        say(c.ben, c.group, chat("second"), at * 1000);
        c.ben.client->step(at, true, true);
        c.ben.client->step(at, true, true);
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits later; chat out"));
        auto row = rowAt(c.ben, first);
        row.body = chatBody(address, "first");
        row.why = GroupOut::Why::None;
        row.next = 0;
        setRow(c.ben, row);
        c.ben.client->groups().forget();
        tick(c.ben, at);
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits room; chat out"));
    }
    // Where the group takes none, nothing is taken at all. A first week of none only waits.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {0, 1000, 100, 4096});
        CHECK_EQ(refusal(c.ben, address, chat("x")), Code::State);
        CHECK_EQ(refusal(c.ben, address, post("s", "b")), Code(0));
        limit(c, kCreated + 3 * kHour, {120, 0, 100, 4096});
        CHECK_EQ(refusal(c.ben, address, chat("x")), Code::State);
        c.group.draft.list.limits.post.day = 0;
        limit(c, kCreated + 4 * kHour, {120, 1000, 0, 4096});
        CHECK_EQ(refusal(c.ben, address, post("s", "b")), Code::State);
        CHECK_EQ(refusal(c.ben, address, chat("from ben")), Code(0));
        CHECK_EQ(refusal(c.dave, address, chat("from dave")), Code(0));
        goOn({&c.ben, &c.dave}, at);
        // The admin's chat goes. The post waits since the group takes none today, the chat of
        // dave since it is their first week.
        CHECK_EQ(chatBy(c.dave, address, c.ben.me), std::string("from ben"));
        CHECK_EQ(outbox(c.ben, address), std::string("post waits room"));
        CHECK_EQ(outbox(c.dave, address), std::string("chat waits room"));
        CHECK_EQ(rowsOf(c.dave, address)[0].next, kNow + kDay + 600);
    }
}

// A reader whose clock is five minutes slow takes what is said in the first minutes of an hour, or
// of a day, for the one before. What waits for room goes late enough for that reader too: dave has
// the text of everything and folds nothing.
TEST(groups_send_slow_reader) {
    const EasyWork easy;
    constexpr int64_t slow = -5 * 60;
    const int64_t at = kNow + 10 * kHour + 20 * 60; // 10:20 (UTC)
    for (const bool posts : {false, true})
        for (const bool day : {false, true}) {
            Circle c;
            const std::string address = c.address();
            auto &limits = posts ? c.group.draft.list.limits.post : c.group.draft.list.limits.chat;
            limits = {day ? 1000 : 3, day ? 3 : 1000, 1000, 4096};
            c.publish(kCreated + 2 * kHour);
            for (const char *body : {"1", "2", "3", "4", "5"})
                say(c.ben, c.group, posts ? post(body, "x") : chat(body), at * 1000);
            const int64_t turn = day ? kNow + kDay : kNow + 11 * kHour;
            for (const int64_t now : {at, turn, turn + 600})
                goOn({&c.ben, &c.dave}, now, &c.dave, slow);
            CHECK_EQ(GroupStore(*c.dave.mailbox).messages(address, posts).size(), size_t(5));
            CHECK(GroupStore(*c.dave.mailbox).folds(address).empty());
            CHECK_EQ(outbox(c.ben, address), std::string(""));
        }
}

// In the first ten minutes of an hour a slow reader counts what is said now in the hour before, so
// ben says as many as that hour has left, and no more. After ten minutes the rest goes.
TEST(groups_send_first_minutes) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    limit(c, kCreated + 2 * kHour, {3, 1000, 1000, 4096});
    const int64_t hour = kNow + 11 * kHour;
    say(c.ben, c.group, chat("before"), (hour - 60) * 1000);
    goOn({&c.ben, &c.dave}, hour - 60);
    for (const char *body : {"1", "2", "3"})
        say(c.ben, c.group, chat(body), (hour + 60) * 1000);
    tick(c.ben, hour + 60);
    CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat works; chat waits room"));
    CHECK_EQ(rowsOf(c.ben, address)[2].next, hour + 600);
    for (const int64_t now : {hour + 60, hour + 599}) {
        goOn({&c.ben, &c.dave}, now);
        CHECK_EQ(chatOf(c.dave, address), std::string("before 1 2"));
    }
    goOn({&c.ben, &c.dave}, hour + 600);
    CHECK_EQ(chatOf(c.dave, address), std::string("before 1 2 3"));
}

// The owner changes a limit while chats wait for room, or are ready: the look asks again.
TEST(groups_send_new_limit) {
    const EasyWork easy;
    const int64_t at = kNow + 10 * kHour + 20 * 60;
    Circle c;
    const std::string address = c.address();
    limit(c, kCreated + 2 * kHour, {3, 1000, 1000, 4096});
    for (const char *body : {"1", "2", "3", "4", "5"})
        say(c.ben, c.group, chat(body), at * 1000);
    goOn({&c.ben, &c.dave}, at);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits room; chat waits room"));
    // Raised: they go at once, and not at the next hour.
    limit(c, kCreated + 3 * kHour, {10, 1000, 1000, 4096});
    goOn({&c.ben, &c.dave}, at);
    CHECK_EQ(chatOf(c.dave, address), std::string("1 2 3 4 5"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));

    // Lowered under what is ready: the last one waits, also when the chan takes a new number.
    for (const bool moved : {false, true}) {
        Circle d;
        const std::string there = d.address();
        limit(d, kCreated + 2 * kHour, {3, 1000, 1000, 4096});
        for (const char *body : {"1", "2", "3"})
            say(d.ben, d.group, chat(body), at * 1000);
        makeReady(d.ben, at);
        const auto before = groupJobs(d.ben);
        CHECK_EQ(before.size(), size_t(3));
        if (moved)
            d.group.nextChan();
        limit(d, kCreated + 3 * kHour, {2, 1000, 1000, 4096});
        tick(d.ben, at);
        CHECK_EQ(outbox(d.ben, there), std::string("chat works; chat works; chat waits room"));
        CHECK_EQ(rowsOf(d.ben, there)[2].next, kNow + 11 * kHour + 600);
        const auto after = groupJobs(d.ben);
        CHECK_EQ(after.size(), size_t(2));
        CHECK_EQ(after[0].id == before[0].id && after[1].id == before[1].id, !moved);
        goOn({&d.ben, &d.dave}, at);
        CHECK_EQ(chatOf(d.dave, there), std::string("1 2"));
        // None at all: what waits goes on waiting. It is not too long.
        limit(d, kCreated + 4 * kHour, {0, 1000, 1000, 4096});
        goOn({&d.ben, &d.dave}, at);
        CHECK_EQ(outbox(d.ben, there), std::string("chat waits room"));
    }
}

// What was made a day ago is made anew, and what stands behind it with an earlier time is too, so
// that what was said first goes first. Posts keep their own order.
TEST(groups_send_order) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t now = kNow + 2 * kDay;
    // Made then, while the program had caught up, and never handed over.
    const auto write = [&](bmc::group::Message message, int64_t at) {
        const int64_t row = say(c.ben, c.group, std::move(message), at * 1000);
        makeReady(c.ben, at);
        return row;
    };
    write(chat("first"), now - 25 * kHour);
    write(chat("second"), now - 15 * kHour);
    const int64_t news = write(post("News", "of then"), now - 15 * kHour);
    const auto kept = jobOf(c.ben, news);
    tick(c.ben, now);
    CHECK_EQ(jobOf(c.ben, news).id, kept.id);
    goOn({&c.ben, &c.dave}, now);
    CHECK_EQ(timesOf(c.dave, address, now * 1000), std::string("first 0; second 1"));
    const auto posts = GroupStore(*c.dave.mailbox).messages(address, true);
    CHECK_EQ(posts.size(), size_t(1));
    CHECK_EQ(posts[0].time, (now - 15 * kHour) * 1000 + 1);

    // An object that stays counts for what stands behind it, however that one came to be older.
    // No look leaves such a pair, so it is made by hand: the second is made, and then the first
    // while the second is set aside.
    Circle d;
    const std::string there = d.address();
    const int64_t first =
        addRow(d.ben, there, Cmd::Chat, GroupOut::State::Waits, "{}"); // cannot be made
    const int64_t second = say(d.ben, d.group, chat("second"), kNow * 1000);
    makeReady(d.ben, kNow);
    auto row = rowAt(d.ben, first);
    row.body = chatBody(there, "first");
    row.why = GroupOut::Why::None;
    row.next = 0;
    setRow(d.ben, row);
    auto aside = rowAt(d.ben, second);
    aside.state = GroupOut::State::Failed;
    setRow(d.ben, aside);
    d.ben.client->groups().forget();
    makeReady(d.ben, kNow + 100);
    aside.state = GroupOut::State::Works;
    setRow(d.ben, aside);
    d.ben.client->groups().forget();
    tick(d.ben, kNow + 100);
    CHECK_EQ(sentOf(d, first), (kNow + 100) * 1000);
    CHECK_EQ(sentOf(d, second), (kNow + 100) * 1000 + 1);

    // The first is made anew and finds no room today, while the second could keep its object of
    // yesterday: it does not, and both go in their order the next day.
    Circle e;
    const std::string room = e.address();
    limit(e, kCreated + 2 * kHour, {100, 2, 100, 4096}); // 2 a day
    const int64_t today = now + kHour;
    say(e.ben, e.group, chat("first"), (today - 25 * kHour) * 1000);
    makeReady(e.ben, today - 25 * kHour);
    say(e.ben, e.group, chat("second"), (today - 15 * kHour) * 1000);
    const int64_t other = say(e.ben, e.group, post("Too", "of then"), (today - 15 * kHour) * 1000);
    makeReady(e.ben, today - 15 * kHour);
    const auto made = jobOf(e.ben, other);
    // Today is full with what ben has written on another computer.
    fake::Reader laptop(bmc::test::tempDir(), "ben");
    CHECK(opensAt(laptop, e.group, kNow));
    laptop.get(e.group.again(kCreated + 2 * kHour), kCreated + 2 * kHour);
    laptop.read(kNow);
    say(laptop, e.group, chat("there1"), (today - 60) * 1000);
    say(laptop, e.group, chat("there2"), (today - 60) * 1000);
    goOn({&laptop, &e.dave}, today - 60);
    for (const auto &object : arrived(e.dave))
        e.ben.get(object, today - 60);
    readAndLook(e.ben, today);
    CHECK_EQ(outbox(e.ben, room), std::string("chat waits room; chat waits room; post works"));
    CHECK_EQ(jobOf(e.ben, other).id, made.id); // chats hold no post back
    goOn({&e.ben, &e.dave}, today);
    goOn({&e.ben, &e.dave}, kNow + 3 * kDay);
    CHECK_EQ(chatBy(e.dave, room, e.ben.me), std::string("there1 there2"));
    goOn({&e.ben, &e.dave}, kNow + 3 * kDay + 600);
    CHECK_EQ(chatBy(e.dave, room, e.ben.me), std::string("there1 there2 first second"));

    // The first is made anew, but the tick has made its ten before it: ten posts of the day before
    // are ahead of it. The second does not keep its object, as it would go first.
    Circle f;
    const std::string place = f.address();
    f.group.draft.list.limits.post = {100, 100, 100, 261000};
    f.publish(kCreated + 2 * kHour);
    for (int i = 0; i < 10; ++i)
        say(f.ben, f.group, post("News", std::to_string(i)), (now - 25 * kHour) * 1000);
    makeReady(f.ben, now - 25 * kHour);
    say(f.ben, f.group, chat("first"), (now - 25 * kHour) * 1000);
    makeReady(f.ben, now - 25 * kHour);
    say(f.ben, f.group, chat("second"), (now - 15 * kHour) * 1000);
    makeReady(f.ben, now - 15 * kHour);
    tick(f.ben, now);
    std::string posts10;
    for (int i = 0; i < 10; ++i)
        posts10 += "post works; ";
    CHECK_EQ(outbox(f.ben, place), posts10 + "chat waits; chat waits");
    goOn({&f.ben, &f.dave}, now);
    CHECK_EQ(chatOf(f.dave, place), std::string("first second"));
}

// The same words said twice are two messages, also when the program has been started again in
// between and its clock is behind.
TEST(groups_send_same_words) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t then = kNow + kHour;
    say(c.ben, c.group, chat("first"), then * 1000);
    c.ben.client->step(then, true, true);
    c.ben.client->step(then, true, true); // out, and not back
    // What is made now takes its time from the one that is out: twice the same.
    c.ben.restart();
    const int64_t one = say(c.ben, c.group, chat("ok"), (then - 20) * 1000);
    tick(c.ben, then - 20);
    c.ben.restart();
    const int64_t two = say(c.ben, c.group, chat("ok"), (then - 10) * 1000);
    tick(c.ben, then - 10);
    CHECK(rowAt(c.ben, one).message != rowAt(c.ben, two).message);
    goOn({&c.ben, &c.dave}, then);
    CHECK_EQ(chatOf(c.dave, address), std::string("first ok ok"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));

    // The first has come back already, and the clock is set back to its very second.
    Circle d;
    const std::string there = d.address();
    say(d.ben, d.group, chat("ok"), then * 1000);
    goOn({&d.ben, &d.dave}, then);
    d.ben.restart();
    say(d.ben, d.group, chat("ok"), then * 1000);
    goOn({&d.ben, &d.dave}, then);
    CHECK_EQ(chatOf(d.dave, there), std::string("ok ok"));
    CHECK_EQ(outbox(d.ben, there), std::string(""));
}

// A clock that was far ahead holds nothing back, and one that steps back a little changes no
// order.
TEST(groups_send_clock) {
    const EasyWork easy;
    const int64_t year = kNow + 365 * kDay;
    // A year ahead for one chat, and right again: both have the time of now.
    {
        Circle c;
        const std::string address = c.address();
        say(c.ben, c.group, chat("ahead"), year * 1000);
        tick(c.ben, year);
        CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
        say(c.ben, c.group, chat("right"), kNow * 1000);
        goOn({&c.ben, &c.dave}, kNow);
        CHECK_EQ(timesOf(c.dave, address, kNow * 1000), std::string("ahead 0; right 1"));
    }
    // What went out then is long out, and lost at once rather than in a year.
    {
        Circle c;
        const std::string address = c.address();
        say(c.ben, c.group, chat("gone ahead"), year * 1000);
        c.ben.client->step(year, true, true);
        c.ben.client->step(year, true, true);
        CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
        const int64_t right = say(c.ben, c.group, chat("right"), kNow * 1000);
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost; chat works"));
        CHECK_EQ(sentOf(c, right), kNow * 1000);
    }
    // From more than 3 hours ahead on, a noted handover is long ago.
    {
        Circle c;
        const std::string address = c.address();
        for (const int64_t ahead : {3 * kHour, 3 * kHour + 1}) {
            auto row = rowAt(c.ben, addRow(c.ben, address, Cmd::Chat, GroupOut::State::Out, "{}"));
            row.out = kNow + ahead;
            setRow(c.ben, row);
        }
        c.ben.client->groups().forget();
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat failed lost"));
    }
    // Ten seconds back between two chats: they keep their order.
    {
        Circle c;
        const std::string address = c.address();
        const int64_t then = kNow + kHour;
        const int64_t one = say(c.ben, c.group, chat("one"), then * 1000);
        tick(c.ben, then);
        const int64_t two = say(c.ben, c.group, chat("two"), (then - 10) * 1000);
        tick(c.ben, then - 10);
        CHECK_EQ(sentOf(c, one), then * 1000);
        CHECK_EQ(sentOf(c, two), then * 1000 + 1);
        goOn({&c.ben, &c.dave}, then);
        CHECK_EQ(timesOf(c.dave, address, then * 1000), std::string("one 0; two 1"));
    }
    // The same with the program started again in between: it no more knows what it gave, and what
    // is ahead of the chat tells it.
    {
        Circle c;
        const std::string address = c.address();
        const int64_t then = kNow + kHour;
        say(c.ben, c.group, chat("one"), then * 1000);
        c.ben.client->step(then, true, true);
        c.ben.client->step(then, true, true);
        c.ben.restart();
        const int64_t two = say(c.ben, c.group, chat("two"), (then - 10) * 1000);
        tick(c.ben, then - 10);
        CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat works"));
        CHECK_EQ(sentOf(c, two), then * 1000 + 999);
        // And it is not made again and again for being behind.
        const auto made = jobOf(c.ben, two);
        c.ben.client->groups().forget();
        tick(c.ben, then - 9);
        CHECK_EQ(jobOf(c.ben, two).id, made.id);
        goOn({&c.ben, &c.dave}, then);
        CHECK_EQ(timesOf(c.dave, address, then * 1000), std::string("one 0; two 999"));
    }
    // What is out counts in the hour that it is now when the clock has stepped back over it: the
    // others have it by their own clocks.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        const int64_t then = kNow + kHour + 5;
        say(c.ben, c.group, chat("one"), then * 1000);
        c.ben.client->step(then, true, true);
        c.ben.client->step(then, true, true);
        say(c.ben, c.group, chat("two"), (then - 10) * 1000);
        tick(c.ben, then - 10);
        CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat waits room"));
        CHECK_EQ(rowsOf(c.ben, address)[1].next, kNow + kHour + 600);
    }
    // A row is judged by the time of its object, and not by the one when it was written: that one
    // can be from a clock that was ahead.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        say(c.ben, c.group, chat("one"), (kNow + kHour) * 1000);
        makeReady(c.ben, kNow);
        const int64_t then = kNow + kHour + 600; // no reader is in the hour of the first any more
        const int64_t two = say(c.ben, c.group, chat("two"), then * 1000);
        makeReady(c.ben, then);
        // The second alone is handed over, as a delivery does it.
        const auto job = jobOf(c.ben, two);
        c.ben.client->groups().handedOver(*c.ben.mailbox, job, then);
        c.ben.mailbox->updateJob(job.id, "submitted");
        tick(c.ben, then);
        CHECK_EQ(outbox(c.ben, address), std::string("chat works; chat out"));
    }
    // What is ahead with a later time counts for the order when it is less than 3 hours ahead.
    for (const int64_t ahead : {3 * kHour - 1, 3 * kHour}) {
        Circle c;
        const std::string address = c.address();
        const int64_t first = addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "{}");
        const int64_t two = say(c.ben, c.group, chat("two"), kNow * 1000);
        tick(c.ben, kNow);
        CHECK_EQ(sentOf(c, two), kNow * 1000);
        auto row = rowAt(c.ben, first);
        row.state = GroupOut::State::Out;
        row.why = GroupOut::Why::None;
        row.out = kNow;
        row.expires = kNow + ahead + 7 * kDay;
        row.message = bmc::Bytes(32, 1);
        setRow(c.ben, row);
        c.ben.client->groups().forget();
        tick(c.ben, kNow);
        CHECK_EQ(sentOf(c, two), ahead < 3 * kHour ? (kNow + ahead) * 1000 + 999 : kNow * 1000);
    }
    // What waits since the clock was a year ahead does not wait until it is there again.
    {
        Circle c;
        const std::string address = c.address();
        limit(c, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
        const int64_t broken = addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits, "{}");
        say(c.ben, c.group, chat("one"), year * 1000);
        say(c.ben, c.group, chat("two"), year * 1000);
        tick(c.ben, year);
        CHECK_EQ(outbox(c.ben, address),
                 std::string("chat waits later; chat works; chat waits room"));
        auto row = rowAt(c.ben, broken);
        row.body = chatBody(address, "mended");
        setRow(c.ben, row);
        c.ben.client->step(kNow, true); // and without a network it says so
        CHECK_EQ(outbox(c.ben, address),
                 std::string("chat waits network; chat works; chat waits network"));
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address),
                 std::string("chat works; chat waits room; chat waits room"));
        CHECK_EQ(rowsOf(c.ben, address)[1].next, kNow + kHour + 600);
    }
    // The same while caught up, and from where on a `next` counts as come: more than a day and 3
    // hours ahead. A row waits for a day and ten minutes at the most.
    {
        Circle c;
        const std::string address = c.address();
        for (const int64_t ahead : {kDay + 3 * kHour, kDay + 3 * kHour + 1}) {
            auto row = rowAt(c.ben, addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits,
                                           chatBody(address, "x")));
            row.why = GroupOut::Why::Later;
            row.next = kNow + ahead;
            setRow(c.ben, row);
        }
        c.ben.client->groups().forget();
        tick(c.ben, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("chat waits later; chat works"));
    }
}

// The node refuses an object: it is made anew an hour later.
TEST(groups_send_rejected) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    const auto job = jobOf(c.ben, row);
    const auto sent = spooled(c.ben);
    CHECK_EQ(sent.size(), size_t(1));
    std::filesystem::create_directories(bmc::path(c.ben.folder + "/receipts"));
    const auto receipt = c.ben.folder + "/receipts/" + job.id + ".json";
    const auto text =
        "{\"state\":\"rejected\",\"hash\":\"" + bmc::Protocol::inventoryHash(sent[0]) + "\"}";
    bmc::test::writeFile(receipt, bmc::view(text));
    const int64_t at = kNow + 600;
    c.ben.client->step(at, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    const auto waits = rowAt(c.ben, row);
    CHECK_EQ(waits.next, at + kHour);
    CHECK(waits.job.empty() && waits.outTo.empty());
    CHECK_EQ(waits.out, int64_t(0));
    CHECK(c.ben.mailbox->jobs().empty());
    CHECK(spooled(c.ben).empty());
    CHECK(!std::filesystem::exists(bmc::path(receipt)));
    // Nothing for an hour, and it says why, also when the network goes.
    goOn({&c.ben, &c.dave}, at + kHour - 1);
    CHECK(arrived(c.dave).empty());
    c.ben.client->step(at + kHour - 1, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    tick(c.ben, at + kHour - 1);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    tick(c.ben, at + kHour); // the time that the last look has noted
    CHECK_EQ(outbox(c.ben, address), std::string("chat works"));
    goOn({&c.ben, &c.dave}, at + kHour);
    CHECK_EQ(chatOf(c.dave, address), std::string("hi"));
    CHECK_EQ(outbox(c.ben, address), std::string(""));

    // When that time has come and the network is away, it waits for that.
    auto held = rowAt(c.ben, addRow(c.ben, address, Cmd::Chat, GroupOut::State::Waits,
                                    chatBody(address, "later")));
    held.why = GroupOut::Why::Later;
    held.next = at + 2 * kHour;
    setRow(c.ben, held);
    c.ben.client->groups().forget();
    c.ben.client->step(at + 2 * kHour - 1, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits later"));
    c.ben.client->step(at + 2 * kHour, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat waits network"));
}

// The node has the object and it never comes back.
TEST(groups_send_lost) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, chat("hi"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    const auto job = jobOf(c.ben, row);
    const auto sent = spooled(c.ben);
    CHECK_EQ(sent.size(), size_t(1));
    // The node says that it has offered it, and nobody gets it.
    std::filesystem::create_directories(bmc::path(c.ben.folder + "/receipts"));
    const auto text =
        "{\"state\":\"offered\",\"hash\":\"" + bmc::Protocol::inventoryHash(sent[0]) + "\"}";
    bmc::test::writeFile(c.ben.folder + "/receipts/" + job.id + ".json", bmc::view(text));
    std::filesystem::remove(bmc::path(c.ben.folder + "/publish/" + job.id + ".object"));
    c.ben.client->step(kNow + 1, true, true);
    CHECK(c.ben.mailbox->jobs().empty());
    c.ben.client->step(kNow + kHour - 1, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    c.ben.client->step(kNow + kHour, true, false); // catching up
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    c.ben.client->step(kNow + kHour, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost"));
    // It comes after all: the row goes, with the network or without it.
    c.ben.get(sent[0], kNow + kHour);
    c.dave.get(sent[0], kNow + kHour);
    c.ben.client->step(kNow + kHour, false);
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    c.dave.read(kNow + kHour);
    CHECK_EQ(chatOf(c.dave, address), std::string("hi"));

    // With nothing else happening the look comes at that hour by itself.
    const int64_t quiet = kNow + 2 * kHour;
    say(c.ben, c.group, chat("again"), quiet * 1000);
    c.ben.client->step(quiet, true, true);
    c.ben.client->step(quiet, true, true);
    tick(c.ben, quiet + 1);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    tick(c.ben, quiet + kHour);
    CHECK_EQ(outbox(c.ben, address), std::string("chat failed lost"));
}

// A row that says that it is out while the node never had its object works again, whatever its
// kind: its job is ready, and neither its file nor a receipt is there.
TEST(groups_send_never_had) {
    Circle c;
    const std::string address = c.address();
    const auto put = [&](std::optional<Cmd> cmd, const std::string &state, bool file,
                         bool receipt) {
        const int64_t row = addRow(c.ben, address, cmd, GroupOut::State::Out, "{}");
        bmc::NetworkJob job;
        job.kind = "group";
        job.address = std::to_string(row);
        job.state = state;
        job.payload = bmc::bytesOf("an object");
        job.expires = kNow + kDay;
        auto out = rowAt(c.ben, row);
        out.job = c.ben.mailbox->addJob(std::move(job));
        out.out = kNow;
        out.outTo = c.group.chanAddress();
        out.chan = c.group.chanAddress(); // where it goes, so it need not be made anew
        out.expires = kNow + 28 * kDay;
        setRow(c.ben, out);
        std::filesystem::create_directories(bmc::path(c.ben.folder + "/publish"));
        std::filesystem::create_directories(bmc::path(c.ben.folder + "/receipts"));
        if (file)
            bmc::test::writeFile(c.ben.folder + "/publish/" + out.job + ".object",
                                 bmc::view("an object"));
        if (receipt)
            bmc::test::writeFile(c.ben.folder + "/receipts/" + out.job + ".json", bmc::view("{}"));
        return row;
    };
    const int64_t statement = put(Cmd::Remove, "ready", false, false);
    put(std::nullopt, "ready", false, false);    // a state
    put(Cmd::Remove, "ready", true, false);      // the file is there
    put(Cmd::Remove, "ready", false, true);      // the receipt is there
    put(Cmd::Remove, "submitted", false, false); // its file was written once
    const int64_t lost = put(Cmd::Remove, "ready", false, false);
    c.ben.mailbox->removeJob(rowAt(c.ben, lost).job);
    c.ben.client->groups().forget();
    tick(c.ben, kNow);
    // The state row goes in a program that has not the coordinator's keys.
    CHECK_EQ(outbox(c.ben, address),
             std::string("remove works; remove out; remove out; remove out; remove out"));
    CHECK_EQ(rowAt(c.ben, statement).out, int64_t(0));
    CHECK(rowAt(c.ben, statement).outTo.empty());
}

// What the node has not got can be taken back, and what has failed can be removed.
TEST(groups_send_cancel) {
    // While it is worked on: the work stops with its job.
    {
        const HeldWork held;
        Circle c;
        const int64_t row = say(c.ben, c.group, chat("worked on"), kNow * 1000);
        c.ben.client->step(kNow, true, true);
        CHECK(c.ben.client->step(kNow, true, true).working);
        CHECK(cancel(c.ben, row));
        CHECK_EQ(outbox(c.ben, c.address()), std::string(""));
        CHECK(c.ben.mailbox->jobs().empty());
        CHECK(!c.ben.client->step(kNow, true, true).working);
    }
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    // While it waits.
    const int64_t waiting = say(c.ben, c.group, post("Never", "sent"), kNow * 1000);
    CHECK(cancel(c.ben, waiting));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    // While its object is ready for the node.
    const int64_t ready = say(c.ben, c.group, chat("nor this"), kNow * 1000);
    makeReady(c.ben, kNow);
    CHECK(cancel(c.ben, ready));
    CHECK_EQ(outbox(c.ben, address), std::string(""));
    CHECK(c.ben.mailbox->jobs().empty());
    goOn({&c.ben, &c.dave}, kNow);
    CHECK(arrived(c.dave).empty());
    // Once the node has it, it is too late.
    const int64_t out = say(c.ben, c.group, chat("too late"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    CHECK(!cancel(c.ben, out));
    CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
    goOn({&c.ben, &c.dave}, kNow);
    CHECK_EQ(chatOf(c.dave, address), std::string("too late"));
    // What has failed goes. What is not there stays not there, and a statement that the node has
    // had once, or a state, stay.
    const int64_t failed = addRow(c.ben, address, Cmd::Chat, GroupOut::State::Failed, "{}");
    CHECK(cancel(c.ben, failed));
    CHECK(!cancel(c.ben, failed));
    const int64_t statement = addRow(c.ben, address, Cmd::Add, GroupOut::State::Waits, "{}");
    auto handed = rowAt(c.ben, statement);
    handed.out = kNow;
    setRow(c.ben, handed);
    const int64_t state = addRow(c.ben, address, std::nullopt, GroupOut::State::Waits, "");
    CHECK(!cancel(c.ben, statement));
    CHECK(!cancel(c.ben, state));
    CHECK_EQ(outbox(c.ben, address), std::string("add waits; state waits"));

    // What a row that is taken back has counted is free at once.
    Circle d;
    limit(d, kCreated + 2 * kHour, {1, 1000, 1000, 4096});
    const int64_t first = say(d.ben, d.group, chat("A"), kNow * 1000);
    say(d.ben, d.group, chat("B"), kNow * 1000);
    makeReady(d.ben, kNow);
    CHECK_EQ(outbox(d.ben, d.address()), std::string("chat works; chat waits room"));
    CHECK(cancel(d.ben, first));
    tick(d.ben, kNow);
    CHECK_EQ(outbox(d.ben, d.address()), std::string("chat works"));
}

// What was written while the group was private does not go into the public chan, and sent again it
// does. What was written for the public chan goes into the private one.
TEST(groups_send_was_private) {
    const EasyWork easy;
    for (const bool ready : {false, true}) {
        Circle c;
        const std::string address = c.address();
        const int64_t row = say(c.ben, c.group, chat("between us"), kNow * 1000);
        if (ready)
            makeReady(c.ben, kNow);
        else
            c.ben.client->step(kNow, true);
        c.group.draft.list.kind = Kind::Public;
        ++c.group.draft.number;
        c.publish(kCreated + 2 * kHour);
        goOn({&c.ben, &c.dave}, kNow);
        CHECK_EQ(outbox(c.ben, address), std::string("chat failed public"));
        CHECK(arrived(c.dave).empty());
        CHECK(c.ben.mailbox->jobs().empty());
        const int64_t added = again(c.ben, row, kNow * 1000);
        CHECK(rowAt(c.ben, added).kind == Kind::Public);
        goOn({&c.ben, &c.dave}, kNow);
        CHECK_EQ(chatOf(c.dave, address), std::string("between us"));
        CHECK_EQ(arrived(c.dave).size(), size_t(1));
        CHECK_EQ(opened(c.group.chan(c.group.draft.number), arrived(c.dave)[0]).body,
                 std::string("between us"));
    }
    for (const bool ready : {false, true}) {
        Circle c;
        const std::string address = c.address();
        c.group.draft.list.kind = Kind::Public;
        ++c.group.draft.number;
        c.publish(kCreated + 2 * kHour);
        const int64_t row = say(c.ben, c.group, chat("to all"), kNow * 1000);
        CHECK(rowAt(c.ben, row).kind == Kind::Public);
        if (ready)
            makeReady(c.ben, kNow);
        else
            c.ben.client->step(kNow, true);
        c.group.draft.list.kind = Kind::Private;
        c.group.nextChan();
        c.publish(kCreated + 3 * kHour);
        goOn({&c.ben, &c.dave}, kNow);
        CHECK_EQ(chatOf(c.dave, address), std::string("to all"));
        CHECK_EQ(outbox(c.ben, address), std::string(""));
        CHECK_EQ(arrived(c.dave).size(), size_t(1));
        CHECK_EQ(opened(c.group.chan(c.group.draft.number), arrived(c.dave)[0]).body,
                 std::string("to all"));
    }
}

// again() is for a chat or a post that has failed: the same text is said now, in a new row behind
// all others.
TEST(groups_send_again) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    const int64_t row = say(c.ben, c.group, post("News", "x"), kNow * 1000);
    c.ben.client->step(kNow, true, true);
    c.ben.client->step(kNow, true, true);
    CHECK_EQ(again(c.ben, row, kNow * 1000), int64_t(0)); // it is out
    c.ben.client->step(kNow + kHour, true, true);
    CHECK_EQ(outbox(c.ben, address), std::string("post failed lost"));
    const auto before = rowAt(c.ben, row);
    CHECK(!before.chan.empty() && !before.message.empty() && !before.outTo.empty());
    CHECK(before.expires && before.out);
    const int64_t later = kNow + 2 * kHour;
    const int64_t added = again(c.ben, row, later * 1000);
    CHECK(added > row);
    CHECK_EQ(outbox(c.ben, address), std::string("post waits"));
    const auto fresh = rowAt(c.ben, added);
    CHECK(fresh.chan.empty() && fresh.message.empty() && fresh.job.empty() && fresh.outTo.empty());
    CHECK_EQ(fresh.expires, int64_t(0));
    CHECK_EQ(fresh.out, int64_t(0));
    CHECK_EQ(fresh.next, int64_t(0));
    CHECK_EQ(fresh.time, later * 1000);
    CHECK(fresh.cmd == Cmd::Post && fresh.kind == Kind::Private);
    CHECK_EQ(fresh.body, before.body);
    CHECK_EQ(again(c.ben, row, later * 1000), int64_t(0));   // it is gone
    CHECK_EQ(again(c.ben, added, later * 1000), int64_t(0)); // it waits
    tick(c.ben, kNow + kHour);                               // it is looked at in the next tick
    CHECK_EQ(outbox(c.ben, address), std::string("post works"));
    CHECK_EQ(again(c.ben, added, later * 1000), int64_t(0)); // it works
    CHECK_EQ(again(c.ben, 1000000, later * 1000), int64_t(0));
    const int64_t statement = addRow(c.ben, address, Cmd::Add, GroupOut::State::Failed, "{}");
    const int64_t state = addRow(c.ben, address, std::nullopt, GroupOut::State::Failed, "");
    CHECK_EQ(again(c.ben, statement, later * 1000), int64_t(0));
    CHECK_EQ(again(c.ben, state, later * 1000), int64_t(0));
    CHECK_EQ(outbox(c.ben, address), std::string("post works; add failed; state failed"));
    // A locked vault: nothing is done.
    {
        const Reopen reopen{c.ben};
        const int64_t other = addRow(c.ben, address, Cmd::Chat, GroupOut::State::Failed, "{}");
        c.ben.vault->lock();
        CHECK_EQ(again(c.ben, other, later * 1000), int64_t(0));
        CHECK(rowAt(c.ben, other).state == GroupOut::State::Failed);
    }

    // The first of three is said again while the others wait: it goes out last.
    Circle d;
    const std::string there = d.address();
    const int64_t first =
        addRow(d.ben, there, Cmd::Chat, GroupOut::State::Failed, chatBody(there, "first"));
    say(d.ben, d.group, chat("second"), kNow * 1000);
    say(d.ben, d.group, chat("third"), kNow * 1000);
    CHECK(again(d.ben, first, kNow * 1000));
    goOn({&d.ben, &d.dave}, kNow);
    CHECK_EQ(chatOf(d.dave, there), std::string("second third first"));

    // Where the group cannot be written to, the next look says why once more.
    Circle closed;
    const int64_t gone = say(closed.ben, closed.group, chat("late"), kNow * 1000);
    closed.group.draft.closed = true;
    closed.publish(kCreated + 2 * kHour);
    goOn({&closed.ben, &closed.dave}, kNow);
    CHECK_EQ(outbox(closed.ben, closed.address()), std::string("chat failed closed"));
    CHECK(again(closed.ben, gone, kNow * 1000));
    CHECK_EQ(outbox(closed.ben, closed.address()), std::string("chat waits"));
    tick(closed.ben, kNow);
    CHECK_EQ(outbox(closed.ben, closed.address()), std::string("chat failed closed"));
}

// Another identity of ben's takes part: what ben has written stays with its words, and again() does
// not send it under the other name. It does when ben takes part again.
TEST(groups_send_again_other) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    c.group.draft.requests = true; // so that another one can ask to get in
    c.publish(kCreated + 2 * kHour);
    // A chat is out and never comes back, a chat and a post wait.
    const int64_t out = say(c.ben, c.group, chat("out"), kNow * 1000);
    fake::handOut(c.ben, kNow);
    const int64_t chatted = say(c.ben, c.group, chat("waiting"), kNow * 1000);
    const int64_t posted = say(c.ben, c.group, post("News", "x"), kNow * 1000);
    CHECK_EQ(outbox(c.ben, address), std::string("chat out; chat waits; post waits"));

    // alice puts ben out, and ben2 asks to get in, and takes the request back.
    c.group.putOut("ben");
    c.group.nextChan();
    const auto without = c.group.state(kCreated + 3 * kHour);
    c.ben.get(without, kCreated + 3 * kHour);
    c.dave.get(without, kCreated + 3 * kHour);
    fake::scanned(c.ben, kNow);
    const AlsoIn second{*c.ben.vault, c.ben.vault->addIdentity(fake::person("ben2"))};
    CHECK(cancel(c.ben, c.ben.client->groups().ask(*c.ben.mailbox, *c.ben.vault, address,
                                                   second.address, "me too", kNow * 1000)));
    const int64_t later = kNow + kHour;
    for (int i = 0; i < 3; ++i)
        readAndLook(c.ben, later);
    const std::string failed = "chat failed lost; chat failed gone; post failed gone";
    CHECK_EQ(outbox(c.ben, address), failed);
    for (const int64_t row : {out, chatted, posted}) {
        const auto before = rowAt(c.ben, row);
        CHECK_EQ(againRefusal(c.ben, row, later * 1000), Code::State);
        CHECK_EQ(rowAt(c.ben, row).body, before.body);
    }
    CHECK_EQ(outbox(c.ben, address), failed);

    // alice lets ben in again, and he asks: he takes part once more, and sends it.
    c.group.letIn("ben", kDayMade);
    c.group.nextChan();
    const auto with = c.group.state(kCreated + 4 * kHour);
    c.ben.get(with, kCreated + 4 * kHour);
    c.dave.get(with, kCreated + 4 * kHour);
    fake::scanned(c.ben, later);
    c.ben.client->groups().ask(*c.ben.mailbox, *c.ben.vault, address, c.ben.me, "back",
                               later * 1000);
    goOn({&c.ben, &c.dave}, later);
    CHECK_EQ(c.ben.members(address), std::string("alice ben dave"));
    const int64_t resent = again(c.ben, chatted, later * 1000);
    CHECK(resent);
    CHECK(again(c.ben, posted, later * 1000));
    // What was sent again is still his: lost once more, he sends it once more.
    fake::handOut(c.ben, later);
    tick(c.ben, later + kHour);
    CHECK(again(c.ben, resent, (later + kHour) * 1000));
    goOn({&c.ben, &c.dave}, later + kHour);
    CHECK_EQ(chatBy(c.dave, address, c.ben.me), std::string("waiting"));
}
