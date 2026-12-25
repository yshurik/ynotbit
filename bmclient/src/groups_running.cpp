// The owner's program runs a group (docs/groups.md, "The next state"): a new group, the orders that
// send() takes and cancel() takes back, and the coordinator's part of a look, which makes the next
// state, or says the newest one again, when its time has come. A state that is in work is a row of
// the outbox without a command, one at a time, and an order is a row of it too.
#include "group_json.h"
#include "groups_sending.h"
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/hash.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <exception>
#include <set>

namespace bmc {
namespace {
// A done order goes this long after the P of the state that carried it out: a day after
// Groups::Reading has forgotten the statements of that time.
constexpr int64_t kOrderKept = 36 * kDay;
// An order that no state has carried out for this long is not carried out any more.
constexpr int64_t kOrderOld = 28 * kDay;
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

// The steps are those of the brief of this part: the state row first, then the orders, and then,
// while nothing stands in the way, the next state, or the newest one once more.
void Groups::Sending::coordinate(GroupStore &store, Entry &entry) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    Group &shown = entry.group;
    auto rows = store.outs(shown.address);
    std::optional<GroupOut> state;
    std::vector<GroupOut> orders;
    for (GroupOut &row : rows)
        if (isOrder(row))
            orders.push_back(std::move(row));
        else if (!row.cmd && !state)
            state = std::move(row);
        else if (!row.cmd)
            remove(store, row); // only a damaged mailbox has two
    const Identity *keys = holdsIdentity(entry) ? coordinatorKeys(entry, vault_) : nullptr;
    const bool served = shown.state && !shown.state->server.empty();
    const bool runs = keys && !served; // this program runs the group as it is
    if (!runs) {
        shown.due.reset();
        shown.full = false;
    }
    if (!keys && !state && orders.empty())
        return; // a group of others
    const auto states = store.states(shown.address);
    const auto [newest, listed] = newestRows(states);
    const Bytes newestBody = newest ? newest->seen.version.sha256 : Bytes();

    // The state row goes when it is done with.
    if (state) {
        const int64_t published = madeAt(*state);
        const bool repeat = state->message == state->base; // it says the newest one again
        bool gone = true;
        if (runs && state->state == State::Out) {
            const bool back = std::any_of(states.begin(), states.end(), [&](const auto &row) {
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
        } else if (runs && state->state == State::Works) {
            const bool news = std::any_of(orders.begin(), orders.end(), [](const GroupOut &one) {
                return one.state == State::Waits;
            });
            if (state->base == newestBody && store.hasJob(state->job) && now_ - published < kDay &&
                published - now_ < kAhead && !news &&
                (!repeat || now_ >= newest->seen.last + group::kStateAgain)) {
                wake(entry, published + kDay);
                gone = false;
            }
        } else if (runs && state->state == State::Waits && state->why == Why::Later &&
                   pending(state->next)) {
            wake(entry, state->next);
            gone = false;
        }
        if (state && gone) {
            remove(store, *state);
            state.reset();
        }
        // A time that has passed, while what says something new is worked on. A row that could not
        // be made has no message.
        if (state && !repeat && !state->message.empty())
            shown.due = published;
    }

    // The orders, but for those that have failed.
    group::Settled was{shown.settled.list, {}, shown.settled.closed};
    std::vector<GroupOut *> live, waiting; // all of them, and those that wait to be carried out
    bool failed = false;
    for (GroupOut &order : orders) {
        if (order.state == State::Failed)
            continue;
        if (state && (order.state == State::Works || order.state == State::Out)) {
            put(store, order, state->state, state->why, state->next);
            live.push_back(&order);
            continue;
        }
        const auto said = group::readMessage(order.body);
        const bool valid = said && said->cmd == group::Cmd::Order;
        const auto &applied = shown.book.state.applied;
        // Done: the newest state has it, or had it. It waits again only when a state that was made
        // at the same time has won.
        if (valid && newest &&
            (std::count(applied.begin(), applied.end(), group::tagOf(shown.me, said->id)) ||
             (order.state == State::Done && (newest->seen.first > order.time / 1000 + 2 * kDay ||
                                             applied.size() >= group::kMaxApplied)))) {
            if (newest->seen.last - order.time / 1000 > kOrderKept) {
                remove(store, order);
                continue;
            }
            put(store, order, State::Done, Why::None, 0);
            live.push_back(&order);
            continue;
        }
        std::optional<Why> why;
        if (!order.kind && !states.empty()) {
            // The group that was there is the one that stays, with the title of its state. That
            // of a list that is closed to this program is inside it.
            why = Why::Exists;
            if (shown.state) {
                store.setTitle(shown.address, shown.state->title);
                shown.title = shown.state->title;
            }
        } else if (newest && newest->seen.closed) {
            why = Why::Closed;
        } else if (valid && newest && newest->seen.last - now_ < kAhead &&
                   newest->seen.last - said->time / 1000 > kOrderOld) {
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
        live.push_back(&order);
        waiting.push_back(&order);
    }
    if (failed) {
        resettle(store, entry);
        tellLines(store, entry, was);
    }

    // What waits says why nothing is made of it.
    const auto wait = [&](Why why, int64_t next) {
        for (GroupOut *order : waiting)
            put(store, *order, State::Waits, why, next);
    };
    if (state) {
        if (state->state == State::Waits)
            wait(Why::Later, state->next);
        else
            wait(Why::None, 0);
        return;
    }
    const bool asked =
        std::any_of(waiting.begin(), waiting.end(), [](const GroupOut *one) { return !one->kind; });
    if (!runs || !caughtUp(entry) || (states.empty() && !asked) ||
        (newest && (!shown.receives || now_ - newest->seen.last >= group::kStateLife ||
                    newest->seen.last - now_ >= kAhead))) {
        wait(Why::Network, 0);
        // What can not be made has no time to go out at.
        if (caughtUp(entry)) {
            shown.due.reset();
            shown.full = false;
        }
        if (newest && newest->seen.last - now_ >= kAhead)
            wake(entry, newest->seen.last - kAhead + 1);
        return;
    }

    // What the next state is planned from: before the first one, the group as it is about to be.
    std::optional<group::State> fresh;
    group::Book started;
    if (states.empty()) {
        const auto creation = std::find_if(waiting.begin(), waiting.end(),
                                           [](const GroupOut *one) { return !one->kind; });
        const auto kind = group::readMessage((*creation)->body)->order.kind;
        fresh = group::newGroup(*identityOf(vault_, shown.me), *keys, shown.title,
                                kind.value_or(group::Kind::Private), now_);
        started = group::newBook(*fresh, shown.address, now_);
    }
    const group::State &current = fresh ? *fresh : *shown.state;
    const group::Book &book = fresh ? started : shown.book;
    std::vector<group::Tag> tags = book.state.applied;
    tags.insert(tags.end(), book.state.held.begin(), book.state.held.end());
    store.noteTags(shown.address, tags, now_);
    group::Known known;
    known.people = store.people(shown.address);
    known.old = store.tagsSince(shown.address, now_ - group::kStateLife);
    std::vector<group::Given> given;
    std::vector<GroupOut *> rowsGiven;
    std::set<std::string> admins; // whom an order that is not done makes admins
    for (GroupOut *order : live)
        if (auto one = givenOf(shown.me, *order)) {
            if (!one->done && one->order.admins)
                for (const auto &admin : *one->order.admins)
                    if (admin != current.list.owner &&
                        !std::count(current.list.admins.begin(), current.list.admins.end(), admin))
                        admins.insert(admin);
            given.push_back(std::move(*one));
            rowsGiven.push_back(order);
        }
    if (!admins.empty())
        known.dropped = droppedBy(store, entry, admins);

    // The row of the state that is planned here.
    GroupOut row;
    row.group = shown.address;
    if (!states.empty())
        row.kind = shown.settled.list.kind;
    row.time = now_ * 1000;
    row.base = newestBody;
    row.expires = now_ + group::kStateLife;
    // Whatever the planning or the writing throws concerns this group alone: its row waits.
    const auto later = [&] {
        row.state = State::Waits;
        row.why = Why::Later;
        row.next = now_ + kHour;
        store.addOut(row);
        wake(entry, row.next);
        wait(Why::Later, row.next);
    };
    std::optional<group::Planned> planned;
    try {
        planned = group::planNext(current, book, given, known, now_);
    } catch (const std::exception &) {
        later();
        return;
    }
    if (!planned->crowded.empty()) {
        was = {shown.settled.list, {}, shown.settled.closed};
        for (const size_t place : planned->crowded)
            fail(store, *rowsGiven[place], Why::Crowd);
        std::erase_if(waiting, [](const GroupOut *one) { return one->state == State::Failed; });
        resettle(store, entry);
        tellLines(store, entry, was);
    }
    shown.due = planned->at;
    shown.full = planned->full;
    // The next state, when it is due; else, 14 days after the last P, the newest one once more.
    const bool due = planned->at && *planned->at <= now_;
    if (planned->at && !due)
        wake(entry, *planned->at);
    if (!due && !(listed && now_ >= newest->seen.last + group::kStateAgain)) {
        if (newest)
            wake(entry, newest->seen.last + group::kStateAgain);
        return;
    }
    if (made_ == kMaking) {
        entry.turn.marked = true; // its turn is the next tick's
        wait(Why::None, 0);
        return;
    }
    ++made_;
    const Bytes last = due ? Bytes() : store.stateObject(listed->id);
    Bytes object;
    try {
        const std::string body =
            due ? group::writeState(group::stateFrom(current, *planned, *keys), *keys,
                                    group::Seal::draw())
                : Wire::decodeBroadcast(last, shown.address).value().message.body; // as it was
        object = Wire::encodeBroadcast(*keys, "", body, row.expires);
        row.message = hash(Digest::Sha256, view(body));
    } catch (const std::exception &) {
        later();
        return;
    }
    row.state = State::Works;
    row.row = store.addOut(row);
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
    for (GroupOut *order : waiting) {
        order->state = State::Works;
        order->why = Why::None;
        order->next = 0;
        order->time = row.time; // its tag stands in `applied` for the 28 days after that
        store.setOut(*order);
    }
}
} // namespace bmc
