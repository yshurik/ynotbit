// Letters about a group (docs/groups.md, "Messages"): an invite, an acceptance and a key go from
// one person to another. They are delivered as letters are and are in no list of letters, and on
// the way in they are no mail for a program that shows groups.
#include "group_world.h"
#include <algorithm>
#include <bmc/chat_format.h>
#include <bmc/group_message.h>
#include <bmc/path.h>
#include <bmc/protocol.h>
#include <bmc/reading_note.h>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

using bmc::group::Cmd;
using bmc::group::Kind;
using fake::deliver;
using fake::EasyWork;
using fake::goOn;
using fake::HandmadeGroup;
using fake::HeldWork;
using fake::kCreated;
using fake::kDay;
using fake::kNow;
using fake::opens;
using fake::pass;
using fake::person;
using fake::Reader;
using fake::spooled;
using fake::tick;
using Letter = bmc::GroupStore::Letter;

namespace {
HandmadeGroup friendsOfAlice() {
    return HandmadeGroup("alice", "Friends", Kind::Private, kCreated);
}

// --- what a letter about a group says ---

std::string inviteBody(const HandmadeGroup &group) {
    bmc::group::Invite invite;
    invite.group = group.address();
    invite.title = group.draft.title;
    invite.kind = group.draft.list.kind;
    invite.token = bmc::Bytes(16, 7);
    return "Come along.\n" + bmc::group::writeInvite(invite);
}
std::string messageBody(bmc::group::Message message, const std::string &group) {
    message.group = group;
    return bmc::group::writeMessage(message);
}
std::string acceptBody(const std::string &group) {
    auto message = fake::said(Cmd::Accept);
    message.token = bmc::Bytes(16, 7);
    return messageBody(std::move(message), group);
}
std::string keyBody(const std::string &group) {
    auto message = fake::said(Cmd::Key);
    message.state = bmc::Bytes(32, 3);
    message.key = bmc::Secret(32);
    std::memset(message.key.data(), 9, 32);
    return messageBody(std::move(message), group);
}

// The reader writes a letter about the group to somebody, at `now`; its id.
std::string letter(Reader &reader, const HandmadeGroup &group, Letter::What what,
                   const std::string &to, int64_t now = kNow) {
    Letter one;
    one.group = group.address();
    one.from = reader.me;
    one.to = person(to).address;
    one.what = what;
    if (what == Letter::What::Invite) {
        one.subject = "Friends";
        one.body = inviteBody(group);
    } else if (what == Letter::What::Accept)
        one.body = acceptBody(group.address());
    else {
        one.of = bmc::Bytes(32, 3);
        one.body = keyBody(group.address());
    }
    return bmc::GroupStore(*reader.mailbox).addLetter(one, now);
}

// --- the programs ---

// The reader has the public key of this person. `behaviors` 0: they send no acknowledgments.
void knows(Reader &reader, const std::string &name, uint32_t behaviors = 1) {
    const auto key = bmc::Wire::publicIdentity(person(name));
    reader.mailbox->savePublicKey(
        {key.address, key.signingKey, key.encryptionKey, 1000, 1000, behaviors, kNow + 28 * kDay});
}
std::string stateOf(Reader &reader, const std::string &id) {
    return reader.mailbox->outgoing(id).state;
}
std::vector<bmc::NetworkJob> jobsOf(Reader &reader, const std::string &owner) {
    std::vector<bmc::NetworkJob> found;
    for (auto &job : reader.mailbox->jobs())
        if (job.owner == owner)
            found.push_back(std::move(job));
    return found;
}
// The one job of a letter.
bmc::NetworkJob jobFor(Reader &reader, const std::string &id) {
    auto found = jobsOf(reader, id);
    CHECK_EQ(found.size(), size_t(1));
    return std::move(found[0]);
}
std::string spoolOf(Reader &reader, const std::string &job) {
    return reader.folder + "/publish/" + job + ".object";
}
bool waitsForNode(Reader &reader, const std::string &job) {
    return std::filesystem::exists(bmc::path(spoolOf(reader, job)));
}
// Delivery takes its turns until the node has the object of the letter.
bmc::Bytes given(Reader &reader, const std::string &id, int64_t now) {
    for (int turn = 0; turn < 20; ++turn) {
        for (const auto &job : jobsOf(reader, id))
            if (job.kind == "message" && waitsForNode(reader, job.id))
                return bmc::test::readFile(spoolOf(reader, job.id));
        deliver(reader, now);
    }
    CHECK(!"the node is not given the object of the letter");
    return {};
}
// The scan alone, to the end of what the node has; how many letters it counts.
int scanned(Reader &reader, int64_t now) {
    return reader.client->delivery().scan(reader.client->cache(), *reader.mailbox, *reader.vault,
                                          now, 512, 0, &reader.client->groups());
}
// The jobs that send acknowledgments of what came in.
int acknowledgments(Reader &reader) {
    int found = 0;
    for (const auto &job : reader.mailbox->jobs())
        found += job.kind == "incoming-ack";
    return found;
}
int lettersIn(Reader &reader, const std::string &folder, bool unreadOnly = false) {
    return reader.mailbox->messageCount(folder, "", "", unreadOnly);
}
std::filesystem::path noteOf(Reader &reader) {
    return bmc::path(reader.folder + "/reading-" + reader.mailbox->keyId());
}
// The states of the letters of a group in their order, "published queued".
std::string states(Reader &reader, const HandmadeGroup &group) {
    std::string all;
    for (const auto &row : bmc::GroupStore(*reader.mailbox).letters(group.address()))
        all += (all.empty() ? "" : " ") + row.state;
    return all;
}

// An ordinary letter and a chat of the reader's that wait to go out; their ids. Written as rows:
// queueing them would ask for the time of day.
std::pair<std::string, std::string> queueLetterAndChat(Reader &reader, const std::string &to) {
    const auto draft = reader.mailbox->saveDraft("", reader.me, to, "Hello", "a letter");
    const std::string chat = "chat-of-this-test", at = std::to_string(kNow);
    fake::damage(reader,
                 "INSERT INTO outbox(id,kind,state,expires) VALUES('" + draft +
                     "','direct','queued'," + std::to_string(kNow + 4 * kDay) +
                     "); UPDATE messages SET folder='Outbox' WHERE hash='" + draft +
                     "'; INSERT INTO chat_messages(id,local_address,peer_address,direction,seqno,"
                     "body,received,expires,state) VALUES('" +
                     chat + "','" + reader.me + "','" + to + "','out',1,'a chat'," + at + "," +
                     std::to_string(kNow + kDay) +
                     ",'queued'); INSERT INTO chat_outbox(id,state,expires) VALUES('" + chat +
                     "','queued'," + std::to_string(kNow + kDay) + ")");
    return {draft, chat};
}

// --- mail that comes in ---

// A chat that has expired when it is read is not kept, and that goes by the real clock.
constexpr int64_t kFar = 4102444800; // 2100
// A msg from alice as her program makes it, which asks for an acknowledgment.
bmc::Bytes mail(const bmc::PublicIdentity &to, const std::string &subject, const std::string &body,
                int64_t expires = kNow + kDay) {
    static int made = 0;
    const auto token =
        bmc::hash(bmc::Digest::Sha256, bmc::view("letter " + std::to_string(++made)));
    return bmc::Wire::encodeMessage(person("alice"), to, subject, body, expires,
                                    bmc::Wire::acknowledgment(token, expires));
}
bmc::Bytes mailToDave(const std::string &subject, const std::string &body) {
    return mail(bmc::Wire::publicIdentity(person("dave")), subject, body);
}
// What people tell each other about a group, each from alice to dave.
std::vector<bmc::Bytes> aboutGroups(const HandmadeGroup &friends) {
    auto owner = fake::said(Cmd::Owner);
    owner.title = friends.draft.title;
    auto hello = fake::chat("hello");
    hello.time = kNow * 1000;
    const auto nowhere = bmc::group::coordinatorOf(person("zoe"), "Nowhere").address;
    return {mailToDave("", acceptBody(friends.address())),
            mailToDave("", keyBody(friends.address())),
            mailToDave("", messageBody(std::move(owner), friends.address())),
            mailToDave("", messageBody(std::move(hello), friends.address())),
            mailToDave("", acceptBody(nowhere)), mailToDave("Friends", inviteBody(friends)),
            // With what the readers let stand before a message and behind an invite.
            mailToDave("", "\xEF\xBB\xBF \r\n\t" + acceptBody(friends.address())),
            mailToDave("Friends", inviteBody(friends) + " \r\n\n")};
}
} // namespace

// alice's program writes to somebody whose key it does not have: the key is asked for and comes,
// the letter goes, and the acknowledgment comes back. It is in no list and has no history.
TEST(groups_letters_goes) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice"), dave(bmc::test::tempDir(), "dave");
    CHECK(opens(alice, friends));
    dave.takeLetters();
    const auto id = letter(alice, friends, Letter::What::Invite, "dave");
    CHECK(!alice.mailbox->publicKey(dave.me, kNow));
    goOn({&alice, &dave}, kNow);

    CHECK(alice.mailbox->publicKey(dave.me, kNow));
    const auto sent = alice.mailbox->outgoing(id);
    CHECK(sent.group);
    CHECK_EQ(sent.state, std::string("acknowledged"));
    CHECK(!sent.objectHash.empty());
    CHECK(alice.mailbox->messages().empty());
    CHECK(alice.mailbox->outbox().empty());
    CHECK(alice.mailbox->groupLetters().empty());
    CHECK(alice.mailbox->events(id).empty());
    CHECK(alice.mailbox->jobs().empty());
    CHECK(spooled(alice).empty());
    CHECK(dave.mailbox->messages().empty());
    CHECK(dave.mailbox->jobs().empty());
}

// Nobody answers: another object after 4, 8 and 12 days, each with four days to live, and on day 16
// the letter is expired. The scan does not start again.
TEST(groups_letters_again) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends));
    knows(alice, "dave");
    alice.get({bmc::Wire::getPubkey(person("zoe").address, kNow + kDay),
               bmc::Wire::getPubkey(person("ben").address, kNow + kDay)},
              kNow);
    alice.readAll(kNow);
    const int64_t checkpoint = alice.mailbox->checkpoint();
    CHECK(checkpoint > 0);
    const auto id = letter(alice, friends, Letter::What::Invite, "dave");

    bmc::Bytes token, acknowledgment;
    for (int tries = 0; tries < 4; ++tries) {
        const int64_t at = kNow + tries * 4 * kDay;
        if (tries) {
            // Not before the four days are over.
            deliver(alice, at - 1);
            CHECK_EQ(alice.mailbox->outgoing(id).attempts, tries);
            CHECK_EQ(stateOf(alice, id), std::string("awaiting_ack"));
            CHECK(jobsOf(alice, id).empty());
        }
        const auto object = given(alice, id, at);
        const auto sent = alice.mailbox->outgoing(id);
        CHECK_EQ(sent.attempts, tries + 1);
        CHECK_EQ(sent.expires, at + 4 * kDay);
        CHECK_EQ(bmc::Wire::header(object)->expires, at + 4 * kDay);
        const auto read = bmc::Wire::decodeMessage(object, person("dave"));
        CHECK(read);
        const auto asks = bmc::Wire::acknowledgmentToken(read->acknowledgment);
        if (tries) {
            CHECK_EQ(asks, token);
            CHECK(read->acknowledgment != acknowledgment);
        }
        token = asks;
        acknowledgment = read->acknowledgment;
        CHECK_EQ(pass({&alice}, at), 1);
        deliver(alice, at);
        CHECK_EQ(stateOf(alice, id), std::string("awaiting_ack"));
        CHECK_EQ(alice.mailbox->checkpoint(), checkpoint);
    }
    for (const int64_t day : {16, 20}) {
        deliver(alice, kNow + day * kDay);
        deliver(alice, kNow + day * kDay);
        CHECK_EQ(stateOf(alice, id), std::string("expired"));
        CHECK_EQ(alice.mailbox->outgoing(id).attempts, 4);
        CHECK(alice.mailbox->jobs().empty());
        CHECK(spooled(alice).empty());
        CHECK(alice.mailbox->groupLetters().empty());
    }
    CHECK_EQ(alice.mailbox->checkpoint(), checkpoint);
    CHECK(alice.mailbox->events(id).empty());
    // An acknowledgment that comes after all is taken, as one for a letter is.
    alice.get(acknowledgment, kNow + 20 * kDay);
    scanned(alice, kNow + 20 * kDay);
    CHECK_EQ(stateOf(alice, id), std::string("acknowledged"));
}

// The node is away. The next try begins when this program sees that the four days are over,
// however late that is, and nothing of the former one is left for the node or in the works.
TEST(groups_letters_away) {
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends));
    knows(alice, "dave");
    knows(alice, "ben");
    const auto searching = letter(alice, friends, Letter::What::Invite, "dave");
    {
        const HeldWork held;
        deliver(alice, kNow);
        deliver(alice, kNow);
        CHECK(alice.client->delivery().working());
        deliver(alice, kNow + 4 * kDay);
        CHECK_EQ(alice.mailbox->outgoing(searching).attempts, 2);
        CHECK(!alice.client->delivery().working());
        CHECK(jobsOf(alice, searching).empty());
    }
    alice.mailbox->setDelivery(searching, "cancelled");
    const EasyWork easy;
    const auto left = letter(alice, friends, Letter::What::Invite, "ben");
    given(alice, left, kNow);
    const auto former = jobFor(alice, left).id;
    CHECK(waitsForNode(alice, former));
    deliver(alice, kNow + 10 * kDay);
    CHECK_EQ(alice.mailbox->outgoing(left).attempts, 2);
    CHECK_EQ(alice.mailbox->outgoing(left).expires, kNow + 14 * kDay);
    CHECK(!waitsForNode(alice, former));
}

// What the node refuses, and what has no identity to go from, is tried again when its four days are
// over: nobody is there to press Retry.
TEST(groups_letters_refused) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends));
    knows(alice, "dave");
    const auto id = letter(alice, friends, Letter::What::Invite, "dave");
    const auto first = given(alice, id, kNow);
    fake::reject(alice, jobFor(alice, id), first, kNow);
    CHECK_EQ(stateOf(alice, id), std::string("failed"));
    CHECK(alice.mailbox->jobs().empty());
    CHECK(spooled(alice).empty());
    deliver(alice, kNow + 4 * kDay - 1);
    CHECK_EQ(stateOf(alice, id), std::string("failed"));
    CHECK(alice.mailbox->jobs().empty());
    const auto second = given(alice, id, kNow + 4 * kDay);
    CHECK(second != first);
    CHECK_EQ(bmc::Wire::header(second)->expires, kNow + 8 * kDay);
    CHECK_EQ(alice.mailbox->outgoing(id).attempts, 2);

    // The key that it waits for is taken also while it has failed.
    const auto unknown = letter(alice, friends, Letter::What::Accept, "carol");
    deliver(alice, kNow);
    deliver(alice, kNow);
    const auto asking = jobFor(alice, unknown);
    CHECK_EQ(asking.kind, std::string("getpubkey"));
    CHECK(waitsForNode(alice, asking.id));
    fake::reject(alice, asking, bmc::test::readFile(spoolOf(alice, asking.id)), kNow);
    CHECK_EQ(stateOf(alice, unknown), std::string("failed"));
    CHECK(!alice.mailbox->publicKey(person("carol").address, kNow));
    alice.get(bmc::Wire::encodePubkey(person("carol"), kNow + 28 * kDay), kNow);
    scanned(alice, kNow);
    CHECK(alice.mailbox->publicKey(person("carol").address, kNow));

    // With the identity out of the vault it fails each time, and in the end it is expired.
    const fake::Without gone(alice, "alice");
    const auto lost = letter(alice, friends, Letter::What::Accept, "dave");
    for (const int day : {0, 4, 8, 12}) {
        const int64_t at = kNow + day * kDay;
        deliver(alice, at); // another try begins, and on day 0 the first is planned
        deliver(alice, at);
        CHECK_EQ(stateOf(alice, lost), std::string("failed"));
        CHECK_EQ(alice.mailbox->outgoing(lost).attempts, day / 4 + 1);
    }
    deliver(alice, kNow + 16 * kDay);
    CHECK_EQ(stateOf(alice, lost), std::string("expired"));
    CHECK(jobsOf(alice, lost).empty());
}

// A letter that is gone, by itself or with its group, takes its job with it: while it is mined,
// while it waits for the node and while the node is away. What else there is goes on.
TEST(groups_letters_gone) {
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben");
    CHECK(opens(alice, friends));
    knows(alice, "dave");
    knows(alice, "ben");
    const auto forget = [&](const std::string &id) {
        fake::damage(alice, "DELETE FROM group_letters WHERE id='" + id + "'");
    };
    // While it is mined.
    const auto mined = letter(alice, friends, Letter::What::Invite, "dave");
    {
        const HeldWork held;
        deliver(alice, kNow);
        deliver(alice, kNow);
        CHECK(alice.client->delivery().working());
        CHECK_EQ(jobsOf(alice, mined).size(), size_t(1));
        forget(mined);
        deliver(alice, kNow);
        CHECK(!alice.client->delivery().working());
        CHECK(alice.mailbox->jobs().empty());
    }
    const EasyWork easy;
    const auto [draft, chat] = queueLetterAndChat(alice, ben.me);
    // While it waits for the node.
    const auto waiting = letter(alice, friends, Letter::What::Accept, "dave");
    given(alice, waiting, kNow);
    const auto spooledJob = jobFor(alice, waiting).id;
    forget(waiting);
    deliver(alice, kNow);
    CHECK(jobsOf(alice, waiting).empty());
    CHECK(!waitsForNode(alice, spooledJob));
    // While the node is away: what is ready waits.
    const auto ready = letter(alice, friends, Letter::What::Invite, "dave");
    for (int i = 0; i < 20; ++i)
        deliver(alice, kNow, false);
    CHECK_EQ(jobFor(alice, ready).state, std::string("ready"));
    forget(ready);
    deliver(alice, kNow);
    CHECK(jobsOf(alice, ready).empty());
    // With its group.
    const auto with = letter(alice, friends, Letter::What::Invite, "dave");
    given(alice, with, kNow);
    const auto withJob = jobFor(alice, with).id;
    fake::damage(alice, "PRAGMA foreign_keys=ON; DELETE FROM group_list WHERE address='" +
                            friends.address() + "'");
    CHECK(!bmc::GroupStore(*alice.mailbox).letter(with));
    deliver(alice, kNow);
    CHECK(jobsOf(alice, with).empty());
    CHECK(!waitsForNode(alice, withJob));
    // The letter and the chat arrive all the same.
    alice.restart();
    goOn({&alice, &ben}, kNow);
    CHECK_EQ(alice.mailbox->outgoing(draft).state, std::string("acknowledged"));
    CHECK_EQ(alice.mailbox->chatState(chat), std::string("acknowledged"));
}

// Where groups are shown, what people tell each other about one is no mail: nothing of it is kept
// or counted, nobody becomes a contact or a subscription by it, and the acknowledgment goes out.
TEST(groups_letters_taken) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    // In a mailbox without a group, and in one that has this one open.
    for (const bool open : {false, true}) {
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        if (open)
            CHECK(opens(dave, friends));
        const auto objects = aboutGroups(friends);
        dave.get(objects, kNow);
        CHECK_EQ(scanned(dave, kNow), 0);
        const auto untouched = [&] {
            CHECK(dave.mailbox->messages().empty());
            CHECK(dave.mailbox->chatSummaries().empty());
            CHECK(dave.mailbox->watched().empty());
            CHECK(dave.mailbox->contacts().empty());
            CHECK_EQ(dave.mailbox->incomingLetterCount(), uint64_t(0));
            CHECK_EQ(dave.mailbox->incomingChatCount(), uint64_t(0));
            CHECK(dave.mailbox->takeArrivalSenders().empty());
        };
        untouched();
        CHECK_EQ(acknowledgments(dave), int(objects.size()));
        CHECK_EQ(dave.mailbox->checkpoint(), dave.client->cache().after(0, 100).back().sequence);
        CHECK(dave.mailbox->publicKey(person("alice").address, kNow)); // to answer
        // Nothing is left in the note: the next start skips none of them.
        CHECK_EQ(bmc::stringOf(bmc::test::readFile(noteOf(dave).string())), std::string(64, ' '));
        // Read again from the start, as after a change of the identities: the same. The vault
        // was locked in between, which does not change what the program shows.
        dave.client->groups().forget();
        dave.mailbox->bindIdentities("another set");
        CHECK_EQ(scanned(dave, kNow), 0);
        untouched();
    }
}

// What is not for that: it stays what it is today.
TEST(groups_letters_mail) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader lena(bmc::test::tempDir(), "lena");
    lena.takeLetters();
    const auto chan = lena.vault->addChannel("the chan of lena", "");
    lena.vault->addIdentity(person("lena-service"));
    lena.client->delivery().setServiceAddresses({person("lena-service").address});
    lena.mailbox->subscribe(person("alice").address, "alice");
    const auto me = bmc::Wire::publicIdentity(person("lena"));
    // A letter costs no note where nothing may be about a group.
    lena.get(mail(me, "Hello", "A letter."), kNow);
    scanned(lena, kNow);
    CHECK(!std::filesystem::exists(noteOf(lena)));

    const auto invite = inviteBody(friends);
    bmc::Identity channel;
    for (const auto &identity : lena.vault->identities())
        if (identity.address == chan) {
            channel.address = identity.address;
            std::memcpy(channel.keys.data(), identity.keys.data(), identity.keys.size());
        }
    lena.get(
        {mail(me, "Re: Friends", acceptBody(friends.address())),
         mail(me, "Fwd", invite + "\nAnd more."),
         mail(me, "Friends", "Come.\ngroup: {\"v\":1,\"cmd\":\"invite\",\"group\":\"BM-\"}"),
         mail(me, "", bmc::chatMessageBody(1, "hi"), kFar),
         mail(bmc::Wire::publicIdentity(channel), "", acceptBody(friends.address())),
         mail(bmc::Wire::publicIdentity(person("lena-service")), "", acceptBody(friends.address())),
         bmc::Wire::encodeBroadcast(person("alice"), "News", invite, kNow + kDay)},
        kNow);
    scanned(lena, kNow);
    CHECK_EQ(lettersIn(lena, "Inbox"), 4); // with the one from before
    CHECK_EQ(lena.mailbox->chatSummaries().size(), size_t(1));
    CHECK_EQ(lettersIn(lena, "Channels"), 1);
    CHECK_EQ(lettersIn(lena, "Broadcasts"), 1);
    CHECK_EQ(lena.mailbox->takeService(10).size(), size_t(1));
    lena.vault->deleteIdentity(chan);
    lena.vault->deleteIdentity(person("lena-service").address);
}

// The program ended while it read one of them: after the next start it is the letter that it is
// today, and the next one is taken as before.
TEST(groups_letters_skipped) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    const auto accept = mailToDave("", acceptBody(friends.address()));
    const auto key = mailToDave("", keyBody(friends.address()));
    const auto hash = bmc::Protocol::inventoryHash(accept);
    for (const bool open : {false, true})
        for (const bool told : {false, true}) {
            Reader dave(bmc::test::tempDir(), "dave");
            dave.takeLetters();
            if (open)
                CHECK(opens(dave, friends));
            if (told) // an earlier run has found the note
                dave.mailbox->setSetting("group-skip:" + hash, "1");
            else
                bmc::ReadingNote(noteOf(dave)).begin(hash);
            dave.restart();
            dave.get({accept, key}, kNow);
            CHECK_EQ(scanned(dave, kNow), 1);
            CHECK_EQ(lettersIn(dave, "Inbox"), 1);
            CHECK_EQ(dave.mailbox->messages().at(0).body, acceptBody(friends.address()));
            CHECK(!dave.mailbox->setting("group-skip:" + hash).empty());
        }
    // What the note said stays also when the scan that read it fails and rolls back.
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    bmc::ReadingNote(noteOf(dave)).begin(hash);
    dave.restart();
    dave.get(accept, kNow);
    fake::damage(dave, "CREATE TRIGGER full BEFORE INSERT ON messages BEGIN SELECT RAISE(ABORT,"
                       "'full'); END");
    CHECK_THROWS(scanned(dave, kNow));
    CHECK(!dave.mailbox->setting("group-skip:" + hash).empty());
    fake::damage(dave, "DROP TRIGGER full");
    dave.restart();
    CHECK_EQ(scanned(dave, kNow), 1);
    CHECK_EQ(lettersIn(dave, "Inbox"), 1);
}

// A program that does not show groups has them all in its Inbox.
TEST(groups_letters_off) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader dave(bmc::test::tempDir(), "dave");
    const auto objects = aboutGroups(friends);
    dave.get(objects, kNow);
    CHECK_EQ(scanned(dave, kNow), int(objects.size()));
    CHECK_EQ(lettersIn(dave, "Inbox"), int(objects.size()));
    CHECK_EQ(lettersIn(dave, "Inbox", true), int(objects.size()));
    CHECK(dave.mailbox->watched() == std::vector<std::string>{person("alice").address});
    CHECK(!std::filesystem::exists(noteOf(dave)));
}

// The node is given nothing of them without the groups. A key waits until the program has caught
// up, an invite and an acceptance do not.
TEST(groups_letters_gates) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    alice.get(bmc::Wire::getPubkey(person("zoe").address, kNow + kDay), kNow);
    alice.readAll(kNow);
    CHECK(alice.mailbox->checkpoint() > 0);
    CHECK(opens(alice, friends)); // what was passed is looked through for it
    CHECK(fake::openGroup(alice, friends.address()).catchingUp);
    for (const char *name : {"dave", "ben", "carol"})
        knows(alice, name);
    const auto invite = letter(alice, friends, Letter::What::Invite, "dave");
    const auto accept = letter(alice, friends, Letter::What::Accept, "ben");
    const auto key = letter(alice, friends, Letter::What::Key, "carol");
    const auto stranger = letter(alice, friends, Letter::What::Invite, "zoe");

    const auto openedBy = [&](const std::string &name) {
        int found = 0;
        for (const auto &object : spooled(alice))
            found += fake::opensWith(person(name), object);
        return found;
    };
    for (int i = 0; i < 20; ++i)
        deliver(alice, kNow, true, false); // no groups
    for (const auto &id : {invite, accept, key})
        CHECK_EQ(jobFor(alice, id).state, std::string("ready"));
    CHECK_EQ(spooled(alice).size(), size_t(1)); // the request for the stranger's key
    CHECK_EQ(jobFor(alice, stranger).kind, std::string("getpubkey"));

    const auto turnOfGroups = [&](bool caughtUp) {
        alice.client->groups().tick(alice.client->cache(), *alice.mailbox, *alice.vault, kNow,
                                    caughtUp);
    };
    deliver(alice, kNow);
    CHECK_EQ(openedBy("dave"), 1);
    CHECK_EQ(openedBy("ben"), 1);
    CHECK_EQ(openedBy("carol"), 0);
    CHECK_EQ(stateOf(alice, key), std::string("calculating_message"));
    // With the network, but with what was passed still to be looked through.
    turnOfGroups(true);
    deliver(alice, kNow);
    CHECK_EQ(openedBy("carol"), 0);
    // The scan is through with that, but the node has not caught up.
    scanned(alice, kNow);
    CHECK(!fake::openGroup(alice, friends.address()).catchingUp);
    turnOfGroups(false);
    deliver(alice, kNow);
    CHECK_EQ(openedBy("carol"), 0);
    turnOfGroups(true);
    deliver(alice, kNow);
    CHECK_EQ(openedBy("carol"), 1);

    // A group that the groups do not have in memory.
    const auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    CHECK(bmc::GroupStore(*alice.mailbox).add({other.address(), "", "", kNow, {0, 0}, {0, 0}}));
    knows(alice, "erin");
    const auto unseen = letter(alice, other, Letter::What::Invite, "erin");
    for (int i = 0; i < 20; ++i)
        deliver(alice, kNow);
    CHECK_EQ(jobFor(alice, unseen).state, std::string("ready"));
    CHECK_EQ(openedBy("erin"), 0);

    // Somebody who sends no acknowledgments: the letter is done when the node has offered it.
    knows(alice, "frank", 0);
    const auto plain = letter(alice, friends, Letter::What::Invite, "frank");
    given(alice, plain, kNow);
    pass({&alice}, kNow);
    deliver(alice, kNow);
    CHECK_EQ(stateOf(alice, plain), std::string("published"));
}

// Stopped after every step of either program: one letter is taken in the end.
TEST(groups_letters_stopped) {
    const EasyWork easy;
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice"), dave(bmc::test::tempDir(), "dave");
    CHECK(opens(alice, friends));
    dave.takeLetters();
    const auto id = letter(alice, friends, Letter::What::Invite, "dave");
    for (int round = 0; round < 40 && stateOf(alice, id) != "acknowledged"; ++round) {
        for (Reader *one : {&alice, &dave}) {
            scanned(*one, kNow);
            one->restart();
            tick(*one, kNow);
            one->restart();
            deliver(*one, kNow); // a proof of work has started
            one->restart();
            deliver(*one, kNow);
            deliver(*one, kNow); // and ended
            one->restart();
        }
        pass({&alice, &dave}, kNow);
        alice.restart();
        dave.restart();
    }
    CHECK_EQ(stateOf(alice, id), std::string("acknowledged"));
    CHECK(dave.mailbox->messages().empty());
    int taken = 0;
    for (const auto &object : fake::arrived(dave))
        taken += fake::opensWith(person("dave"), object);
    CHECK_EQ(taken, 1);
    CHECK(alice.mailbox->jobs().empty());
    CHECK(dave.mailbox->jobs().empty());
    CHECK(spooled(alice).empty());
    CHECK(spooled(dave).empty());
}

// The rows of the letters: in their order, without their bodies; those whose delivery is not over,
// and the end of them with their group.
TEST(groups_letters_rows) {
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends));
    const auto first = letter(alice, friends, Letter::What::Invite, "dave");
    const auto second = letter(alice, friends, Letter::What::Key, "ben");
    const auto third = letter(alice, friends, Letter::What::Accept, "carol");
    CHECK(first.rfind("group-", 0) == 0);
    CHECK(first != second);

    bmc::GroupStore store(*alice.mailbox);
    const auto rows = store.letters(friends.address());
    CHECK_EQ(rows.size(), size_t(3));
    CHECK_EQ(rows[0].id, first);
    CHECK_EQ(rows[1].id, second);
    CHECK_EQ(rows[2].id, third);
    CHECK_EQ(rows[1].group, friends.address());
    CHECK_EQ(rows[1].from, alice.me);
    CHECK_EQ(rows[1].to, person("ben").address);
    CHECK(rows[1].what == Letter::What::Key);
    CHECK_EQ(rows[1].of, bmc::Bytes(32, 3));
    CHECK_EQ(rows[1].state, std::string("queued"));
    CHECK(rows[1].body.empty());
    CHECK_EQ(rows[0].subject, std::string("Friends"));
    CHECK(rows[0].of.empty());
    CHECK(store.letter(third)->what == Letter::What::Accept);
    CHECK(store.letter(third)->body.empty());
    CHECK(!store.letter("group-nothing"));

    auto going = alice.mailbox->groupLetters();
    CHECK_EQ(going.size(), size_t(3));
    CHECK_EQ(going[0].id, first);
    CHECK(going[0].group);
    CHECK_EQ(going[0].kind, std::string("direct"));
    CHECK_EQ(going[0].expires, kNow + 4 * kDay);
    CHECK_EQ(going[0].attempts, 1);
    CHECK_EQ(going[0].message.from, alice.me);
    CHECK_EQ(going[0].message.to, person("dave").address);
    CHECK_EQ(going[0].message.subject, std::string("Friends"));
    CHECK_EQ(going[0].message.body, inviteBody(friends));
    CHECK(alice.mailbox->outbox().empty());
    CHECK(alice.mailbox->messages().empty());
    const auto one = alice.mailbox->outgoing(second);
    CHECK(one.group);
    CHECK(one.message.body.empty());
    CHECK_THROWS(alice.mailbox->outgoing("group-nothing"));
    CHECK_THROWS(alice.mailbox->renewLetter("group-nothing", kNow));

    alice.mailbox->setDelivery(first, "published");
    alice.mailbox->setDelivery(second, "failed", "why");
    alice.client->delivery().cancel(*alice.mailbox, third);
    going = alice.mailbox->groupLetters();
    CHECK_EQ(going.size(), size_t(1));
    CHECK_EQ(going[0].id, second);
    CHECK_EQ(going[0].error, std::string("why"));
    CHECK_EQ(stateOf(alice, third), std::string("cancelled"));
    CHECK(alice.mailbox->events(third).empty());

    fake::damage(alice, "PRAGMA foreign_keys=ON; DELETE FROM group_list WHERE address='" +
                            friends.address() + "'");
    CHECK(store.letters(friends.address()).empty());
}

// Those that are over go 30 days after their last try ended, at a look at a group.
TEST(groups_letters_forgotten) {
    const auto friends = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    CHECK(opens(alice, friends));
    for (const char *state :
         {"acknowledged", "published", "cancelled", "expired", "failed", "queued"})
        alice.mailbox->setDelivery(letter(alice, friends, Letter::What::Invite, "dave"), state);
    const auto lookAt = [&](int64_t now) {
        alice.client->groups().forget(); // every group is looked at
        tick(alice, now);
    };
    lookAt(kNow + 34 * kDay - 1);
    CHECK_EQ(states(alice, friends),
             std::string("acknowledged published cancelled expired failed queued"));
    lookAt(kNow + 34 * kDay);
    CHECK_EQ(states(alice, friends), std::string("failed queued"));
}
