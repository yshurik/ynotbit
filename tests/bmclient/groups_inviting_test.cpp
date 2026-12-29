// Somebody is invited to a group, sees the invitation, and joins or declines (docs/groups.md,
// "Messages"; section 8 of the design). The invite is a letter from a person to a person, and the
// invitation is what the program of the reader keeps of it.
#include "group_world.h"
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/identity.h>
#include <bmc/protocol.h>
#include <bmc/sqlite.h>
#include <sqlcipher/sqlite3.h>
#include <string>
#include <vector>

using bmc::Code;
using bmc::GroupInvitation;
using bmc::group::Cmd;
using bmc::group::Kind;
using fake::deliver;
using fake::EasyWork;
using fake::given;
using fake::goOn;
using fake::HandmadeGroup;
using fake::HeldWork;
using fake::jobFor;
using fake::jobsOf;
using fake::kCreated;
using fake::kDay;
using fake::kDayMade;
using fake::kHour;
using fake::kNow;
using fake::knows;
using fake::lettersIn;
using fake::letterState;
using fake::mail;
using fake::openGroup;
using fake::opens;
using fake::pass;
using fake::person;
using fake::Reader;
using fake::scanned;
using fake::spooled;
using fake::tick;
using fake::waitsForNode;
using Letter = bmc::GroupStore::Letter;
using What = Letter::What;

namespace {
HandmadeGroup friendsOfAlice() {
    return HandmadeGroup("alice", "Friends", Kind::Private, kCreated);
}

// --- invites as a letter has them ---

// 16 bytes, another for each number.
bmc::Bytes token(int number) {
    bmc::Bytes made(16, 0);
    made[0] = uint8_t(number);
    made[1] = uint8_t(number >> 8);
    made[2] = 1;
    return made;
}
// An invite as the program of somebody writes it into a letter.
struct Written {
    bmc::group::Invite line;
    std::string subject = "Friends", words = "Come along.";
    std::string body() const {
        const auto last = bmc::group::writeInvite(line);
        return words.empty() ? last : words + "\n" + last;
    }
};
Written written(const HandmadeGroup &group, int number) {
    Written made;
    made.line.group = group.address();
    made.line.title = group.draft.title;
    made.line.name = group.draft.name;
    made.line.kind = group.draft.list.kind;
    made.line.token = token(number);
    return made;
}
// The object of that letter.
bmc::Bytes sent(const std::string &from, const std::string &to, const Written &invite,
                int64_t expires = kNow + 4 * kDay) {
    return mail(bmc::Wire::publicIdentity(person(to)), invite.subject, invite.body(), expires,
                from);
}

// --- the programs ---

void invite(Reader &inviter, const HandmadeGroup &group, const std::string &name,
            int64_t now = kNow) {
    inviter.client->groups().invite(*inviter.mailbox, *inviter.vault, group.address(),
                                    person(name).address, "Friends", "Come along.", now * 1000);
}
std::vector<bmc::GroupInvited> invitedOf(Reader &reader, const HandmadeGroup &group,
                                         int64_t now = kNow) {
    return reader.client->groups().invited(*reader.mailbox, *reader.vault, group.address(), now);
}
void uninvite(Reader &reader, const HandmadeGroup &group, const std::string &name) {
    reader.client->groups().uninvite(*reader.mailbox, group.address(), person(name).address);
}
std::vector<GroupInvitation> invitationsOf(Reader &reader, int64_t now = kNow) {
    return reader.client->groups().invitations(*reader.mailbox, *reader.vault, now);
}
void joins(Reader &reader, const GroupInvitation &invitation, int64_t now = kNow) {
    reader.client->groups().join(*reader.mailbox, *reader.vault, invitation, now * 1000);
}
void declines(Reader &reader, const GroupInvitation &invitation) {
    reader.client->groups().decline(*reader.mailbox, invitation);
}
// What a call refuses with; the code 0 when it does what it is asked.
template <class Call> Code refused(Call call) {
    try {
        call();
    } catch (const bmc::Error &e) {
        return e.code();
    }
    return Code(0);
}
Code inviteRefusal(Reader &reader, const std::string &group, const std::string &person,
                   const std::string &subject = "Friends",
                   const std::string &words = "Come along.") {
    return refused([&] {
        reader.client->groups().invite(*reader.mailbox, *reader.vault, group, person, subject,
                                       words, kNow * 1000);
    });
}
// The letters of one kind that the reader has written about the group, in their order.
std::vector<Letter> lettersOf(Reader &reader, const HandmadeGroup &group, What what) {
    std::vector<Letter> found;
    for (auto &letter : bmc::GroupStore(*reader.mailbox).letters(group.address()))
        if (letter.what == what)
            found.push_back(std::move(letter));
    return found;
}
std::string states(Reader &reader, const HandmadeGroup &group) {
    std::string all;
    for (const auto &row : bmc::GroupStore(*reader.mailbox).letters(group.address()))
        all += (all.empty() ? "" : " ") + row.state;
    return all;
}
// The body of a letter, which outgoing() does not tell.
std::string bodyOf(Reader &reader, const std::string &id) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    std::string body;
    {
        bmc::Statement s(db, "SELECT body FROM group_letters WHERE id=?");
        s.text(1, id);
        CHECK(s.row());
        body = s.text(0);
    }
    sqlite3_close(db);
    return body;
}
// How many of the objects that wait for the node this person opens.
int objectsFor(Reader &reader, const std::string &name) {
    int found = 0;
    for (const auto &object : spooled(reader))
        found += fake::opensWith(person(name), object);
    return found;
}
// Nothing of an invite has made a mail, a contact or a subscription.
void untouched(Reader &reader) {
    CHECK(reader.mailbox->messages().empty());
    CHECK(reader.mailbox->chatSummaries().empty());
    CHECK(reader.mailbox->watched().empty());
    CHECK(reader.mailbox->contacts().empty());
    CHECK_EQ(reader.mailbox->incomingLetterCount(), uint64_t(0));
    CHECK_EQ(reader.mailbox->incomingChatCount(), uint64_t(0));
    CHECK(reader.mailbox->takeArrivalSenders().empty());
}
// An identity or a chan that a vault has while the test runs: the vaults are shared.
struct Added {
    Reader &reader;
    std::string address;
    Added(Reader &reader, const std::string &name) : reader(reader), address(person(name).address) {
        reader.vault->addIdentity(person(name));
    }
    ~Added() {
        reader.vault->deleteIdentity(address);
    }
};
using Invitation = bmc::GroupStore::Invitation;
// The row of an invitation as the mailbox keeps it.
Invitation rowOf(Reader &reader, int64_t row) {
    const auto found = bmc::GroupStore(*reader.mailbox).invitation(row);
    CHECK(found);
    return *found;
}
// It is over: what names it is there, and not a word of the letter.
void over(Reader &reader, int64_t row) {
    const auto kept = rowOf(reader, row);
    CHECK(kept.state == Invitation::State::Over);
    CHECK(kept.subject.empty() && kept.words.empty() && kept.title.empty() && kept.name.empty());
    CHECK(!kept.me.empty() && !kept.group.empty() && !kept.inviter.empty() && !kept.token.empty());
}
// Whether a letter with this subject and body is among the mail.
bool among(Reader &reader, const std::string &subject, const std::string &body) {
    for (const auto &message : reader.mailbox->messages())
        if (message.subject == subject && message.body == body)
            return true;
    return false;
}
} // namespace

// alice invites dave: the letter has her subject and words, and its last line reads back as the
// group, with its title, name, kind and a token. dave's key is in her node's store, and the scan
// has passed it.
TEST(groups_inviting_letter) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.draft.name = "+friends";
    Reader alice(bmc::test::tempDir(), "alice"), dave(bmc::test::tempDir(), "dave");
    join(alice, group);
    dave.takeLetters();
    alice.get(bmc::Wire::encodePubkey(person("dave"), kNow + 28 * kDay), kNow);
    alice.readAll(kNow);
    CHECK(!alice.mailbox->publicKey(dave.me, kNow));

    invite(alice, group, "dave");
    const auto letters = lettersOf(alice, group, What::Invite);
    CHECK_EQ(letters.size(), size_t(1));
    const std::string id = letters[0].id;
    scanned(alice, kNow);
    CHECK(alice.mailbox->publicKey(dave.me, kNow));

    const auto letter = alice.mailbox->outgoing(id);
    CHECK_EQ(letter.message.from, alice.me);
    CHECK_EQ(letter.message.to, dave.me);
    CHECK_EQ(letter.message.subject, std::string("Friends"));
    const std::string body = bodyOf(alice, id);
    const auto trailer = bmc::splitBotTrailer(body);
    CHECK(trailer);
    CHECK_EQ(trailer->words, std::string("Come along."));
    const auto line = bmc::group::readInvite(body);
    CHECK(line);
    CHECK_EQ(line->group, group.address());
    CHECK_EQ(line->title, std::string("Friends"));
    CHECK_EQ(line->name, std::string("+friends"));
    CHECK(line->kind == Kind::Private);
    CHECK_EQ(line->token.size(), size_t(16));
    CHECK(line->token != bmc::Bytes(16, 0));

    auto list = invitedOf(alice, group);
    CHECK_EQ(list.size(), size_t(1));
    CHECK_EQ(list[0].person, dave.me);
    CHECK_EQ(list[0].until, kNow + 14 * kDay);
    CHECK(!list[0].received);
    goOn({&alice, &dave}, kNow);
    CHECK_EQ(letterState(alice, id), std::string("acknowledged"));
    CHECK(invitedOf(alice, group).at(0).received);
    CHECK_EQ(invitedOf(alice, group, kNow + 14 * kDay - 1).size(), size_t(1));
    CHECK(invitedOf(alice, group, kNow + 14 * kDay).empty());
    CHECK(invitedOf(alice, group, kNow + 15 * kDay).empty());

    // Another to erin, and one more to dave: each of them once, the latest first. Each invite has
    // a token of its own, and what was received before stays so.
    invite(alice, group, "erin", kNow + 100);
    invite(alice, group, "dave", kNow + 200);
    list = invitedOf(alice, group, kNow + 200);
    CHECK_EQ(list.size(), size_t(2));
    CHECK_EQ(list[0].person, dave.me);
    CHECK_EQ(list[0].until, kNow + 200 + 14 * kDay);
    CHECK(list[0].received);
    CHECK_EQ(list[1].person, person("erin").address);
    CHECK(!list[1].received);
    const auto more = lettersOf(alice, group, What::Invite);
    CHECK_EQ(more.size(), size_t(3));
    CHECK(bmc::group::readInvite(bodyOf(alice, more[2].id))->token != line->token);

    // Once dave is on the list he is invited no more, as far as the program tells.
    group.letIn("dave", kDayMade + 3);
    group.draft.rev = 20; // above what alice's program may have made
    alice.get(group.state(kNow), kNow);
    alice.read(kNow);
    list = invitedOf(alice, group, kNow + 200);
    CHECK_EQ(list.size(), size_t(1));
    CHECK_EQ(list[0].person, person("erin").address);
    // Nor is who is banned by now.
    group.draft.list.banned->emplace(person("erin").address, group.owner.address);
    alice.get(group.state(kNow + 1), kNow + 1);
    alice.read(kNow + 1);
    CHECK(invitedOf(alice, group, kNow + 200).empty());

    // The rows go 30 days after they were written.
    bmc::GroupStore store(*alice.mailbox);
    CHECK_EQ(store.invited(group.address()).size(), size_t(3));
    alice.restart();
    tick(alice, kNow + 30 * kDay - 1);
    CHECK_EQ(bmc::GroupStore(*alice.mailbox).invited(group.address()).size(), size_t(3));
    alice.restart();
    tick(alice, kNow + 30 * kDay + 100);
    CHECK_EQ(bmc::GroupStore(*alice.mailbox).invited(group.address()).size(), size_t(1));
}

// Who is neither the owner nor an admin, a closed group, somebody who is on the list or banned,
// what is no address and an address of this vault: all refused, and nothing is written.
TEST(groups_inviting_refused) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.letIn("ben", kDayMade);
    group.letIn("carol", kDayMade);
    group.draft.list.admins = {person("ben").address};
    group.draft.list.banned->emplace(person("mallory").address, group.owner.address);
    group.nextChan();
    Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        carol(bmc::test::tempDir(), "carol"), erin(bmc::test::tempDir(), "erin");
    const std::string address = group.address(), dave = person("dave").address;
    const auto state = group.state(kCreated + kHour);
    const Added other(alice, "alice2");
    const auto chan = alice.vault->addChannel("the chan of alice", "");

    // Nothing is open, then a group of which no state has come.
    CHECK_EQ(inviteRefusal(alice, address, dave), Code::State);
    CHECK(fake::opensAt(alice, group, kNow));
    CHECK_EQ(inviteRefusal(alice, address, dave), Code::State);
    for (Reader *one : {&alice, &ben, &carol}) {
        if (one != &alice)
            CHECK(fake::opensAt(*one, group, kNow));
        one->get(state, kCreated + kHour);
        one->read(kNow);
    }
    CHECK(opens(erin, group)); // only reads
    erin.get(state, kCreated + kHour);
    erin.read(kNow);
    CHECK_EQ(inviteRefusal(erin, address, dave), Code::State);

    // A plain member.
    for (const auto &who : {dave, std::string("BM-nothing"), alice.me, person("mallory").address})
        CHECK_EQ(inviteRefusal(carol, address, who), Code::State);
    CHECK_EQ(inviteRefusal(carol, address, dave, "", ""), Code::State);

    // The owner and an admin.
    for (Reader *one : {&alice, &ben}) {
        CHECK_EQ(inviteRefusal(*one, address, "BM-nothing"), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, ""), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, one->me), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, person("carol").address), Code::State);
        CHECK_EQ(inviteRefusal(*one, address, person("mallory").address), Code::State);
        CHECK_EQ(inviteRefusal(*one, address, dave, "", ""), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, dave, " \t", " \r\n "), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, dave, "Two\nlines"), Code::Argument);
        CHECK_EQ(inviteRefusal(*one, address, dave, "Two\rlines"), Code::Argument);
        CHECK_EQ(
            inviteRefusal(*one, address, dave, "Friends", std::string(bmc::kMaxLetterText, 'x')),
            Code::Argument);
    }
    CHECK_EQ(inviteRefusal(alice, address, other.address), Code::Argument);
    CHECK_EQ(inviteRefusal(alice, address, chan), Code::Argument);
    alice.vault->deleteIdentity(chan);
    CHECK(bmc::GroupStore(*alice.mailbox).letters(address).empty());
    CHECK(bmc::GroupStore(*alice.mailbox).invited(address).empty());
    CHECK(bmc::GroupStore(*carol.mailbox).letters(address).empty());

    // One without words, and one without a subject, and words that fill a letter to the last byte.
    CHECK_EQ(inviteRefusal(alice, address, dave, "Friends", ""), Code(0));
    CHECK_EQ(inviteRefusal(alice, address, dave, "", "Come."), Code(0));
    const auto line = bodyOf(alice, lettersOf(alice, group, What::Invite).at(0).id);
    CHECK(line.find('\n') == std::string::npos);
    const size_t room = bmc::kMaxLetterText - bmc::letterTextBytes("Friends", "\n" + line);
    CHECK_EQ(inviteRefusal(alice, address, dave, "Friends", std::string(room + 1, 'x')),
             Code::Argument);
    CHECK_EQ(inviteRefusal(alice, address, dave, "Friends", std::string(room, 'x')), Code(0));
    CHECK_EQ(lettersOf(alice, group, What::Invite).size(), size_t(3));
    CHECK_EQ(bmc::GroupStore(*alice.mailbox).invited(address).size(), size_t(3));

    // A locked vault.
    {
        const fake::Reopen again{alice};
        alice.vault->lock();
        CHECK_EQ(inviteRefusal(alice, address, dave), Code::State);
    }
    // ben is put out by a state whose box is closed to him: the older list, which has him as an
    // admin, is all his program knows.
    group.putOut("ben");
    group.nextChan();
    ben.get(group.state(kNow), kNow);
    ben.read(kNow);
    CHECK(!openGroup(ben, address).receives);
    CHECK_EQ(inviteRefusal(ben, address, dave), Code::State);
    // The group is closed.
    group.draft.closed = true;
    group.draft.rev = 20;
    alice.get(group.state(kNow), kNow);
    alice.read(kNow);
    CHECK_EQ(inviteRefusal(alice, address, dave), Code::State);
    CHECK_EQ(lettersOf(alice, group, What::Invite).size(), size_t(3));
}

// uninvite() ends the invites to a person at any point of their delivery: nothing of them goes out
// later, and nothing is left for the node.
TEST(groups_inviting_taken_back) {
    auto group = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice");
    join(alice, group);
    const auto only = [&](const std::string &name) {
        const auto found = lettersOf(alice, group, What::Invite);
        for (auto letter = found.rbegin(); letter != found.rend(); ++letter)
            if (letter->to == person(name).address)
                return letter->id;
        CHECK(!"a letter to them");
        return std::string();
    };
    const auto gone = [&](const std::string &name) {
        CHECK_EQ(letterState(alice, only(name)), std::string("cancelled"));
        CHECK(jobsOf(alice, only(name)).empty());
        for (const auto &row : bmc::GroupStore(*alice.mailbox).invited(group.address()))
            CHECK(row.person != person(name).address);
        for (const auto &row : invitedOf(alice, group))
            CHECK(row.person != person(name).address);
    };
    {
        const EasyWork easy;
        // While it waits for the key.
        invite(alice, group, "erin"); // whom nobody takes back
        knows(alice, "erin");
        given(alice, only("erin"), kNow);
        invite(alice, group, "dave");
        const std::string asking = only("dave");
        for (int turn = 0; turn < 10 && (jobsOf(alice, asking).empty() ||
                                         !waitsForNode(alice, jobsOf(alice, asking).at(0).id));
             ++turn)
            deliver(alice, kNow);
        const auto request = jobsOf(alice, asking).at(0);
        CHECK_EQ(request.kind, std::string("getpubkey"));
        CHECK(waitsForNode(alice, request.id));
        uninvite(alice, group, "dave");
        CHECK(!waitsForNode(alice, request.id));
        gone("dave");
    }
    // While it is mined.
    knows(alice, "ben");
    {
        const HeldWork held;
        invite(alice, group, "ben");
        deliver(alice, kNow);
        deliver(alice, kNow);
        CHECK(alice.client->delivery().working());
        uninvite(alice, group, "ben");
        deliver(alice, kNow);
        CHECK(!alice.client->delivery().working());
        gone("ben");
    }
    const EasyWork easy;
    const auto later = [&] { // days of turns, which give the node nothing for anybody taken back
        for (const int day : {0, 4, 8, 12})
            for (int turn = 0; turn < 10; ++turn)
                deliver(alice, kNow + day * kDay);
    };
    // While it waits for the node.
    knows(alice, "carol");
    invite(alice, group, "carol");
    given(alice, only("carol"), kNow);
    const auto waiting = jobFor(alice, only("carol")).id;
    CHECK_EQ(objectsFor(alice, "carol"), 1);
    uninvite(alice, group, "carol");
    CHECK(!waitsForNode(alice, waiting));
    CHECK_EQ(objectsFor(alice, "carol"), 0);
    gone("carol");
    // After it went out, and after another one to the same person.
    knows(alice, "frank");
    invite(alice, group, "frank");
    invite(alice, group, "frank");
    for (const auto &letter : lettersOf(alice, group, What::Invite))
        if (letter.to == person("frank").address)
            given(alice, letter.id, kNow);
    pass({&alice}, kNow);
    deliver(alice, kNow);
    CHECK_EQ(letterState(alice, only("frank")), std::string("awaiting_ack"));
    uninvite(alice, group, "frank");
    for (const auto &letter : lettersOf(alice, group, What::Invite))
        if (letter.to == person("frank").address) {
            CHECK_EQ(letterState(alice, letter.id), std::string("cancelled"));
            CHECK(jobsOf(alice, letter.id).empty());
        }
    gone("frank");
    later();
    for (const char *name : {"dave", "ben", "carol", "frank"})
        CHECK_EQ(objectsFor(alice, name), 0);
    CHECK(objectsFor(alice, "erin") > 0); // the other one goes on
    CHECK_EQ(invitedOf(alice, group).size(), size_t(1));
    CHECK_EQ(invitedOf(alice, group).at(0).person, person("erin").address);

    // What is over stays as it is, and its rows go all the same.
    alice.mailbox->setDelivery(only("erin"), "acknowledged");
    uninvite(alice, group, "erin");
    CHECK_EQ(letterState(alice, only("erin")), std::string("acknowledged"));
    CHECK(bmc::GroupStore(*alice.mailbox).invited(group.address()).empty());
    uninvite(alice, group, "erin"); // nobody to take back
}

// A look ends the letters that nobody waits for: the invites to whoever is on the list or banned
// by now, all of them once the group is closed, and the accept of whoever is on the list.
TEST(groups_inviting_over) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {}); // ben is an admin
    Reader alice(bmc::test::tempDir(), "alice");
    join(alice, group);
    std::vector<std::string> ids;
    for (const char *name : {"dave", "erin", "frank"}) {
        knows(alice, name);
        invite(alice, group, name);
        const auto letters = lettersOf(alice, group, What::Invite);
        CHECK(!letters.empty());
        ids.push_back(letters.back().id);
    }
    for (const auto &id : ids)
        given(alice, id, kNow);
    pass({&alice}, kNow);
    deliver(alice, kNow);
    CHECK_EQ(states(alice, group), std::string("awaiting_ack awaiting_ack awaiting_ack"));

    alice.get(group.say("ben", fake::said(Cmd::Add, "dave"), kNow), kNow);
    alice.get(group.say("ben", fake::said(Cmd::Ban, "erin"), kNow), kNow);
    fake::readAndLook(alice, kNow);
    CHECK_EQ(states(alice, group), std::string("cancelled cancelled awaiting_ack"));
    // Another computer of alice's closes the group.
    group.draft.closed = true;
    group.draft.rev = 20;
    alice.get(group.state(kNow), kNow);
    fake::readAndLook(alice, kNow);
    CHECK_EQ(states(alice, group), std::string("cancelled cancelled cancelled"));
    for (const auto &id : ids)
        CHECK(jobsOf(alice, id).empty());
    for (const int day : {4, 8, 12})
        for (int turn = 0; turn < 3; ++turn)
            deliver(alice, kNow + day * kDay);
    for (const char *name : {"dave", "erin", "frank"})
        CHECK_EQ(objectsFor(alice, name), 0);

    // The accept of dave, who has not heard from anybody, ends once a state has him.
    auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    dave.get(sent("alice", "dave", written(other, 1)), kNow);
    scanned(dave, kNow);
    joins(dave, invitationsOf(dave).at(0));
    const std::string accept = lettersOf(dave, other, What::Accept).at(0).id;
    given(dave, accept, kNow);
    pass({&dave}, kNow);
    deliver(dave, kNow);
    CHECK_EQ(letterState(dave, accept), std::string("awaiting_ack"));
    other.letIn("dave", kDayMade);
    other.nextChan();
    const int64_t row = invitationsOf(dave).at(0).row;
    scanned(dave, kNow); // passes what is there before the state
    dave.get(other.state(kNow), kNow);
    // Once the identity is on the list it is over, also before a look has said so.
    fake::settleOnce(dave);
    CHECK_EQ(dave.members(other.address()), std::string("alice dave"));
    CHECK(invitationsOf(dave).empty());
    CHECK(rowOf(dave, row).state == Invitation::State::Joined);
    tick(dave, kNow);
    over(dave, row);
    CHECK_EQ(letterState(dave, accept), std::string("cancelled"));
    CHECK(jobsOf(dave, accept).empty());
}

// dave sees one invitation with all that the letter says, the words too. Nothing else is made of
// it, and the same letter is not a second one, however it comes back.
TEST(groups_inviting_waits) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.draft.name = "+friends";
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    const auto object = sent("alice", "dave", written(group, 1), kNow + 10 * kDay);
    dave.get(object, kNow + 100);
    CHECK_EQ(scanned(dave, kNow + 100), 0);
    auto found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(1));
    CHECK(found[0].row > 0);
    CHECK_EQ(found[0].subject, std::string("Friends"));
    CHECK_EQ(found[0].words, std::string("Come along."));
    CHECK_EQ(found[0].group, group.address());
    CHECK_EQ(found[0].title, std::string("Friends"));
    CHECK_EQ(found[0].name, std::string("+friends"));
    CHECK(found[0].kind == Kind::Private);
    CHECK_EQ(found[0].me, dave.me);
    CHECK_EQ(found[0].inviter, person("alice").address);
    // The earlier of its arrival and its signed end less four days, and 14 days.
    CHECK_EQ(found[0].until, kNow + 100 + 14 * kDay);
    CHECK(found[0].state == GroupInvitation::State::Waits);
    CHECK(!found[0].received);
    untouched(dave);

    // The same letter in another object, and all of them read again from the first one.
    dave.get(HandmadeGroup::copy(object), kNow + 200);
    scanned(dave, kNow + 200);
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));
    dave.mailbox->bindIdentities("another set");
    CHECK_EQ(scanned(dave, kNow + 200), 0);
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));
    untouched(dave);

    // A second invite, with other words and no subject, which comes late: its end counts.
    auto second = written(group, 2);
    second.words = "Do come.";
    second.subject = "";
    dave.get(sent("alice", "dave", second, kNow + 4 * kDay), kNow + 3 * kDay);
    scanned(dave, kNow + 3 * kDay);
    found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(2)); // the newest first
    CHECK_EQ(found[0].words, std::string("Do come."));
    CHECK_EQ(found[0].subject, std::string());
    CHECK_EQ(found[0].until, kNow + 14 * kDay);
    CHECK_EQ(found[1].words, std::string("Come along."));

    // One with nothing but its line.
    auto bare = written(group, 3);
    bare.words = "";
    bare.subject = "";
    dave.get(sent("alice", "dave", bare), kNow);
    scanned(dave, kNow);
    found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(3));
    CHECK_EQ(found[0].words, std::string());
    CHECK_EQ(found[0].subject, std::string());
    untouched(dave);
}

// Declined: gone, whatever comes of the letter. Joined: the group is open with dave, an accept with
// the token goes to alice, and it says when her program has it. Once dave is on the list that one
// is gone too. What is over keeps its row, without a word of the letter, so that no new scan brings
// it back.
TEST(groups_inviting_answers) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.draft.name = "+friends";
    Reader alice(bmc::test::tempDir(), "alice"), dave(bmc::test::tempDir(), "dave");
    join(alice, group);
    alice.takeLetters();
    dave.takeLetters();
    invite(alice, group, "dave");
    goOn({&alice, &dave}, kNow);
    auto found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(1));
    const int64_t declined = found[0].row;

    declines(dave, found[0]);
    CHECK(invitationsOf(dave).empty());
    over(dave, declined);
    declines(dave, found[0]); // what is over stays so
    over(dave, declined);
    dave.mailbox->bindIdentities("another set");
    scanned(dave, kNow);
    CHECK(invitationsOf(dave).empty());
    // The last object of the letter comes on day 15, and on day 80 all of them are read again.
    const auto body = bodyOf(alice, lettersOf(alice, group, What::Invite).at(0).id);
    dave.get(mail(bmc::Wire::publicIdentity(person("dave")), "Friends", body, kNow + 16 * kDay),
             kNow + 15 * kDay);
    CHECK_EQ(scanned(dave, kNow + 15 * kDay), 0);
    CHECK(invitationsOf(dave, kNow + 15 * kDay).empty());
    dave.mailbox->bindIdentities("a third set");
    CHECK_EQ(scanned(dave, kNow + 80 * kDay), 0);
    CHECK(invitationsOf(dave, kNow + 80 * kDay).empty());
    CHECK_EQ(lettersIn(dave, "Inbox"), 0);
    over(dave, declined);
    // A new invite waits again.
    invite(alice, group, "dave", kNow + 100);
    goOn({&alice, &dave}, kNow + 100);
    found = invitationsOf(dave, kNow + 100);
    CHECK_EQ(found.size(), size_t(1));
    CHECK(found[0].state == GroupInvitation::State::Waits);
    const auto invitation = found[0];
    const auto invites = lettersOf(alice, group, What::Invite);
    CHECK_EQ(invites.size(), size_t(2));
    const auto asked = bmc::group::readInvite(bodyOf(alice, invites[1].id))->token;

    // The key of the inviter is looked for in what the node has kept, also behind the scan.
    dave.get(bmc::Wire::encodePubkey(person("alice"), kNow + 28 * kDay), kNow);
    scanned(dave, kNow + 100);
    fake::damage(dave, "DELETE FROM public_keys");

    joins(dave, invitation, kNow + 100);
    found = invitationsOf(dave, kNow + 100);
    CHECK_EQ(found.size(), size_t(1));
    CHECK(found[0].state == GroupInvitation::State::Joined);
    CHECK(!found[0].received);
    CHECK_EQ(openGroup(dave, group.address()).me, dave.me);
    CHECK(openGroup(dave, group.address()).title.empty()); // a state tells it
    const auto accepts = lettersOf(dave, group, What::Accept);
    CHECK_EQ(accepts.size(), size_t(1));
    const auto accept = dave.mailbox->outgoing(accepts[0].id);
    CHECK_EQ(accept.message.from, dave.me);
    CHECK_EQ(accept.message.to, alice.me);
    CHECK(accept.message.subject.empty());
    const auto message = bmc::group::readMessage(bodyOf(dave, accepts[0].id));
    CHECK(message);
    CHECK(message->cmd == Cmd::Accept);
    CHECK_EQ(message->group, group.address());
    CHECK_EQ(message->token, asked);
    scanned(dave, kNow + 100);
    CHECK(dave.mailbox->publicKey(alice.me, kNow));

    // Joined twice, with the struct from before and with the one of now.
    CHECK_EQ(refused([&] { joins(dave, invitation, kNow + 100); }), Code::State);
    CHECK_EQ(refused([&] { joins(dave, found[0], kNow + 100); }), Code::State);

    goOn({&alice, &dave}, kNow + 100);
    CHECK_EQ(letterState(dave, accepts[0].id), std::string("acknowledged"));
    CHECK(invitationsOf(dave, kNow + 100).at(0).received);
    CHECK_EQ(lettersIn(alice, "Inbox"), 0); // the accept is no mail
    {
        // Without the vault there is nothing to see and nothing to answer.
        const fake::Reopen again{dave};
        dave.vault->lock();
        CHECK(invitationsOf(dave).empty());
        CHECK_EQ(refused([&] { joins(dave, found[0]); }), Code::State);
    }
    // alice's program lets dave in: that one is gone too, also after a new scan on day 80.
    group.letIn("dave", kDayMade + 3);
    group.draft.rev = 20;
    dave.get(group.state(kNow + 100), kNow + 100);
    dave.read(kNow + 100);
    CHECK(invitationsOf(dave, kNow + 100).empty());
    over(dave, invitation.row);
    dave.mailbox->bindIdentities("a fourth set");
    CHECK_EQ(scanned(dave, kNow + 80 * kDay), 0);
    CHECK(invitationsOf(dave, kNow + 80 * kDay).empty());
    CHECK_EQ(lettersIn(dave, "Inbox"), 0);
}

// dave's program knows no groups. He answers with a letter that has the invite below a line of
// dashes: it is in alice's Inbox, unread, word by word. Who he sends it on to has all his words.
TEST(groups_inviting_quoted) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice"), erin(bmc::test::tempDir(), "erin");
    join(alice, group);
    alice.takeLetters();
    erin.takeLetters();
    const auto answer = "Thanks, see you there!\n\n"
                        "------------------------------------------------------\n" +
                        written(group, 9).body();

    alice.get(mail(bmc::Wire::publicIdentity(person("alice")), "Re: Friends", answer,
                   kNow + 4 * kDay, "dave"),
              kNow);
    CHECK_EQ(scanned(alice, kNow), 1);
    CHECK_EQ(lettersIn(alice, "Inbox", true), 1);
    CHECK_EQ(alice.mailbox->messages().at(0).body, answer);
    CHECK(invitationsOf(alice).empty());

    erin.get(mail(bmc::Wire::publicIdentity(person("erin")), "Fwd: Friends", answer,
                  kNow + 4 * kDay, "dave"),
             kNow);
    CHECK_EQ(scanned(erin, kNow), 0);
    const auto found = invitationsOf(erin);
    CHECK_EQ(found.size(), size_t(1));
    CHECK_EQ(found[0].words, std::string("Thanks, see you there!\n\n"
                                         "------------------------------------------------------\n"
                                         "Come along."));
    CHECK_EQ(found[0].inviter, person("dave").address);
    CHECK_EQ(found[0].me, erin.me);
}

// Whoever quotes an invite below words of their own, its inviter too, has written a letter: it is
// in the Inbox, unread, word by word, and nothing changes about the invitation, whether that waits,
// was joined or is over.
TEST(groups_inviting_quotes_itself) {
    const EasyWork easy;
    const auto group = friendsOfAlice();
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    const Written first = written(group, 1);
    dave.get(sent("alice", "dave", first), kNow);
    CHECK_EQ(scanned(dave, kNow), 0);
    const int64_t row = invitationsOf(dave).at(0).row;
    int letters = 0;
    // The line of the first invite below new words, or with another subject.
    const auto writesAgain = [&](const Written &again) {
        const auto before = rowOf(dave, row);
        const size_t waiting = invitationsOf(dave).size();
        dave.get(sent("alice", "dave", again), kNow);
        CHECK_EQ(scanned(dave, kNow), 1);
        CHECK_EQ(lettersIn(dave, "Inbox", true), ++letters);
        CHECK(among(dave, again.subject, again.body()));
        const auto after = rowOf(dave, row);
        CHECK(after.state == before.state && after.until == before.until &&
              after.accept == before.accept);
        CHECK_EQ(after.subject, before.subject);
        CHECK_EQ(after.words, before.words);
        CHECK_EQ(after.title, before.title);
        CHECK_EQ(invitationsOf(dave).size(), waiting);
    };
    Written more = first;
    more.words = "Please come.";
    writesAgain(more);
    Written other = first;
    other.subject = "Re: Friends";
    writesAgain(other);
    Written split = first; // subject and body read the same when put together without a break
    split.subject = "Friend";
    split.words = "sCome along.";
    writesAgain(split);
    Written renamed = first; // the same words, and a line that says another title
    renamed.line.title = "Foes";
    writesAgain(renamed);
    // The same letter once more is not one.
    dave.get(sent("alice", "dave", first), kNow);
    CHECK_EQ(scanned(dave, kNow), 0);
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));

    joins(dave, invitationsOf(dave).at(0));
    more.words = "Still waiting for you.";
    writesAgain(more);
    declines(dave, invitationsOf(dave).at(0));
    over(dave, row);
    more.words = "Never mind.";
    writesAgain(more);
    // A new scan leaves them all as they are.
    dave.mailbox->bindIdentities("another set");
    scanned(dave, kNow); // counts the letters that it passes again, and stores none twice
    CHECK_EQ(lettersIn(dave, "Inbox", true), letters);
    CHECK(invitationsOf(dave).empty());
    over(dave, row);
}

// An invite that has run out waits until it is declined: it cannot be joined, and it takes none of
// the 50 places. One that was joined and never answered stays, however long that takes, and can be
// declined.
TEST(groups_inviting_runs_out) {
    const EasyWork easy;
    const auto group = friendsOfAlice();
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    dave.get(sent("alice", "dave", written(group, 1)), kNow);
    scanned(dave, kNow);
    const auto first = invitationsOf(dave).at(0);
    const int64_t end = kNow + 14 * kDay, late = kNow + 15 * kDay;
    CHECK_EQ(first.until, end);
    CHECK_EQ(invitationsOf(dave, late).size(), size_t(1));
    CHECK(invitationsOf(dave, late).at(0).state == GroupInvitation::State::Waits);
    CHECK_EQ(refused([&] { joins(dave, first, end); }), Code::State);
    CHECK_EQ(refused([&] { joins(dave, first, late); }), Code::State);
    CHECK(bmc::GroupStore(*dave.mailbox).groups().empty());

    std::vector<bmc::Bytes> more;
    for (int i = 0; i < 50; ++i)
        more.push_back(sent("zoe", "dave", written(group, 100 + i), late + 4 * kDay));
    dave.get(more, late);
    CHECK_EQ(scanned(dave, late), 0);
    CHECK_EQ(invitationsOf(dave, late).size(), size_t(51));
    declines(dave, first);
    over(dave, first.row);
    CHECK_EQ(invitationsOf(dave, late).size(), size_t(50));

    const auto joined = invitationsOf(dave, late).at(0);
    CHECK_EQ(joined.until, late + 14 * kDay);
    joins(dave, joined, late); // the group is open here now, and is looked at
    const int64_t day60 = kNow + 60 * kDay;
    dave.restart();
    tick(dave, day60);
    const auto found = invitationsOf(dave, day60);
    CHECK_EQ(found.size(), size_t(50)); // 49 that wait, and the one that is joined
    CHECK_EQ(found[0].row, joined.row);
    CHECK(found[0].state == GroupInvitation::State::Joined);
    declines(dave, found[0]);
    over(dave, joined.row);
    // Those that wait have run out long ago, and are there all the same.
    CHECK_EQ(invitationsOf(dave, kNow + 100 * kDay).size(), size_t(49));
}

// An invite that has run out by the time it is read is the letter that it is; so is one that ends
// this very second. What was declined is not read as a new one, however late its letter comes
// again.
TEST(groups_inviting_late) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.draft.name = "+friends";
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    dave.get(sent("alice", "dave", written(group, 1)), kNow);
    CHECK_EQ(scanned(dave, kNow + 14 * kDay), 1);
    CHECK(invitationsOf(dave).empty());
    dave.get(sent("alice", "dave", written(group, 2)), kNow);
    CHECK_EQ(scanned(dave, kNow + 14 * kDay - 1), 0);
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));

    const auto declined = invitationsOf(dave).at(0);
    declines(dave, declined);
    over(dave, declined.row);
    // 80 days on an object of the letter comes, which has run out like any other: it is that
    // letter still.
    const int64_t later = kNow + 80 * kDay;
    dave.get(sent("alice", "dave", written(group, 2)), later);
    CHECK_EQ(scanned(dave, later), 0);
    CHECK(invitationsOf(dave, later).empty());
    over(dave, declined.row);
}

// alice and ben both invite dave: two invitations. He joins by one of them; once he is on the list
// that one is over, and the other stays until he declines it.
TEST(groups_inviting_two) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {}); // ben is an admin
    Reader alice(bmc::test::tempDir(), "alice"), ben(bmc::test::tempDir(), "ben"),
        dave(bmc::test::tempDir(), "dave");
    const auto state = group.state(kCreated + kHour);
    for (Reader *one : {&alice, &ben}) {
        CHECK(fake::opensAt(*one, group, kNow));
        one->get(state, kCreated + kHour);
        one->read(kNow);
    }
    dave.takeLetters();
    invite(alice, group, "dave");
    invite(ben, group, "dave", kNow + 10);
    goOn({&alice, &ben, &dave}, kNow + 10);
    auto found = invitationsOf(dave, kNow + 10);
    CHECK_EQ(found.size(), size_t(2));
    CHECK(found[0].inviter != found[1].inviter);

    joins(dave, found[1], kNow + 10);
    found = invitationsOf(dave, kNow + 10);
    CHECK_EQ(found.size(), size_t(2));
    CHECK(found[0].state == GroupInvitation::State::Waits);
    CHECK(found[1].state == GroupInvitation::State::Joined);

    group.letIn("dave", kDayMade + 3);
    group.draft.rev = 20;
    dave.get(group.state(kNow), kNow);
    dave.read(kNow);
    CHECK_EQ(dave.members(group.address()), std::string("alice ben dave"));
    // The one by which he has joined is over. The other one is there with its words, and only dave
    // can do away with it.
    const auto left = invitationsOf(dave, kNow + 10);
    CHECK_EQ(left.size(), size_t(1));
    CHECK_EQ(left[0].row, found[0].row);
    CHECK(left[0].state == GroupInvitation::State::Waits);
    CHECK_EQ(left[0].words, std::string("Come along."));
    over(dave, found[1].row);
    CHECK_EQ(refused([&] { joins(dave, left[0], kNow + 10); }), Code::State);
    declines(dave, left[0]);
    CHECK(invitationsOf(dave, kNow + 10).empty());
    over(dave, found[0].row);
}

// Two identities of one vault are invited to a group, and one of them takes part in it: while one
// has joined and waits to be let in, the other cannot join. Declined, its answer does not go out
// any more, and the other joins. The same identity joins by every invite of its own, and what an
// identity has joined of another group is in nobody's way.
TEST(groups_inviting_second) {
    const EasyWork easy;
    const auto group = friendsOfAlice();
    const auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    knows(dave, "alice");
    const Added second(dave, "dave2");
    dave.get(sent("alice", "dave", written(other, 1)), kNow);
    dave.get(sent("alice", "dave", written(group, 2)), kNow);
    dave.get(sent("alice", "dave2", written(group, 3)), kNow);
    dave.get(sent("alice", "dave2", written(group, 4)), kNow);
    CHECK_EQ(scanned(dave, kNow), 0);
    const auto found = invitationsOf(dave); // the newest first
    CHECK_EQ(found.size(), size_t(4));
    const auto elsewhere = found[3], mine = found[2], theirs = found[1], another = found[0];
    CHECK_EQ(mine.me, dave.me);
    CHECK_EQ(theirs.me, second.address);
    joins(dave, elsewhere);
    joins(dave, mine);
    CHECK_EQ(refused([&] { joins(dave, theirs); }), Code::State);
    CHECK_EQ(openGroup(dave, group.address()).me, dave.me);
    CHECK_EQ(lettersOf(dave, group, What::Accept).size(), size_t(1));

    const std::string accept = lettersOf(dave, group, What::Accept).at(0).id;
    given(dave, accept, kNow);
    const std::string job = jobFor(dave, accept).id;
    CHECK(waitsForNode(dave, job));
    declines(dave, mine);
    over(dave, mine.row);
    CHECK_EQ(letterState(dave, accept), std::string("cancelled"));
    CHECK(!waitsForNode(dave, job));
    CHECK(jobsOf(dave, accept).empty());

    joins(dave, theirs);
    joins(dave, another);
    CHECK_EQ(openGroup(dave, group.address()).me, second.address);
    CHECK_EQ(lettersOf(dave, group, What::Accept).size(), size_t(3));
    CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Joined);
    CHECK(invitationsOf(dave).at(1).state == GroupInvitation::State::Joined);

    // One that has joined and is not in the vault any more is in nobody's way.
    Reader fresh(bmc::test::tempDir(), "dave"); // the same vault, another mailbox
    fresh.takeLetters();
    fresh.get(sent("alice", "dave", written(group, 5)), kNow);
    fresh.get(sent("alice", "dave2", written(group, 6)), kNow);
    scanned(fresh, kNow);
    const auto both = invitationsOf(fresh);
    joins(fresh, both.at(1));
    const fake::Without gone(fresh, "dave");
    joins(fresh, both.at(0));
    CHECK_EQ(openGroup(fresh, group.address()).me, second.address);
}

// At most 50 invites of people who are not in the address book wait: more of them are letters, and
// a contact's is an invitation all the same.
TEST(groups_inviting_strangers) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    const auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    std::vector<bmc::Bytes> many;
    for (int i = 0; i < 50; ++i)
        many.push_back(sent("zoe", "dave", written(group, i)));
    dave.get(many, kNow);
    CHECK_EQ(scanned(dave, kNow), 0);
    CHECK_EQ(invitationsOf(dave).size(), size_t(50));
    int number = 100;
    // Whether dave takes another invite of `from` to `group` as an invitation.
    const auto taken = [&](const std::string &from, const HandmadeGroup &to) {
        const size_t before = invitationsOf(dave).size();
        const int letters = lettersIn(dave, "Inbox", true);
        dave.get(sent(from, "dave", written(to, ++number)), kNow);
        scanned(dave, kNow);
        const bool kept = invitationsOf(dave).size() > before;
        CHECK_EQ(lettersIn(dave, "Inbox", true), letters + !kept);
        return kept;
    };
    CHECK(!taken("zoe", group));
    CHECK(!taken("yvonne", group));
    dave.mailbox->saveContact(person("ben").address, "ben");
    CHECK(taken("ben", group));
    CHECK(!taken("yvonne", group));

    declines(dave, invitationsOf(dave).back()); // one of zoe's
    CHECK(taken("yvonne", group));
    CHECK(!taken("yvonne", group));
    // One that is joined waits no more either.
    joins(dave, invitationsOf(dave).back());
    CHECK(taken("yvonne", group));
    CHECK(!taken("yvonne", group));
    // Nor does one that is about a group in which dave is on the list by now.
    group.letIn("dave", kDayMade);
    group.nextChan();
    dave.get(group.state(kNow), kNow);
    dave.read(kNow);
    CHECK(taken("yvonne", other));

    // A contact that was removed is none: ben's earlier one counts like the others now, and his
    // next one is a letter.
    for (int i = 0; i < 49; ++i)
        CHECK(taken("zoe", other));
    CHECK(!taken("zoe", other));
    dave.mailbox->removeContact(person("ben").address);
    CHECK(!taken("ben", other));
}

// dave follows a public group. He joins by an invite: the same group with him, and what it had is
// still there. With another identity of his on the list: not.
TEST(groups_inviting_follower) {
    const EasyWork easy;
    HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
    square.letIn("carol", kDayMade);
    const auto state = square.state(kCreated + kHour);
    const auto hello = square.say("carol", fake::chat("hello"), kNow);
    const auto follow = [&](Reader &reader) {
        reader.takeLetters();
        reader.get(state, kCreated + kHour);
        reader.get(hello, kNow);
    };
    const auto invited = [&](Reader &reader) {
        reader.get(sent("alice", "dave", written(square, 1)), kNow);
        reader.readAll(kNow);
        return invitationsOf(reader).at(0);
    };
    {
        Reader dave(bmc::test::tempDir(), "dave");
        follow(dave);
        CHECK(opens(dave, square));
        dave.readAll(kNow);
        CHECK(openGroup(dave, square.address()).me.empty());
        CHECK_EQ(fake::shown(dave, square.address()), fake::list({"carol hello"}));
        const auto invitation = invited(dave);
        joins(dave, invitation);
        CHECK_EQ(openGroup(dave, square.address()).me, dave.me);
        CHECK_EQ(openGroup(dave, square.address()).title, std::string("Square"));
        CHECK(openGroup(dave, square.address()).state);
        CHECK_EQ(fake::shown(dave, square.address()), fake::list({"carol hello"}));
        dave.readAll(kNow);
        CHECK_EQ(fake::shown(dave, square.address()), fake::list({"carol hello"}));
        CHECK_EQ(bmc::GroupStore(*dave.mailbox).groups().size(), size_t(1));
    }
    // Another identity of dave's vault is on the list, and the group is open with it.
    square.letIn("dave2", kDayMade);
    const auto later = square.state(kCreated + 2 * kHour);
    {
        Reader dave(bmc::test::tempDir(), "dave");
        const Added second(dave, "dave2");
        follow(dave);
        dave.get(later, kCreated + 2 * kHour);
        CHECK(dave.client->groups().open(*dave.mailbox, square.address(), second.address, kNow));
        dave.readAll(kNow);
        const auto invitation = invited(dave);
        CHECK_EQ(refused([&] { joins(dave, invitation); }), Code::State);
        CHECK_EQ(openGroup(dave, square.address()).me, second.address);
        CHECK(bmc::GroupStore(*dave.mailbox).letters(square.address()).empty());
        CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Waits);
    }
    // Nor is one that is on the list while the group is only read.
    {
        Reader dave(bmc::test::tempDir(), "dave");
        const Added second(dave, "dave2");
        follow(dave);
        CHECK(opens(dave, square));
        dave.get(later, kCreated + 2 * kHour);
        dave.readAll(kNow);
        CHECK(openGroup(dave, square.address()).me.empty());
        CHECK_EQ(refused([&] { joins(dave, invited(dave)); }), Code::State);
    }
    // Another identity that is not on the list gives way to the one that was invited.
    {
        Reader dave(bmc::test::tempDir(), "dave");
        const Added second(dave, "dave3");
        follow(dave);
        CHECK(dave.client->groups().open(*dave.mailbox, square.address(), second.address, kNow));
        dave.readAll(kNow);
        joins(dave, invited(dave));
        CHECK_EQ(openGroup(dave, square.address()).me, dave.me);
    }
    // So does one that is on the list and is not in the vault any more.
    {
        Reader dave(bmc::test::tempDir(), "dave");
        follow(dave);
        CHECK(dave.client->groups().open(*dave.mailbox, square.address(), person("carol").address,
                                         kNow));
        dave.readAll(kNow);
        joins(dave, invited(dave));
        CHECK_EQ(openGroup(dave, square.address()).me, dave.me);
    }
    // With the identity that was invited gone from the vault there is nothing to join with.
    {
        Reader dave(bmc::test::tempDir(), "dave");
        follow(dave);
        const auto invitation = invited(dave);
        const fake::Without gone(dave, "dave");
        CHECK_EQ(refused([&] { joins(dave, invitation); }), Code::State);
        CHECK(bmc::GroupStore(*dave.mailbox).groups().empty());
    }
}

// dave has a private group open by its address, as nobody, and the state that has him stays
// closed. He joins by an invite: it is read again with his key, and opens.
TEST(groups_inviting_private) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.letIn("dave", kDayMade);
    group.nextChan();
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    CHECK(opens(dave, group));
    dave.get(group.state(kCreated + kHour), kCreated + kHour);
    dave.get(group.say("alice", fake::chat("welcome"), kNow), kNow);
    dave.get(sent("alice", "dave", written(group, 1)), kNow);
    dave.readAll(kNow);
    CHECK(!openGroup(dave, group.address()).state);
    CHECK(fake::shown(dave, group.address()).empty());

    joins(dave, invitationsOf(dave).at(0));
    // Both passes of the group are open again, and it catches up until they are read.
    const auto row = bmc::GroupStore(*dave.mailbox).groups().at(0);
    CHECK(row.pass.isOpen());
    CHECK(row.letters.isOpen());
    CHECK(openGroup(dave, group.address()).catchingUp);
    dave.readAll(kNow);
    CHECK(!openGroup(dave, group.address()).catchingUp);
    CHECK(openGroup(dave, group.address()).state);
    CHECK(openGroup(dave, group.address()).receives);
    CHECK_EQ(dave.members(group.address()), std::string("alice dave"));
    CHECK_EQ(fake::shown(dave, group.address()), fake::list({"alice welcome"}));
    CHECK(invitationsOf(dave).empty());
}

// dave is put out of a private group by a state whose box is closed to him, so the older list,
// which has him, is all that his program can read. He is not on the list for all that: a new invite
// waits, to him or to another identity of his, he joins, and the look leaves his answer to go.
TEST(groups_inviting_again) {
    const EasyWork easy;
    for (const bool other : {false, true}) {
        auto group = friendsOfAlice();
        group.letIn("dave", kDayMade);
        group.nextChan();
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, group);
        group.putOut("dave");
        group.nextChan();
        dave.get(group.state(kNow), kNow);
        dave.readAll(kNow);
        CHECK(!openGroup(dave, group.address()).receives);
        CHECK_EQ(dave.members(group.address()), std::string("alice dave"));

        const Added second(dave, "dave2");
        const std::string name = other ? "dave2" : "dave";
        dave.get(sent("alice", name, written(group, 1)), kNow);
        CHECK_EQ(scanned(dave, kNow), 0);
        auto found = invitationsOf(dave);
        CHECK_EQ(found.size(), size_t(1));
        joins(dave, found[0]);
        CHECK_EQ(openGroup(dave, group.address()).me, person(name).address);
        dave.readAll(kNow);
        tick(dave, kNow);
        const std::string accept = lettersOf(dave, group, What::Accept).at(0).id;
        CHECK(letterState(dave, accept) != std::string("cancelled"));
        found = invitationsOf(dave);
        CHECK_EQ(found.size(), size_t(1));
        CHECK(found[0].state == GroupInvitation::State::Joined);
        // Let in again: the answer ends, and the invitation is done with.
        group.letIn(name, kDayMade + 3);
        group.nextChan();
        dave.get(group.state(kNow + 1), kNow + 1);
        dave.readAll(kNow + 1);
        CHECK(openGroup(dave, group.address()).receives);
        CHECK_EQ(letterState(dave, accept), std::string("cancelled"));
        CHECK(invitationsOf(dave).empty());
    }
}

// What else an invite can be: of a member, by oneself, about an address that is no coordinator's,
// with an end far ahead, with a token of somebody else's, with a person for a group. None of it
// throws.
TEST(groups_inviting_wrong) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    group.letIn("dave", kDayMade);
    group.nextChan();
    const auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    join(dave, group);
    const auto letters = [&] { return lettersIn(dave, "Inbox"); };
    const auto arrives = [&](const std::string &from, const Written &invite,
                             int64_t expires = kNow + 4 * kDay) {
        dave.get(sent(from, "dave", invite, expires), kNow);
        scanned(dave, kNow);
    };
    arrives("carol", written(group, 1)); // dave is on the list
    CHECK_EQ(letters(), 1);
    CHECK(invitationsOf(dave).empty());
    arrives("dave", written(other, 2)); // by himself
    CHECK_EQ(letters(), 2);
    auto old = written(other, 3);
    old.line.group = bmc::Protocol::channel("no coordinator", "", 3).address;
    arrives("alice", old);
    CHECK_EQ(letters(), 3);
    CHECK(invitationsOf(dave).empty());

    // An end 28 days ahead: the arrival counts.
    auto far = written(other, 4);
    far.words = "Far.";
    arrives("alice", far, kNow + 28 * kDay);
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));
    CHECK_EQ(invitationsOf(dave).at(0).until, kNow + 14 * kDay);
    // The token of an invitation that somebody else uses is his own. Another object of the same
    // letter changes nothing, and with other words it is a letter.
    arrives("carol", far);
    CHECK_EQ(invitationsOf(dave).size(), size_t(2));
    arrives("alice", far, kNow + 27 * kDay);
    CHECK_EQ(letters(), 3);
    far.words = "Again.";
    arrives("alice", far, kNow + 27 * kDay);
    const auto found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(2));
    CHECK_EQ(found[1].words, std::string("Far."));
    CHECK_EQ(letters(), 4);

    // Words as long as a letter can be stay whole.
    auto longest = written(other, 5);
    longest.words = std::string(200000, 'w');
    arrives("alice", longest);
    CHECK_EQ(invitationsOf(dave).at(0).words, longest.words);

    // A person's address for a group: joining opens a group that no state comes to, and what that
    // person writes to everybody still comes in.
    auto persons = written(other, 6);
    persons.line.group = person("ben").address;
    arrives("alice", persons);
    joins(dave, invitationsOf(dave).at(0));
    dave.mailbox->subscribe(person("ben").address, "ben");
    dave.get(bmc::Wire::encodeBroadcast(person("ben"), "", "A post.", kNow + kDay), kNow);
    dave.readAll(kNow);
    CHECK_EQ(lettersIn(dave, "Broadcasts"), 1);
}

// Stopped after every step, a join gives one group, one accept and one row. So does a join that is
// stopped between two of its writes, and an invite that is stopped there writes nothing.
TEST(groups_inviting_stopped) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    Reader alice(bmc::test::tempDir(), "alice"), dave(bmc::test::tempDir(), "dave");
    join(alice, group);
    alice.takeLetters();
    dave.takeLetters();
    // An invite is one commit: the letter, the row and what is to be read again.
    scanned(alice, kNow);
    for (const std::string stop :
         {"BEFORE INSERT ON group_letters", "BEFORE INSERT ON group_invited",
          "BEFORE INSERT ON settings WHEN NEW.name LIKE 'scan:%'"}) {
        fake::damage(alice, "CREATE TRIGGER stop_here " + stop +
                                " BEGIN SELECT RAISE(ABORT,'stopped'); END");
        CHECK_THROWS(invite(alice, group, "dave"));
        fake::damage(alice, "DROP TRIGGER stop_here");
        CHECK(bmc::GroupStore(*alice.mailbox).letters(group.address()).empty());
        CHECK(bmc::GroupStore(*alice.mailbox).invited(group.address()).empty());
    }
    invite(alice, group, "dave");
    for (int round = 0; round < 40 && invitationsOf(dave).empty(); ++round) {
        goOn({&alice, &dave}, kNow);
        alice.restart();
        dave.restart();
    }
    scanned(dave, kNow); // passes what dave has, so that there is something to read again
    for (const std::string stop : {"BEFORE INSERT ON group_list", "BEFORE INSERT ON group_letters",
                                   "BEFORE UPDATE ON group_invitations",
                                   "BEFORE INSERT ON settings WHEN NEW.name LIKE 'scan:%'"}) {
        fake::damage(dave, "CREATE TRIGGER stop_here " + stop +
                               " BEGIN SELECT RAISE(ABORT,'stopped'); END");
        CHECK_THROWS(joins(dave, invitationsOf(dave).at(0)));
        fake::damage(dave, "DROP TRIGGER stop_here");
        dave.restart();
        CHECK(bmc::GroupStore(*dave.mailbox).groups().empty());
        CHECK(bmc::GroupStore(*dave.mailbox).letters(group.address()).empty());
        CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Waits);
    }
    joins(dave, invitationsOf(dave).at(0));
    // A decline of one that is joined is one commit: the answer does not end without the row.
    fake::damage(dave, "CREATE TRIGGER stop_here BEFORE UPDATE ON group_invitations "
                       "BEGIN SELECT RAISE(ABORT,'stopped'); END");
    CHECK_THROWS(declines(dave, invitationsOf(dave).at(0)));
    fake::damage(dave, "DROP TRIGGER stop_here");
    dave.restart();
    CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Joined);
    CHECK_EQ(letterState(dave, lettersOf(dave, group, What::Accept).at(0).id),
             std::string("queued"));
    for (int round = 0; round < 40 && !invitationsOf(dave).at(0).received; ++round) {
        for (Reader *one : {&alice, &dave}) {
            scanned(*one, kNow);
            one->restart();
            tick(*one, kNow);
            one->restart();
            deliver(*one, kNow);
            one->restart();
            deliver(*one, kNow);
            deliver(*one, kNow);
            one->restart();
        }
        pass({&alice, &dave}, kNow);
        alice.restart();
        dave.restart();
    }
    CHECK(invitationsOf(dave).at(0).received);
    CHECK_EQ(bmc::GroupStore(*dave.mailbox).groups().size(), size_t(1));
    CHECK_EQ(lettersOf(dave, group, What::Accept).size(), size_t(1));
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));
    CHECK_EQ(lettersIn(alice, "Inbox"), 0);
}

// dave has left a group and is invited again with another identity. While the leave has not gone
// out that one cannot join, for what the user has said is not dropped without a word. Then it
// joins, and what the first one had still to say is not said by the second, which would be a member
// that has left and would show that the two are one.
TEST(groups_inviting_left) {
    const EasyWork easy;
    // The leave waits, is out, or has been out and is about to be said again.
    for (const int left : {0, 1, 2}) {
        auto group = friendsOfAlice();
        group.letIn("dave", kDayMade);
        group.nextChan();
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, group);
        fake::say(dave, group, fake::chat("bye"), kNow * 1000);
        fake::say(dave, group, fake::said(Cmd::Leave), kNow * 1000 + 1);
        const int64_t at = left == 2 ? kNow + 15 * kDay : kNow;
        if (left)
            fake::handOut(dave, kNow);
        if (left == 2) {
            dave.restart();
            tick(dave, at);
        }
        const Added second(dave, "dave2");
        dave.get(sent("alice", "dave2", written(group, 1), at + 4 * kDay), at);
        dave.readAll(at);
        if (!left) {
            CHECK_EQ(refused([&] { joins(dave, invitationsOf(dave, at).at(0), at); }), Code::State);
            CHECK_EQ(openGroup(dave, group.address()).me, dave.me);
            CHECK(invitationsOf(dave, at).at(0).state == GroupInvitation::State::Waits);
            fake::handOut(dave, at); // nothing was dropped: it goes out
        }
        joins(dave, invitationsOf(dave, at).at(0), at);
        CHECK_EQ(openGroup(dave, group.address()).me, second.address);
        // What others have heard of the leave is no failure.
        for (const auto &row : fake::rowsOf(dave, group.address()))
            CHECK(row.cmd != Cmd::Leave);
        // alice's program lets the second identity in.
        group.letIn("dave2", kDayMade + 3);
        group.draft.rev = 20;
        dave.get(group.state(at), at);
        dave.readAll(at);
        for (const int64_t day : {0, 15}) {
            dave.restart();
            tick(dave, at + day * kDay);
            CHECK(openGroup(dave, group.address()).settled.list.members.count(second.address));
            // What was handed to the node before may still have a job; none may go out.
            for (const auto &job : fake::groupJobs(dave))
                CHECK(!dave.client->groups().mayGo(*dave.mailbox, job, at + day * kDay));
        }
        for (const auto &row : fake::rowsOf(dave, group.address()))
            CHECK(row.state == bmc::GroupOut::State::Failed ||
                  (row.cmd == Cmd::Chat && row.state == bmc::GroupOut::State::Out));
    }
}

// What does not hold anybody back: their own leave that waits, which still goes out; and for the
// other identity a chat that waits, which is not sent then, a leave that has failed and a leave of
// an identity that the vault has no more.
TEST(groups_inviting_left_behind) {
    const EasyWork easy;
    {
        auto group = friendsOfAlice();
        group.letIn("dave", kDayMade);
        group.nextChan();
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, group);
        fake::say(dave, group, fake::said(Cmd::Leave), kNow * 1000);
        dave.get(sent("alice", "dave", written(group, 1)), kNow);
        dave.readAll(kNow);
        joins(dave, invitationsOf(dave).at(0));
        const auto rows = fake::rowsOf(dave, group.address());
        CHECK_EQ(rows.size(), size_t(1));
        CHECK(rows[0].cmd == Cmd::Leave);
        CHECK(rows[0].state == bmc::GroupOut::State::Waits);
    }
    {
        auto group = friendsOfAlice();
        group.letIn("dave", kDayMade);
        group.nextChan();
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, group);
        fake::say(dave, group, fake::chat("bye"), kNow * 1000);
        group.putOut("dave");
        group.nextChan();
        dave.get(group.state(kNow), kNow);
        const Added second(dave, "dave2");
        dave.get(sent("alice", "dave2", written(group, 1)), kNow);
        dave.readAll(kNow);
        joins(dave, invitationsOf(dave).at(0));
        CHECK_EQ(openGroup(dave, group.address()).me, second.address);
        const auto rows = fake::rowsOf(dave, group.address());
        CHECK_EQ(rows.size(), size_t(1));
        CHECK(rows[0].state == bmc::GroupOut::State::Failed);
        CHECK(rows[0].why == bmc::GroupOut::Why::Gone);
    }
    {
        HandmadeGroup square("alice", "Square", Kind::Public, kCreated);
        square.letIn("dave", kDayMade);
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, square);
        fake::say(dave, square, fake::said(Cmd::Leave), kNow * 1000);
        square.putOut("dave");
        square.draft.rev = 20;
        // A month on the program is on again: the leave is too old to count.
        const int64_t month = kNow + 29 * kDay;
        dave.get(square.state(month), month);
        dave.readAll(month);
        dave.restart();
        tick(dave, month);
        CHECK(fake::rowsOf(dave, square.address()).at(0).state == bmc::GroupOut::State::Failed);
        const Added second(dave, "dave2");
        dave.get(sent("alice", "dave2", written(square, 1), month + 4 * kDay), month);
        dave.readAll(month);
        joins(dave, invitationsOf(dave, month).at(0), month);
        CHECK_EQ(openGroup(dave, square.address()).me, second.address);
    }
    {
        auto group = friendsOfAlice();
        group.letIn("dave", kDayMade);
        group.nextChan();
        Reader dave(bmc::test::tempDir(), "dave");
        dave.takeLetters();
        join(dave, group);
        fake::say(dave, group, fake::said(Cmd::Leave), kNow * 1000);
        const Added second(dave, "dave2");
        dave.get(sent("alice", "dave2", written(group, 1)), kNow);
        dave.readAll(kNow);
        const fake::Without gone(dave, "dave");
        joins(dave, invitationsOf(dave).at(0));
        CHECK_EQ(openGroup(dave, group.address()).me, second.address);
    }
}
