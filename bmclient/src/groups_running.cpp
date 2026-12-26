// The owner's program runs a group (docs/groups.md, "The next state"): a new group, the orders that
// send() takes and cancel() takes back, and the coordinator's part of a look, which makes the next
// state, or says the newest one again, when its time has come. A state that is in work is a row of
// the outbox without a command, one at a time, and an order is a row of it too.
#include "group_json.h"
#include "group_undo.h"
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/hash.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <exception>
#include <map>
#include <set>
#include <tuple>

namespace bmc {
namespace {
// A done order goes this long after the P of the state that carried it out: a day after
// Groups::Reading has forgotten the statements of that time.
constexpr int64_t kOrderKept = 36 * kDay;
// An order that no state has carried out for this long is not carried out any more.
constexpr int64_t kOrderOld = 28 * kDay;
// Of the statements that were dropped, the newest that the planner is given.
constexpr size_t kDroppedRead = 2000;
// A public key that has not come by then is not asked for any more.
constexpr int64_t kKeyWait = 28 * kDay;

bool isOrder(const GroupOut &row) {
    return row.cmd == group::Cmd::Order;
}
// An order as the planner takes it; nullopt for a body that no program takes.
std::optional<group::Given> givenOf(const std::string &owner, const GroupOut &row) {
    auto said = group::readMessage(row.body);
    if (!said || said->cmd != group::Cmd::Order)
        return {};
    return group::Given{{row.time, group::tagOf(owner, said->id)},
                        std::move(said->order),
                        row.state == GroupOut::State::Done};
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
// Who of these rows has been let in since their row was made: a state has an `add` of them that is
// later, by an admin or by the owner's other computer, and the list says what has become of that.
// Only an `add` tells it: of a removal that a state lists nobody can tell whether it counted or the
// owner refused it.
std::set<std::string> letInSince(const group::Book &book, const std::vector<group::Fate> &fates,
                                 const std::vector<GroupOut> &rows) {
    std::map<std::string, int64_t> made; // when the row of each person was made
    for (const GroupOut &row : rows)
        made.emplace(row.person, row.time);
    std::set<std::string> since;
    for (size_t i = 0; i < book.statements.size() && i < fates.size(); ++i) {
        const group::Statement &said = book.statements[i].statement;
        if (said.act != group::Cmd::Add || fates[i] != group::Fate::Done)
            continue;
        if (const auto row = made.find(said.address); row != made.end() && said.time > row->second)
            since.insert(said.address);
    }
    return since;
}
} // namespace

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

    const auto rows = store.groups();
    const auto here = std::find_if(rows.begin(), rows.end(), [&order](const GroupStore::Row &row) {
        return row.address == order.group;
    });
    if (here != rows.end()) {
        // Only what has neither a state nor an order that asks for one can be made: as after a
        // creation that was taken back.
        const auto outbox = store.outs(order.group);
        const bool asked = std::any_of(outbox.begin(), outbox.end(), [](const GroupOut &one) {
            return isOrder(one) && !one.kind;
        });
        if (here->me != owner || asked || !store.states(order.group).empty())
            throw Error(Code::State, "this mailbox has the group already");
    }
    // What the scan has passed is looked through again, with the group in it.
    const GroupPass passed{0, mailbox.checkpoint()};
    Mailbox::Batch batch(mailbox);
    if (here != rows.end()) {
        store.setTitle(order.group, title);
        store.setPass(order.group, passed);
        store.setLetters(order.group, passed);
    } else {
        store.add({order.group, owner, title, nowMs / 1000, passed, passed});
    }
    store.addOut(order);
    batch.commit();
    forget(); // what is in memory does not have it, or has another title
    load(mailbox);
    return order.group;
}

int64_t Groups::order(Mailbox &mailbox, const Vault &vault, Entry &entry, group::Message message,
                      int64_t nowMs) {
    const Group &shown = entry.group;
    const group::Order &asked = message.order;
    const group::List &list = shown.settled.list;
    if (!coordinatorKeys(entry, vault))
        throw Error(Code::State, "only the program of the owner runs the group");
    if (!shown.state->server.empty())
        throw Error(Code::State, "a server runs this group");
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
    if (asked.undo && asked.undo->admin == list.owner)
        throw Error(Code::Argument, "the owner does not undo themselves");
    if (!asked.takeOver.empty())
        throw Error(Code::Argument, "a program takes no group over");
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
            if (!row.cmd && row.state == State::Out && madeAt(row) >= *said)
                return false;
    for (GroupOut &row : rows)
        if (!row.cmd && row.state != State::Out) {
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
    std::vector<GroupOut> keyRows; // those that wait for a public key, and those that gave up
    std::vector<GroupStore::StateRow> states;
    const GroupStore::StateRow *newest = nullptr, *listed = nullptr; // into `states`
    Bytes newestBody;                // the SHA-256 of the body of `newest`; empty: there is none
    const Identity *keys = nullptr;  // of the coordinator
    bool runs = false;               // this program runs the group as it is
    std::vector<GroupOut *> live;    // the orders but for those that have failed
    std::vector<GroupOut *> waiting; // those of them that wait to be carried out
};

// The state row first, then the orders and the rows that wait for a key, and then, while nothing
// stands in the way, the next state, or the newest one once more.
void Groups::Sending::coordinate(GroupStore &store, Entry &entry) {
    Group &shown = entry.group;
    Running run;
    for (GroupOut &row : store.outs(shown.address))
        if (isOrder(row))
            run.orders.push_back(std::move(row));
        else if (row.awaitsKey())
            run.keyRows.push_back(std::move(row));
        else if (!row.cmd && !run.state)
            run.state = std::move(row);
        else if (!row.cmd)
            remove(store, row); // only a damaged mailbox has two
    run.keys = holdsIdentity(entry) ? coordinatorKeys(entry, vault_) : nullptr;
    const bool served = shown.state && !shown.state->server.empty();
    run.runs = run.keys && !served;
    if (!run.runs) {
        shown.due.reset();
        shown.full = false;
    }
    if (!run.keys && !run.state && run.orders.empty() && run.keyRows.empty())
        return; // a group of others
    run.states = store.states(shown.address);
    std::tie(run.newest, run.listed) = newestRows(run.states);
    if (run.newest)
        run.newestBody = run.newest->seen.version.sha256;
    endStateRow(store, entry, run);
    judgeOrders(store, entry, run);
    judgeKeyRows(store, entry, run);
    if (!hindered(store, entry, run))
        planState(store, entry, run);
}

// The state row goes when it is done with.
void Groups::Sending::endStateRow(GroupStore &store, Entry &entry, Running &run) {
    using State = GroupOut::State;
    std::optional<GroupOut> &state = run.state;
    if (!state)
        return;
    const int64_t published = madeAt(*state);
    const bool repeat = state->message == state->base; // it says the newest one again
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
    } else if (run.runs && state->state == State::Works) {
        const bool news =
            std::any_of(run.orders.begin(), run.orders.end(),
                        [](const GroupOut &one) { return one.state == State::Waits; });
        if (state->base == run.newestBody && store.hasJob(state->job) && now_ - published < kDay &&
            published - now_ < kAhead && !news &&
            (!repeat || now_ >= run.newest->seen.last + group::kStateAgain)) {
            wake(entry, published + kDay);
            gone = false;
        }
    } else if (run.runs && state->state == State::Waits && state->why == GroupOut::Why::Later &&
               pending(state->next)) {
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
    bool failed = false;
    for (GroupOut &order : run.orders) {
        if (order.state == State::Failed)
            continue;
        if (run.state && (order.state == State::Works || order.state == State::Out)) {
            put(store, order, run.state->state, run.state->why, run.state->next);
            run.live.push_back(&order);
            continue;
        }
        const auto said = group::readMessage(order.body);
        const bool valid = said && said->cmd == group::Cmd::Order;
        const auto &applied = shown.book.state.applied;
        // Done: the newest state has it, or had it. It waits again only when a state that was made
        // at the same time has won.
        if (valid && run.newest &&
            (std::count(applied.begin(), applied.end(), group::tagOf(shown.me, said->id)) ||
             (order.state == State::Done &&
              (run.newest->seen.first > order.time / 1000 + 2 * kDay ||
               applied.size() >= group::kMaxApplied)))) {
            if (run.newest->seen.last - order.time / 1000 > kOrderKept) {
                remove(store, order);
                continue;
            }
            put(store, order, State::Done, Why::None, 0);
            run.live.push_back(&order);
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
        } else if (valid && run.newest && run.newest->seen.last - now_ < kAhead &&
                   run.newest->seen.last - said->time / 1000 > kOrderOld) {
            why = Why::Old; // not by a P far ahead: there one of two clocks is wrong
        } else if (!valid) {
            why = Why::Gone;
        }
        if (why) {
            fail(store, order, *why);
            failed = true;
            continue;
        }
        if (order.state == State::Done) // another state has won, without it
            put(store, order, State::Waits, Why::None, 0);
        run.live.push_back(&order);
        run.waiting.push_back(&order);
    }
    if (failed) {
        resettle(store, entry);
        tellLines(store, entry, was);
    }
}

// The rows that wait for a public key. One goes when there is no reason to ask any more: without
// the coordinator's keys or with a server that runs the group, when it is closed, and when the
// person is banned, on the list, let in since the row was made (letInSince()), or out by now.
// While the group is still public and a state is on its way, that state has not left them out yet,
// and a row whose person is on the list waits for it. Else the key makes it the owner's add, or a
// request for it goes out; and where no next state could be made, nothing happens to the rows
// either.
void Groups::Sending::judgeKeyRows(GroupStore &store, Entry &entry, Running &run) {
    // Without a state nothing can be told of them, as only a damaged mailbox has a row then.
    if (run.keyRows.empty() || !entry.group.state)
        return;
    const Group &shown = entry.group;
    const bool notBack = shown.book.state.kind == group::Kind::Public && run.state;
    const bool gone = !run.runs || shown.settled.closed;
    const auto out = gone ? std::set<std::string>() : putOutSince(store, entry, run.keyRows);
    const auto since = letInSince(shown.book, shown.settled.fates, run.keyRows);
    std::vector<GroupOut> kept;
    for (GroupOut &row : run.keyRows) {
        const group::List &list = shown.settled.list;
        const bool banned = list.banned && list.banned->count(row.person);
        const bool isIn = !notBack && list.members.count(row.person);
        if (gone || banned || isIn || since.count(row.person) || out.count(row.person))
            remove(store, row);
        else
            kept.push_back(std::move(row));
    }
    run.keyRows = std::move(kept);
    if (noNextState(entry, run))
        return;
    for (GroupOut &row : run.keyRows) {
        const group::List &list = shown.settled.list;
        if (row.state != GroupOut::State::Waits || list.members.count(row.person))
            continue; // it has failed, or they are a member still
        const size_t room = list.kind == group::Kind::Private ? group::kMaxPrivateMembers
                                                              : group::kMaxPublicMembers;
        const auto keys = keysOf(row.person);
        if (keys && list.members.size() < room)
            addKeyed(store, entry, row, *keys);
        else
            askForKey(store, entry, row, !keys);
    }
}

// Whether no next state can be made of what is here: the program has not read all there is, or
// the newest state is not listed, is too old, or comes from a clock far ahead of this one.
bool Groups::Sending::noNextState(const Entry &entry, const Running &run) const {
    const GroupStore::StateRow *newest = run.newest;
    return !caughtUp(entry) ||
           (newest && (!entry.group.receives || now_ - newest->seen.last >= group::kStateLife ||
                       newest->seen.last - now_ >= kAhead));
}

// The whole book says it, with all orders of the outbox, so that what the owner has taken back
// does not count. No time is compared: what was said before the switch may have come after it.
std::set<std::string> Groups::Sending::putOutSince(const GroupStore &store, const Entry &entry,
                                                   const std::vector<GroupOut> &rows) const {
    const Group &shown = entry.group;
    group::Known known;
    known.people = store.people(shown.address);
    group::Book book = shown.book;
    // Each with the entry that a state had of them: whom an admin has let in goes where that
    // admin's words are taken back.
    for (const GroupOut &row : rows)
        if (const auto had = known.people.find(row.person); had != known.people.end())
            book.state.members.try_emplace(row.person, had->second);
    const auto settled =
        group::settleUndone(book, givenBy(shown.me, store.outs(shown.address)), known, now_);
    std::set<std::string> out;
    for (const GroupOut &row : rows)
        if (!settled.list.members.count(row.person))
            out.insert(row.person);
    return out;
}

// The owner's add of somebody whose key has come: from now on a statement like any other.
void Groups::Sending::addKeyed(GroupStore &store, Entry &entry, GroupOut &row,
                               const group::PublicKeys &keys) {
    const Group &shown = entry.group;
    group::Message add;
    add.cmd = group::Cmd::Add;
    add.group = shown.address;
    add.address = row.person;
    add.keys = keys;
    giveId(add);
    add.time = timeOf(store, entry, add, now_ * 1000, groups_.lastSent_);
    const group::Settled was{shown.settled.list, {}, shown.settled.closed};
    row.body = group::writeMessage(add);
    row.time = now_ * 1000;
    row.why = GroupOut::Why::None;
    row.next = 0;
    store.setOut(row);
    groups_.lastSent_ = add.time;
    resettle(store, entry); // the group is due again, so it goes out with the next tick
    tellLines(store, entry, was);
}

// A request for the key goes out once a day, the first an hour after the row was made, because the
// node often has the key already. After 28 days the row has failed. `unknown`: the key is not here;
// where it is, only room is missing, and the row waits for that and asks for nothing.
void Groups::Sending::askForKey(GroupStore &store, Entry &entry, GroupOut &row, bool unknown) {
    // One that a clock far ahead has made is made now.
    if (row.time / 1000 - now_ >= kAhead) {
        row.time = now_ * 1000;
        row.next = now_ + kHour;
        store.setOut(row);
    }
    const int64_t end = row.time / 1000 + kKeyWait;
    if (now_ >= end) {
        fail(store, row, unknown ? GroupOut::Why::Key : GroupOut::Why::Crowd);
        return;
    }
    wake(entry, end);
    if (!unknown) {
        hold(store, row, GroupOut::Why::Crowd, 0);
        return;
    }
    if (!pending(row.next)) {
        NetworkJob job;
        job.kind = "getpubkey";
        job.address = row.person;
        job.expires = now_ + kDay;
        job.payload = Wire::getPubkey(row.person, job.expires);
        mailbox_.addJob(std::move(job));
        hold(store, row, GroupOut::Why::Key, now_ + kDay);
    }
    wake(entry, row.next);
}

// The rows of whoever the state that was just made leaves out for want of a key. Somebody who
// still waits from an earlier time keeps the row that they have. With the rows what the node has
// already is read again, for the keys.
void Groups::Sending::waitForKeys(GroupStore &store, Entry &entry,
                                  const std::vector<std::string> &keyless,
                                  const std::vector<GroupOut> &rows) {
    for (const auto &person : keyless) {
        if (std::any_of(rows.begin(), rows.end(),
                        [&person](const GroupOut &one) { return one.person == person; }))
            continue;
        GroupOut row;
        row.group = entry.group.address;
        row.cmd = group::Cmd::Add;
        // Their place on the list is from the public time: nothing of the private one is in the
        // add, so it goes into a public chan too, whenever the key comes.
        row.kind = group::Kind::Public;
        row.person = person;
        row.time = now_ * 1000;
        row.why = GroupOut::Why::Key;
        row.next = now_ + kHour;
        store.addOut(row);
        wake(entry, row.next);
    }
    if (!keyless.empty())
        Delivery::rereadKept(mailbox_);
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
    if (run.state) {
        if (run.state->state == GroupOut::State::Waits)
            tellWaiting(store, run.waiting, Why::Later, run.state->next);
        else
            tellWaiting(store, run.waiting, Why::None, 0);
        return true;
    }
    const bool asked = std::any_of(run.waiting.begin(), run.waiting.end(),
                                   [](const GroupOut *one) { return !one->kind; });
    const GroupStore::StateRow *newest = run.newest;
    if (!run.runs || (run.states.empty() && !asked) || noNextState(entry, run)) {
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
    for (GroupOut *order : run.live)
        if (auto one = givenOf(shown.me, *order)) {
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
    // A private group holds nobody without a key. What its rows lack is looked up: always for the
    // admins, for whom a public group wraps its box too, and while an order makes the group private
    // for everybody a state had as a member.
    std::set<std::string> people = admins;
    people.insert(current.list.admins.begin(), current.list.admins.end());
    if (toPrivate)
        for (const auto &[person, member] : known.people)
            people.insert(person);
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
    const group::State &current = fresh ? *fresh : *shown.state;
    const group::Book &book = fresh ? started : shown.book;
    const Material material = materialFor(store, entry, run, current, book);

    // The row of the state that is planned here.
    GroupOut row;
    row.group = shown.address;
    if (!run.states.empty())
        row.kind = shown.settled.list.kind;
    row.time = now_ * 1000;
    row.base = run.newestBody;
    row.expires = now_ + group::kStateLife;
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
    shown.due = planned->at;
    shown.full = planned->full;
    // The next state, when it is due; else, 14 days after the last P, the newest one once more.
    const bool due = planned->at && *planned->at <= now_;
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
        tellWaiting(store, run.waiting, GroupOut::Why::None, 0);
        return;
    }
    ++made_;
    const Bytes last = due ? Bytes() : store.stateObject(run.listed->id);
    Bytes object;
    try {
        const std::string body =
            due ? group::writeState(group::stateFrom(current, planned, *run.keys), *run.keys,
                                    group::Seal::draw())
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
    NetworkJob job;
    job.kind = "group";
    job.address = std::to_string(row.row);
    job.payload = std::move(object);
    job.expires = row.expires;
    row.job = mailbox_.addJob(std::move(job));
    store.setOut(row);
    wake(entry, now_ + kDay); // it is a day old then
    // Only a state that was planned here leaves somebody out: one said again is as it was.
    if (due)
        waitForKeys(store, entry, planned.keyless, run.keyRows);
    // An order that waits makes a state due, so it is in this one. Its row is written also where it
    // works already, as its time is new: put() does not look at that.
    for (GroupOut *order : run.waiting) {
        order->state = GroupOut::State::Works;
        order->why = GroupOut::Why::None;
        order->next = 0;
        order->time = row.time; // its tag stands in `applied` for the 28 days after that
        store.setOut(*order);
    }
}
} // namespace bmc
