// The owner's other computers (docs/groups.md, "Messages": `owner`): the message by which the
// program that runs a group tells them of it, what becomes of one that comes, a group opened by its
// title, and a group removed from a mailbox.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <exception>
#include <set>

namespace bmc {
namespace {
// The owner's other computers hear of a group this often.
constexpr int64_t kOwnerAgain = 14 * kDay;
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
    // letters says it: else it would stand in the owner's own Inbox when it comes back.
    bool wanted = keys && groups_.takesLetters_ && shown.state && !shown.settled.closed &&
                  !isSilent(store, entry, vault_, now_);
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
    out.chan = shown.me; // to the owner's own address
    out.expires = now_ + group::lifeOf(message.cmd);
    Bytes object;
    try {
        // Signed by the coordinator, and without an acknowledgment.
        out.body = group::writeMessage(message);
        object = Wire::encodeMessage(*keys, Wire::publicIdentity(*identityOf(vault_, shown.me)), "",
                                     out.body, out.expires);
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
} // namespace bmc
