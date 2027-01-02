// A silent group (docs/groups.md, "The next state"): the program that runs a group whose newest
// state is 28 days old, or that has none, puts nothing into its chan and asks the members for a
// newer one. The question is a row of the outbox without a command, with the body of
// writeRecover(): a broadcast of the coordinator, as a state is, and with no body of its own.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/mailbox.h>
#include <exception>

namespace bmc {
bool Groups::Sending::isQuestion(const GroupOut &row) {
    return !row.cmd && !row.body.empty();
}

bool Groups::Sending::isState(const GroupOut &row) {
    return !row.cmd && row.body.empty();
}

bool Groups::Sending::isGoingOn(const GroupOut &row) {
    return isState(row) && row.earlier;
}

std::optional<int64_t> Groups::Sending::silentFrom(const GroupStore &store, const Entry &entry) {
    const Group &shown = entry.group;
    if (entry.serverMode || shown.settled.closed || (shown.state && !shown.state->server.empty()))
        return {};
    const auto rows = store.states(shown.address);
    if (const GroupStore::StateRow *newest = newestRows(rows).first)
        return newest->seen.last + group::kStateLife;
    // With no state it says nothing, but for a new group whose creation still waits.
    const auto outs = store.outs(shown.address);
    const bool created = std::any_of(outs.begin(), outs.end(), [](const GroupOut &row) {
        return row.cmd == group::Cmd::Order && !row.kind && row.state != GroupOut::State::Failed;
    });
    if (created)
        return {};
    return 0;
}

std::string Groups::Sending::questionFor(const GroupStore::StateRow *newest) {
    group::Recover named; // 0 and 0: any
    if (newest)
        named = {newest->seen.version.created, newest->seen.version.rev};
    return group::writeRecover(named);
}

void Groups::Sending::noteSilence(const GroupStore &store, Entry &entry) {
    Turn &turn = entry.turn;
    turn.keys = !entry.serverMode && holdsIdentity(entry) && coordinatorKeys(entry, vault_);
    if (!turn.keys)
        return;
    const auto from = silentFrom(store, entry);
    turn.silent = from && now_ >= *from;
    // A group that nothing else is due for turns silent too.
    if (from && !turn.silent)
        wake(entry, *from);
}

int64_t Groups::Sending::askedSince(const GroupOut &row) const {
    // A time of a clock that was far ahead counts as now: else the members would not have been
    // asked for long.
    const int64_t at = row.time / 1000;
    return at - now_ >= kAhead ? now_ : at;
}

void Groups::Sending::waitForMembers(GroupStore &store, GroupOut &row) {
    if (row.state == GroupOut::State::Works)
        unmake(store, row);
    if (row.state == GroupOut::State::Waits)
        hold(store, row, GroupOut::Why::Members, 0);
}

void Groups::Sending::askMembers(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows,
                                 const Identity *keys, const GroupStore::StateRow *newest) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    Group &shown = entry.group;
    shown.asked.reset();
    // One is kept while the group is silent; only a damaged mailbox has two.
    GroupOut *row = nullptr;
    for (GroupOut &one : rows)
        if (entry.turn.silent && !row)
            row = &one;
        else
            remove(store, one);
    if (!entry.turn.silent)
        return;
    if (row && askedSince(*row) != row->time / 1000) { // a time of a clock that was far ahead
        row->time = now_ * 1000;
        store.setOut(*row);
    }
    shown.asked = row ? row->time / 1000 : 0;
    if (!caughtUp(entry)) {
        if (row && row->state == State::Waits)
            waitForNetwork(store, entry, *row);
        return;
    }
    const std::string body = questionFor(newest);
    // The one that is there does while it asks this and can still arrive: it goes out anew when
    // its 28 days are over, and while it waits for the node it is made anew after a day.
    if (row && row->body == body) {
        const bool fresh = madeAt(*row) - now_ < kAhead;
        if (row->state == State::Out && now_ < row->expires && fresh) {
            wake(entry, row->expires);
            return;
        }
        if (row->state == State::Works && store.hasJob(row->job) && now_ - madeAt(*row) < kDay &&
            fresh) {
            wake(entry, madeAt(*row) + kDay);
            return;
        }
        if (row->state == State::Waits && putOff(entry, *row))
            return;
    }
    if (made_ == kMaking) {
        entry.turn.marked = true; // its turn is the next tick's
        return;
    }
    ++made_;
    GroupOut out = row ? *row : GroupOut();
    if (row)
        endJob(mailbox_, groups_.root_, out);
    out.group = shown.address;
    out.body = body;
    out.expires = now_ + group::kStateLife;
    out.state = State::Works;
    out.why = Why::None;
    out.next = 0;
    Bytes object;
    try {
        object = Wire::encodeBroadcast(*keys, "", body, out.expires);
    } catch (const std::exception &) {
        out.state = State::Waits;
        out.why = Why::Later;
        out.next = now_ + kHour;
        wake(entry, out.next);
    }
    if (!row)
        out.row = store.addOut(out);
    if (out.state == State::Works) {
        NetworkJob job;
        job.kind = "group";
        job.address = std::to_string(out.row);
        job.payload = std::move(object);
        job.expires = out.expires;
        out.job = mailbox_.addJob(std::move(job));
        wake(entry, now_ + kDay); // it is a day old then
    }
    store.setOut(out);
}
} // namespace bmc
