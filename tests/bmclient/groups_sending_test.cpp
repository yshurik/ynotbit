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
using fake::chat;
using fake::damage;
using fake::EasyWork;
using fake::goOn;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::opens;
using fake::opensAt;
using fake::outbox;
using fake::pass;
using fake::Reopen;
using fake::said;

namespace {
bmc::group::Message post(const std::string &subject, const std::string &body) {
    auto message = said(Cmd::Post);
    message.subject = subject;
    message.body = body;
    return message;
}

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

int64_t say(fake::Reader &reader, const fake::HandmadeGroup &group, bmc::group::Message message,
            int64_t nowMs) {
    return reader.client->groups().send(*reader.mailbox, *reader.vault, group.address(),
                                        std::move(message), nowMs);
}
// What send() refuses with; the code 0 when it takes the message.
Code refusal(fake::Reader &reader, const std::string &group, bmc::group::Message message) {
    try {
        reader.client->groups().send(*reader.mailbox, *reader.vault, group, std::move(message),
                                     kNow * 1000);
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
// The groups' turn alone, told that the program has caught up.
void tick(fake::Reader &reader, int64_t now) {
    reader.client->groups().tick(reader.client->cache(), *reader.mailbox, *reader.vault, now, true);
}
// The delivery's turn alone, with the groups or without them.
void deliver(fake::Reader &reader, int64_t now, bool online = true, bool withGroups = true) {
    reader.client->delivery().tick(*reader.mailbox, *reader.vault, online, now,
                                   withGroups ? &reader.client->groups() : nullptr);
}
// The scan and the groups' turn, as a step begins.
void readAndLook(fake::Reader &reader, int64_t now) {
    reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault, now, 512,
                                   150, &reader.client->groups());
    tick(reader, now);
}
// The jobs of the rows of an outbox.
std::vector<bmc::NetworkJob> groupJobs(fake::Reader &reader) {
    std::vector<bmc::NetworkJob> found;
    for (auto &job : reader.mailbox->jobs())
        if (job.kind == "group")
            found.push_back(std::move(job));
    return found;
}
// The objects that wait for the node to take them.
std::vector<bmc::Bytes> spooled(fake::Reader &reader) {
    std::vector<bmc::Bytes> found;
    const auto folder = bmc::path(reader.folder + "/publish");
    if (std::filesystem::is_directory(folder))
        for (const auto &entry : std::filesystem::directory_iterator(folder))
            found.push_back(bmc::test::readFile(entry.path().string()));
    return found;
}
// The messages that have come to a reader's node, chats and posts among them.
std::vector<bmc::Bytes> arrived(fake::Reader &reader) {
    std::vector<bmc::Bytes> found;
    for (auto &object : reader.client->cache().after(0, 2000))
        if (bmc::Wire::header(object.payload)->type == 2)
            found.push_back(std::move(object.payload));
    return found;
}
// The message in an object that this chan opens.
bmc::group::Message opened(const bmc::Identity &chan, const bmc::Bytes &object) {
    const auto read = bmc::Wire::decodeMessage(object, chan);
    CHECK(read);
    auto message = bmc::group::readMessage(read->message.body);
    CHECK(message);
    return std::move(*message);
}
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
    return GroupStore(*reader.mailbox).addOut(out);
}
// The body of a chat of this group as send() writes it.
std::string chatBody(const std::string &group, const std::string &text) {
    auto message = chat(text);
    message.group = group;
    message.time = kNow * 1000;
    return bmc::group::writeMessage(message);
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
// handedOver() with no file written: the chat arrives once. With another chan while it is stopped
// it arrives once in that one, or in the former one where the node has it already, or it is lost
// and nobody has it.
TEST(groups_send_stopped) {
    const EasyWork easy;
    for (int change = -1; change < 8; ++change) { // the stop at which another chan comes; -1: none
        Circle c;
        const std::string address = c.address();
        const int64_t former = c.group.draft.number;
        int stops = 0;
        const auto stop = [&] {
            c.ben.restart();
            if (stops++ != change)
                return;
            c.group.nextChan();
            const auto state = c.group.state(kNow);
            c.ben.get(state, kNow);
            c.dave.get(state, kNow);
        };
        say(c.ben, c.group, chat("hi"), kNow * 1000);
        stop(); // 0: written
        readAndLook(c.ben, kNow);
        stop(); // 1: the object is made
        readAndLook(c.ben, kNow);
        deliver(c.ben, kNow, false);
        stop(); // 2: its proof of work has started
        readAndLook(c.ben, kNow);
        deliver(c.ben, kNow, false);
        deliver(c.ben, kNow, false);
        stop(); // 3: and ended
        readAndLook(c.ben, kNow);
        // As a delivery does, up to the line before it writes the file.
        if (const auto jobs = groupJobs(c.ben);
            !jobs.empty() && jobs[0].state == "ready" &&
            c.ben.client->groups().mayGo(*c.ben.mailbox, jobs[0]))
            c.ben.client->groups().handedOver(*c.ben.mailbox, jobs[0], kNow);
        stop(); // 4: the row says that it is out, and there is no file
        readAndLook(c.ben, kNow);
        deliver(c.ben, kNow);
        stop(); // 5: the file is there
        pass({&c.ben, &c.dave}, kNow);
        stop(); // 6: the node has offered it
        readAndLook(c.ben, kNow);
        stop(); // 7: it has come back
        CHECK_EQ(stops, 8);
        goOn({&c.ben, &c.dave}, kNow);

        const bool lost = change == 4;
        if (lost) {
            CHECK_EQ(outbox(c.ben, address), std::string("chat out"));
            goOn({&c.ben, &c.dave}, kNow + kHour);
        }
        CHECK_EQ(outbox(c.ben, address), std::string(lost ? "chat failed lost" : ""));
        CHECK_EQ(chatOf(c.dave, address), std::string(lost ? "" : "hi"));
        CHECK_EQ(chatOf(c.ben, address), std::string(lost ? "" : "hi"));
        CHECK(c.ben.mailbox->jobs().empty());
        CHECK(spooled(c.ben).empty());
        // One object, and none where it is lost; into the chan that was there when the node got it.
        const auto went = arrived(c.dave);
        CHECK_EQ(went.size(), size_t(lost ? 0 : 1));
        if (!lost)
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
    const auto mayGo = [&](GroupOut::State state, const std::string &chan) {
        GroupStore store(*c.ben.mailbox);
        auto row = *store.outAt(addRow(c.ben, address, Cmd::Chat, state, "{}"));
        row.chan = chan;
        store.setOut(row);
        bmc::NetworkJob job;
        job.kind = "group";
        job.address = std::to_string(row.row);
        return c.ben.client->groups().mayGo(*c.ben.mailbox, job);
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
    bmc::NetworkJob job;
    job.kind = "group";
    job.address = "1000000"; // no such row
    CHECK(!c.ben.client->groups().mayGo(*c.ben.mailbox, job));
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

// A tick makes objects for a short time only; the rest comes with the next ones, in order.
TEST(groups_send_many) {
    const EasyWork easy;
    Circle c;
    const std::string address = c.address();
    c.group.draft.list.limits.chat = {1200, 10000, 1000, 4096}; // room for all of them
    c.publish(kCreated + 2 * kHour);
    constexpr size_t kMany = 1000; // more than any computer makes in one turn
    {
        bmc::Mailbox::Batch batch(*c.ben.mailbox);
        for (size_t i = 0; i < kMany; ++i)
            say(c.ben, c.group, chat("number " + std::to_string(i)), kNow * 1000);
        batch.commit();
    }
    c.ben.client->step(kNow, true); // every one waits for the network
    tick(c.ben, kNow);
    CHECK(!groupJobs(c.ben).empty());
    CHECK(groupJobs(c.ben).size() < kMany);
    // What is not made yet waits for its turn, not for the network.
    for (const auto &row : GroupStore(*c.ben.mailbox).outs(address))
        CHECK(row.why == GroupOut::Why::None);
    for (size_t i = 0; i < kMany && groupJobs(c.ben).size() < kMany; ++i)
        tick(c.ben, kNow);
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
}
