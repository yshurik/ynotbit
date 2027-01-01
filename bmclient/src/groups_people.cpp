// What people tell each other about a group (docs/groups.md, "Messages"): invite, accept and key go
// from person to person, and where the program shows groups they are no mail. Those that go out are
// rows of GroupStore::Letter (group_store_people.cpp); the way in is Reading::letter(). Then what
// becomes of an invite: who is invited from here, and the invitations that have come.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/groups.h>
#include <bmc/hash.h>
#include <bmc/identity.h>
#include <bmc/mailbox.h>
#include <bmc/protocol.h>
#include <bmc/random.h>
#include <bmc/text.h>
#include <bmc/vault.h>
#include <cstring>
#include <map>
#include <set>
#include <sodium.h>
#include <string>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
// How many invitations of people who are not in the address book wait at most.
constexpr int kStrangers = 50;
// How many `add`s a look says at most.
constexpr int kAddsALook = 10;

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
// How many members a group of this kind takes.
size_t roomIn(const group::List &list) {
    return list.kind == group::Kind::Private ? group::kMaxPrivateMembers : group::kMaxPublicMembers;
}
// Whether this one is the owner or an admin.
bool mayLetIn(const group::List &list, const std::string &person) {
    return person == list.owner ||
           std::find(list.admins.begin(), list.admins.end(), person) != list.admins.end();
}
Secret copyOf(const Secret &key) {
    Secret copy(key.size());
    std::memcpy(copy.data(), key.data(), key.size());
    return copy;
}
// Whom `me` has said an `add` about, and when last (seconds), whatever has become of it: the
// statements that have come back or wait to, and the rows of the outbox, also one that has failed.
std::map<std::string, int64_t> addedBy(const std::string &me, const group::Book &book,
                                       const std::vector<GroupOut> &outs) {
    std::map<std::string, int64_t> found;
    const auto note = [&found](const std::string &person, int64_t time) {
        int64_t &last = found[person];
        last = std::max(last, time);
    };
    for (const group::SeenStatement &seen : book.statements)
        if (seen.statement.act == group::Cmd::Add && seen.statement.author == me)
            note(seen.statement.address, seen.statement.time / 1000);
    for (const GroupOut &row : outs)
        if (row.cmd == group::Cmd::Add)
            note(row.person, row.time / 1000);
    return found;
}
} // namespace

void Groups::takeLetters(bool takes) {
    if (takes != takesLetters_) // what a program says about its groups goes by it
        for (auto &[address, entry] : entries_)
            entry.turn.marked = true;
    takesLetters_ = takes;
}

bool Groups::Reading::letter(const DecodedEnvelope &read, const CachedObject &object,
                             const ObjectHeader &header, const std::string &id) {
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
    std::optional<group::Message> message;
    if (said)
        message = group::readMessage(mail.body);
    std::optional<group::Invite> invite;
    if (!message && invited)
        invite = group::readInvite(mail.body);
    note.end();
    // A message of a group has no words of a person in it: it is always taken.
    if (!message)
        return invite && takeInvite(*invite, read, object, header, id);
    if (message->cmd == group::Cmd::Accept)
        takeAccept(*message, read, header);
    else if (message->cmd == group::Cmd::Key)
        takeKey(*message, read);
    else if (message->cmd == group::Cmd::Owner)
        takeOwner(*message, read, header);
    return true;
}

void Groups::Reading::takeAccept(const group::Message &message, const DecodedEnvelope &read,
                                 const ObjectHeader &header) {
    // Which identity of the vault it was sent to is not asked: the token says which invite it
    // answers, and only the one who was invited has it.
    const PublicIdentity &sender = read.sender;
    const group::PublicKeys keys{group::compressed(sender.signingKey),
                                 group::compressed(sender.encryptionKey)};
    if (GroupStore(mailbox_).acceptInvited(message.group, read.message.from, message.token, keys,
                                           header.expires))
        groups_.mark(message.group);
}

void Groups::Reading::takeKey(const group::Message &message, const DecodedEnvelope &read) {
    const auto found = groups_.entries_.find(message.group);
    if (found == groups_.entries_.end() || found->second.group.me != read.message.to)
        return;
    GroupStore store(mailbox_);
    const auto rows = store.states(message.group);
    const auto named = std::find_if(rows.begin(), rows.end(), [&](const auto &row) {
        return row.seen.version.sha256 == message.state;
    });
    // The state that it names, when it is here: one that is open needs no key, and one that has
    // given its object up to a newer state cannot be opened.
    Bytes object;
    if (named != rows.end()) {
        if (named->seen.listed)
            return;
        object = store.stateObject(named->id);
        if (object.empty())
            return;
    }
    store.addKey(message.group,
                 {read.message.from, read.message.to, message.state, copyOf(message.key)});
    // Many keys can name one state: it is read once for all that wait.
    if (named != rows.end() &&
        std::none_of(waiting_.begin(), waiting_.end(), [&](const Waiting &one) {
            return one.address == message.group && one.state.sha256 == message.state;
        }))
        stateAgain(found->second, object, named->seen.last);
}

void Groups::Reading::stateAgain(const Entry &entry, const Bytes &object, int64_t published) {
    const std::string &coordinator = entry.group.address;
    const auto read = Wire::decodeBroadcast(object, coordinator);
    if (!read)
        return;
    auto state = group::readState(read->message.body, coordinator, {});
    if (!state)
        return;
    waitingBytes_ += object.size();
    waiting_.push_back({coordinator, published, std::move(*state), object});
    if (full())
        workIn();
}

void Groups::Reading::tryKeys(GroupStore &store, const Entry &entry, Waiting &waiting) {
    const std::string &coordinator = entry.group.address;
    // A state is tried with what is here when it comes, or when a key does: all of them go then,
    // whatever comes of it.
    const auto keys = store.takeKeys(coordinator, waiting.state.sha256);
    if (keys.empty() || waiting.state.opened || waiting.state.list.kind == group::Kind::Public)
        return;
    const std::string hash = Protocol::inventoryHash(waiting.object);
    const auto read = Wire::decodeBroadcast(waiting.object, coordinator);
    if (groups_.skipped_.count(hash) || !read)
        return;
    std::optional<group::State> opened;
    ReadingNote &note = groups_.note(mailbox_, now_);
    note.begin(hash);
    for (const auto &key : keys) {
        if (key.recipient != entry.group.me)
            continue;
        auto state = group::readState(read->message.body, coordinator,
                                      {{}, {key.key.data(), key.key.size()}});
        if (!state || !state->opened)
            continue;
        // Believed only from the owner or an admin of the state that it opens.
        if (!mayLetIn(state->list, key.sender))
            store.denyInvitations(key.recipient, coordinator, key.sender);
        else if (!opened)
            opened = std::move(state);
    }
    note.end();
    if (opened)
        waiting.state = std::move(*opened);
}

bool Groups::letIn(Mailbox &mailbox, Entry &entry, const std::string &person,
                   const group::PublicKeys &keys, int64_t nowMs) {
    group::Message add;
    add.cmd = group::Cmd::Add;
    add.group = entry.group.address;
    add.address = person;
    add.keys = keys;
    try {
        say(mailbox, entry, std::move(add), nowMs);
    } catch (const Error &error) {
        if (error.code() != Code::State)
            throw;
        return false; // the list does not let it be done
    }
    return true;
}

void Groups::Sending::admit(GroupStore &store, Entry &entry) {
    // Only a program that has caught up knows who went out in the meantime.
    if (!caughtUp(entry) || !holdsIdentity(entry) || !entry.group.state)
        return;
    std::vector<GroupStore::Invited> accepted;
    for (auto &row : store.invited(entry.group.address))
        if (row.stage == GroupStore::Invited::Stage::Accepted)
            accepted.push_back(std::move(row));
    if (accepted.empty() || isSilent(store, entry, vault_, now_))
        return;
    auto said = addedBy(entry.group.me, entry.group.book, store.outs(entry.group.address));
    int added = 0; // `add`s of this look: each is said to the whole group, so only so many
    for (const auto &row : accepted) {
        if (added == kAddsALook)
            return; // what was said has marked the group, so the next tick goes on
        const Group &shown = entry.group; // say() works out what is in it anew
        const group::List &list = shown.settled.list;
        // Whether the token is used up: the invite is too old for an answer to count, nobody gets
        // in any more, or this identity has said its `add` since and says no other.
        const auto add = said.find(row.person);
        bool used = now_ >= row.made + GroupStore::kInvitedKept || shown.settled.closed ||
                    (add != said.end() && add->second >= row.made);
        // Else the program has to know the list. Whom somebody else has let in waits: should it
        // turn out that they had left before they answered, this answer lets them in again.
        if (!used && shown.receives && !list.members.count(row.person)) {
            const int64_t written = row.ends - GroupStore::kLetterTry;
            used = !isBoss(shown) || isBanned(list, row.person) ||
                   group::outSince(shown.book, shown.settled, row.person, row.made, written);
            // A full group takes nobody, and it is not tried: each try costs.
            if (!used && list.members.size() < roomIn(list) &&
                groups_.letIn(mailbox_, entry, row.person, row.keys, now_ * 1000)) {
                used = true;
                ++added;
                said[row.person] = now_; // another answer of theirs is done with it
            }
        }
        // What waits, and what the list has not let through yet, is tried again by the next looks.
        if (used)
            store.useInvited(row.row);
    }
}

bool Groups::keyWanted(const Entry &entry, const std::string &person, ByteView state, int64_t now) {
    const Group &shown = entry.group;
    if (!shown.state || !shown.receives)
        return false;
    // A key opens what was written under this number before, so only a group with `history` hands
    // it out.
    const group::List &list = shown.settled.list;
    if (list.kind != group::Kind::Private || !list.history || shown.settled.closed)
        return false;
    // Of the newest state, while it lives.
    const group::SeenState &current = group::currentOf(shown.book);
    if (!std::equal(state.begin(), state.end(), current.version.sha256.begin(),
                    current.version.sha256.end()) ||
        now - current.last >= group::kStateLife)
        return false;
    if (!list.members.count(person) || shown.state->list.members.count(person))
        return false;
    for (size_t i = 0; i < shown.book.statements.size(); ++i) {
        const group::Statement &said = shown.book.statements[i].statement;
        const group::Fate fate = shown.settled.fates[i];
        if (said.act == group::Cmd::Add && said.author == shown.me && said.address == person &&
            (fate == group::Fate::Counts || fate == group::Fate::Done))
            return true;
    }
    return false;
}

void Groups::Sending::giveKeys(GroupStore &store, Entry &entry) {
    const Group &shown = entry.group;
    if (!caughtUp(entry) || !holdsIdentity(entry) || !shown.state)
        return;
    const Bytes &state = shown.state->sha256;
    std::set<std::string> wanting;
    for (const auto &seen : shown.book.statements) {
        const group::Statement &said = seen.statement;
        if (said.act == group::Cmd::Add && said.author == shown.me &&
            keyWanted(entry, said.address, state, now_))
            wanting.insert(said.address);
    }
    if (wanting.empty())
        return;
    // One for each state and person. One that was ended has not reached them.
    for (const auto &letter : store.letters(shown.address))
        if (letter.what == GroupStore::Letter::What::Key && letter.of == state &&
            letter.state != "cancelled")
            wanting.erase(letter.to);
    if (wanting.empty())
        return;
    const auto rows = store.states(shown.address);
    const GroupStore::StateRow *newest = newestRows(rows).first; // it is listed: `receives`
    for (const auto &person : wanting) {
        group::Message key;
        key.cmd = group::Cmd::Key;
        key.group = shown.address;
        key.state = state;
        key.key = copyOf(newest->content);
        GroupStore::Letter letter;
        letter.group = shown.address;
        letter.from = shown.me;
        letter.to = person;
        letter.what = GroupStore::Letter::What::Key;
        letter.of = state;
        letter.body = group::writeMessage(key);
        store.addLetter(letter, now_);
        sodium_memzero(letter.body.data(), letter.body.size());
    }
    // A key that the node has already is not asked for: what is kept is read again. An `asks` says
    // nothing about the work that its person wants, so their public key is not saved by it.
    if (std::any_of(wanting.begin(), wanting.end(),
                    [&](const std::string &person) { return !mailbox_.publicKey(person, now_); }))
        Delivery::rereadKept(mailbox_);
}

bool Groups::Reading::takeInvite(const group::Invite &invite, const DecodedEnvelope &read,
                                 const CachedObject &object, const ObjectHeader &header,
                                 const std::string &id) {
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
    const int64_t until = std::min(object.received, header.expires - GroupStore::kLetterTry) +
                          GroupStore::kAnswerable;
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
    // An invite that is in the mail already is a letter: it does not wait here as well.
    if (store.hasMail(id, hex(read.id)))
        return false;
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
        const int64_t until = row.made + GroupStore::kAnswerable;
        if (row.stage != GroupStore::Invited::Stage::Sent || until <= now ||
            list.members.count(row.person) || isBanned(list, row.person))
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
    std::vector<std::string> ids;
    for (const auto &row : store.invited(group))
        if (row.person == person)
            ids.push_back(row.letter);
    endLetters(mailbox, ids);
    store.removeInvited(group, person);
    batch.commit();
}

void Groups::endLetters(Mailbox &mailbox, const std::vector<std::string> &ids) {
    GroupStore store(mailbox);
    std::set<std::string> going;
    for (const auto &id : ids)
        if (const auto letter = store.letter(id); letter && !isOver(letter->state))
            going.insert(id);
    if (going.empty())
        return;
    // As Delivery::cancel() does for a letter.
    for (const auto &job : mailbox.jobs())
        if (going.count(job.owner))
            Delivery::removeSpooled(root_, job.id);
    for (const auto &id : going)
        mailbox.cancel(id);
}

void Groups::tidyInvites(Mailbox &mailbox, GroupStore &store, const Entry &entry, int64_t now) {
    const group::Settled &settled = entry.group.settled;
    const group::List &list = settled.list;
    // A key is judged by what a program that has caught up knows, as it is written by one alone.
    const bool caughtUp = caughtUp_ && !entry.group.catchingUp;
    std::vector<std::string> ids;
    for (const auto &letter : store.letters(entry.group.address)) {
        if (isOver(letter.state))
            continue;
        using What = GroupStore::Letter::What;
        const bool invite =
            letter.what == What::Invite &&
            (settled.closed || list.members.count(letter.to) || isBanned(list, letter.to));
        const bool accept = letter.what == What::Accept && onList(entry.group.address, letter.from);
        const bool key =
            letter.what == What::Key && caughtUp && !keyWanted(entry, letter.to, letter.of, now);
        if (invite || accept || key)
            ids.push_back(letter.id);
    }
    endLetters(mailbox, ids);
    for (const auto &[row, me] : store.joined(entry.group.address))
        if (onList(entry.group.address, me))
            store.endInvitation(row);
}

std::vector<GroupInvitation> Groups::invitations(Mailbox &mailbox, const Vault &vault) {
    std::vector<GroupInvitation> found;
    // As in find(): neither a closed mailbox nor a locked vault leaves keys or lists in memory.
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        return found;
    }
    load(mailbox);
    GroupStore store(mailbox);
    for (auto &row : store.invitations()) {
        const bool joined = row.state != GroupStore::Invitation::State::Waits;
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
            // A key has shown it, or the list that is here for this identity does.
            const auto entry = entries_.find(told.group);
            // A list from before this identity was put out says nothing.
            const bool noRight = row.state == GroupStore::Invitation::State::NoRight ||
                                 (entry != entries_.end() && entry->second.group.me == told.me &&
                                  entry->second.group.receives && entry->second.group.state &&
                                  !mayLetIn(entry->second.group.settled.list, told.inviter));
            told.state = noRight ? GroupInvitation::State::NoRight : GroupInvitation::State::Joined;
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
    checkPart(mailbox, vault, row->group, row->me, now);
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
    if (row->state != GroupStore::Invitation::State::Waits) // joined, whatever it says
        endLetters(mailbox, {row->accept});
    store.endInvitation(row->row, true);
    batch.commit();
}
} // namespace bmc
