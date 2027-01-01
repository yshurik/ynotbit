// A state that turns up late (docs/groups.md, "The next state"): a member gives back a state that
// the group has gone on without. The program that runs the group keeps it aside beside the state
// that the group went on from (the base), names it in the next state so that the others stay
// silent, and lets the owner take it over (`takeOver`) or keep the list as it is (`keepList()`).
#include "groups_sending.h"
#include <algorithm>
#include <bmc/mailbox.h>
#include <bmc/vault.h>

namespace bmc {
namespace {
// Opens the state kept in an aside row with `reader`'s encryption key. Nullopt for a damaged row
// or one whose box stays closed.
std::optional<group::State> openAside(const std::string &group, const Identity &reader,
                                      const GroupStore::Aside &row) {
    const auto read = Wire::decodeBroadcast(row.object, group);
    if (!read || !read->message.subject.empty())
        return {};
    auto state = group::readState(read->message.body, group, {{reader.keys.data() + 32, 32}, {}});
    if (!state || !state->opened)
        return {};
    return state;
}

// Whether `sent` comes from `base`: both stand in the same gap, or neither has one. Two computers
// of the owner that went on from two different states cannot tell what the other took back.
bool comesFromBase(const group::State &sent, const group::State &base) {
    if (sent.created != base.created)
        return false;
    if (!sent.restored && !base.restored)
        return true;
    return sent.restored && base.restored && sent.restored->next == base.restored->next;
}
} // namespace

std::optional<GroupSent> Groups::sentBack(Mailbox &mailbox, const Vault &vault,
                                          const std::string &group) {
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !shown->state || !shown->receives || shown->state->closed ||
        !shown->state->server.empty() || !shown->state->restored)
        return {};
    Entry &entry = entries_.at(group);
    const Identity *me = identityOf(vault, shown->me);
    if (!me || !coordinatorKeys(entry, vault))
        return {};
    GroupStore store(mailbox);
    const int64_t gap = shown->state->restored->next;
    const auto row = store.aside(group, gap, true);
    if (!row || row->answer != GroupStore::Aside::Answer::None)
        return {};
    auto sent = openAside(group, *me, *row);
    if (!sent)
        return {};
    bool canTakeOver = false;
    if (const auto baseRow = store.aside(group, gap, false))
        if (const auto base = openAside(group, *me, *baseRow))
            canTakeOver = comesFromBase(*sent, *base);
    return GroupSent{row->sentBy, row->published, std::move(*sent), canTakeOver};
}

void Groups::keepList(Mailbox &mailbox, const std::string &group) {
    GroupStore(mailbox).keepSent(group);
}

void Groups::Reading::keepBase(GroupStore &store, Entry &entry, const GroupStore::StateRow &newest,
                               const group::State &coming) {
    // Only the program that runs the group keeps a base, and nothing is kept in a closed group.
    if (!runs(entry) || coming.closed || !coming.server.empty() || !newest.seen.listed ||
        !group::wentOnFrom(coming, newest.seen.version))
        return;
    const Bytes object = store.stateObject(newest.id);
    if (object.empty())
        return;
    store.putAside(entry.group.address, {coming.restored->next,
                                         false,
                                         newest.seen.version,
                                         newest.seen.last,
                                         {},
                                         GroupStore::Aside::Answer::None,
                                         object});
}

void Groups::Reading::noteAside(GroupStore &store, const std::set<std::string> &newerStates) {
    std::set<std::string> check = newerStates;
    for (const Waiting &waiting : waiting_)
        if (waiting.state.opened && groups_.entries_.count(waiting.address))
            check.insert(waiting.address);
    for (const auto &address : check) {
        Entry &entry = groups_.entries_.at(address);
        if (entry.newest && entry.newest->closed) {
            store.forgetAside(address);
            continue;
        }
        if (entry.group.state && entry.group.receives && entry.group.state->restored) {
            if (newerStates.count(address))
                store.forgetAside(address, entry.group.state->restored->next);
            markTaken(store, entry);
        }
    }
    for (const Waiting &waiting : waiting_) {
        if (waiting.sentBy.empty() || !waiting.state.opened)
            continue;
        if (const auto found = groups_.entries_.find(waiting.address);
            found != groups_.entries_.end())
            keepAside(store, found->second, waiting);
    }
}

void Groups::Reading::keepAside(GroupStore &store, Entry &entry, const Waiting &waiting) {
    if (!runs(entry) || !entry.group.state || !entry.group.receives || entry.group.state->closed ||
        !entry.group.state->restored)
        return;
    const group::State &newest = *entry.group.state;
    const group::Version version = group::versionOf(waiting.state);
    const bool without = group::goneOnWithout(newest, waiting.state);
    // The state that names it can be read ahead of the message that brings it.
    const bool named =
        waiting.state.created == newest.created && newest.restored->rev == version.rev &&
        newest.restored->sha256 == version.sha256 && !group::wentOnFrom(newest, version);
    if (!without && !named)
        return;
    const std::string &group = entry.group.address;
    const int64_t gap = newest.restored->next;
    const auto had = store.aside(group, gap, true);
    if (had && !group::newer(version, had->version))
        return;
    // A newer one of a branch that was taken over starts from the one that was taken, so that
    // whoever the owner has put out since does not come back.
    if (had && had->answer == GroupStore::Aside::Answer::Taken) {
        GroupStore::Aside base = *had;
        base.sent = false;
        base.sentBy.clear();
        base.answer = GroupStore::Aside::Answer::None;
        base.takenRev = 0;
        base.takenSha256.clear();
        store.putAside(group, base);
    }
    store.putAside(group, {gap, true, version, waiting.published, waiting.sentBy,
                           GroupStore::Aside::Answer::None, waiting.object});
    markTaken(store, entry);
    groups_.mark(group);
}

void Groups::Reading::markTaken(GroupStore &store, Entry &entry) {
    if (!runs(entry) || !entry.group.state || !entry.group.receives || entry.group.state->closed ||
        !entry.group.state->restored)
        return;
    const std::string &group = entry.group.address;
    const group::State &newest = *entry.group.state;
    const int64_t gap = newest.restored->next;
    const auto sentRow = store.aside(group, gap, true);
    if (!sentRow)
        return;
    auto answer = sentRow->answer;
    int64_t takenRev = sentRow->takenRev;
    Bytes takenSha256 = sentRow->takenSha256;
    const bool mayRollBack = answer == GroupStore::Aside::Answer::Taken && newest.rev == takenRev &&
                             newest.sha256 != takenSha256;
    // Earlier states in this batch whose last applied tag stands in `newest` are ancestors of
    // `newest`, so one that already took `sent` over sets or lowers `takenRev`.
    const auto &newestApplied = newest.list.applied;
    std::vector<const group::State *> ancestors;
    for (const Waiting &waiting : waiting_) {
        if (waiting.address != group || !waiting.state.opened ||
            waiting.state.created != newest.created || !waiting.state.restored ||
            waiting.state.restored->next != gap || waiting.state.rev >= newest.rev)
            continue;
        if (answer == GroupStore::Aside::Answer::Taken && waiting.state.rev >= takenRev)
            continue;
        const auto &applied = waiting.state.list.applied;
        if (!applied.empty() &&
            std::count(newestApplied.begin(), newestApplied.end(), applied.back()))
            ancestors.push_back(&waiting.state);
    }
    if (answer == GroupStore::Aside::Answer::Taken && !mayRollBack && ancestors.empty())
        return;
    const auto baseRow = store.aside(group, gap, false);
    const Identity *me = identityOf(vault_, entry.group.me);
    if (!baseRow || !me)
        return;
    const auto sent = openAside(group, *me, *sentRow);
    const auto base = openAside(group, *me, *baseRow);
    if (!sent || !base || !comesFromBase(*sent, *base))
        return;

    bool changed = false;
    std::optional<std::pair<int64_t, Bytes>> earliest;
    for (const group::State *state : ancestors) {
        if (!group::sayTheSame(group::takenOver(*sent, *base, *state), *state))
            continue;
        if (!earliest || state->rev < earliest->first ||
            (state->rev == earliest->first && state->sha256 < earliest->second))
            earliest = {state->rev, state->sha256};
    }
    if (earliest && (answer != GroupStore::Aside::Answer::Taken || earliest->first < takenRev)) {
        answer = GroupStore::Aside::Answer::Taken;
        takenRev = earliest->first;
        takenSha256 = earliest->second;
        changed = true;
    }

    const bool same = group::sayTheSame(group::takenOver(*sent, *base, newest), newest);
    if (answer == GroupStore::Aside::Answer::Taken) {
        // A rival at the same rev that beats the state which took it over takes Taken back if it
        // does not carry the same list; a higher rev keeps Taken so later changes stand.
        if (newest.rev == takenRev && newest.sha256 != takenSha256 && !same) {
            answer = GroupStore::Aside::Answer::None;
            takenRev = 0;
            takenSha256.clear();
            changed = true;
        }
    } else if (same) {
        answer = GroupStore::Aside::Answer::Taken;
        takenRev = newest.rev;
        takenSha256 = newest.sha256;
        changed = true;
    }
    if (changed) {
        store.answerAside(group, gap, answer, takenRev, takenSha256);
        groups_.mark(group);
    }
}

void Groups::Sending::loadAside(const GroupStore &store, Entry &entry, Aside &aside) const {
    const Group &shown = entry.group;
    if (!shown.state || !shown.state->restored)
        return;
    const int64_t gap = shown.state->restored->next;
    aside.sent = store.aside(shown.address, gap, true);
    if (!aside.sent)
        return;
    aside.base = store.aside(shown.address, gap, false);
    const Identity *me = identityOf(vault_, shown.me);
    if (!aside.base || !me)
        return;
    aside.sentState = openAside(shown.address, *me, *aside.sent);
    aside.baseState = openAside(shown.address, *me, *aside.base);
    aside.canTakeOver =
        aside.sentState && aside.baseState && comesFromBase(*aside.sentState, *aside.baseState);
}

bool Groups::Sending::takesSent(const Aside &aside, const Bytes &sha256) {
    return aside.canTakeOver && aside.sent && aside.sent->version.sha256 == sha256;
}

bool Groups::Sending::namesSent(const Aside &aside, const group::State &state) {
    if (!aside.sent || !state.restored)
        return false;
    const group::Version named{state.created, state.restored->rev, state.restored->sha256};
    return aside.sent->version.created == state.created && group::newer(aside.sent->version, named);
}

void Groups::Sending::keepGoingBase(GroupStore &store, const std::string &group,
                                    const GroupStore::StateRow *listed) {
    if (!listed)
        return;
    const Bytes object = store.stateObject(listed->id);
    if (object.empty())
        return;
    store.putAside(group, {listed->seen.version.rev + group::kGap,
                           false,
                           listed->seen.version,
                           listed->seen.last,
                           {},
                           GroupStore::Aside::Answer::None,
                           object});
}

std::optional<group::State> Groups::Sending::takeOverSent(GroupStore &store, Entry &entry,
                                                          const Aside &aside,
                                                          std::vector<GroupOut *> &live,
                                                          std::vector<GroupOut *> &waiting) {
    if (!aside.canTakeOver || !aside.sent || !aside.sentState || !aside.baseState ||
        !entry.group.state)
        return {};
    std::vector<GroupOut *> taking;
    for (GroupOut *order : waiting)
        if (const auto said = group::readMessage(order->body);
            said && takesSent(aside, said->order.takeOver))
            taking.push_back(order);
    if (taking.empty())
        return {};
    group::State over = group::takenOver(*aside.sentState, *aside.baseState, *entry.group.state);
    const size_t room = over.list.kind == group::Kind::Private ? group::kMaxPrivateMembers
                                                               : group::kMaxPublicMembers;
    if (over.list.members.size() <= room)
        return over;
    for (GroupOut *order : taking)
        fail(store, *order, GroupOut::Why::Crowd);
    const auto failed = [](const GroupOut *one) { return one->state == GroupOut::State::Failed; };
    std::erase_if(live, failed);
    std::erase_if(waiting, failed);
    return {};
}
} // namespace bmc
