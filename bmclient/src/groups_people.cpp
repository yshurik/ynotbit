// What people tell each other about a group (docs/groups.md, "Messages"): invite, accept and key go
// from person to person, and where the program shows groups they are no mail. Those that go out are
// rows of GroupStore::Letter (group_store_people.cpp); the way in is Reading::letter(). Then what
// becomes of an invite: who is invited from here, and the invitations that have come.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_message.h>
#include <bmc/groups.h>
#include <bmc/hash.h>
#include <bmc/identity.h>
#include <bmc/mailbox.h>
#include <bmc/random.h>
#include <bmc/text.h>
#include <bmc/vault.h>
#include <string>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
// An invite can be answered for this long.
constexpr int64_t kAnswerable = 14 * kDay;
// How many invitations of people who are not in the address book wait at most.
constexpr int kStrangers = 50;

// Whether a body may be a message of a group: readMessage() takes only an object of JSON, before
// which its parser lets a byte order mark and white space stand.
bool mayBeMessage(std::string_view body) {
    if (body.starts_with("\xEF\xBB\xBF"))
        body.remove_prefix(3);
    const auto first = body.find_first_not_of(" \t\r\n");
    return first != std::string_view::npos && body[first] == '{';
}
// Whether it may end with an invite: readInvite() reads the last line that has anything on it,
// "group: {...}" (bot_trailer.h).
bool mayBeInvite(std::string_view body) {
    const auto end = body.find_last_not_of(" \t\r\n");
    if (end == std::string_view::npos)
        return false;
    const auto before = body.rfind('\n', end);
    return body.substr(before == std::string_view::npos ? 0 : before + 1).starts_with("group:");
}
// Whether the delivery of a letter is over: nothing of it goes out any more. One that has failed
// is tried again.
bool isOver(const std::string &state) {
    return state == "acknowledged" || state == "published" || state == "cancelled" ||
           state == "expired";
}
bool isBanned(const group::List &list, const std::string &person) {
    return list.banned && list.banned->count(person);
}
} // namespace

void Groups::takeLetters(bool takes) {
    takesLetters_ = takes;
}

bool Groups::Reading::letter(const DecodedEnvelope &read, const CachedObject &object,
                             const ObjectHeader &header) {
    if (!groups_.takesLetters_)
        return false;
    // A cheap look first, so that an ordinary letter costs no note.
    const Message &mail = read.message;
    const bool said = mail.subject.empty() && mayBeMessage(mail.body);
    const bool invited = mayBeInvite(mail.body);
    if (!said && !invited)
        return false;
    ReadingNote &note = groups_.note(mailbox_, now_);
    // One that ended the program once is not read again: it stays the letter that it is today. A
    // mailbox without groups has not loaded skipped_, so the setting is asked.
    if (!mailbox_.setting(std::string(kSkip) + object.hash).empty())
        return false;
    note.begin(object.hash);
    const bool message = said && group::readMessage(mail.body).has_value();
    std::optional<group::Invite> invite;
    if (!message && invited)
        invite = group::readInvite(mail.body);
    note.end();
    // A message of a group has no words of a person in it: it is always taken.
    return message || (invite && takeInvite(*invite, read, object, header));
}

bool Groups::Reading::takeInvite(const group::Invite &invite, const DecodedEnvelope &read,
                                 const CachedObject &object, const ObjectHeader &header) {
    const Message &mail = read.message;
    // Nobody could join a group at an address that is no coordinator's (open()).
    const auto tag = Wire::tagOfAddress(invite.group);
    if (!tag || tag->empty())
        return false;
    GroupStore store(mailbox_);
    const Bytes sha = hash(Digest::Sha256, view(mail.subject + "\n" + mail.body));
    // The same letter in another object, or read again: nothing changes, so what was answered does
    // not come back. With other words somebody has quoted it, and that is a letter.
    if (const auto known = store.invitationSha(mail.to, invite.group, mail.from, invite.token))
        return *known == sha;
    // 14 days after it came, or 14 days after the start of its object where that was sooner: one
    // try of a letter lives for 4 days.
    const int64_t until =
        std::min(object.received, header.expires - GroupStore::kLetterTry) + kAnswerable;
    if (until <= now_ || mail.from == mail.to || groups_.onList(invite.group, mail.to))
        return false;
    // Anybody can write, so only so many of those who are not in the address book wait. What waits
    // about a group in which the identity is on the list is done with.
    if (!store.inBook(mail.from)) {
        int waiting = 0;
        for (const auto &[me, group] : store.strangers(now_))
            waiting += !groups_.onList(group, me);
        if (waiting >= kStrangers)
            return false;
    }
    GroupStore::Invitation row;
    row.me = mail.to;
    row.group = invite.group;
    row.inviter = mail.from;
    row.token = invite.token;
    row.title = invite.title;
    row.name = invite.name;
    row.kind = invite.kind;
    row.until = until;
    row.sha = sha;
    row.subject = mail.subject;
    row.words = splitBotTrailer(mail.body)->words; // readInvite() has read the last line so
    store.addInvitation(row);
    return true;
}

bool Groups::onList(const std::string &group, const std::string &identity) const {
    const auto found = entries_.find(group);
    return found != entries_.end() && found->second.group.receives &&
           found->second.group.settled.list.members.count(identity);
}

void Groups::invite(Mailbox &mailbox, const Vault &vault, const std::string &group,
                    const std::string &person, const std::string &subject, const std::string &words,
                    int64_t nowMs) {
    const Group *shown = find(mailbox, vault, group);
    // As send() of an add: the list that counts is that of the newest state.
    if (!shown || !shown->state)
        throw Error(Code::State, "the group is not open here, or has no state yet");
    if (shown->settled.closed)
        throw Error(Code::State, "the group is closed");
    if (!shown->receives || !isBoss(*shown) || !identityOf(vault, shown->me))
        throw Error(Code::State, "only the owner and the admins invite to a group");
    if (!Wire::validAddress(person))
        throw Error(Code::Argument, "somebody is invited by their address");
    if (identityOf(vault, person))
        throw Error(Code::Argument, "an address of this vault is not invited");
    const group::List &list = shown->settled.list;
    if (list.members.count(person))
        throw Error(Code::State, "they are on the list already");
    if (isBanned(list, person))
        throw Error(Code::State, "they are banned");
    if (text::isBlank(subject) && text::isBlank(words))
        throw Error(Code::Argument, "an invite says something");
    if (subject.find_first_of("\r\n") != std::string::npos)
        throw Error(Code::Argument, "the subject of a letter is one line");
    group::Invite line;
    line.group = group;
    line.title = shown->title;
    line.name = shown->state->name;
    line.kind = list.kind;
    line.token.resize(16);
    randomBytes(line.token.data(), line.token.size());
    const std::string last = group::writeInvite(line);
    const std::string body = words.empty() ? last : words + "\n" + last;
    if (letterTextBytes(subject, body) > kMaxLetterText)
        throw Error(Code::Argument, "this does not fit into a letter");
    const int64_t now = nowMs / 1000;
    GroupStore store(mailbox);
    Mailbox::Batch batch(mailbox);
    GroupStore::Letter letter;
    letter.group = group;
    letter.from = shown->me;
    letter.to = person;
    letter.subject = subject;
    letter.body = body;
    letter.what = GroupStore::Letter::What::Invite;
    const std::string id = store.addLetter(letter, now);
    store.addInvited({group, person, line.token, now, id});
    Delivery::rereadKept(mailbox); // their key may be kept already
    batch.commit();
}

std::vector<GroupInvited> Groups::invited(Mailbox &mailbox, const Vault &vault,
                                          const std::string &group, int64_t now) {
    std::vector<GroupInvited> found;
    const Group *shown = find(mailbox, vault, group);
    if (!shown)
        return found;
    GroupStore store(mailbox);
    const group::List &list = shown->settled.list;
    std::map<std::string, size_t> places;          // of the persons in `found`
    for (const auto &row : store.invited(group)) { // the latest first
        const int64_t until = row.made + kAnswerable;
        if (until <= now || list.members.count(row.person) || isBanned(list, row.person))
            continue;
        const auto letter = store.letter(row.letter);
        const bool received = letter && letter->state == "acknowledged";
        const auto [place, fresh] = places.try_emplace(row.person, found.size());
        if (fresh)
            found.push_back({row.person, until, received});
        else
            found[place->second].received = found[place->second].received || received;
    }
    return found;
}

void Groups::uninvite(Mailbox &mailbox, const std::string &group, const std::string &person) {
    GroupStore store(mailbox);
    Mailbox::Batch batch(mailbox);
    for (const auto &row : store.invited(group))
        if (row.person == person)
            endLetter(mailbox, row.letter);
    store.removeInvited(group, person);
    batch.commit();
}

void Groups::endLetter(Mailbox &mailbox, const std::string &id) {
    const auto letter = GroupStore(mailbox).letter(id);
    if (!letter || isOver(letter->state))
        return;
    // As Delivery::cancel() does for a letter.
    for (const auto &job : mailbox.jobs())
        if (job.owner == id)
            Delivery::removeSpooled(root_, job.id);
    mailbox.cancel(id);
}

void Groups::tidyInvites(Mailbox &mailbox, GroupStore &store, const Entry &entry) {
    const group::Settled &settled = entry.group.settled;
    const group::List &list = settled.list;
    for (const auto &letter : store.letters(entry.group.address)) {
        if (isOver(letter.state))
            continue;
        using What = GroupStore::Letter::What;
        const bool invite =
            letter.what == What::Invite &&
            (settled.closed || list.members.count(letter.to) || isBanned(list, letter.to));
        const bool accept = letter.what == What::Accept && onList(entry.group.address, letter.from);
        if (invite || accept)
            endLetter(mailbox, letter.id);
    }
    for (const auto &[row, me] : store.joined(entry.group.address))
        if (onList(entry.group.address, me))
            store.endInvitation(row);
}

std::vector<GroupInvitation> Groups::invitations(Mailbox &mailbox, const Vault &vault,
                                                 int64_t /*now*/) {
    std::vector<GroupInvitation> found;
    // As in find(): neither a closed mailbox nor a locked vault leaves keys or lists in memory.
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        return found;
    }
    load(mailbox);
    GroupStore store(mailbox);
    for (auto &row : store.invitations()) {
        const bool joined = row.state == GroupStore::Invitation::State::Joined;
        // Joined and on the list: it is over, and the next look writes that down.
        if (joined && onList(row.group, row.me))
            continue;
        GroupInvitation told;
        told.row = row.row;
        told.subject = std::move(row.subject);
        told.words = std::move(row.words);
        told.group = std::move(row.group);
        told.title = std::move(row.title);
        told.name = std::move(row.name);
        told.kind = row.kind;
        told.me = std::move(row.me);
        told.inviter = std::move(row.inviter);
        told.until = row.until;
        if (joined) {
            told.state = GroupInvitation::State::Joined;
            const auto accept = store.letter(row.accept);
            told.received = accept && accept->state == "acknowledged";
        }
        found.push_back(std::move(told));
    }
    return found;
}

void Groups::join(Mailbox &mailbox, const Vault &vault, const GroupInvitation &invitation,
                  int64_t nowMs) {
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        throw Error(Code::State, "the mailbox is closed or the vault is locked");
    }
    load(mailbox);
    const int64_t now = nowMs / 1000;
    GroupStore store(mailbox);
    const auto row = store.invitation(invitation.row);
    if (!row || row->state != GroupStore::Invitation::State::Waits || onList(row->group, row->me))
        throw Error(Code::State, "this invitation does not wait any more");
    if (row->until <= now)
        throw Error(Code::State, "this invite has run out");
    if (!identityOf(vault, row->me))
        throw Error(Code::State, "the identity that was invited is not in the vault");
    checkPart(mailbox, vault, row->group, row->me);
    group::Message accept;
    accept.cmd = group::Cmd::Accept;
    accept.group = row->group;
    accept.token = row->token;
    GroupStore::Letter letter;
    letter.group = row->group;
    letter.from = row->me;
    letter.to = row->inviter;
    letter.body = group::writeMessage(accept);
    letter.what = GroupStore::Letter::What::Accept;
    Mailbox::Batch batch(mailbox);
    takePart(mailbox, row->group, row->me, now);
    const std::string id = store.addLetter(letter, now);
    store.joinInvitation(row->row, id);
    Delivery::rereadKept(mailbox); // the inviter's key may be kept already
    batch.commit();
    forget(); // memory does not have the group as it is now
}

void Groups::decline(Mailbox &mailbox, const GroupInvitation &invitation) {
    GroupStore store(mailbox);
    const auto row = store.invitation(invitation.row);
    if (!row || row->state == GroupStore::Invitation::State::Over)
        return;
    Mailbox::Batch batch(mailbox);
    if (row->state == GroupStore::Invitation::State::Joined)
        endLetter(mailbox, row->accept);
    store.endInvitation(row->row);
    batch.commit();
}
} // namespace bmc
