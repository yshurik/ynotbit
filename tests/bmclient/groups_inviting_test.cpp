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
std::vector<GroupInvitation> invitationsOf(Reader &reader) {
    return reader.client->groups().invitations(*reader.mailbox, *reader.vault);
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

    // The rows go 28 days after they were written.
    bmc::GroupStore store(*alice.mailbox);
    CHECK_EQ(store.invited(group.address()).size(), size_t(3));
    alice.restart();
    tick(alice, kNow + 28 * kDay - 1);
    CHECK_EQ(bmc::GroupStore(*alice.mailbox).invited(group.address()).size(), size_t(3));
    alice.restart();
    tick(alice, kNow + 28 * kDay + 100);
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
    CHECK(invitationsOf(dave).empty());
    dave.mailbox->bindIdentities("a third set");
    CHECK_EQ(scanned(dave, kNow + 80 * kDay), 0);
    CHECK(invitationsOf(dave).empty());
    CHECK_EQ(lettersIn(dave, "Inbox"), 0);
    over(dave, declined);
    // A new invite waits again.
    invite(alice, group, "dave", kNow + 100);
    goOn({&alice, &dave}, kNow + 100);
    found = invitationsOf(dave);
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
    found = invitationsOf(dave);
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
    CHECK(invitationsOf(dave).at(0).received);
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
    CHECK(invitationsOf(dave).empty());
    over(dave, invitation.row);
    dave.mailbox->bindIdentities("a fourth set");
    CHECK_EQ(scanned(dave, kNow + 80 * kDay), 0);
    CHECK(invitationsOf(dave).empty());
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
    CHECK_EQ(invitationsOf(dave).size(), size_t(1));
    CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Waits);
    CHECK_EQ(refused([&] { joins(dave, first, end); }), Code::State);
    CHECK_EQ(refused([&] { joins(dave, first, late); }), Code::State);
    CHECK(bmc::GroupStore(*dave.mailbox).groups().empty());

    std::vector<bmc::Bytes> more;
    for (int i = 0; i < 50; ++i)
        more.push_back(sent("zoe", "dave", written(group, 100 + i), late + 4 * kDay));
    dave.get(more, late);
    CHECK_EQ(scanned(dave, late), 0);
    CHECK_EQ(invitationsOf(dave).size(), size_t(51));
    declines(dave, first);
    over(dave, first.row);
    CHECK_EQ(invitationsOf(dave).size(), size_t(50));

    const auto joined = invitationsOf(dave).at(0);
    CHECK_EQ(joined.until, late + 14 * kDay);
    joins(dave, joined, late); // the group is open here now, and is looked at
    const int64_t day60 = kNow + 60 * kDay;
    dave.restart();
    tick(dave, day60);
    const auto found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(50)); // 49 that wait, and the one that is joined
    CHECK_EQ(found[0].row, joined.row);
    CHECK(found[0].state == GroupInvitation::State::Joined);
    declines(dave, found[0]);
    over(dave, joined.row);
    // Those that wait have run out long ago, and are there all the same.
    CHECK_EQ(invitationsOf(dave).size(), size_t(49));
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
    CHECK(invitationsOf(dave).empty());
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
    auto found = invitationsOf(dave);
    CHECK_EQ(found.size(), size_t(2));
    CHECK(found[0].inviter != found[1].inviter);

    joins(dave, found[1], kNow + 10);
    found = invitationsOf(dave);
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
    const auto left = invitationsOf(dave);
    CHECK_EQ(left.size(), size_t(1));
    CHECK_EQ(left[0].row, found[0].row);
    CHECK(left[0].state == GroupInvitation::State::Waits);
    CHECK_EQ(left[0].words, std::string("Come along."));
    over(dave, found[1].row);
    CHECK_EQ(refused([&] { joins(dave, left[0], kNow + 10); }), Code::State);
    declines(dave, left[0]);
    CHECK(invitationsOf(dave).empty());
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
    CHECK(rowOf(dave, mine.row).accept.empty()); // it never left this computer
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

// The 51st and 52nd invites of strangers are letters. When there is room later and the scan reads
// everything again, they stay letters: the one under its id, the other, which asked for no
// acknowledgment and was mined again, under what was signed. Erased, they are in nobody's way.
TEST(groups_inviting_stays_a_letter) {
    const EasyWork easy;
    const auto group = friendsOfAlice();
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    std::vector<bmc::Bytes> many;
    for (int i = 0; i < 50; ++i)
        many.push_back(sent("zoe", "dave", written(group, i)));
    dave.get(many, kNow);
    CHECK_EQ(scanned(dave, kNow), 0);
    const Written acked = written(group, 50), bare = written(group, 51);
    dave.get(sent("zoe", "dave", acked), kNow);
    auto object = bmc::Wire::encodeMessage(person("zoe"), bmc::Wire::publicIdentity(person("dave")),
                                           bare.subject, bare.body(), kNow + 4 * kDay);
    dave.get(object, kNow);
    CHECK_EQ(scanned(dave, kNow), 2);

    const auto shown = invitationsOf(dave);
    declines(dave, shown.at(0));
    declines(dave, shown.at(1));
    object[7] ^= 1; // another nonce: another object with the same letter in it
    dave.get(object, kNow);
    {
        const Added second(dave, "dave2"); // the scan begins anew
        scanned(dave, kNow);
        CHECK_EQ(invitationsOf(dave).size(), size_t(48));
    }
    for (const auto &message : dave.mailbox->messages()) {
        dave.mailbox->moveMessage(message.hash, "Trash");
        dave.mailbox->deleteMessage(message.hash);
    }
    const Added third(dave, "dave3");
    scanned(dave, kNow);
    CHECK_EQ(invitationsOf(dave).size(), size_t(50));
    CHECK_EQ(lettersIn(dave, "Inbox"), 0);
}

// The node has taken dave's answers when dave removes the cards. With them dave may be let in yet,
// so dave2 cannot join either group until no accept of those invites counts any more: 28 days
// after they were written.
TEST(groups_inviting_answer_out) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    const auto other = HandmadeGroup("alice", "Other", Kind::Private, kCreated);
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    knows(dave, "alice");
    const Added second(dave, "dave2");
    dave.get(sent("alice", "dave", written(group, 1)), kNow);
    dave.get(sent("alice", "dave", written(other, 2)), kNow);
    scanned(dave, kNow);
    const auto found = invitationsOf(dave); // the newest first
    const auto mine = found.at(1), elsewhere = found.at(0);
    joins(dave, mine);
    joins(dave, elsewhere);
    const std::string accept = lettersOf(dave, group, What::Accept).at(0).id;
    const std::string again = lettersOf(dave, other, What::Accept).at(0).id;
    given(dave, accept, kNow);
    given(dave, again, kNow);
    pass({&dave}, kNow);
    deliver(dave, kNow);
    declines(dave, mine); // the node has the object of this try
    over(dave, mine.row);
    CHECK_EQ(rowOf(dave, mine.row).accept, accept);
    deliver(dave, kNow + 4 * kDay + 1); // nobody has acknowledged: another try, not handed yet
    CHECK(dave.mailbox->outgoing(again).objectHash.empty());
    declines(dave, elsewhere); // an earlier try went out
    CHECK_EQ(rowOf(dave, elsewhere.row).accept, again);

    const int64_t later = kNow + 25 * kDay, end = kNow + 28 * kDay;
    dave.get(sent("alice", "dave2", written(group, 3), later + 4 * kDay), later);
    dave.get(sent("alice", "dave2", written(other, 4), later + 4 * kDay), later);
    scanned(dave, later);
    const auto next = invitationsOf(dave);
    const auto here = next.at(1), there = next.at(0);
    CHECK_EQ(here.me, second.address);
    CHECK_EQ(refused([&] { joins(dave, here, end - 1); }), Code::State);
    CHECK_EQ(refused([&] { joins(dave, there, end - 1); }), Code::State);
    joins(dave, here, end);
    joins(dave, there, end);

    // On the list the card of dave2 is over, and keeps nothing of an answer that went out.
    const std::string last = rowOf(dave, here.row).accept;
    given(dave, last, end);
    pass({&dave}, end);
    deliver(dave, end);
    CHECK(!dave.mailbox->outgoing(last).objectHash.empty());
    group.letIn("dave2", kDayMade);
    group.nextChan();
    dave.get(group.state(end), end);
    scanned(dave, end);
    tick(dave, end);
    over(dave, here.row);
    CHECK(rowOf(dave, here.row).accept.empty());
}

// What the mailbox has written goes 30 days after its last try, but not the answer of a card that
// says that alice's program has it.
TEST(groups_inviting_received) {
    const EasyWork easy;
    const auto group = friendsOfAlice();
    Reader dave(bmc::test::tempDir(), "dave");
    dave.takeLetters();
    dave.get(sent("alice", "dave", written(group, 1)), kNow);
    scanned(dave, kNow);
    joins(dave, invitationsOf(dave).at(0));
    const std::string accept = lettersOf(dave, group, What::Accept).at(0).id;
    dave.mailbox->setDelivery(accept, "acknowledged");
    dave.restart(); // a look at every group
    tick(dave, kNow + 40 * kDay);
    CHECK_EQ(lettersOf(dave, group, What::Accept).size(), size_t(1));
    CHECK(invitationsOf(dave).at(0).received);
    declines(dave, invitationsOf(dave).at(0)); // no card needs the letter any more
    dave.restart();
    tick(dave, kNow + 40 * kDay);
    CHECK(lettersOf(dave, group, What::Accept).empty());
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
            CHECK_EQ(refused([&] { joins(dave, invitationsOf(dave).at(0), at); }), Code::State);
            CHECK_EQ(openGroup(dave, group.address()).me, dave.me);
            CHECK(invitationsOf(dave).at(0).state == GroupInvitation::State::Waits);
            fake::handOut(dave, at); // nothing was dropped: it goes out
        }
        joins(dave, invitationsOf(dave).at(0), at);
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
        joins(dave, invitationsOf(dave).at(0), month);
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

// --- letting in, and the key ---

namespace {
// The first column of what a query of the reader's mailbox file gives, in one string.
std::string queried(Reader &reader, const std::string &sql) {
    sqlite3 *db = nullptr;
    CHECK_EQ(sqlite3_open_v2(reader.mailPath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr),
             SQLITE_OK);
    const auto &key = reader.vault->mailboxKey(reader.mailboxKey);
    CHECK_EQ(sqlite3_key(db, key.data(), int(key.size())), SQLITE_OK);
    std::string all;
    {
        bmc::Statement s(db, sql.c_str());
        while (s.row())
            all += (all.empty() ? "" : " ") + s.text(0);
    }
    sqlite3_close(db);
    return all;
}
// The stages of the invites to this person, the latest first: 0 sent, 1 accepted, 2 used up.
std::string stagesOf(Reader &reader, const std::string &name) {
    return queried(reader, "SELECT stage FROM group_invited WHERE person='" + person(name).address +
                               "' ORDER BY made DESC,id DESC");
}
// How many keys wait in the reader's mailbox for their states.
std::string waiting(Reader &reader) {
    return queried(reader, "SELECT count(*) FROM group_waiting_keys");
}
// Whom the `add`s of the reader's outbox are about: "erin frank".
std::string addsOf(Reader &reader, const HandmadeGroup &group) {
    std::vector<std::string> names;
    for (const auto &row : fake::rowsOf(reader, group.address()))
        if (row.cmd == Cmd::Add)
            names.push_back(fake::nameOf(row.person));
    std::sort(names.begin(), names.end());
    std::string all;
    for (const auto &name : names)
        all += (all.empty() ? "" : " ") + name;
    return all;
}
// The keys that the reader has written, in their order: whom each is for and the state of its
// delivery, "erin:queued".
std::string keysOf(Reader &reader, const HandmadeGroup &group) {
    std::string all;
    for (const auto &letter : lettersOf(reader, group, What::Key))
        all += (all.empty() ? "" : " ") + fake::nameOf(letter.to) + ":" + letter.state;
    return all;
}
int keysFor(Reader &reader, const HandmadeGroup &group, const std::string &name) {
    int found = 0;
    for (const auto &letter : lettersOf(reader, group, What::Key))
        found += letter.to == person(name).address;
    return found;
}
// The token of the invite that the reader has sent to this person.
bmc::Bytes tokenOf(Reader &reader, const HandmadeGroup &group, const std::string &name) {
    for (const auto &row : bmc::GroupStore(*reader.mailbox).invited(group.address()))
        if (row.person == person(name).address)
            return row.token;
    CHECK(!"they were invited");
    return {};
}
// An `accept` as the program of the invitee writes it, in an object that ends at `expires`.
bmc::Bytes acceptOf(const std::string &from, const std::string &to, const HandmadeGroup &group,
                    const bmc::Bytes &token, int64_t expires = kNow + 4 * kDay) {
    auto accept = fake::said(Cmd::Accept);
    accept.group = group.address();
    accept.token = token;
    return bmc::Wire::encodeMessage(person(from), bmc::Wire::publicIdentity(person(to)), "",
                                    bmc::group::writeMessage(accept), expires);
}
// What a `key` names and carries for the state in this object: the SHA-256 of its body and its
// content key, as the coordinator reads them.
struct StateKey {
    bmc::Bytes state;
    bmc::Secret key;
};
StateKey stateKey(const HandmadeGroup &group, const bmc::Bytes &object) {
    const auto read = bmc::Wire::decodeBroadcast(object, group.address());
    CHECK(read);
    auto opened = bmc::group::readState(read->message.body, group.address(),
                                        {fake::encryptionKey(group.coordinator), {}});
    CHECK(opened);
    CHECK(opened->opened);
    return {opened->sha256, std::move(opened->contentKey)};
}
// A `key` as a program writes it, from one person to another.
bmc::Bytes keyOf(const std::string &from, const std::string &to, const HandmadeGroup &group,
                 const bmc::Bytes &state, const bmc::Secret &key, const std::string &address = "") {
    auto message = fake::said(Cmd::Key);
    message.group = address;
    message.state = state;
    message.key = bmc::Secret(key.size());
    std::memcpy(message.key.data(), key.data(), key.size());
    return group.send(person(from), person(to), std::move(message), kNow);
}
// Where the invitation of this inviter stands.
GroupInvitation::State invitationOf(Reader &reader, const std::string &inviter) {
    for (const auto &invitation : invitationsOf(reader))
        if (invitation.inviter == person(inviter).address)
            return invitation.state;
    CHECK(!"there is such an invitation");
    return GroupInvitation::State::Waits;
}
// erin's program takes part in the group as this person has invited it: she has joined, and her
// node has nothing of the group.
void joinedBy(Reader &erin, const std::string &inviter, const HandmadeGroup &group, int number) {
    erin.takeLetters();
    erin.get(sent(inviter, "erin", written(group, number)), kNow);
    scanned(erin, kNow);
    for (const auto &invitation : invitationsOf(erin))
        if (invitation.state == GroupInvitation::State::Waits)
            joins(erin, invitation);
}

// A group of alice's with ben as an admin and carol as a member, private and with history unless
// the arguments say otherwise. alice, ben and carol take part and are caught up, and erin, who is
// nobody of it, has a node that has what theirs have. alice's program runs the group, and is off
// while only the others() go on.
struct Letting {
    HandmadeGroup group;
    Reader alice{bmc::test::tempDir(), "alice"}, ben{bmc::test::tempDir(), "ben"},
        carol{bmc::test::tempDir(), "carol"}, erin{bmc::test::tempDir(), "erin"};
    bmc::Bytes first;

    // `crowd` puts so many more members into the group, who are nobody that takes part here.
    explicit Letting(Kind kind = Kind::Private, bool history = true, int64_t adds = 50,
                     int crowd = 0)
        : group("alice", "Friends", kind, kCreated) {
        fake::admit(group, {"carol"});
        fake::addCrowd(group, 0, crowd);
        group.draft.list.history = history;
        group.draft.list.limits.add = adds;
        first = group.state(kCreated + kHour);
        for (Reader *one : {&alice, &ben, &carol, &erin}) {
            one->takeLetters();
            one->get(first, kCreated + kHour);
        }
        for (Reader *one : {&alice, &ben, &carol})
            CHECK(fake::opensAt(*one, group, kNow));
        all(kNow);
    }
    void all(int64_t now) {
        goOn({&alice, &ben, &carol, &erin}, now);
    }
    // alice is off: her node gets what the others send, as every node does, and her program does
    // nothing.
    void others(int64_t now = kNow) {
        for (int round = 0; round < 1000; ++round) {
            bool moved = false;
            for (Reader *one : {&ben, &carol, &erin})
                moved = fake::turn(*one, now) || moved;
            if (!pass({&alice, &ben, &carol, &erin}, now) && !moved)
                return;
        }
        CHECK(!"the programs do not come to rest");
    }
    // ben invites erin, and the letter reaches her.
    void invitesErin() {
        knows(ben, "erin");
        invite(ben, group, "erin");
        others();
    }
    // She joins, and everybody but alice goes on.
    void erinJoins() {
        joins(erin, invitationsOf(erin).at(0));
        others();
    }
    // erin's program has sent its `accept`, which is in ben's node and nothing has read it.
    void acceptReachesBen() {
        joins(erin, invitationsOf(erin).at(0));
        const auto id = lettersOf(erin, group, What::Accept).at(0).id;
        ben.get(given(erin, id, kNow), kNow);
    }
};
} // namespace

// ben, an admin, invites erin; she joins; alice, the owner, is off: erin gets the key, is on the
// list at ben's, carol's and her own, reads what was written before under this number and writes.
// A day after alice is back a state has her, and no more keys go.
TEST(groups_letting_in) {
    const EasyWork easy;
    Letting world;
    Reader &alice = world.alice, &ben = world.ben, &carol = world.carol, &erin = world.erin;
    const auto &group = world.group;
    const auto address = group.address();
    fake::say(carol, group, fake::chat("before"), kNow * 1000);
    world.others();
    world.invitesErin();
    CHECK(invitationsOf(erin).at(0).state == GroupInvitation::State::Waits);
    world.erinJoins();

    for (Reader *one : {&ben, &carol, &erin})
        CHECK_EQ(one->members(address), std::string("alice ben carol erin"));
    // No state has her: she has opened this one with the key that ben sent.
    CHECK_EQ(fake::newestState(erin, address).list.members.count(erin.me), size_t(0));
    CHECK_EQ(fake::shown(erin, address), fake::list({"carol before"}));
    CHECK(invitationsOf(erin).empty());
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged"));
    const auto key = lettersOf(ben, group, What::Key).at(0);
    CHECK_EQ(key.from, ben.me);
    CHECK_EQ(key.of, fake::newestState(ben, address).sha256);
    CHECK_EQ(keysOf(carol, group), std::string()); // she has let nobody in
    fake::say(erin, group, fake::chat("hello"), kNow * 1000 + 1);
    world.others();
    for (Reader *one : {&ben, &carol, &erin})
        CHECK_EQ(fake::shown(*one, address), fake::list({"carol before", "erin hello"}));

    world.all(kNow);
    world.all(kNow + kDay);
    for (Reader *one : {&alice, &ben, &carol, &erin})
        CHECK_EQ(fake::newestState(*one, address).list.members.count(erin.me), size_t(1));
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged"));
    CHECK_EQ(keysOf(alice, group), std::string());
    CHECK_EQ(keysOf(carol, group), std::string());
}

// The same in a public group: no key goes out. Who is invited by a member who is no admin there is
// told that nothing will come of it, and can take the answer back.
TEST(groups_letting_public) {
    const EasyWork easy;
    Letting world(Kind::Public);
    Reader &ben = world.ben, &carol = world.carol, &erin = world.erin;
    const auto &group = world.group;
    world.invitesErin();
    world.erinJoins();
    for (Reader *one : {&ben, &carol, &erin})
        CHECK_EQ(one->members(group.address()), std::string("alice ben carol erin"));
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string());

    // frank is invited by carol, by alice and by ben. No state has been read yet, so all that can
    // be said is that he has joined.
    Reader frank(bmc::test::tempDir(), "frank");
    frank.takeLetters();
    int number = 5;
    for (const char *inviter : {"carol", "alice", "ben"})
        frank.get(sent(inviter, "frank", written(group, number++)), kNow);
    scanned(frank, kNow);
    for (const auto &invitation : invitationsOf(frank))
        joins(frank, invitation);
    for (const char *inviter : {"carol", "alice", "ben"})
        CHECK(invitationOf(frank, inviter) == GroupInvitation::State::Joined);
    frank.get(world.first, kCreated + kHour);
    frank.readAll(kNow);
    CHECK(openGroup(frank, group.address()).state);
    CHECK(invitationOf(frank, "carol") == GroupInvitation::State::NoRight);
    CHECK(invitationOf(frank, "alice") == GroupInvitation::State::Joined);
    CHECK(invitationOf(frank, "ben") == GroupInvitation::State::Joined);
}

// Without `history` no key goes: the next state, which has a new number, lets erin in, and what was
// written before stays closed to her.
TEST(groups_letting_history) {
    const EasyWork easy;
    Letting world(Kind::Private, false);
    Reader &ben = world.ben, &carol = world.carol, &erin = world.erin;
    const auto &group = world.group;
    const auto address = group.address();
    fake::say(carol, group, fake::chat("before"), kNow * 1000);
    world.others();
    world.invitesErin();
    world.erinJoins();
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string());
    CHECK_EQ(ben.members(address), std::string("alice ben carol erin"));
    CHECK(!openGroup(erin, address).state);
    CHECK(invitationsOf(erin).at(0).state == GroupInvitation::State::Joined);
    const int64_t number = fake::newestState(ben, address).number;

    world.all(kNow);
    world.all(kNow + kDay);
    CHECK(fake::newestState(erin, address).number > number);
    CHECK_EQ(erin.members(address), std::string("alice ben carol erin"));
    CHECK_EQ(keysOf(ben, group), std::string());
    fake::say(carol, group, fake::chat("after"), (kNow + kDay) * 1000);
    world.all(kNow + kDay);
    CHECK_EQ(fake::shown(erin, address), fake::list({"carol after"}));
}

// Not let in: somebody banned, somebody who went out at the moment of the invite or later, and
// nobody is let in by one who is no admin any more, is put out himself, or in a closed group. The
// token is used up in every such case. Whom somebody else has let in gets no `add` either, and the
// answer waits.
TEST(groups_letting_refused) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"carol"});
    group.draft.list.history = true;
    Reader ben(bmc::test::tempDir(), "ben");
    ben.takeLetters();
    join(ben, group);
    const int64_t made = kNow;
    for (const char *name :
         {"erin", "frank", "grace", "heidi", "ivan", "judy", "kim", "mallory", "leo"}) {
        knows(ben, name);
        invite(ben, group, name, made);
    }
    const auto accept = [&](const std::string &name, int64_t expires = kNow + 4 * kDay) {
        ben.get(acceptOf(name, "ben", group, tokenOf(ben, group, name), expires), kNow);
    };
    const auto alice = [&](Cmd cmd, const std::string &about, int64_t time) {
        ben.get(group.say("alice", fake::said(cmd, about), time), kNow);
    };
    alice(Cmd::Ban, "grace", kNow);
    alice(Cmd::Add, "heidi", made + 1);
    alice(Cmd::Remove, "heidi", made + 2);
    alice(Cmd::Add, "ivan", made - 10);
    alice(Cmd::Remove, "ivan", made);
    alice(Cmd::Add, "judy", made + 1);
    accept("erin");
    for (const char *name : {"grace", "heidi", "ivan", "judy"})
        accept(name);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    for (const char *name : {"erin", "grace", "heidi", "ivan"})
        CHECK_EQ(stagesOf(ben, name), std::string("2"));
    CHECK_EQ(stagesOf(ben, "judy"), std::string("1")); // alice has let her in
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued"));

    // Another accept of one who was refused is nothing.
    accept("grace");
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));

    // ben is no admin any more.
    group.draft.list.admins.clear();
    group.draft.rev = 10;
    ben.get(group.state(kNow), kNow);
    accept("kim");
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(stagesOf(ben, "kim"), std::string("2"));

    // He is put out, and cannot read the state that says so.
    group.draft.list.admins = {person("ben").address};
    group.draft.rev = 20;
    ben.get(group.state(kNow + 1), kNow);
    group.putOut("ben");
    group.nextChan();
    ben.get(group.state(kNow + 2), kNow);
    accept("mallory");
    fake::readAndLook(ben, kNow);
    CHECK(!openGroup(ben, group.address()).receives);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(stagesOf(ben, "mallory"), std::string("1")); // he does not know the list

    // An admin again, of a group that is closed.
    group.letIn("ben", kDayMade);
    group.draft.list.admins = {person("ben").address};
    group.nextChan();
    group.draft.closed = true;
    ben.get(group.state(kNow + 3), kNow);
    accept("leo");
    fake::readAndLook(ben, kNow);
    CHECK(openGroup(ben, group.address()).settled.closed);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(stagesOf(ben, "leo"), std::string("2"));
    CHECK_EQ(stagesOf(ben, "mallory"), std::string("2")); // and now he does: it is closed
    CHECK_EQ(stagesOf(ben, "judy"), std::string("2"));
    // Nobody is told anything.
    CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled"));
    CHECK_EQ(lettersOf(ben, group, What::Invite).size(), size_t(9));
    CHECK(lettersOf(ben, group, What::Accept).empty());
}

// An answer counts for 28 days from when the invite was written, as long as a statement counts: by
// then no removal can have been forgotten. When its object ends says nothing about that.
TEST(groups_letting_month) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    for (const char *name : {"erin", "frank"}) {
        knows(ben, name);
        invite(ben, group, name);
    }
    const int64_t end = kNow + 28 * kDay;
    for (const auto &[name, now] : {std::pair{"erin", end - 1}, std::pair{"frank", end}}) {
        ben.get(acceptOf(name, "ben", group, tokenOf(ben, group, name), kNow + 40 * kDay), now);
        fake::readAndLook(ben, now);
        CHECK_EQ(stagesOf(ben, name), std::string("2"));
    }
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
}

// An accept counts only from the person whose token it is, and the first one stays. To which
// identity of the vault it was sent is not asked.
TEST(groups_letting_token) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    for (const char *name : {"erin", "frank", "grace"}) {
        knows(ben, name);
        invite(ben, group, name);
    }
    const auto erins = tokenOf(ben, group, "erin");
    ben.get(acceptOf("mallory", "ben", group, erins), kNow);
    ben.get(acceptOf("erin", "ben", group, token(99)), kNow);
    const HandmadeGroup other("alice", "Other", Kind::Private, kCreated);
    ben.get(acceptOf("erin", "ben", other, erins), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string());
    CHECK_EQ(stagesOf(ben, "erin"), std::string("0"));

    const auto right = acceptOf("erin", "ben", group, erins);
    ben.get(right, kNow);
    ben.get(HandmadeGroup::copy(right), kNow);
    ben.get(acceptOf("erin", "ben", group, erins), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued"));
    // The first of frank's is noted, and the second is not heard.
    const auto franks = tokenOf(ben, group, "frank");
    ben.get(acceptOf("frank", "ben", group, franks, kNow + 5 * kDay), kNow);
    ben.get(acceptOf("frank", "ben", group, franks), kNow);
    scanned(ben, kNow);
    CHECK_EQ(queried(ben, "SELECT ends FROM group_invited WHERE person='" +
                              person("frank").address + "'"),
             std::to_string(kNow + 5 * kDay));
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin frank"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued frank:queued"));
    ben.get(acceptOf("erin", "ben", group, erins), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin frank"));

    const Added second(ben, "ben2");
    ben.get(acceptOf("grace", "ben2", group, tokenOf(ben, group, "grace")), kNow);
    ben.readAll(kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin frank grace"));
}

// ben invites erin, frank and grace. alice bans frank, and lets erin in and puts her out again;
// they join, and nothing comes of it. grace was put out before she was invited: she gets in.
TEST(groups_letting_removed) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"grace"});
    group.draft.list.history = true;
    Reader ben(bmc::test::tempDir(), "ben"), erin(bmc::test::tempDir(), "erin"),
        frank(bmc::test::tempDir(), "frank"), grace(bmc::test::tempDir(), "grace");
    const auto first = group.state(kCreated + kHour);
    group.putOut("grace");
    group.nextChan();
    const auto second = group.state(kCreated + 2 * kHour);
    for (Reader *one : {&ben, &erin, &frank, &grace}) {
        one->takeLetters();
        one->get(first, kCreated + kHour);
        one->get(second, kCreated + 2 * kHour);
    }
    CHECK(fake::opensAt(ben, group, kNow));
    ben.readAll(kNow);
    for (const char *name : {"erin", "frank", "grace"}) {
        knows(ben, name);
        invite(ben, group, name);
    }
    goOn({&ben, &erin, &frank, &grace}, kNow);
    ben.get(group.say("alice", fake::said(Cmd::Ban, "frank"), kNow + 1), kNow);
    ben.get(group.say("alice", fake::said(Cmd::Add, "erin"), kNow + 1), kNow);
    ben.get(group.say("alice", fake::said(Cmd::Remove, "erin"), kNow + 2), kNow);
    goOn({&ben, &erin, &frank, &grace}, kNow);
    for (Reader *one : {&erin, &frank, &grace})
        joins(*one, invitationsOf(*one).at(0));
    goOn({&ben, &erin, &frank, &grace}, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("grace"));
    CHECK_EQ(keysOf(ben, group), std::string("grace:acknowledged"));
    CHECK_EQ(grace.members(group.address()), std::string("alice ben grace"));
    for (const char *name : {"erin", "frank", "grace"})
        CHECK_EQ(stagesOf(ben, name), std::string("2"));
    for (Reader *one : {&erin, &frank})
        CHECK(invitationsOf(*one).at(0).state == GroupInvitation::State::Joined);
}

// ben has let in as many as he may today: the add of erin waits for alice, and no key goes. alice
// allows it: the next state has erin, and again no key goes.
TEST(groups_letting_limit) {
    const EasyWork easy;
    Letting world(Kind::Private, true, 1);
    Reader &alice = world.alice, &ben = world.ben, &erin = world.erin;
    const auto &group = world.group;
    const auto address = group.address();
    fake::say(ben, group, fake::said(Cmd::Add, "dave"), kNow * 1000);
    world.others();
    world.invitesErin();
    world.erinJoins();
    CHECK_EQ(addsOf(ben, group), std::string("dave erin"));
    CHECK_EQ(ben.members(address), std::string("alice ben carol dave"));
    CHECK_EQ(keysFor(ben, group, "erin"), 0);
    CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    CHECK(invitedOf(ben, group).empty()); // answered, so it is not listed
    // Once more for the same invite says no second add.
    ben.get(acceptOf("erin", "ben", group, tokenOf(ben, group, "erin")), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("dave erin"));

    world.all(kNow);
    CHECK_EQ(alice.members(address), std::string("alice ben carol dave"));
    CHECK(!openGroup(erin, address).state); // no box opens for her, and no key has come
    bmc::group::Order order;
    for (const auto &seen : openGroup(alice, address).book.statements)
        if (seen.statement.address == erin.me)
            order.allow = {seen.statement.tag};
    CHECK_EQ(order.allow.size(), size_t(1));
    fake::give(alice, group, order, kNow);
    world.all(kNow);
    world.all(kNow + kDay);
    CHECK_EQ(fake::newestState(erin, address).list.members.count(erin.me), size_t(1));
    CHECK_EQ(keysFor(ben, group, "erin"), 0);
}

// The number changes before a state has erin: ben's add goes out again, and a key for the new state
// with it. The former key ends if it has not gone out, and it does not go once a newer state has
// been read, also before a look has ended it.
TEST(groups_letting_moves) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben, &carol = world.carol, &erin = world.erin;
    auto &group = world.group;
    const auto address = group.address();
    world.invitesErin();
    world.erinJoins();
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged"));

    // alice's other computer changes the number, and erin is in no state of it.
    int64_t published = kNow;
    const auto next = [&] {
        group.nextChan();
        const auto state = group.state(++published);
        for (Reader *one : {&ben, &carol, &erin})
            one->get(state, kNow);
    };
    next();
    fake::readAndLook(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged erin:queued"));
    CHECK_EQ(lettersOf(ben, group, What::Key).at(1).of, fake::newestState(ben, address).sha256);
    fake::handOut(ben, kNow);
    int again = 0;
    for (const auto &object : spooled(ben))
        if (fake::opensWith(group.chan(group.draft.number), object))
            again += fake::opened(group.chan(group.draft.number), object).cmd == Cmd::Add;
    CHECK_EQ(again, 1);
    world.others();
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged erin:acknowledged"));
    CHECK_EQ(fake::newestState(erin, address).number, group.draft.number);
    for (Reader *one : {&ben, &carol, &erin})
        CHECK_EQ(one->members(address), std::string("alice ben carol erin"));

    // The next one does not go out before the one after it is there.
    next();
    fake::readAndLook(ben, kNow);
    next();
    fake::readAndLook(ben, kNow);
    CHECK_EQ(keysOf(ben, group),
             std::string("erin:acknowledged erin:acknowledged erin:cancelled erin:queued"));
    world.others();
    CHECK_EQ(fake::newestState(erin, address).number, group.draft.number);

    // A key that is made and waits for the node.
    next();
    fake::readAndLook(ben, kNow);
    const auto key = lettersOf(ben, group, What::Key).back().id;
    fake::makeReady(ben, kNow);
    CHECK_EQ(jobFor(ben, key).state, std::string("ready"));
    CHECK(!waitsForNode(ben, jobFor(ben, key).id));
    next();
    scanned(ben, kNow);
    deliver(ben, kNow);
    CHECK(!waitsForNode(ben, jobFor(ben, key).id));
    tick(ben, kNow);
    CHECK_EQ(letterState(ben, key), std::string("cancelled"));
}

// erin is put out while the key waits for her public key: it never goes.
TEST(groups_letting_gone) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    auto &group = world.group;
    world.invitesErin();
    world.acceptReachesBen();
    scanned(ben, kNow);
    fake::damage(ben, "DELETE FROM public_keys WHERE address='" + person("erin").address + "'");
    tick(ben, kNow);
    for (int i = 0; i < 5; ++i)
        deliver(ben, kNow);
    const auto key = lettersOf(ben, group, What::Key).at(0).id;
    CHECK_EQ(letterState(ben, key), std::string("awaiting_pubkey"));
    ben.get(group.say("alice", fake::said(Cmd::Remove, "erin"), kNow + 1), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(letterState(ben, key), std::string("cancelled"));
    ben.get(bmc::Wire::encodePubkey(person("erin"), kNow + 28 * kDay), kNow);
    scanned(ben, kNow);
    for (int i = 0; i < 5; ++i)
        deliver(ben, kNow);
    CHECK(jobsOf(ben, key).empty());
    CHECK_EQ(objectsFor(ben, "erin"), 0);
    CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled"));
}

// The accept comes while ben's program has not caught up: nothing is done, and erin, who has
// answered, is not shown as invited any more. Then the add and the key.
TEST(groups_letting_offline) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    world.invitesErin();
    CHECK_EQ(invitedOf(ben, group).size(), size_t(1));
    world.acceptReachesBen();
    scanned(ben, kNow);
    ben.client->groups().tick(ben.client->cache(), *ben.mailbox, *ben.vault, kNow, false);
    CHECK_EQ(addsOf(ben, group), std::string());
    CHECK_EQ(keysOf(ben, group), std::string());
    CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
    CHECK(invitedOf(ben, group).empty());
    tick(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued"));
    CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
}

// The key comes before its state, and before erin's node has anything of the group: it waits, and
// opens the state when that comes. With 20 others in between it is gone, and nothing breaks.
TEST(groups_key_early) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"carol"});
    const auto state = group.state(kCreated + kHour);
    const auto opens = stateKey(group, state);
    const auto address = group.address();
    const auto key = [&] { return keyOf("ben", "erin", group, opens.state, opens.key); };
    const auto open = [&](Reader &erin) {
        const auto &shown = openGroup(erin, address);
        CHECK(shown.state);
        CHECK(shown.receives);
        CHECK_EQ(erin.members(address), std::string("alice ben carol"));
        CHECK_EQ(waiting(erin), std::string("0"));
    };
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "ben", group, 1);
        erin.get(key(), kNow);
        erin.get(key(), kNow); // the same once more makes no second row
        erin.readAll(kNow);
        CHECK_EQ(waiting(erin), std::string("1"));
        CHECK(!openGroup(erin, address).state);
        erin.get(state, kNow);
        erin.readAll(kNow);
        open(erin);
    }
    // In one reading, in either order.
    for (const bool keyFirst : {true, false}) {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "ben", group, 1);
        erin.get(keyFirst ? key() : state, kNow);
        erin.get(keyFirst ? state : key(), kNow);
        erin.readAll(kNow);
        open(erin);
    }
    // 20 wait for each group, and the oldest goes.
    for (const int others : {19, 20}) {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "ben", group, 1);
        const HandmadeGroup other("alice", "Other", Kind::Private, kCreated);
        joinedBy(erin, "alice", other, 2);
        erin.get(keyOf("alice", "erin", other, bmc::Bytes(32, 99), opens.key), kNow);
        erin.get(key(), kNow);
        for (int i = 0; i < others; ++i)
            erin.get(keyOf("ben", "erin", group, bmc::Bytes(32, uint8_t(i)), opens.key), kNow);
        erin.readAll(kNow);
        CHECK_EQ(waiting(erin), std::string("21")); // 20 of one group and 1 of the other
        erin.get(state, kNow);
        erin.readAll(kNow);
        if (others == 19) {
            CHECK(openGroup(erin, address).state);
            CHECK_EQ(waiting(erin), std::string("20"));
        } else {
            CHECK(!openGroup(erin, address).state);
            CHECK_EQ(waiting(erin), std::string("21"));
        }
    }
}

// From a member who is no admin: the state stays closed, and the invitation says NoRight. With
// another key, for a state that is open, for an unknown group, to another identity and from one who
// was an admin of an earlier state: nothing, and none of them waits when the state is here. The
// owner's opens it. An invitation that says NoRight is one that is joined in all else.
TEST(groups_key_wrong) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"carol"});
    const auto state = group.state(kCreated + kHour);
    const auto opens = stateKey(group, state);
    const auto address = group.address();
    bmc::Secret wrong(32);
    std::memset(wrong.data(), 7, wrong.size());
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "carol", group, 1);
        joinedBy(erin, "ben", group, 2);
        joinedBy(erin, "dave", group, 3);
        erin.get(state, kCreated + kHour);
        erin.readAll(kNow);
        const auto closed = [&] {
            CHECK(!openGroup(erin, address).state);
            CHECK_EQ(waiting(erin), std::string("0"));
        };
        erin.get(keyOf("carol", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        closed();
        CHECK(invitationOf(erin, "carol") == GroupInvitation::State::NoRight);
        CHECK(invitationOf(erin, "ben") == GroupInvitation::State::Joined);
        CHECK(invitationOf(erin, "dave") == GroupInvitation::State::Joined);
        erin.get(keyOf("ben", "erin", group, opens.state, wrong), kNow);
        erin.get(keyOf("ben", "erin", group, opens.state, opens.key,
                       HandmadeGroup("alice", "Nowhere", Kind::Private, kCreated).address()),
                 kNow);
        erin.readAll(kNow);
        closed();
        CHECK(invitationOf(erin, "ben") == GroupInvitation::State::Joined);
        {
            const Added second(erin, "erin2");
            erin.get(keyOf("ben", "erin2", group, opens.state, opens.key), kNow);
            erin.get(keyOf("ben", "erin2", group, bmc::Bytes(32, 5), opens.key), kNow);
            erin.readAll(kNow);
            closed();
        }
        erin.get(keyOf("alice", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        CHECK(openGroup(erin, address).receives);
        CHECK_EQ(erin.members(address), std::string("alice ben carol"));
        CHECK(invitationOf(erin, "carol") == GroupInvitation::State::NoRight);
        CHECK(invitationOf(erin, "ben") == GroupInvitation::State::Joined);
        // dave has sent nothing: the list that is here now says it.
        CHECK(invitationOf(erin, "dave") == GroupInvitation::State::NoRight);
        erin.get(keyOf("ben", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        CHECK_EQ(waiting(erin), std::string("0"));
        CHECK(openGroup(erin, address).receives);
    }
    // A state in which ben is no admin any more.
    {
        group.draft.list.admins.clear();
        const auto next = group.state(kCreated + 2 * kHour);
        const auto opensNext = stateKey(group, next);
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "ben", group, 1);
        erin.get(next, kCreated + 2 * kHour);
        erin.readAll(kNow);
        erin.get(keyOf("ben", "erin", group, opensNext.state, opensNext.key), kNow);
        erin.readAll(kNow);
        CHECK(!openGroup(erin, address).state);
        CHECK_EQ(waiting(erin), std::string("0"));
        CHECK(invitationOf(erin, "ben") == GroupInvitation::State::NoRight);
    }
    // While one says NoRight the other identity cannot join, and declined it takes its answer back.
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "carol", group, 1);
        erin.get(state, kCreated + kHour);
        erin.get(keyOf("carol", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        CHECK(invitationOf(erin, "carol") == GroupInvitation::State::NoRight);
        const Added second(erin, "erin2");
        erin.get(sent("alice", "erin2", written(group, 9)), kNow);
        erin.readAll(kNow);
        const auto invitations = invitationsOf(erin);
        const auto other = std::find_if(invitations.begin(), invitations.end(),
                                        [&](const auto &one) { return one.me == second.address; });
        CHECK(other != invitations.end());
        CHECK_EQ(refused([&] { joins(erin, *other); }), Code::State);
        const auto accept = lettersOf(erin, group, What::Accept).at(0).id;
        for (const auto &invitation : invitationsOf(erin))
            if (invitation.state == GroupInvitation::State::NoRight)
                declines(erin, invitation);
        CHECK_EQ(invitationsOf(erin).size(), size_t(1));
        CHECK_EQ(letterState(erin, accept), std::string("cancelled"));
        joins(erin, *other);
    }
    // Declined, it stays gone whatever comes from that inviter.
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "carol", group, 1);
        erin.get(state, kCreated + kHour);
        erin.readAll(kNow);
        declines(erin, invitationsOf(erin).at(0));
        erin.get(keyOf("carol", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        CHECK(invitationsOf(erin).empty());
    }
    // Once erin is on the list it is over, as any that is joined.
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "carol", group, 1);
        erin.get(state, kCreated + kHour);
        erin.get(keyOf("carol", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        const int64_t row = invitationsOf(erin).at(0).row;
        group.letIn("erin", kDayMade + 1);
        erin.get(group.state(kNow), kNow);
        erin.readAll(kNow);
        tick(erin, kNow);
        over(erin, row);
    }
}

// The key of a state that a newer closed one has followed: nothing. One that waits for a state
// which comes behind a newer one opens that one, with its chan.
TEST(groups_key_older) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"carol"});
    const auto address = group.address();
    const auto first = group.state(kCreated + kHour);
    const auto opens = stateKey(group, first);
    const auto chan = group.chanAddress();
    const auto early = group.say("carol", fake::chat("early"), kCreated + kHour + 60);
    group.nextChan();
    const auto second = group.state(kCreated + 2 * kHour);
    {
        Reader erin(bmc::test::tempDir(), "erin");
        joinedBy(erin, "ben", group, 1);
        erin.get(first, kCreated + kHour);
        erin.get(second, kCreated + 2 * kHour);
        erin.readAll(kNow);
        erin.get(keyOf("ben", "erin", group, opens.state, opens.key), kNow);
        erin.readAll(kNow);
        CHECK(!openGroup(erin, address).state);
        CHECK_EQ(waiting(erin), std::string("0"));
    }
    Reader erin(bmc::test::tempDir(), "erin");
    joinedBy(erin, "ben", group, 1);
    erin.get(early, kNow);
    erin.get(keyOf("ben", "erin", group, opens.state, opens.key), kNow);
    erin.readAll(kNow);
    erin.get(second, kCreated + 2 * kHour);
    erin.readAll(kNow);
    CHECK_EQ(waiting(erin), std::string("1"));
    erin.get(first, kCreated + kHour);
    erin.readAll(kNow);
    CHECK_EQ(waiting(erin), std::string("0"));
    CHECK_EQ(fake::newestState(erin, address).number, int64_t(2));
    CHECK(!openGroup(erin, address).receives);
    bool found = false;
    for (const auto &one : bmc::GroupStore(*erin.mailbox).chans(address))
        found = found || one.address == chan;
    CHECK(found);
    CHECK_EQ(fake::shown(erin, address), fake::list({"carol early"}));
}

// Stopped after every step of either program: one add, one key, and erin is in.
TEST(groups_letting_stopped) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben, &erin = world.erin;
    const auto &group = world.group;
    const auto address = group.address();
    world.invitesErin();
    world.acceptReachesBen();
    const auto stop = [](Reader &reader, const std::string &at, auto step) {
        fake::damage(reader, "CREATE TRIGGER stop_here " + at +
                                 " BEGIN SELECT RAISE(ABORT,'stopped'); END");
        CHECK_THROWS(step());
        fake::damage(reader, "DROP TRIGGER stop_here");
        reader.restart();
    };
    stop(ben, "BEFORE UPDATE ON group_invited", [&] { scanned(ben, kNow); });
    CHECK_EQ(stagesOf(ben, "erin"), std::string("0"));
    scanned(ben, kNow);
    ben.restart();
    CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
    for (const std::string at : {"BEFORE INSERT ON group_outbox", "BEFORE UPDATE ON group_invited",
                                 "BEFORE INSERT ON group_letters"}) {
        stop(ben, at, [&] { tick(ben, kNow); });
        CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
        CHECK_EQ(addsOf(ben, group), std::string());
        CHECK_EQ(keysOf(ben, group), std::string());
    }
    tick(ben, kNow);
    ben.restart();
    tick(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued"));

    erin.readAll(kNow); // she has the state, closed
    CHECK(!openGroup(erin, address).state);
    given(ben, lettersOf(ben, group, What::Key).at(0).id, kNow);
    pass({&ben, &erin}, kNow);
    for (const std::string at :
         {"BEFORE INSERT ON group_waiting_keys", "BEFORE DELETE ON group_waiting_keys",
          "BEFORE UPDATE ON group_states", "BEFORE INSERT ON group_chans"}) {
        stop(erin, at, [&] { scanned(erin, kNow); });
        CHECK_EQ(waiting(erin), std::string("0"));
        CHECK(!openGroup(erin, address).state);
    }
    scanned(erin, kNow);
    CHECK(openGroup(erin, address).receives);
    for (int round = 0; round < 5; ++round) {
        world.others();
        ben.restart();
        erin.restart();
    }
    world.others();
    CHECK_EQ(erin.members(address), std::string("alice ben carol erin"));
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged"));
}

// ben's program is off from day 3 to day 40 after the invites, and erin has answered in between.
// Its first look has not caught up: the rows stay, and erin's accept, which the scan has still to
// read, finds its own. An answer of that age lets nobody in. Then what nobody has answered goes.
TEST(groups_letting_late) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    for (const char *name : {"erin", "frank"}) {
        knows(ben, name);
        invite(ben, group, name);
    }
    const auto accept =
        acceptOf("erin", "ben", group, tokenOf(ben, group, "erin"), kNow + 8 * kDay);
    const int64_t back = kNow + 40 * kDay;
    ben.restart();
    ben.client->groups().tick(ben.client->cache(), *ben.mailbox, *ben.vault, back, false);
    CHECK_EQ(stagesOf(ben, "erin"), std::string("0"));
    CHECK_EQ(stagesOf(ben, "frank"), std::string("0"));
    ben.get(accept, kNow + 4 * kDay);
    scanned(ben, back);
    CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
    tick(ben, back);
    CHECK_EQ(addsOf(ben, group), std::string());
    CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    CHECK_EQ(stagesOf(ben, "frank"), std::string());
}

// alice's program runs her group, and what it has of it is old by the time erin answers: nothing is
// said, and the accept stays while the group is silent. A second less, and erin is let in; the key
// does not go once the state is that old.
TEST(groups_letting_silent) {
    const EasyWork easy;
    const int64_t end = kCreated + kHour + 28 * kDay; // of the first state
    for (const bool silent : {false, true}) {
        auto group = friendsOfAlice();
        fake::admit(group, {"carol"});
        group.draft.list.history = true;
        Reader alice(bmc::test::tempDir(), "alice");
        alice.takeLetters();
        join(alice, group);
        knows(alice, "erin");
        invite(alice, group, "erin");
        alice.get(acceptOf("erin", "alice", group, tokenOf(alice, group, "erin")), kNow);
        const int64_t now = silent ? end : end - 1;
        scanned(alice, now);
        tick(alice, now);
        if (!silent) {
            CHECK_EQ(addsOf(alice, group), std::string("erin"));
            CHECK_EQ(keysOf(alice, group), std::string("erin:queued"));
            const auto key = lettersOf(alice, group, What::Key).at(0).id;
            fake::makeReady(alice, now);
            deliver(alice, end);
            CHECK(!waitsForNode(alice, jobFor(alice, key).id));
            deliver(alice, now);
            CHECK(waitsForNode(alice, jobFor(alice, key).id));
            alice.restart();
            tick(alice, end);
            CHECK_EQ(letterState(alice, key), std::string("cancelled"));
            continue;
        }
        CHECK_EQ(addsOf(alice, group), std::string());
        CHECK_EQ(stagesOf(alice, "erin"), std::string("1"));
        alice.restart();
        tick(alice, kNow + 27 * kDay);
        CHECK_EQ(addsOf(alice, group), std::string());
        CHECK_EQ(stagesOf(alice, "erin"), std::string("1"));
        group.draft.rev = 20; // above what alice's program may have made
        alice.get(group.state(kNow + 27 * kDay), kNow + 27 * kDay);
        scanned(alice, kNow + 27 * kDay);
        tick(alice, kNow + 27 * kDay);
        CHECK_EQ(addsOf(alice, group), std::string("erin"));
    }
    // Neither a closed group nor one that a server runs is ever silent here, however old its state
    // is: what was accepted is refused in the first and said in the second.
    for (const bool closed : {true, false}) {
        auto group = friendsOfAlice();
        fake::admit(group, {"carol"});
        if (!closed)
            group.draft.server = bmc::Bytes(8, 1);
        Reader alice(bmc::test::tempDir(), "alice");
        alice.takeLetters();
        join(alice, group);
        knows(alice, "erin");
        invite(alice, group, "erin");
        if (closed) {
            group.draft.closed = true;
            alice.get(group.state(kCreated + kHour), kNow);
        }
        alice.get(acceptOf("erin", "alice", group, tokenOf(alice, group, "erin")), kNow);
        scanned(alice, end);
        tick(alice, end);
        CHECK_EQ(addsOf(alice, group), closed ? std::string() : std::string("erin"));
        CHECK_EQ(stagesOf(alice, "erin"), std::string("2"));
    }
    // ben's program does not run the group and so is never silent: what erin has answered is done,
    // also when the state is on no node any more. No key goes out for that state.
    Letting world;
    world.invitesErin();
    world.acceptReachesBen();
    scanned(world.ben, end);
    tick(world.ben, end);
    CHECK_EQ(addsOf(world.ben, world.group), std::string("erin"));
    CHECK_EQ(keysOf(world.ben, world.group), std::string());
}
// A private group takes no more than 200 members: nothing is tried in a full one, and the accept
// stays. When somebody leaves, erin is let in; when 28 days are over, the token is used up.
TEST(groups_letting_full) {
    const EasyWork easy;
    for (const bool room : {true, false}) {
        Letting world(Kind::Private, true, 50, 197);
        Reader &ben = world.ben;
        const auto &group = world.group;
        world.invitesErin();
        world.erinJoins();
        CHECK_EQ(addsOf(ben, group), std::string());
        CHECK_EQ(keysOf(ben, group), std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
        if (room) {
            auto remove = fake::said(Cmd::Remove);
            remove.address = fake::newcomer(0).address;
            fake::say(ben, group, std::move(remove), kNow * 1000);
            world.others();
            CHECK_EQ(addsOf(ben, group), std::string("erin"));
            CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
            continue;
        }
        ben.restart();
        tick(ben, kNow + 28 * kDay - 1);
        CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
        ben.restart();
        tick(ben, kNow + 28 * kDay);
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
        CHECK_EQ(addsOf(ben, group), std::string());
    }
}
// A key that was ended has not reached erin, so a new one is written when she is let in again. One
// that has run out was tried often enough, and no other follows it.
TEST(groups_letting_again) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    world.invitesErin();
    world.acceptReachesBen();
    scanned(ben, kNow);
    tick(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:queued"));
    fake::say(ben, group, fake::said(Cmd::Remove, "erin"), kNow * 1000);
    tick(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled"));
    fake::say(ben, group, fake::said(Cmd::Add, "erin"), kNow * 1000);
    tick(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled erin:queued"));

    fake::damage(ben, "UPDATE group_letters SET state='expired' WHERE id='" +
                          lettersOf(ben, group, What::Key).at(1).id + "'");
    ben.restart();
    tick(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled erin:expired"));
}
// What is refused, also when say() would let it pass or leave it to wait for the owner. ben may let
// one in a day, and has let dave in.
TEST(groups_letting_over) {
    const EasyWork easy;
    Letting world(Kind::Private, true, 1);
    Reader &ben = world.ben;
    auto &group = world.group;
    const auto heard = [&](const std::string &from, bmc::group::Message message, int64_t time) {
        ben.get(group.say(from, std::move(message), time), kNow);
    };
    fake::say(ben, group, fake::said(Cmd::Add, "dave"), kNow * 1000);
    heard("carol", fake::said(Cmd::Leave), kNow);
    fake::readAndLook(ben, kNow);
    std::map<std::string, bmc::Bytes> tokens;
    for (const char *name : {"erin", "frank", "carol", "grace"}) {
        knows(ben, name);
        invite(ben, group, name);
        tokens[name] = tokenOf(ben, group, name);
    }
    const auto accepts = [&](const std::string &name) {
        ben.get(acceptOf(name, "ben", group, tokens.at(name)), kNow);
        fake::readAndLook(ben, kNow);
        CHECK_EQ(stagesOf(ben, name), std::string("2"));
    };
    // frank's `add` waits for the owner. alice lets frank in herself: it is not ben's word that
    // did, so it is not ben who gives the key.
    accepts("frank");
    CHECK_EQ(addsOf(ben, group), std::string("dave frank"));
    heard("alice", fake::said(Cmd::Add, "frank"), kNow + 1);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(ben.members(group.address()), std::string("alice ben dave frank"));
    CHECK_EQ(keysFor(ben, group, "frank"), 0);
    // carol left in the second in which ben invited, and erin is banned since: neither `add` is
    // said, though both would only wait.
    accepts("carol");
    heard("alice", fake::said(Cmd::Ban, "erin"), kNow + 2);
    accepts("erin");
    CHECK_EQ(addsOf(ben, group), std::string("dave frank"));
    // alice has put ben out. The newest state has him as an admin still, and the list does not.
    heard("alice", fake::said(Cmd::Remove, "ben"), kNow + 3);
    accepts("grace");
    CHECK_EQ(addsOf(ben, group), std::string("dave frank"));
}
// A key that waits ends with a state that closes the group, and with one that ben cannot open.
TEST(groups_letting_ended) {
    const EasyWork easy;
    for (const bool closes : {true, false}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        world.invitesErin();
        world.acceptReachesBen();
        scanned(ben, kNow);
        tick(ben, kNow);
        // ben hears his own `add` from the chan, so it is in his book whatever comes of his outbox.
        fake::handOut(ben, kNow);
        for (const auto &object : spooled(ben))
            ben.get(object, kNow);
        fake::readAndLook(ben, kNow);
        CHECK_EQ(keysFor(ben, group, "erin"), 1);
        if (closes) {
            group.draft.closed = true;
        } else {
            group.putOut("ben");
            group.nextChan();
        }
        ben.get(group.state(kNow), kNow);
        fake::readAndLook(ben, kNow);
        CHECK_EQ(openGroup(ben, group.address()).receives, closes);
        CHECK_EQ(keysOf(ben, group), std::string("erin:cancelled"));
    }
}
// A state that has taken ben's `add` in still leaves it ben's word: whom such a state lacks and the
// list has, gets the key of it from him.
TEST(groups_letting_done) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    auto &group = world.group;
    world.invitesErin();
    world.erinJoins();
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged"));
    for (const auto &seen : openGroup(ben, group.address()).book.statements)
        if (seen.statement.address == person("erin").address)
            group.draft.list.applied = {seen.statement.tag};
    CHECK_EQ(group.draft.list.applied.size(), size_t(1));
    group.nextChan();
    ben.get(group.state(kNow + 1), kNow);
    ben.get(group.say("alice", fake::said(Cmd::Add, "erin"), kNow + 2), kNow);
    fake::readAndLook(ben, kNow);
    CHECK_EQ(keysOf(ben, group), std::string("erin:acknowledged erin:queued"));
}

// alice has put erin out before ben invited her, and no state has that yet: ben's `add` would not
// let her in. The accept stays, and she gets in when the state has come.
TEST(groups_letting_waits) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    auto &group = world.group;
    ben.get(group.say("alice", fake::said(Cmd::Remove, "erin"), kNow - 10), kNow);
    world.invitesErin();
    world.erinJoins();
    CHECK_EQ(addsOf(ben, group), std::string());
    CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
    ben.get(group.state(kNow), kNow);
    world.others();
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    CHECK_EQ(ben.members(group.address()), std::string("alice ben carol erin"));
}
// The newest state is closed to ben, so he does not know the list: the accept stays. With a state
// that he opens again erin is let in; after 28 days the token is used up.
TEST(groups_letting_unreadable) {
    const EasyWork easy;
    for (const bool again : {true, false}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        world.invitesErin();
        world.acceptReachesBen();
        auto &entry = group.draft.list.members[person("ben").address];
        const auto key = entry.key;
        entry.key.clear(); // no wrap for him
        group.nextChan();
        ben.get(group.state(kNow), kNow);
        fake::readAndLook(ben, kNow);
        CHECK(!openGroup(ben, group.address()).receives);
        CHECK_EQ(addsOf(ben, group), std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
        if (again) {
            group.draft.list.members[person("ben").address].key = key;
            ben.get(group.state(kNow + 1), kNow);
            fake::readAndLook(ben, kNow);
            CHECK_EQ(addsOf(ben, group), std::string("erin"));
            CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
            continue;
        }
        ben.restart();
        tick(ben, kNow + 28 * kDay);
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
        CHECK_EQ(addsOf(ben, group), std::string());
    }
}
// erin was let in and has left, between the invite and ben's look: what counts is whether she left
// before she accepted it or since.
TEST(groups_letting_left) {
    const EasyWork easy;
    for (const bool acceptFirst : {false, true}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        world.invitesErin(); // at kNow
        const int64_t written = acceptFirst ? kNow + 10 : kNow + 30;
        ben.get(acceptOf("erin", "ben", group, tokenOf(ben, group, "erin"), written + 4 * kDay),
                written);
        ben.get(group.say("alice", fake::said(Cmd::Add, "erin"), kNow + 20), kNow + 20);
        ben.get(group.say("erin", fake::said(Cmd::Leave), kNow + 25), kNow + 25);
        fake::readAndLook(ben, kNow + 40);
        CHECK_EQ(addsOf(ben, group), acceptFirst ? std::string() : std::string("erin"));
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    }
}
// alice let erin in and put her out again, and ben has never got the `add`: the removal after the
// invite ends it, also once a state has taken it in.
TEST(groups_letting_never_seen) {
    const EasyWork easy;
    for (const bool taken : {false, true}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        world.invitesErin();
        world.acceptReachesBen();
        ben.get(group.say("alice", fake::said(Cmd::Remove, "erin"), kNow + 20), kNow + 20);
        if (taken)
            ben.get(group.state(kNow + 30), kNow + 30);
        fake::readAndLook(ben, kNow + 40);
        CHECK_EQ(addsOf(ben, group), std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    }
}
// A ban after the invite that has been lifted since: whoever lifts it can invite again. A ban that
// was lifted before the invite was written does not stand against it.
TEST(groups_letting_unbanned) {
    const EasyWork easy;
    for (const bool before : {false, true}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        const int64_t at = before ? kNow - 20 : kNow + 10;
        if (!before)
            world.invitesErin();
        ben.get(group.say("alice", fake::said(Cmd::Ban, "erin"), at), at);
        ben.get(group.say("alice", fake::said(Cmd::Unban, "erin"), at + 10), at + 10);
        fake::readAndLook(ben, kNow + 30);
        if (before)
            world.invitesErin();
        world.acceptReachesBen();
        // A state takes both in.
        for (const auto &seen : openGroup(ben, group.address()).book.statements)
            if (seen.statement.address == person("erin").address)
                group.draft.list.applied.push_back(seen.statement.tag);
        CHECK_EQ(group.draft.list.applied.size(), size_t(2));
        ben.get(group.state(kNow + 30), kNow + 30);
        fake::readAndLook(ben, kNow + 40);
        CHECK_EQ(addsOf(ben, group), before ? std::string("erin") : std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    }
}
// 25 answers at once: ten `add`s in a look, and the next tick goes on.
TEST(groups_letting_many) {
    const EasyWork easy;
    Letting world;
    Reader &ben = world.ben;
    const auto &group = world.group;
    std::vector<std::string> guests;
    for (int i = 0; i < 25; ++i) {
        guests.push_back("guest" + std::to_string(i));
        knows(ben, guests.back());
        invite(ben, group, guests.back());
    }
    for (const auto &guest : guests)
        ben.get(acceptOf(guest, "ben", group, tokenOf(ben, group, guest)), kNow);
    scanned(ben, kNow);
    const auto adds = [&] {
        int count = 0;
        for (const auto &row : fake::rowsOf(ben, group.address()))
            count += row.cmd == Cmd::Add;
        return count;
    };
    for (const int after : {10, 20, 25, 25}) {
        tick(ben, kNow);
        CHECK_EQ(adds(), after);
    }
}
// erin was a member and was put out, and cannot open what came since. Who is an admin now is in no
// list that she can read, so the old one does not say that carol may not let her in.
TEST(groups_letting_new_admin) {
    const EasyWork easy;
    auto group = friendsOfAlice();
    fake::admit(group, {"carol", "erin"});
    Reader erin(bmc::test::tempDir(), "erin");
    erin.takeLetters();
    erin.get(group.state(kCreated + kHour), kCreated + kHour);
    CHECK(fake::opensAt(erin, group, kNow));
    group.putOut("erin");
    group.nextChan();
    group.draft.list.admins = {person("ben").address, person("carol").address};
    erin.get(group.state(kCreated + 2 * kHour), kCreated + 2 * kHour);
    erin.readAll(kNow);
    CHECK(!openGroup(erin, group.address()).receives);
    erin.get(sent("carol", "erin", written(group, 1)), kNow);
    scanned(erin, kNow);
    joins(erin, invitationsOf(erin).at(0));
    CHECK(invitationOf(erin, "carol") == GroupInvitation::State::Joined);
}
// alice's removal of erin is older than the invite; after it she is let in again, and an undo puts
// her out: that she went out since, only the states tell. Also when the admin who let her in, here
// carol, is dismissed with the undo, so that the `add` counts no more, and when erin had left
// where alice had removed her.
TEST(groups_letting_undone) {
    const EasyWork easy;
    for (const std::string adder : {"alice", "carol"})
        for (const Cmd went : {Cmd::Remove, Cmd::Leave}) {
            Letting world;
            Reader &ben = world.ben;
            auto &group = world.group;
            const auto heard = [&](const bmc::Bytes &object, int64_t at) {
                ben.get(object, at);
                fake::readAndLook(ben, at);
            };
            // The next state takes in what was said about erin.
            const auto taken = [&] {
                group.draft.list.applied.clear();
                for (const auto &seen : openGroup(ben, group.address()).book.statements)
                    if (seen.statement.address == person("erin").address)
                        group.draft.list.applied.push_back(seen.statement.tag);
            };
            group.draft.list.admins = {person("ben").address, person("carol").address};
            group.letIn("erin", kDayMade); // she was a member once
            heard(group.state(kNow - 30), kNow - 30);
            heard(went == Cmd::Leave
                      ? group.say("erin", fake::said(Cmd::Leave), kNow - 20)
                      : group.say("alice", fake::said(Cmd::Remove, "erin"), kNow - 20),
                  kNow - 20);
            taken();
            group.putOut("erin");
            group.nextChan();
            heard(group.state(kNow - 10), kNow - 10);
            world.invitesErin(); // at kNow
            heard(group.say(adder, fake::said(Cmd::Add, "erin"), kNow + 10), kNow + 10);
            taken();
            group.letIn("erin", kDayMade);
            heard(group.state(kNow + 20), kNow + 20);
            group.putOut("erin"); // the undo
            if (adder == "carol")
                group.draft.list.admins = {person("ben").address};
            group.nextChan();
            heard(group.state(kNow + 30), kNow + 30);
            CHECK_EQ(ben.members(group.address()), std::string("alice ben carol"));
            world.acceptReachesBen();
            fake::readAndLook(ben, kNow + 40);
            CHECK_EQ(addsOf(ben, group), std::string());
            CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
        }
}
// alice lets erin in herself while ben's invite waits, and erin answers it all the same. While
// ben's list has her, her answer waits. When a `leave` of hers from before she answered comes to
// him, he lets her in again, once. A `leave` from after her answer ends it.
TEST(groups_letting_already_in) {
    const EasyWork easy;
    for (const bool leftFirst : {true, false}) {
        Letting world;
        Reader &alice = world.alice, &ben = world.ben;
        auto &group = world.group;
        const auto address = group.address();
        const auto toAll = [&](const bmc::Bytes &object, int64_t at) {
            for (Reader *one : {&world.alice, &world.ben, &world.carol, &world.erin})
                one->get(object, at);
        };
        world.invitesErin(); // at kNow
        toAll(group.say("alice", fake::said(Cmd::Add, "erin"), kNow + 10), kNow + 10);
        world.all(kNow + 10);
        CHECK_EQ(ben.members(address), std::string("alice ben carol erin"));
        const int64_t answered = kNow + 30, left = kNow + (leftFirst ? 20 : 40);
        ben.get(acceptOf("erin", "ben", group, tokenOf(ben, group, "erin"), answered + 4 * kDay),
                answered);
        fake::readAndLook(ben, kNow + 50);
        CHECK_EQ(addsOf(ben, group), std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("1"));
        toAll(group.say("erin", fake::said(Cmd::Leave), left), kNow + 60);
        fake::readAndLook(ben, kNow + 60);
        CHECK_EQ(addsOf(ben, group), leftFirst ? std::string("erin") : std::string());
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
        world.all(kNow + kHour);
        world.all(kNow + 2 * kDay); // alice's next state comes a day after what is new to it
        CHECK_EQ(addsOf(ben, group), leftFirst ? std::string("erin") : std::string());
        CHECK_EQ(fake::newestState(alice, address).list.members.count(person("erin").address),
                 size_t(leftFirst));
    }
}
// ben allows erin's request, and she answers his invite as well: he has said his `add` about her
// since he invited her and says no other, whatever has become of that one. An `add` from before the
// invite is another matter.
TEST(groups_letting_twice) {
    const EasyWork easy;
    // The answer is read at once; after alice has undone him, with a state that her clock, which is
    // behind, dates before his `add` (both when this program said it and when another one of his
    // did); and after the `add` has failed, ben being no admin for a moment.
    enum class Then { Nothing, Undone, Other, Failed };
    for (const Then then : {Then::Nothing, Then::Undone, Then::Other, Then::Failed}) {
        Letting world;
        Reader &ben = world.ben;
        auto &group = world.group;
        const auto address = group.address();
        const auto heard = [&](const bmc::Bytes &object, int64_t at) {
            ben.get(object, at);
            fake::readAndLook(ben, at);
        };
        group.draft.requests = true;
        heard(group.state(kNow - 10), kNow - 10);
        world.invitesErin(); // at kNow
        if (then == Then::Other) {
            heard(group.say("ben", fake::said(Cmd::Add, "erin"), kNow + 20), kNow + 20);
        } else {
            auto asks = fake::said(Cmd::Asks, "erin");
            asks.words = "Let me in";
            asks.until = kNow + 7 * kDay;
            heard(group.say("alice", std::move(asks), kNow + 10), kNow + 10);
            ben.client->groups().allow(ben.client->cache(), *ben.mailbox, *ben.vault, address,
                                       person("erin").address, (kNow + 20) * 1000);
            CHECK_EQ(addsOf(ben, group), std::string("erin"));
        }
        if (then == Then::Undone || then == Then::Other) {
            for (const auto &seen : openGroup(ben, address).book.statements)
                group.draft.list.applied.push_back(seen.statement.tag);
            heard(group.state(kNow + 15), kNow + 25);
            CHECK_EQ(ben.members(address), std::string("alice ben carol"));
        }
        if (then == Then::Failed) {
            group.draft.list.admins.clear();
            heard(group.state(kNow + 25), kNow + 25);
            CHECK(fake::outbox(ben, address).find("add failed gone") != std::string::npos);
            group.draft.list.admins = {person("ben").address};
            heard(group.state(kNow + 30), kNow + 30);
        }
        world.acceptReachesBen();
        fake::readAndLook(ben, kNow + 40);
        CHECK_EQ(addsOf(ben, group), then == Then::Other ? std::string() : std::string("erin"));
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
    }
    // Two invites of his, both answered before he looks, while he may let nobody in without the
    // owner: his `add` waits, and there is one.
    {
        Letting world(Kind::Private, true, 0);
        Reader &ben = world.ben;
        const auto &group = world.group;
        knows(ben, "erin");
        invite(ben, group, "erin");
        invite(ben, group, "erin");
        for (const auto &row : bmc::GroupStore(*ben.mailbox).invited(group.address()))
            ben.get(acceptOf("erin", "ben", group, row.token), kNow);
        fake::readAndLook(ben, kNow);
        CHECK_EQ(addsOf(ben, group), std::string("erin"));
        CHECK_EQ(stagesOf(ben, "erin"), std::string("2 2"));
    }
    // He had let her in and put her out again, and now invites her.
    Letting world;
    Reader &ben = world.ben;
    auto &group = world.group;
    ben.get(group.say("ben", fake::said(Cmd::Add, "erin"), kNow - 20), kNow - 20);
    ben.get(group.say("ben", fake::said(Cmd::Remove, "erin"), kNow - 10), kNow - 10);
    fake::readAndLook(ben, kNow);
    world.invitesErin();
    world.acceptReachesBen();
    fake::readAndLook(ben, kNow);
    CHECK_EQ(addsOf(ben, group), std::string("erin"));
    CHECK_EQ(stagesOf(ben, "erin"), std::string("2"));
}
