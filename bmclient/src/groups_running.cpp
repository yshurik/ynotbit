// The owner's program runs a group (docs/groups.md, "The next state"): a new group, the orders that
// send() takes and cancel() takes back, and the coordinator's part of a look, which makes the next
// state, or says the newest one again, when its time has come. A state that is in work is a row of
// the outbox without a command or a body, one at a time, and an order is a row of it too.
#include "group_json.h"
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/hash.h>
#include <bmc/mailbox.h>
#include <bmc/random.h>
#include <bmc/vault.h>
#include <cstring>
#include <exception>
#include <map>
#include <set>
#include <tuple>

namespace bmc {
namespace {
// A done order goes this long after the P of the state that carried it out: a day after
// Groups::Reading has forgotten what had arrived by then. As long as a statement is known, what the
// owner has refused and undone about it has to be known too.
constexpr int64_t kOrderKept = 36 * kDay;
// An order that the newest state lacks has failed when the first P of that state is more than this
// after it was given: another computer of the owner has made that state without it, and the owner
// may have decided otherwise there.
constexpr int64_t kOrderOld = 2 * kDay;
// Of the statements that were dropped, the newest that the planner is given.
constexpr size_t kDroppedRead = 2000;

bool isOrder(const GroupOut &row) {
    return row.cmd == group::Cmd::Order;
}
// An order as the planner takes it; nullopt for a body that no program takes.
std::optional<group::Given> givenOf(const std::string &owner, const GroupOut &row) {
    auto said = group::readMessage(row.body);
    if (!said || said->cmd != group::Cmd::Order)
        return {};
    // The earlier of the two times is when the owner gave it. The time inside it can be later, as
    // it is dated after what is known, until makeState() dates it back. The time of its row is that
    // moment until a state is made with it, and not before it from then on.
    return group::Given{{row.time, group::tagOf(owner, said->id)},
                        std::move(said->order),
                        row.state == GroupOut::State::Done,
                        std::min(said->time, row.time) / 1000};
}
// Writes a row when there is news: its state, what it waits for and until when.
void put(GroupStore &store, GroupOut &row, GroupOut::State state, GroupOut::Why why, int64_t next) {
    if (row.state == state && row.why == why && row.next == next)
        return;
    row.state = state;
    row.why = why;
    row.next = next;
    store.setOut(row);
}
// What waits says why nothing is made of it.
void tellWaiting(GroupStore &store, const std::vector<GroupOut *> &waiting, GroupOut::Why why,
                 int64_t next) {
    for (GroupOut *order : waiting)
        put(store, *order, GroupOut::State::Waits, why, next);
}
} // namespace

bool Groups::isSilent(const GroupStore &store, Entry &entry, const Vault &vault, int64_t now) {
    if (!identityOf(vault, entry.group.me) || !coordinatorKeys(entry, vault))
        return false;
    const auto from = Sending::silentFrom(store, entry);
    return from && now >= *from;
}

std::vector<group::Given> Groups::givenBy(const std::string &owner,
                                          const std::vector<GroupOut> &rows) {
    std::vector<group::Given> given;
    for (const GroupOut &row : rows)
        if (isOrder(row) && row.state != GroupOut::State::Failed)
            if (auto one = givenOf(owner, row))
                given.push_back(std::move(*one));
    return given;
}

std::string Groups::create(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                           const std::string &title, group::Order wishes, int64_t nowMs) {
    GroupStore store(mailbox); // throws Error(State) when the mailbox is closed
    const Identity *identity = identityOf(vault, owner);
    if (!identity || identity->chan)
        throw Error(Code::Argument, "a group is made by an identity of the vault that is no chan");
    if (wishes.admins || !wishes.allow.empty() || !wishes.refuse.empty() || wishes.undo ||
        !wishes.takeOver.empty() || wishes.changeKey || wishes.close)
        throw Error(Code::Argument, "a new group has nobody to appoint and nothing to take back");
    if (wishes.about && group::codePoints(*wishes.about) > group::kMaxAbout)
        throw Error(Code::Argument, "the text about a group is longer than it may be");
    if (wishes.doorCard && !wishes.doorCard->empty() && !group::validDoorCard(*wishes.doorCard))
        throw Error(Code::Argument, "invalid door card");
    if (wishes.doorChecker && wishes.doorChecker->size() > group::kMaxDoorCheckerBytes)
        throw Error(Code::Argument, "door checker of more than 16,384 bytes");
    wishes.kind = wishes.kind.value_or(group::Kind::Private);
    group::Message message;
    message.cmd = group::Cmd::Order;
    // Throws Error(Argument) for a title with a fault.
    message.group = group::coordinatorOf(*identity, title).address;
    giveId(message);
    message.time = nowMs;
    message.order = std::move(wishes);
    // The wishes are an order of the outbox, and the one that has no kind: there is no state yet.
    GroupOut order;
    order.group = message.group;
    order.cmd = message.cmd;
    order.body = group::writeMessage(message); // throws for what no program takes
    order.time = nowMs;

    // What the scan has passed is looked through again, with the group in it.
    const GroupPass passed{0, mailbox.checkpoint()};
    Mailbox::Batch batch(mailbox);
    // A group that is here is not made anew: one without a state comes back by restore().
    if (!store.add({order.group, owner, title, nowMs / 1000, passed, passed}))
        throw Error(Code::State, "this mailbox has the group already");
    store.addOut(order);
    batch.commit();
    forget(); // what is in memory does not have it, or has another title
    load(mailbox);
    return order.group;
}

std::string Groups::serve(Mailbox &mailbox, const Vault &vault, const std::string &group,
                          int64_t /*nowMs*/) {
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !shown->state || !shown->receives)
        throw Error(Code::State, "the group has no live state yet");
    if (shown->settled.closed)
        throw Error(Code::State, "the group is closed");
    Entry &entry = entries_.at(group);
    if (entry.serverMode)
        throw Error(Code::State, "a server cannot export another server file");
    const Identity *coord = identityOf(vault, shown->me) ? coordinatorKeys(entry, vault) : nullptr;
    if (!coord || shown->me != shown->state->list.owner)
        throw Error(Code::State, "only the owner can move the coordinator to a server");

    GroupStore store(mailbox);
    const auto rows = store.states(group);
    const auto [_, listed] = newestRows(rows);
    if (!listed)
        throw Error(Code::State, "no open state broadcast is stored for this group");
    Bytes stateObj = store.stateObject(listed->id);
    if (stateObj.empty())
        throw Error(Code::State, "the stored state broadcast is missing");

    Bytes serverId(8);
    do {
        randomBytes(serverId.data(), serverId.size());
    } while (serverId == shown->state->server);

    group::ServerFile file;
    file.group = group;
    file.title = shown->title;
    file.server = serverId;
    file.coordinator.address = coord->address;
    file.coordinator.label = coord->label;
    file.coordinator.chan = coord->chan;
    std::memcpy(file.coordinator.keys.data(), coord->keys.data(), file.coordinator.keys.size());
    file.state = std::move(stateObj);
    const std::string json = group::writeServerFile(file);

    Mailbox::Batch batch(mailbox);
    mailbox.setSetting(std::string(kServerTarget) + group, hex(serverId));
    dropState(mailbox, store, group, {});
    batch.commit();
    mark(group);
    return json;
}

void Groups::runHere(Mailbox &mailbox, const Vault &vault, const std::string &group,
                     int64_t /*nowMs*/) {
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !shown->state || !shown->receives)
        throw Error(Code::State, "the group has no live state yet");
    if (shown->settled.closed)
        throw Error(Code::State, "the group is closed");
    Entry &entry = entries_.at(group);
    if (entry.serverMode)
        throw Error(Code::State, "only the owner's app can take the coordinator back");
    const Identity *coord = identityOf(vault, shown->me) ? coordinatorKeys(entry, vault) : nullptr;
    if (!coord || shown->me != shown->state->list.owner)
        throw Error(Code::State, "only the owner can take the coordinator back");

    GroupStore store(mailbox);
    Mailbox::Batch batch(mailbox);
    mailbox.setSetting(std::string(kServerTarget) + group, "none");
    dropState(mailbox, store, group, {});
    batch.commit();
    mark(group);
}

int64_t Groups::order(Mailbox &mailbox, const Vault &vault, Entry &entry, group::Message message,
                      int64_t nowMs) {
    const Group &shown = entry.group;
    const group::Order &asked = message.order;
    const group::List &list = shown.settled.list;
    const bool served = !shown.state->server.empty();
    if (!served && !coordinatorKeys(entry, vault))
        throw Error(Code::State, "only the program of the owner runs the group");
    if (served && (shown.me != list.owner || !identityOf(vault, shown.me)))
        throw Error(Code::State, "only the owner can send orders to a server");
    // planNext() and writeState() do not look at what follows again: an order like that would
    // keep every state from being made.
    if (asked.kind == group::Kind::Private && list.members.size() > group::kMaxPrivateMembers)
        throw Error(Code::State, "a private group has no room for so many members");
    if (asked.changeKey && list.kind == group::Kind::Public)
        throw Error(Code::State, "a public group has no key to change");
    if (asked.admins) {
        std::set<std::string> admins(asked.admins->begin(), asked.admins->end());
        admins.erase(list.owner);
        if (admins.size() > group::kMaxAdmins)
            throw Error(Code::Argument, "a group has at most 10 admins");
        for (const auto &admin : admins)
            if (!list.members.count(admin))
                throw Error(Code::Argument, "only a member can be an admin");
    }
    if (asked.about && group::codePoints(*asked.about) > group::kMaxAbout)
        throw Error(Code::Argument, "the text about a group is longer than it may be");
    if (asked.doorCard && !asked.doorCard->empty() && !group::validDoorCard(*asked.doorCard))
        throw Error(Code::Argument, "invalid door card");
    if (asked.doorChecker && asked.doorChecker->size() > group::kMaxDoorCheckerBytes)
        throw Error(Code::Argument, "door checker of more than 16,384 bytes");
    if (asked.undo && asked.undo->admin == list.owner)
        throw Error(Code::Argument, "the owner does not undo themselves");
    // The owner's word to go on from a state is an order of its own: with another wish beside it,
    // one could not tell what the owner has agreed to.
    if (!asked.takeOver.empty() &&
        (asked.admins || asked.name || asked.about || asked.requests || asked.history ||
         asked.limits || asked.kind || !asked.allow.empty() || !asked.refuse.empty() ||
         asked.undo || asked.changeKey || asked.close || asked.doorCard || asked.doorChecker))
        throw Error(Code::Argument, "an order to go on from a state asks for nothing else");
    giveId(message);
    GroupStore store(mailbox);
    message.time = Sending::timeOf(store, entry, message, nowMs, lastSent_);
    GroupOut out;
    out.group = shown.address;
    out.cmd = message.cmd;
    out.kind = list.kind;
    out.body = group::writeMessage(message); // throws for what no program takes
    out.time = nowMs;
    const group::Settled was{list, {}, shown.settled.closed};
    int64_t row = 0;
    try {
        Mailbox::Batch batch(mailbox);
        row = store.addOut(out);
        // What it allows and refuses counts here at once.
        if (!asked.allow.empty() || !asked.refuse.empty()) {
            resettle(store, entry);
            tellLines(store, entry, was);
        }
        batch.commit();
    } catch (...) {
        forget(); // the batch has rolled back, and memory may be ahead of the mailbox
        throw;
    }
    lastSent_ = message.time;
    mark(out.group);
    return row;
}

bool Groups::unorder(Mailbox &mailbox, const Vault &vault, const GroupOut &row) {
    using State = GroupOut::State;
    if ((row.state != State::Waits && row.state != State::Works && row.state != State::Failed) ||
        !find(mailbox, vault, row.group))
        return false;
    // Before any state has come the group is no more than what asked for it: a creation that is
    // taken back takes it along.
    if (!row.kind && GroupStore(mailbox).states(row.group).empty()) {
        Mailbox::Batch batch(mailbox);
        discard(mailbox, row.group);
        batch.commit();
        forget(); // memory still has it
        return true;
    }
    Entry &entry = entries_.at(row.group);
    const group::Settled was{entry.group.settled.list, {}, entry.group.settled.closed};
    try {
        GroupStore store(mailbox);
        Mailbox::Batch batch(mailbox);
        store.removeOut(row.row);
        // The state that is worked on may carry it out. A failed one is in none.
        if (row.state != State::Failed)
            dropState(mailbox, store, row.group, {});
        resettle(store, entry);
        tellLines(store, entry, was);
        batch.commit();
    } catch (...) {
        forget();
        throw;
    }
    mark(row.group);
    return true;
}

bool Groups::dropState(Mailbox &mailbox, GroupStore &store, const std::string &group,
                       std::optional<int64_t> said) {
    using State = GroupOut::State;
    auto rows = store.outs(group);
    // One that is out and was made since may have it: then it cannot be taken back.
    if (said)
        for (const GroupOut &row : rows)
            if (Sending::isState(row) && row.state == State::Out && madeAt(row) >= *said)
                return false;
    for (GroupOut &row : rows)
        if (Sending::isState(row) && row.state != State::Out) {
            Sending::endJob(mailbox, root_, row);
            store.removeOut(row.row);
        } else if (isOrder(row) && row.state == State::Works) {
            put(store, row, State::Waits, GroupOut::Why::None, 0);
        }
    return true;
}

std::vector<group::Statement> Groups::Sending::droppedBy(const GroupStore &store,
                                                         const Entry &entry,
                                                         const std::set<std::string> &people) {
    auto rows = store.dropped(entry.group.address);
    std::erase_if(rows, [&people](const GroupStore::Dropped &row) {
        return !people.count(row.sender) || !group::isStatement(row.cmd) ||
               row.cmd == group::Cmd::Leave;
    });
    std::stable_sort(rows.begin(), rows.end(),
                     [](const auto &a, const auto &b) { return a.arrived > b.arrived; });
    if (rows.size() > kDroppedRead)
        rows.erase(rows.begin() + kDroppedRead, rows.end());
    std::vector<group::Statement> statements;
    // The scan has read these objects before without harm, so no note is made of them here.
    for (const auto &row : rows) {
        const auto key = entry.chans.find(row.chan);
        const auto object = cache_.object(row.object);
        if (key == entry.chans.end() || !object)
            continue;
        const auto read =
            Wire::decodeMessage(object->payload, {row.chan, true, key->second.keys.data()});
        if (!read)
            continue;
        const auto said = group::readMessage(read->message.body);
        if (!said)
            continue;
        if (auto statement = group::statementOf(*said, read->sender.address,
                                                std::min(object->received, row.arrived)))
            statements.push_back(std::move(*statement));
    }
    return statements;
}

// What the planner is given beside the book.
struct Groups::Sending::Material {
    group::Known known;
    std::vector<group::Given> given;
    std::vector<GroupOut *> rows; // of the orders in `given`, each at its place
};

// What the steps of the coordinator's part of one look share.
struct Groups::Sending::Running {
    std::optional<GroupOut> state; // the state that is worked on or is out
    std::vector<GroupOut> orders;
    std::vector<GroupStore::StateRow> states;
    const GroupStore::StateRow *newest = nullptr, *listed = nullptr; // into `states`
    Bytes newestBody;                // the SHA-256 of the body of `newest`; empty: there is none
    const Identity *keys = nullptr;  // of the coordinator
    bool runs = false;               // this program runs the group as it is
    bool served = false;             // the newest state names a server
    std::optional<Bytes> serverTarget; // pending hand-off (8 bytes) or take-back (empty)
    std::vector<GroupOut *> live;    // the orders but for those that have failed
    std::vector<GroupOut *> waiting; // those of them that wait to be carried out
    int64_t asked = 0;               // since when the members are asked; 0: not yet
    bool goesOn = false;             // the silent group goes on now
    Aside aside;                     // what this program keeps aside for the present gap
};

// The state row first, then the orders and the keys that are lacked, and then, while nothing stands
// in the way, the next state, or the newest one once more.
void Groups::Sending::coordinate(GroupStore &store, Entry &entry) {
    Group &shown = entry.group;
    Running run;
    std::vector<GroupOut> told; // the `owner` message
    std::vector<GroupOut> questions;
    for (GroupOut &row : store.outs(shown.address))
        if (isOrder(row))
            run.orders.push_back(std::move(row));
        else if (row.cmd == group::Cmd::Owner)
            told.push_back(std::move(row));
        else if (isQuestion(row))
            questions.push_back(std::move(row));
        else if (!row.cmd && !run.state)
            run.state = std::move(row);
        else if (!row.cmd)
            remove(store, row); // only a damaged mailbox has two
    run.keys = entry.serverMode ? coordinatorKeys(entry, vault_)
                                : (holdsIdentity(entry) ? coordinatorKeys(entry, vault_) : nullptr);
    run.served = shown.state && !shown.state->server.empty();
    run.states = store.states(shown.address);
    std::tie(run.newest, run.listed) = newestRows(run.states);
    if (entry.serverMode) {
        const auto *srv = groups_.serverFor(shown.address);
        const auto ss =
            srv ? groups_.evaluateServer(mailbox_, *srv, shown, run.newest, caughtUp(entry))
                : ServerState::Stopped;
        run.runs = run.keys && ss == ServerState::Running;
    } else {
        if (auto target = pendingServerTarget(mailbox_, shown.address)) {
            if (shown.state && shown.state->server == *target)
                mailbox_.setSetting(std::string(kServerTarget) + shown.address, "");
            else if (run.keys && !shown.settled.closed)
                run.serverTarget = std::move(target);
        }
        run.runs = run.keys && (!run.served || run.serverTarget.has_value());
    }
    shown.sentBy.clear();
    if (!run.runs) {
        shown.due.reset();
        shown.full = false;
    }
    if (!run.keys && !run.state && run.orders.empty()) {
        askForKeys(store, entry, run); // what was asked for is not any more
        tellOwner(store, entry, told, nullptr);
        askMembers(store, entry, questions, nullptr, nullptr); // there is none to ask any more
        return; // a group of others
    }
    if (run.newest) {
        run.newestBody = run.newest->seen.version.sha256;
        if (run.runs)
            shown.sentBy = run.newest->sentBy;
    }
    if (run.runs && shown.state && shown.receives && !shown.state->closed && shown.state->restored)
        loadAside(store, entry, run.aside);
    if (entry.turn.silent && !questions.empty())
        run.asked = askedSince(questions.front());
    endStateRow(store, entry, run);
    judgeOrders(store, entry, run);
    if (!run.runs && run.served && !entry.serverMode && holdsIdentity(entry) && shown.state &&
        shown.me == shown.state->list.owner)
        sendRemoteOrders(store, entry, run);
    askForKeys(store, entry, run);
    run.goesOn = goesOn(entry, run);
    // An idle program goes on by itself.
    if (const auto at = byItself(entry, run); at && *at > now_)
        wake(entry, *at);
    if (!hindered(store, entry, run))
        planState(store, entry, run);
    tellOwner(store, entry, told, run.runs ? run.keys : nullptr);
    askMembers(store, entry, questions, run.runs ? run.keys : nullptr, run.newest);
}

// A day after the members were asked first, if a state was alive while this mailbox had the group.
std::optional<int64_t> Groups::Sending::byItself(const Entry &entry, const Running &run) const {
    const bool alive = std::any_of(run.states.begin(), run.states.end(), [&](const auto &row) {
        return row.seen.last + group::kStateLife > entry.openedAt;
    });
    if (!entry.turn.silent || !entry.group.receives || !run.asked || !alive)
        return {};
    return run.asked + kDay;
}

// The one place that says it, which all others ask: once caught up, on an order that takes over the
// newest state, or when the time to go on by itself has come.
bool Groups::Sending::goesOn(const Entry &entry, const Running &run) const {
    if (!entry.turn.silent || !caughtUp(entry) || !entry.group.receives)
        return false;
    const auto when = byItself(entry, run);
    // A done order names no newest state: the state that carried it out is newer.
    return (when && *when <= now_) ||
           std::any_of(run.live.begin(), run.live.end(), [&](const GroupOut *order) {
               const auto said = group::readMessage(order->body);
               return said && said->order.takeOver == run.newestBody;
           });
}

// The state row goes when it is done with.
void Groups::Sending::endStateRow(GroupStore &store, Entry &entry, Running &run) {
    using State = GroupOut::State;
    std::optional<GroupOut> &state = run.state;
    if (!state)
        return;
    const int64_t published = madeAt(*state);
    const bool repeat = state->message == state->base; // it says the newest one again
    // A going-on state fits only while the group is silent, and a normal one only while it is live.
    const bool fits = isGoingOn(*state) == entry.turn.silent;
    bool gone = true;
    if (run.runs && state->state == State::Out) {
        const bool back = std::any_of(run.states.begin(), run.states.end(), [&](const auto &row) {
            return row.seen.version.sha256 == state->message && row.seen.last >= published;
        });
        if (back) {
            store.removeOut(state->row); // its job is Delivery's
            state.reset();
        } else if (state->out - now_ <= kAhead && now_ < state->out + kHour) {
            wake(entry, state->out + kHour);
            gone = false;
        } else {
            gone = caughtUp(entry); // lost
        }
    } else if (run.runs && fits && state->state == State::Works) {
        const bool news =
            std::any_of(run.orders.begin(), run.orders.end(),
                        [](const GroupOut &one) { return one.state == State::Waits; });
        if (state->base == run.newestBody && store.hasJob(state->job) && now_ - published < kDay &&
            published - now_ < kAhead && !news &&
            (!repeat || now_ >= run.newest->seen.last + group::kStateAgain)) {
            wake(entry, published + kDay);
            gone = false;
        }
    } else if (run.runs && fits && state->state == State::Waits &&
               state->why == GroupOut::Why::Later && pending(state->next)) {
        wake(entry, state->next);
        gone = false;
    }
    if (state && gone) {
        remove(store, *state);
        state.reset();
    }
    // A time that has passed, while what says something new is worked on. A row that could not be
    // made has no message.
    if (state && !repeat && !state->message.empty())
        entry.group.due = published;
}

// The orders, but for those that have failed.
void Groups::Sending::judgeOrders(GroupStore &store, Entry &entry, Running &run) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    Group &shown = entry.group;
    const group::Settled was{shown.settled.list, {}, shown.settled.closed};
    // Whether the newest state has gone on from the one whose body has this hash.
    const auto wentOn = [&](const Bytes &body) {
        const auto named = std::find_if(run.states.begin(), run.states.end(), [&](const auto &row) {
            return row.seen.version.sha256 == body;
        });
        return shown.receives && named != run.states.end() &&
               group::wentOnFrom(*shown.state, named->seen.version);
    };
    const std::string owner = shown.state ? shown.state->list.owner : shown.me;
    const bool remoteOrders = !run.runs && run.served && !entry.serverMode;
    bool failed = false;
    for (GroupOut &order : run.orders) {
        if (order.state == State::Failed)
            continue;
        if (!remoteOrders && run.state &&
            (order.state == State::Works || order.state == State::Out)) {
            put(store, order, run.state->state, run.state->why, run.state->next);
            run.live.push_back(&order);
            continue;
        }
        const auto said = group::readMessage(order.body);
        const bool valid = said && said->cmd == group::Cmd::Order;
        // The state that an order to take over names: a sent state of this gap that can be taken
        // over, or the newest one that a silent group goes on from.
        const Bytes *takes =
            valid && !said->order.takeOver.empty() ? &said->order.takeOver : nullptr;
        const bool takesLate = takes && takesSent(run.aside, *takes);
        const bool takesGoing = takes && !takesLate;
        const auto &applied = shown.book.state.applied;
        // Done: the newest state has it, or had it. A done one stays done when that state may have
        // dropped its tag: after 28 days, or because `applied` is full. One that takes over is done
        // also when the state went on from what it names, without it: another computer of the owner
        // was faster. One about a late state is done once that state is taken.
        if (valid && run.newest &&
            (std::count(applied.begin(), applied.end(), group::tagOf(owner, said->id)) ||
             (order.state == State::Done &&
              (takesGoing || run.newest->seen.first > order.time / 1000 + group::kStateLife ||
               applied.size() >= group::kMaxApplied)) ||
             (takesGoing && wentOn(*takes)) ||
             (takesLate && run.aside.sent->answer == GroupStore::Aside::Answer::Taken))) {
            if (run.newest->seen.last - order.time / 1000 > kOrderKept) {
                remove(store, order);
                continue;
            }
            put(store, order, State::Done, Why::None, 0);
            run.live.push_back(&order);
            continue;
        }
        if (takesGoing) {
            // It waits for the state that goes on from what it names. Else the list that the owner
            // has agreed to is not the one that would go on.
            if (run.runs && (!entry.turn.silent || *takes != run.newestBody)) {
                fail(store, order, Why::Gone);
                failed = true;
            } else {
                run.live.push_back(&order);
                run.waiting.push_back(&order);
            }
            continue;
        }
        std::optional<Why> why;
        if (!order.kind && !run.states.empty()) {
            // The group that was there is the one that stays, with the title of its state. That
            // of a list that is closed to this program is inside it.
            why = Why::Exists;
            if (shown.state) {
                store.setTitle(shown.address, shown.state->title);
                shown.title = shown.state->title;
            }
        } else if (run.newest && run.newest->seen.closed) {
            why = Why::Closed;
        } else if (!entry.serverMode && valid && run.newest &&
                   run.newest->seen.first - now_ < kAhead &&
                   run.newest->seen.first - said->time / 1000 > kOrderOld) {
            // Lost when a state had it. The first P, so that a state that is only said again is no
            // newer word; not a P far ahead, where one of two clocks is wrong.
            why = order.state == State::Done ? Why::Lost : Why::Old;
        } else if (valid && order.kind == group::Kind::Private &&
                   shown.book.state.kind == group::Kind::Public && !said->order.kind &&
                   (said->order.about || said->order.name)) {
            why = Why::Public; // nothing of the private time goes into a public state
        } else if (!valid) {
            why = Why::Gone;
        }
        if (why) {
            fail(store, order, *why);
            failed = true;
            continue;
        }
        if (!remoteOrders && order.state != State::Waits)
            put(store, order, State::Waits, Why::None, 0);
        run.live.push_back(&order);
        run.waiting.push_back(&order);
    }
    if (failed) {
        resettle(store, entry);
        tellLines(store, entry, was);
    }
}

void Groups::Sending::sendRemoteOrders(GroupStore &store, Entry &entry, Running &run) {
    using State = GroupOut::State;
    constexpr int64_t kRepeat = 14 * kDay;
    for (GroupOut *order : run.waiting) {
        if (order->state == State::Out) {
            if (order->out - now_ <= kAhead && now_ - order->out < kRepeat) {
                wake(entry, order->out + kRepeat);
                continue;
            }
            order->state = State::Waits;
            order->job.clear();
            order->out = 0;
            store.setOut(*order);
        }
        if (order->state == State::Works) {
            if (store.hasJob(order->job) && now_ - madeAt(*order) < kDay &&
                madeAt(*order) - now_ < kAhead) {
                wake(entry, madeAt(*order) + kDay);
                continue;
            }
            unmake(store, *order);
        }
        if (!putOff(entry, *order))
            make(store, entry, *order, order->body, 0, run.orders);
    }
}

// The public keys that a private group lacks (docs/groups.md, "A new state is due"): of whoever
// stands in its newest state without one, is still on the list, and is not known to this program.
// The first request goes out an hour after that is seen, because the node often has the key
// already, and then one a day. Who is not lacked any more has no row.
void Groups::Sending::askForKeys(GroupStore &store, Entry &entry, const Running &run) {
    const Group &shown = entry.group;
    const group::List &state = shown.book.state;
    const bool asks = run.runs && !shown.settled.closed && state.kind == group::Kind::Private;
    if (asks && noNextState(entry, run))
        return; // nothing can be told of them now
    std::set<std::string> lacking;
    if (asks)
        for (const auto &[person, member] : state.members)
            if (member.key.empty() && shown.settled.list.members.count(person))
                lacking.insert(person);
    if (!lacking.empty()) {
        const auto people = store.people(shown.address);
        std::erase_if(lacking, [&](const std::string &person) {
            const auto kept = people.find(person);
            return (kept != people.end() && !kept->second.key.empty()) || keysOf(person);
        });
    }
    auto rows = store.awaited(shown.address);
    bool fresh = false; // somebody is asked for who was not before
    for (const auto &person : lacking) {
        const auto row = rows.find(person);
        int64_t next = now_ + kHour;
        if (row == rows.end()) {
            fresh = true;
            store.await(shown.address, person, next);
        } else {
            next = row->second;
            rows.erase(row);
            if (!pending(next)) {
                NetworkJob job;
                job.kind = "getpubkey";
                job.address = person;
                job.expires = now_ + kDay;
                job.payload = Wire::getPubkey(person, job.expires);
                mailbox_.addJob(std::move(job));
                next = now_ + kDay;
                store.await(shown.address, person, next);
            }
        }
        wake(entry, next);
    }
    for (const auto &[person, next] : rows)
        store.await(shown.address, person, 0);
    // What the node has already is read again, for the keys of the new ones.
    if (fresh)
        Delivery::rereadKept(mailbox_);
}

// Whether no next state can be made of what is here: the program has not read all there is, or
// the newest state is not listed, is too old, or comes from a clock far ahead of this one.
bool Groups::Sending::noNextState(const Entry &entry, const Running &run) const {
    const GroupStore::StateRow *newest = run.newest;
    return !caughtUp(entry) ||
           (newest && (!entry.group.receives || now_ - newest->seen.last >= group::kStateLife ||
                       newest->seen.last - now_ >= kAhead));
}

// An address is the hash of its keys, so a key that has run out is as good.
std::optional<group::PublicKeys> Groups::Sending::keysOf(const std::string &person) const {
    if (const Identity *identity = identityOf(vault_, person))
        return group::publicKeys(*identity);
    const auto stored = mailbox_.publicKey(person, 0);
    if (!stored)
        return {};
    try {
        group::PublicKeys keys{group::compressed(stored->signingKey),
                               group::compressed(stored->encryptionKey)};
        if (group::keysMake(person, keys))
            return keys;
    } catch (const Error &) {
        // What is no public key concerns this person alone.
    }
    return {};
}

void Groups::Sending::addKnownKeys(group::Known &known, const std::set<std::string> &people) const {
    for (const auto &person : people) {
        const auto had = known.people.find(person);
        if (had != known.people.end() && !had->second.key.empty())
            continue;
        if (const auto keys = keysOf(person))
            known.people[person].key = keys->encryption;
    }
}

// What stands in the way of the next state: one that is worked on, or what keeps any from being
// made. The orders that wait say which.
bool Groups::Sending::hindered(GroupStore &store, Entry &entry, const Running &run) {
    using Why = GroupOut::Why;
    Group &shown = entry.group;
    // Of a silent group no state goes out but the one that it goes on with. Until that one is made,
    // what waits waits for the members.
    if (entry.turn.silent && (!run.goesOn || (run.state && !isGoingOn(*run.state)))) {
        tellWaiting(store, run.waiting, caughtUp(entry) ? Why::Members : Why::Network, 0);
        if (caughtUp(entry)) {
            shown.due = byItself(entry, run);
            shown.full = false;
        }
        return true;
    }
    if (run.state) {
        if (run.state->state == GroupOut::State::Waits)
            tellWaiting(store, run.waiting, Why::Later, run.state->next);
        else
            tellWaiting(store, run.waiting, Why::None, 0);
        return true;
    }
    if (run.goesOn)
        return false; // the newest state is as old as the silence, which is no hindrance here
    const bool asked = std::any_of(run.waiting.begin(), run.waiting.end(),
                                   [](const GroupOut *one) { return !one->kind; });
    const GroupStore::StateRow *newest = run.newest;
    if (!run.runs || (run.states.empty() && !asked) || noNextState(entry, run)) {
        if (!run.served || entry.serverMode)
            tellWaiting(store, run.waiting, Why::Network, 0);
        // What can not be made has no time to go out at.
        if (caughtUp(entry)) {
            shown.due.reset();
            shown.full = false;
        }
        if (newest && newest->seen.last - now_ >= kAhead)
            wake(entry, newest->seen.last - kAhead + 1);
        return true;
    }
    return false;
}

// What the planner is given beside the book: what is known of the people, the tags that have stood
// for long, the orders, and what was dropped of those whom an order makes admins.
Groups::Sending::Material Groups::Sending::materialFor(GroupStore &store, Entry &entry,
                                                       const Running &run,
                                                       const group::State &current,
                                                       const group::Book &book) {
    Group &shown = entry.group;
    std::vector<group::Tag> tags = book.state.applied;
    tags.insert(tags.end(), book.state.held.begin(), book.state.held.end());
    store.noteTags(shown.address, tags, now_);
    Material material;
    group::Known &known = material.known;
    known.people = store.people(shown.address);
    known.old = store.tagsSince(shown.address, now_ - group::kStateLife);
    std::set<std::string> admins; // whom an order that is not done makes admins
    bool toPrivate = false;       // an order that is not done makes it private
    const std::string owner = shown.state ? shown.state->list.owner : shown.me;
    for (GroupOut *order : run.live)
        if (auto one = givenOf(owner, *order)) {
            toPrivate |= !one->done && one->order.kind == group::Kind::Private;
            if (!one->done && one->order.admins)
                for (const auto &admin : *one->order.admins)
                    if (admin != current.list.owner &&
                        !std::count(current.list.admins.begin(), current.list.admins.end(), admin))
                        admins.insert(admin);
            material.given.push_back(std::move(*one));
            material.rows.push_back(order);
        }
    if (!admins.empty())
        known.dropped = droppedBy(store, entry, admins);
    // Keys that the states lack are looked up: always for the admins, for whom a public group wraps
    // its box too, and while the group is private, or an order makes it so, for everybody a state
    // had as a member.
    std::set<std::string> people = admins;
    people.insert(current.list.admins.begin(), current.list.admins.end());
    if (toPrivate || current.list.kind == group::Kind::Private) {
        for (const auto &[person, member] : known.people)
            people.insert(person);
        for (const auto &[person, member] : current.list.members)
            people.insert(person);
    }
    addKnownKeys(known, people);
    return material;
}

// Whatever the planning or the writing of a state throws concerns this group alone: its row waits.
void Groups::Sending::stateLater(GroupStore &store, Entry &entry, const Running &run,
                                 GroupOut &row) {
    row.state = GroupOut::State::Waits;
    row.why = GroupOut::Why::Later;
    row.next = now_ + kHour;
    store.addOut(row);
    wake(entry, row.next);
    tellWaiting(store, run.waiting, GroupOut::Why::Later, row.next);
}

// Plans the next state, and makes it when it is due, or says the newest one once more.
void Groups::Sending::planState(GroupStore &store, Entry &entry, Running &run) {
    Group &shown = entry.group;
    // What the next state is planned from: before the first one, the group as it is about to be.
    std::optional<group::State> fresh;
    group::Book started;
    if (run.states.empty()) {
        const auto creation = std::find_if(run.waiting.begin(), run.waiting.end(),
                                           [](const GroupOut *one) { return !one->kind; });
        const auto kind = group::readMessage((*creation)->body)->order.kind;
        fresh = group::newGroup(*identityOf(vault_, shown.me), *run.keys, shown.title,
                                kind.value_or(group::Kind::Private), now_);
        started = group::newBook(*fresh, shown.address, now_);
    }
    std::optional<group::State> over;
    group::Book overBook;
    if (!run.states.empty())
        over = takeOverSent(store, entry, run.aside, run.live, run.waiting);
    if (over) {
        overBook = shown.book;
        overBook.state = over->list;
        overBook.requests = over->requests;
    }
    const group::State &current = over ? *over : (fresh ? *fresh : *shown.state);
    const group::Book &book = over ? overBook : (fresh ? started : shown.book);
    const Material material = materialFor(store, entry, run, current, book);

    // The row of the state that is planned here.
    GroupOut row;
    row.group = shown.address;
    if (!run.states.empty())
        row.kind = shown.settled.list.kind;
    row.time = now_ * 1000;
    row.base = run.newestBody;
    row.expires = now_ + group::kStateLife;
    row.earlier = entry.turn.silent; // marks the state that a silent group goes on with
    std::optional<group::Planned> planned;
    try {
        planned = group::planNext(current, book, material.given, material.known, now_);
    } catch (const std::exception &) {
        stateLater(store, entry, run, row);
        return;
    }
    // An order that a private group has no room for has failed.
    if (!planned->crowded.empty()) {
        const group::Settled was{shown.settled.list, {}, shown.settled.closed};
        for (const size_t place : planned->crowded)
            fail(store, *material.rows[place], GroupOut::Why::Crowd);
        std::erase_if(run.waiting,
                      [](const GroupOut *one) { return one->state == GroupOut::State::Failed; });
        resettle(store, entry);
        tellLines(store, entry, was);
    }
    // Naming a newer sent state in `restored` is a reason of its own, an hour after the last P.
    if (!entry.turn.silent && !current.closed && namesSent(run.aside, current)) {
        const int64_t soon = group::currentOf(book).last + kHour;
        planned->at = std::min(soon, planned->at.value_or(soon));
    }
    // A silent group that gets this far goes on, taking over a closed state closes at once, and a
    // pending server hand-off or take-back publishes immediately.
    const bool silent = entry.turn.silent;
    const bool closing = over && planned->closed;
    const bool handOff = run.serverTarget.has_value();
    shown.due = silent || closing || handOff ? now_ : planned->at;
    shown.full = planned->full;
    // The next state, when it is due; else, 14 days after the last P, the newest one once more.
    const bool due = silent || closing || handOff || (planned->at && *planned->at <= now_);
    if (planned->at && !due)
        wake(entry, *planned->at);
    if (!due && !(run.listed && now_ >= run.newest->seen.last + group::kStateAgain)) {
        if (run.newest)
            wake(entry, run.newest->seen.last + group::kStateAgain);
        return;
    }
    makeState(store, entry, run, current, *planned, std::move(row), due);
}

// Makes the object of the state that was planned, or of the newest one once more, and its job. The
// orders that wait are in it.
void Groups::Sending::makeState(GroupStore &store, Entry &entry, const Running &run,
                                const group::State &current, const group::Planned &planned,
                                GroupOut row, bool due) {
    if (made_ == kMaking) {
        entry.turn.marked = true; // its turn is the next tick's
        tellWaiting(store, run.waiting,
                    entry.turn.silent ? GroupOut::Why::Members : GroupOut::Why::None, 0);
        return;
    }
    ++made_;
    const Bytes last = due ? Bytes() : store.stateObject(run.listed->id);
    Bytes object;
    // The state of a silent group goes far beyond what it goes on from (kGap), and a normal one
    // names a newer sent state of its gap in `restored`.
    const auto next = [&] {
        group::State state = group::stateFrom(current, planned, *run.keys);
        if (run.serverTarget)
            state.server = *run.serverTarget;
        if (entry.turn.silent)
            return group::goingOn(std::move(state), *entry.group.state);
        if (namesSent(run.aside, state))
            state.restored = {run.aside.sent->version.rev, run.aside.sent->version.sha256,
                              state.restored->next};
        return state;
    };
    try {
        const std::string body = due ? group::writeState(next(), *run.keys, group::Seal::draw())
                                     : Wire::decodeBroadcast(last, entry.group.address)
                                           .value()
                                           .message.body; // as it was
        object = Wire::encodeBroadcast(*run.keys, "", body, row.expires);
        row.message = hash(Digest::Sha256, view(body));
    } catch (const std::exception &) {
        stateLater(store, entry, run, row);
        return;
    }
    row.state = GroupOut::State::Works;
    row.row = store.addOut(row);
    if (entry.turn.silent && !planned.closed)
        keepGoingBase(store, entry.group.address, run.listed);
    NetworkJob job;
    job.kind = "group";
    job.address = std::to_string(row.row);
    job.payload = std::move(object);
    job.expires = row.expires;
    row.job = mailbox_.addJob(std::move(job));
    store.setOut(row);
    wake(entry, now_ + kDay); // it is a day old then
    // An order that waits makes a state due, so it is in this one. Its row is written also where it
    // works already, as its time is new: put() does not look at that.
    for (GroupOut *order : run.waiting) {
        order->state = GroupOut::State::Works;
        order->why = GroupOut::Why::None;
        order->next = 0;
        // The row is about to lose the moment when the order was given. An order that was dated
        // ahead of that moment is dated back to it here: an allow is for what had arrived by then.
        int64_t given = order->time;
        if (auto said = group::readMessage(order->body)) {
            given = std::min(said->time, order->time);
            if (said->time != given) {
                said->time = given;
                order->body = group::writeMessage(*said);
            }
        }
        // Its tag stands in `applied` for the 28 days after this time. Not before the moment of
        // giving, also with a clock that has stepped back: that moment is lost otherwise.
        order->time = std::max(row.time, given);
        store.setOut(*order);
    }
}
} // namespace bmc
