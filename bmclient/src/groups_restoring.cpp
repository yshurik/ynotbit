// The owner's other computers (docs/groups.md, "Messages": `owner`): the message by which the
// program that runs a group tells them of it, what becomes of one that comes, a group opened by its
// title, and a group removed from a mailbox. And what a member gives back to the coordinator
// (`state`): the newest state of the group that their program has, when a `group-recover` asks for
// it, and by itself when the group has gone on without that state.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/mailbox.h>
#include <bmc/random.h>
#include <bmc/vault.h>
#include <exception>
#include <set>

namespace bmc {
namespace {
// The owner's other computers hear of a group this often.
constexpr int64_t kOwnerAgain = 14 * kDay;
// An answer is given up this long after it was written.
constexpr int64_t kAnswerKept = 12 * kDay;
// It goes after a wait of less than this, drawn at random, so that not all members answer at once.
constexpr int64_t kAnswerWait = kHour;
// What goneOnWithout() needs of the state that an answer brings, for when that state has given up
// its object: `created`, `rev` and the `next` of its `restored`, 0 for none, as 8 bytes each. Then
// the P of the question that the answer was written for, or of the state that made the program
// write it unasked. They stand in the `message` of the row.
constexpr size_t kBrought = 32;

int64_t askedAt(const GroupOut &row) {
    return row.message.size() == kBrought ? int64_t(getBE(ByteView(row.message).subspan(24, 8)))
                                          : 0;
}

// Never 0: the answer would go out in the step in which it is written.
int64_t drawWait() {
    uint32_t drawn = 0;
    randomBytes(&drawn, sizeof drawn);
    return 1 + drawn % uint32_t(kAnswerWait - 1);
}

bool goneOnWithoutBrought(const group::State &current, const GroupOut &row) {
    if (row.message.size() != kBrought)
        return false;
    const ByteView numbers(row.message);
    group::State mine;
    mine.created = int64_t(getBE(numbers.subspan(0, 8)));
    mine.rev = int64_t(getBE(numbers.subspan(8, 8)));
    mine.sha256 = row.base;
    if (const auto next = int64_t(getBE(numbers.subspan(16, 8))))
        mine.restored = group::Restored{0, {}, next};
    return group::goneOnWithout(current, mine);
}
} // namespace

std::string Groups::restore(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                            const std::string &title, int64_t now) {
    GroupStore store(mailbox); // throws Error(State) when the mailbox is closed
    const Identity *identity = identityOf(vault, owner);
    if (!identity || identity->chan)
        throw Error(Code::Argument,
                    "a group is restored by an identity of the vault that is no chan");
    // Throws Error(Argument) for a title with a fault.
    const std::string address = group::coordinatorOf(*identity, title).address;
    Mailbox::Batch batch(mailbox);
    takeOwn(mailbox, address, owner, title, now);
    batch.commit();
    forget(); // memory does not have the group as it is now
    load(mailbox);
    return address;
}

void Groups::takeOwn(Mailbox &mailbox, const std::string &group, const std::string &owner,
                     const std::string &title, int64_t now) {
    takePart(mailbox, group, owner, now);
    const auto found = entries_.find(group);
    if (found == entries_.end() || found->second.group.title.empty())
        GroupStore(mailbox).setTitle(group, title);
}

void Groups::remove(Mailbox &mailbox, const std::string &group) {
    GroupStore store(mailbox); // throws Error(State) when the mailbox is closed
    load(mailbox);
    if (!entries_.count(group))
        return;
    Mailbox::Batch batch(mailbox);
    discard(mailbox, group);
    store.noteRemoved(group);
    batch.commit();
    forget(); // memory still has it
}

void Groups::discard(Mailbox &mailbox, const std::string &group) {
    GroupStore store(mailbox);
    // The jobs of its rows and of its letters, and those that ask for keys that no other group
    // waits for.
    std::set<std::string> rows, letters, asked;
    for (const GroupOut &row : store.outs(group))
        rows.insert(std::to_string(row.row));
    for (const auto &letter : store.letters(group))
        letters.insert(letter.id);
    for (const auto &[person, next] : store.awaited(group))
        asked.insert(person);
    for (const auto &[person, other] : store.awaited())
        if (other != group)
            asked.erase(person);
    for (const auto &job : mailbox.jobs())
        if ((job.kind == "group" && rows.count(job.address)) || letters.count(job.owner) ||
            (job.kind == "getpubkey" && job.owner.empty() && asked.count(job.address))) {
            Delivery::removeSpooled(root_, job.id);
            mailbox.removeJob(job.id);
        }
    // What was joined is over, and what waits stays.
    for (const auto &[row, me] : store.joined(group))
        store.endInvitation(row);
    store.removeGroup(group); // with all that hangs on it
}

void Groups::Reading::takeOwner(const group::Message &message, const DecodedEnvelope &read,
                                const ObjectHeader &header) {
    // Anybody can write one. It counts when the coordinator that the identity and the title give
    // has signed it, which nobody without the owner's keys can do. The cheap question first.
    if (read.message.from != message.group)
        return;
    const Identity *owner = identityOf(vault_, read.message.to);
    if (!owner || owner->chan ||
        group::coordinatorOf(*owner, message.title).address != message.group)
        return;
    // P: the object ends with the life of the command after that. Not after now.
    const int64_t published = std::min(header.expires - group::lifeOf(message.cmd), now_);
    Own &own = owned_[message.group];
    own = {owner->address, message.title, std::max(own.published, published)};
}

void Groups::Reading::comeIn() {
    if (owned_.empty())
        return;
    GroupStore store(mailbox_);
    for (const auto &[group, own] : owned_) {
        const auto found = groups_.entries_.find(group);
        const bool here = found != groups_.entries_.end();
        if (!here && store.removed(group))
            continue; // the user has removed it
        // A group of one's own has to be run, so the owner takes part, whoever did before. What
        // the node has of it is read with their key. Rows only: see ~Reading().
        if (!here || found->second.group.me != own.me || found->second.group.title.empty()) {
            groups_.takeOwn(mailbox_, group, own.me, own.title, now_);
            came_ = true;
        }
        // The same message again tells nothing new, and nothing is written for it.
        if (own.published > store.ownerHeard(group)) {
            store.setOwnerHeard(group, own.published);
            groups_.mark(group);
        }
    }
    owned_.clear();
}

void Groups::Sending::tellOwner(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows,
                                const Identity *keys) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    const Group &shown = entry.group;
    // Whether the owner's other computers are to hear of the group now. Only a program that takes
    // letters (or a server coordinator) says it: else it would stand in the owner's own Inbox when
    // it comes back.
    bool wanted = keys && (groups_.takesLetters_ || entry.serverMode) && shown.state &&
                  !shown.settled.closed && !entry.turn.silent;
    if (wanted) {
        // What any computer has said counts, this one's too when it has come back.
        int64_t heard = store.ownerHeard(shown.address);
        if (heard > now_) // from a wrong clock: it counts as now
            store.setOwnerHeard(shown.address, heard = now_);
        if (now_ - heard < kOwnerAgain) {
            wake(entry, heard + kOwnerAgain);
            wanted = false;
        }
    }
    // The one that is worked on or is out stays while it may still arrive.
    bool stays = false;
    for (GroupOut &row : rows) {
        if (!wanted || stays) {
            remove(store, row);
        } else if (row.state == State::Out && row.out - now_ <= kAhead && now_ < row.out + kHour) {
            stays = true;
            wake(entry, row.out + kHour);
        } else if (row.state == State::Out) {
            // It is lost, which only a program that has caught up can say.
            stays = !caughtUp(entry);
            if (!stays)
                remove(store, row);
        } else if (row.state == State::Works && store.hasJob(row.job) &&
                   now_ - madeAt(row) < kDay && madeAt(row) - now_ < kAhead) {
            stays = true;
            wake(entry, madeAt(row) + kDay);
        } else if (row.state == State::Waits && row.why == Why::Later && pending(row.next)) {
            stays = true;
            wake(entry, row.next);
        } else {
            remove(store, row);
        }
    }
    if (!wanted || stays || !caughtUp(entry))
        return;
    if (made_ == kMaking) {
        entry.turn.marked = true; // its turn is the next tick's
        return;
    }
    ++made_;
    group::Message message;
    message.cmd = group::Cmd::Owner;
    message.group = shown.address;
    message.title = shown.title;
    GroupOut out;
    out.group = shown.address;
    out.cmd = message.cmd;
    out.time = now_ * 1000;
    const std::string ownerAddr = entry.serverMode ? shown.state->list.owner : shown.me;
    out.chan = ownerAddr; // to the owner's own address
    out.expires = now_ + group::lifeOf(message.cmd);
    Bytes object;
    try {
        // Signed by the coordinator, and without an acknowledgment.
        out.body = group::writeMessage(message);
        const PublicIdentity ownerPub =
            entry.serverMode
                ? PublicIdentity{shown.state->owner.address,
                                 group::uncompressed(shown.state->owner.keys.signing),
                                 group::uncompressed(shown.state->owner.keys.encryption),
                                 1000,
                                 1000,
                                 0,
                                 false}
                : Wire::publicIdentity(*identityOf(vault_, shown.me));
        object = Wire::encodeMessage(*keys, ownerPub, "", out.body, out.expires);
    } catch (const std::exception &) {
        out.why = Why::Later;
        out.next = now_ + kHour;
        store.addOut(out);
        wake(entry, out.next);
        return;
    }
    out.state = State::Works;
    out.row = store.addOut(out);
    NetworkJob job;
    job.kind = "group";
    job.address = std::to_string(out.row);
    job.payload = std::move(object);
    job.expires = out.expires;
    out.job = mailbox_.addJob(std::move(job));
    store.setOut(out);
    wake(entry, now_ + kDay); // it is a day old then
}

void Groups::Reading::noteQuestion(const std::string &group, const group::Recover &recover,
                                   int64_t expires) {
    if (expires <= now_)
        return; // it has run out
    // P, which is not after now: what a clock that is ahead asks, it asks now.
    const int64_t published = std::min(expires - group::kStateLife, now_);
    questions_[group].emplace(published, recover.created, recover.rev);
}

void Groups::Reading::answerQuestions(GroupStore &store) {
    for (const auto &[group, asked] : questions_) {
        const auto found = groups_.entries_.find(group);
        if (found == groups_.entries_.end())
            continue;
        Entry &entry = found->second;
        const auto rows = store.states(group);
        const auto *newest = newestRows(rows).first;
        if (!newest)
            continue;
        const group::Version &here = newest->seen.version;
        for (const auto &[published, created, rev] : asked) {
            if (std::pair(here.created, here.rev) <= std::pair(created, rev)) {
                // The coordinator has that state, so an answer that brings it goes, unless it was
                // written for a later question: the coordinator may have lost the state since.
                // One that brings a state which the group has gone on without stays. So does any
                // in the program that runs the group: the question may be its own, and the answer
                // for another computer of the owner.
                if (!runs(entry))
                    dropAnswer(store, group, &here.sha256, published);
                continue;
            }
            const group::State *state = entry.group.state ? &*entry.group.state : nullptr;
            if (newest->seen.last < published && !gaveSince(store, group, published) &&
                mayGive(entry, *newest, state))
                writeAnswer(store, entry, *newest, *state, published);
        }
    }
    questions_.clear();
}

void Groups::Reading::overtake(GroupStore &store, Entry &entry, const Waiting &coming) {
    // Nearly every state that comes is one that is here or an older one: no row is read for it.
    if (entry.group.state && !group::newer(coming.state, *entry.group.state))
        return;
    const std::string &group = entry.group.address;
    const auto rows = store.states(group);
    const auto *newest = newestRows(rows).first;
    if (!newest || !group::newer(group::versionOf(coming.state), newest->seen.version))
        return; // the newest one stays that
    // The answer that waits stays only while the group has gone on without what it brings.
    for (GroupOut &row : store.outs(group))
        if (row.cmd == group::Cmd::State && !goneOnWithoutBrought(coming.state, row)) {
            Sending::endJob(mailbox_, groups_.root_, row);
            store.removeOut(row.row);
        }
    if (!coming.state.restored)
        return;
    keepBase(store, entry, *newest, coming.state);
    // The newest one here, while it has its object: what memory has, or one that came in this
    // step ahead of the one that comes.
    const group::State *here = nullptr;
    if (entry.group.state && entry.group.state->sha256 == newest->seen.version.sha256)
        here = &*entry.group.state;
    for (const Waiting &other : waiting_) {
        if (here || &other == &coming)
            break;
        if (other.state.sha256 == newest->seen.version.sha256)
            here = &other.state;
    }
    const int64_t published = std::min(coming.published, now_);
    if (here && group::goneOnWithout(coming.state, *here) && !gaveSince(store, group, published) &&
        mayGive(entry, *newest, here))
        writeAnswer(store, entry, *newest, *here, published);
}

bool Groups::Reading::runs(Entry &entry) const {
    // The coordinator's keys are here, and either no server has them in its care or this server
    // actively runs the group.
    const auto &state = entry.group.state;
    if (entry.serverMode) {
        const auto *srv = groups_.serverFor(entry.group.address);
        return srv && state && state->server == srv->server;
    }
    return identityOf(vault_, entry.group.me) && (!state || state->server.empty()) &&
           coordinatorKeys(entry, vault_);
}

bool Groups::Reading::mayGive(const Entry &entry, const GroupStore::StateRow &newest,
                              const group::State *state) const {
    // One who takes part, whose identity is here and whom the newest state has. It has to be open.
    return identityOf(vault_, entry.group.me) && newest.seen.listed && state &&
           state->sha256 == newest.seen.version.sha256 && state->list.members.count(entry.group.me);
}

bool Groups::Reading::gaveSince(GroupStore &store, const std::string &group,
                                int64_t published) const {
    int64_t gave = store.gaveState(group);
    if (gave > now_) // written by a clock that was ahead: it counts as written now
        store.setGaveState(group, gave = now_);
    return gave > published - kDay;
}

void Groups::Reading::writeAnswer(GroupStore &store, Entry &entry, const GroupStore::StateRow &row,
                                  const group::State &state, int64_t asked) {
    const std::string &coordinator = entry.group.address;
    group::Message message;
    message.cmd = group::Cmd::State;
    message.group = coordinator;
    message.object = store.stateObject(row.id);
    GroupOut out;
    try {
        out.body = group::writeMessage(message);
    } catch (const std::exception &) {
        return; // what cannot be made is not given back
    }
    if (letterTextBytes("", out.body) > kMaxLetterText)
        return; // nor what is too large for a message
    out.group = coordinator;
    out.cmd = message.cmd;
    out.kind = state.list.kind;
    out.person = entry.group.me;
    out.time = now_ * 1000;
    out.next = now_ + drawWait();
    out.base = state.sha256;
    putBE(out.message, uint64_t(state.created), 8);
    putBE(out.message, uint64_t(state.rev), 8);
    putBE(out.message, uint64_t(state.restored ? state.restored->next : 0), 8);
    putBE(out.message, uint64_t(asked), 8);
    dropAnswer(store, coordinator); // one for a group
    store.addOut(out);
    store.setGaveState(coordinator, now_);
    groups_.mark(coordinator);
}

void Groups::Reading::dropAnswer(GroupStore &store, const std::string &group, const Bytes *brings,
                                 int64_t published) {
    for (GroupOut &row : store.outs(group))
        if (row.cmd == group::Cmd::State &&
            (!brings || (row.base == *brings && askedAt(row) <= published))) {
            Sending::endJob(mailbox_, groups_.root_, row);
            store.removeOut(row.row);
        }
}

void Groups::Sending::giveBack(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows) {
    using State = GroupOut::State;
    for (GroupOut &row : rows) {
        if (row.cmd != group::Cmd::State || row.state == State::Done)
            continue;
        int64_t written = row.time / 1000;
        // It goes after 12 days, and when the identity that wrote it no longer takes part here.
        if (row.state == State::Failed || row.person != entry.group.me || !holdsIdentity(entry) ||
            now_ >= written + kAnswerKept) {
            remove(store, row);
            continue;
        }
        // A time of a clock that was far ahead counts as now, as in gaveSince(), and so does the
        // wait that was drawn then: the answer goes within the hour.
        if (written - now_ > kAhead) {
            written = now_;
            row.time = written * 1000;
            row.next = std::min(row.next, now_ + drawWait());
            store.setOut(row);
        }
        wake(entry, written + kAnswerKept);
        if (row.state == State::Out) {
            // Only the coordinator opens it, so it never comes back: it is made anew when its
            // object has run out.
            if (now_ < row.expires) {
                wake(entry, row.expires);
                continue;
            }
            unmake(store, row);
        } else if (row.state == State::Works) {
            if (store.hasJob(row.job) && now_ - madeAt(row) < kDay && madeAt(row) - now_ < kAhead) {
                wake(entry, madeAt(row) + kDay);
                continue;
            }
            unmake(store, row);
        }
        if (!caughtUp(entry))
            waitForNetwork(store, entry, row);
        else if (pending(row.next))
            wake(entry, row.next);
        else
            makeAnswer(store, entry, row);
    }
}

void Groups::Sending::makeAnswer(GroupStore &store, Entry &entry, GroupOut &row) {
    if (made_ == kMaking) {
        hold(store, row, GroupOut::Why::None, 0);
        entry.turn.marked = true; // its turn is the next tick's
        return;
    }
    ++made_;
    const Identity *sender = identityOf(vault_, entry.group.me);
    const auto to = coordinatorOf(store, entry);
    const auto whole = store.outAt(row.row); // with its body
    const int64_t expires = now_ + group::lifeOf(group::Cmd::State);
    Bytes object;
    try {
        if (sender && to && whole) // signed by the member, and without an acknowledgment
            object = Wire::encodeMessage(*sender, *to, "", whole->body, expires);
    } catch (const std::exception &) {
    }
    if (object.empty()) {
        remove(store, row); // what cannot be made is not given back, and not tried again
        return;
    }
    row.state = GroupOut::State::Works;
    row.why = GroupOut::Why::None;
    row.next = 0;
    row.chan.clear(); // the coordinator
    row.expires = expires;
    NetworkJob job;
    job.kind = "group";
    job.address = std::to_string(row.row);
    job.payload = std::move(object);
    job.expires = expires;
    row.job = mailbox_.addJob(std::move(job));
    store.setOut(row);
    wake(entry, now_ + kDay); // it is a day old then
}
} // namespace bmc
