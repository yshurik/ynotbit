// What goes out to the groups of a mailbox (groups.h): what the user says is taken into the outbox,
// made into an object once the program has caught up with the network and, for a chat and a post,
// there is room for it in the limits, and handed to the node through a job of the kind "group". The
// row of a chat, a post or a hide goes when the message has come back. What is more about
// statements is in groups_saying.cpp.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <cstdlib>
#include <exception>
#include <functional>
#include <map>
#include <utility>
#include <vector>

namespace bmc {
namespace {
// What a job of the kind "group" says of its row; 0, which no row has, for anything else.
int64_t rowOf(const NetworkJob &job) {
    return std::strtoll(job.address.c_str(), nullptr, 10);
}
// Rows of the writer that count against the limits of the group, by command and by the hour and the
// day of their moment.
struct Tally {
    std::map<std::pair<group::Cmd, int64_t>, int64_t> hours, days;

    void add(group::Cmd cmd, int64_t moment) {
        ++hours[{cmd, moment / kHour}];
        ++days[{cmd, moment / kDay}];
    }
    void addTo(group::Taken &taken, group::Cmd cmd, int64_t moment) const {
        if (const auto found = hours.find({cmd, moment / kHour}); found != hours.end())
            taken.hour += found->second;
        if (const auto found = days.find({cmd, moment / kDay}); found != days.end())
            taken.day += found->second;
    }
};

// The clock of a reader may be this much behind that of the writer.
constexpr int64_t kSlow = 600;

// What the others would do with a chat or a post whose object has `sent` (seconds). judge() says
// it, so that no rule of the limits is written a second time. It is asked twice: for a reader whose
// clock is right, for whom the object arrives now at the earliest, and for one whose clock is slow,
// who takes it for the hour before in the first minutes of an hour, together with all that has been
// said since. nullopt: both take it. 0: it is longer than the group takes. Else the hour or the day
// is full for one of them, until then.
std::optional<int64_t> fullUntil(const group::Message &message, const std::string &author,
                                 int64_t sent, int64_t now, const group::Place &place,
                                 const std::function<group::Taken(int64_t moment)> &taken) {
    const int64_t expires = sent + group::lifeOf(message.cmd);
    std::optional<int64_t> prompt; // the moment for a reader whose clock is right
    for (const int64_t arrived : {now, now - kSlow}) {
        group::Arrival arrival = group::arrivalOf(message, author, expires, arrived);
        arrival.sent = sent * 1000;
        const int64_t moment = group::momentOf(message.cmd, arrival.sent, expires, arrived);
        if (prompt && moment / kHour == *prompt / kHour)
            break; // the same answer
        const auto verdict = [&](group::Taken counted) {
            return group::judge(arrival, place, [counted](int64_t) { return counted; });
        };
        // With less than nothing taken only the length can be against it, also where a limit is 0.
        if (verdict({-1, -1}) == group::Verdict::Over)
            return 0;
        group::Taken counted = taken(moment);
        // For the slow reader what has been said in the later hour, or day, counts in this one too.
        if (prompt) {
            const group::Taken since = taken(*prompt);
            counted.hour += since.hour;
            if (moment / kDay != *prompt / kDay)
                counted.day += since.day;
        }
        if (verdict(counted) != group::Verdict::Take) {
            const int64_t span = verdict({-1, counted.day}) == group::Verdict::Over ? kDay : kHour;
            return (moment / span + 1) * span + kSlow;
        }
        prompt = moment;
    }
    return {};
}

struct Made {
    Bytes object, id; // the id as DecodedEnvelope::id has it
    int64_t expires = 0;
};
// The object of what a message says, from the sender to `to`. With `opens` it is read back for its
// id. Throws for keys that are none, as only a damaged mailbox has them.
std::optional<Made> objectOf(const group::Message &message, int64_t expires, const Identity &sender,
                             const PublicIdentity &to, const IdentityRef *opens) {
    Made made;
    made.expires = expires;
    made.object = Wire::encodeMessage(sender, to, "", group::writeMessage(message), expires);
    if (opens) {
        auto read = Wire::decodeMessage(made.object, *opens);
        if (!read)
            return {};
        made.id = std::move(read->id);
    }
    return made;
}
// Whom an object for a chan is for. A chan takes what is written into it without acknowledgments,
// with the network's least work.
PublicIdentity recipientOf(const GroupStore::Chan &chan) {
    return {chan.address,
            group::uncompressed(chan.signing),
            group::uncompressed(group::publicKey({chan.key.data(), chan.key.size()})),
            1000,
            1000,
            0,
            true};
}
} // namespace

bool Groups::Sending::isMessage(const GroupOut &row) {
    return row.cmd == group::Cmd::Chat || row.cmd == group::Cmd::Post;
}

bool Groups::Sending::isStatement(const GroupOut &row) {
    return row.cmd && group::isStatement(*row.cmd);
}

bool Groups::Sending::isFolding(const GroupOut &row) {
    return row.cmd == group::Cmd::Hide || row.cmd == group::Cmd::Unhide;
}

void Groups::Sending::endJob(Mailbox &mailbox, const std::string &root, GroupOut &row) {
    if (row.job.empty())
        return;
    Delivery::removeSpooled(root, row.job);
    mailbox.removeJob(row.job);
    row.job.clear();
}

int64_t Groups::send(Mailbox &mailbox, const Vault &vault, const std::string &group,
                     group::Message message, int64_t nowMs) {
    // Chats, posts, statements and hides stand first in the order of Cmd. An order of the owner
    // stands last.
    if (message.cmd > group::Cmd::Unhide && message.cmd != group::Cmd::Order)
        throw Error(Code::Argument, "this is not said to a group this way");
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !shown->state)
        throw Error(Code::State, "the group is not open here, or has no state yet");
    if (shown->settled.closed)
        throw Error(Code::State, "the group is closed");
    if (!shown->receives || !shown->settled.list.members.count(shown->me) ||
        !identityOf(vault, shown->me))
        throw Error(Code::State, "only a member of the group can write to it");
    message.group = group;
    if (message.cmd == group::Cmd::Order)
        return order(mailbox, vault, entries_.at(group), std::move(message), nowMs);
    if (message.cmd != group::Cmd::Chat && message.cmd != group::Cmd::Post)
        return say(mailbox, entries_.at(group), std::move(message), nowMs);
    message.time = nowMs;
    const std::string body = group::writeMessage(message); // throws for what no program takes
    const group::Limits &limits = shown->settled.list.limits;
    const auto &limit = message.cmd == group::Cmd::Chat ? limits.chat : limits.post;
    // A first week of none only holds a newcomer back. With one of these nothing is ever taken.
    if (limit.hour == 0 || limit.day == 0)
        throw Error(Code::State, "the group takes no messages of this kind");
    // Counted as the others count them, and as long as a letter at most.
    const auto size = group::arrivalOf(*group::readMessage(body), shown->me, 0, 0).bytes;
    if (int64_t(size) > limit.bytes)
        throw Error(Code::Argument, "this is longer than the group takes");
    if (letterTextBytes("", body) > kMaxLetterText)
        throw Error(Code::Argument, "this does not fit into an object of the network");
    GroupOut out;
    out.group = group;
    out.cmd = message.cmd;
    out.kind = shown->settled.list.kind;
    out.person = shown->me;
    out.body = body;
    out.time = nowMs;
    const int64_t row = GroupStore(mailbox).addOut(out);
    mark(group);
    return row;
}

std::vector<GroupOut> Groups::outgoing(Mailbox &mailbox, const std::string &group) const {
    std::vector<GroupOut> found;
    if (!mailbox.isOpen())
        return found;
    GroupStore store(mailbox);
    for (const auto &row : store.outs(group))
        if (row.cmd && row.cmd != group::Cmd::Owner && row.cmd != group::Cmd::State &&
            row.state != GroupOut::State::Done)
            if (auto whole = store.outAt(row.row)) // with its body
                found.push_back(std::move(*whole));
    return found;
}

bool Groups::cancel(Mailbox &mailbox, const Vault &vault, int64_t row) {
    GroupStore store(mailbox);
    auto found = store.outAt(row);
    if (!found)
        return false;
    if (found->cmd == group::Cmd::Order)
        return unorder(mailbox, vault, *found);
    if (Sending::isStatement(*found))
        return unsay(mailbox, vault, *found);
    if ((!Sending::isMessage(*found) && !Sending::isFolding(*found) &&
         found->cmd != group::Cmd::Request) ||
        (found->state != GroupOut::State::Waits && found->state != GroupOut::State::Works &&
         found->state != GroupOut::State::Failed))
        return false;
    Mailbox::Batch batch(mailbox);
    Sending::endJob(mailbox, root_, *found);
    store.removeOut(row);
    batch.commit();
    mark(found->group); // what it has counted is free again
    return true;
}

int64_t Groups::again(Mailbox &mailbox, const Vault &vault, int64_t row, int64_t nowMs) {
    GroupStore store(mailbox);
    const auto failed = store.outAt(row);
    if (!failed || failed->state != GroupOut::State::Failed ||
        (!Sending::isMessage(*failed) && failed->cmd != group::Cmd::Request))
        return 0;
    const Group *shown = find(mailbox, vault, failed->group);
    if (!shown)
        return 0;
    // Sent under another name it would show that both are one person, all the more when an object
    // of it has gone out.
    if (failed->person != shown->me)
        throw Error(Code::State, "another identity has written this");
    // A request is asked again by the rules of ask(), with the same words and as the identity that
    // takes part now.
    if (failed->cmd == group::Cmd::Request) {
        const auto said = group::readMessage(failed->body);
        return said ? ask(mailbox, vault, failed->group, std::string(shown->me), said->words, nowMs,
                          said->values)
                    : 0;
    }
    // The user says the same text now, to the group as it is now: in a row of its own, so that its
    // place in the order is that of what is said now.
    GroupOut fresh;
    fresh.group = failed->group;
    fresh.cmd = failed->cmd;
    fresh.kind = shown->settled.list.kind;
    fresh.person = failed->person;
    fresh.body = failed->body;
    fresh.time = nowMs;
    Mailbox::Batch batch(mailbox);
    store.removeOut(row);
    const int64_t added = store.addOut(fresh);
    batch.commit();
    mark(failed->group);
    return added;
}

void Groups::tick(Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now, bool caughtUp) {
    // As in find(): neither a closed mailbox nor a locked vault leaves keys or lists in memory.
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        return;
    }
    load(mailbox); // ahead of the next line: it forgets what memory had
    caughtUp_ = caughtUp;
    try {
        Sending(*this, cache, mailbox, vault, now).run();
    } catch (...) {
        forget(); // the batch has rolled back, and memory may be ahead of the mailbox
        throw;
    }
}

bool Groups::mayGo(Mailbox &mailbox, const NetworkJob &job, int64_t now) {
    if (!mailbox.isOpen())
        return false;
    load(mailbox); // ahead of the next line: it forgets what memory had of another mailbox
    if (job.kind != "group") {
        // The object of a letter about a group, which the job has as its owner: of a group that is
        // open here. A key opens a state of the group, so it waits like what goes into a chan.
        const auto letter = GroupStore(mailbox).letter(job.owner);
        if (!letter)
            return false;
        const auto found = entries_.find(letter->group);
        return found != entries_.end() && (letter->what != GroupStore::Letter::What::Key ||
                                           (caughtUp_ && !found->second.group.catchingUp &&
                                            keyWanted(found->second, letter->to, letter->of, now)));
    }
    const auto row = GroupStore(mailbox).outAt(rowOf(job));
    if (!row || row->job != job.id ||
        (row->state != GroupOut::State::Works && row->state != GroupOut::State::Out))
        return false;
    const auto found = entries_.find(row->group);
    if (found == entries_.end())
        return false;
    const Entry &entry = found->second;
    const bool caughtUp = caughtUp_ && !entry.group.catchingUp;
    // Of a silent group nothing but the question and the state that it goes on with goes, and a
    // going-on state does not go once the group is live again: this is the last chance to see it.
    const auto silent = [&] {
        if (!entry.turn.keys)
            return false;
        const auto from = Sending::silentFrom(GroupStore(mailbox), entry);
        return from && now >= *from;
    };
    // A question goes while it is silent and asks what there is to ask. A state goes to
    // everybody, and only while nothing newer than what it was made from has come and the silence
    // matches what it was made for.
    if (!row->cmd) {
        const auto states = GroupStore(mailbox).states(row->group);
        const auto *newest = newestRows(states).first;
        if (Sending::isQuestion(*row))
            return caughtUp && row->body == Sending::questionFor(newest) && silent();
        return caughtUp && row->base == (newest ? newest->seen.version.sha256 : Bytes()) &&
               Sending::isGoingOn(*row) == silent();
    }
    // The `owner` message goes to the owner, from a program that takes it out of the mail again or
    // from a server coordinator so the owner's other computers can rediscover the group.
    if (row->cmd == group::Cmd::Owner) {
        const std::string owner =
            !entry.group.me.empty()
                ? entry.group.me
                : (entry.group.state ? entry.group.state->list.owner : std::string());
        return (takesLetters_ || entry.serverMode) && caughtUp && !owner.empty() &&
               row->chan == owner && !silent();
    }
    const auto to = Sending::whereTo(entry, *row, now);
    if (!to || *to != row->chan)
        return false;
    if (row->cmd == group::Cmd::Request)
        return Sending::mayAsk(entry, caughtUp_);
    // A leave to the coordinator goes also while the program has not caught up. Silence holds back
    // what goes into a chan.
    return Sending::toCoordinator(*row, to) || (caughtUp && (to->empty() || !silent()));
}

void Groups::handedOver(Mailbox &mailbox, const NetworkJob &job, int64_t now) {
    GroupStore store(mailbox);
    auto row = store.outAt(rowOf(job));
    if (!row || row->job != job.id)
        return;
    row->state = GroupOut::State::Out;
    row->why = GroupOut::Why::None;
    const bool state = Sending::isState(*row);
    // The node has had an object of it before: a refusal of this one does not take that back.
    // On a state row `earlier` marks a going-on state and stays as it was.
    if (!state)
        row->earlier = row->earlier || row->out != 0;
    row->out = now;
    row->outTo = row->chan;
    // When the members were asked first.
    if (Sending::isQuestion(*row) && !row->time)
        row->time = now * 1000;
    row->body.clear(); // setOut() keeps the one that is stored
    Mailbox::Batch batch(mailbox);
    store.setOut(*row);
    // The orders that a state carries out are out with it (skip remote orders that have their own
    // network job). On a server, record when `owner` was handed over so it repeats every 14 days.
    if (state) {
        for (GroupOut &order : store.outs(row->group))
            if (order.cmd == group::Cmd::Order && order.state == GroupOut::State::Works &&
                order.job.empty()) {
                order.state = GroupOut::State::Out;
                store.setOut(order);
            }
    } else if (row->cmd == group::Cmd::Owner && isServer(row->group)) {
        store.setOwnerHeard(row->group, now);
    }
    batch.commit();
    mark(row->group);
}

void Groups::rejected(Mailbox &mailbox, const NetworkJob &job, int64_t now) {
    GroupStore store(mailbox);
    auto row = store.outAt(rowOf(job));
    if (!row || row->job != job.id)
        return;
    row->state = GroupOut::State::Waits;
    row->why = GroupOut::Why::Later;
    row->next = now + kHour;
    row->job.clear();
    row->out = 0;
    row->outTo.clear();
    // A question that the node has not had has asked nobody.
    if (Sending::isQuestion(*row) && !row->earlier)
        row->time = 0;
    row->body.clear();
    store.setOut(*row);
    mark(row->group);
}

void Groups::mark(const std::string &group) {
    if (const auto found = entries_.find(group); found != entries_.end())
        found->second.turn.marked = true;
}

void Groups::Sending::run() {
    std::vector<Entry *> looked;
    for (auto &[address, entry] : groups_.entries_)
        if (due(entry))
            looked.push_back(&entry);
    if (looked.empty())
        return;
    Mailbox::Batch batch(mailbox_);
    GroupStore store(mailbox_);
    for (Entry *entry : looked)
        look(store, *entry);
    batch.commit();
}

bool Groups::Sending::caughtUp(const Entry &entry) const {
    return groups_.caughtUp_ && !entry.group.catchingUp;
}

bool Groups::Sending::holdsIdentity(const Entry &entry) const {
    return identityOf(vault_, entry.group.me) != nullptr;
}

bool Groups::Sending::due(const Entry &entry) const {
    const Turn &turn = entry.turn;
    // A clock that steps back must not hold everything back until it is where it was.
    // A request to the coordinator waits for the passes of its group also while the program has
    // not caught up.
    return turn.marked || turn.caughtUp != caughtUp(entry) ||
           turn.identity != holdsIdentity(entry) || turn.reading != entry.group.catchingUp ||
           now_ < turn.looked || (turn.next && now_ >= *turn.next);
}

bool Groups::Sending::pending(int64_t next) const {
    // One more than a day and kAhead ahead is from a wrong clock, and has come. A row waits for a
    // day and ten minutes at the most, a clock can step back a little, and a key request goes out
    // again after a day.
    return next > now_ && next - now_ <= kDay + kAhead;
}

void Groups::Sending::look(GroupStore &store, Entry &entry) {
    entry.turn = {false, caughtUp(entry), holdsIdentity(entry), entry.group.catchingUp,
                  now_,  std::nullopt};
    noteSilence(store, entry);
    // What was said from person to person long ago, and what became of invites long ago. Only a
    // program that has caught up has read every `accept` that has come.
    store.forgetLetters(now_);
    if (caughtUp(entry))
        store.forgetInvited(now_);
    // Ahead of the rows, so that what it says goes with them.
    admit(store, entry);
    auto rows = store.outs(entry.group.address);
    // What has come back is gone, and what the node never had works again.
    for (GroupOut &row : rows) {
        cameBack(store, row);
        recover(store, row);
    }
    // The statements by themselves first: what becomes of them says who is on the list.
    const group::Settled was{entry.group.settled.list, {}, entry.group.settled.closed};
    Standing standing = standingOf(entry);
    bool changed = false;
    for (GroupOut &row : rows) {
        if (!isStatement(row))
            continue;
        const std::string body = row.body;
        changed = statement(store, entry, row, standing) || changed;
        // One that is said anew stands elsewhere among the words, and the next rows go by that.
        if (row.body != body) {
            resettle(store, entry);
            standing = standingOf(entry);
        }
    }
    // A look that has changed nothing settles nothing anew: that would mark the group, and the
    // looks would never end.
    if (changed) {
        resettle(store, entry);
        tellLines(store, entry, was);
    }
    // With the list as it is now, some letters about the group are no longer waited for.
    groups_.tidyInvites(mailbox_, store, entry, now_);
    // Then the chats, the posts and the hides by themselves, with the list as it is now, so that
    // only what is left then is counted.
    for (GroupOut &row : rows)
        if (isMessage(row) || isFolding(row))
            settle(store, entry, row);
        else if (row.cmd == group::Cmd::Request)
            settleRequest(store, entry, row);
    passOn(store, entry, rows);
    queue(store, entry, rows);
    giveBack(store, entry, rows);
    coordinate(store, entry);
    giveKeys(store, entry);
}

void Groups::Sending::cameBack(GroupStore &store, GroupOut &row) {
    using State = GroupOut::State;
    // It is in the chat, or its hide is kept, or a lost one has come after all.
    if ((isMessage(row) || isFolding(row)) &&
        (row.state == State::Out ||
         (row.state == State::Failed && row.why == GroupOut::Why::Lost)) &&
        store.known(row.message)) {
        store.removeOut(row.row);
        row.state = State::Done; // it is gone, and takes no part in what follows
    }
}

void Groups::Sending::recover(GroupStore &store, GroupOut &row) {
    // Stopped between handedOver() and the writing of the file: the node never had the object.
    if (row.state != GroupOut::State::Out || store.jobState(row.job) != "ready" ||
        Delivery::inSpool(groups_.root_, row.job))
        return;
    row.state = GroupOut::State::Works;
    row.out = 0;
    row.outTo.clear();
    // A question that the node has never had has asked nobody.
    if (isQuestion(row) && !row.earlier)
        row.time = 0;
    store.setOut(row);
}

void Groups::Sending::waitForNetwork(GroupStore &store, Entry &entry, GroupOut &row) {
    // Unless there is a time that it waits for.
    if (pending(row.next))
        wake(entry, row.next);
    else
        hold(store, row, GroupOut::Why::Network, 0);
}

void Groups::Sending::settle(GroupStore &store, Entry &entry, GroupOut &row) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    if (row.state == State::Out) {
        // It is lost an hour after it went out. A time far ahead is from a wrong clock, and long
        // ago.
        if (row.out - now_ <= kAhead && now_ < row.out + kHour)
            wake(entry, row.out + kHour);
        else if (caughtUp(entry))
            fail(store, row, Why::Lost);
    } else if (row.state == State::Waits && !caughtUp(entry)) {
        waitForNetwork(store, entry, row);
    } else if ((row.state == State::Waits || row.state == State::Works) && caughtUp(entry)) {
        if (entry.turn.silent)
            waitForMembers(store, row); // and is judged when there is a state
        else if (const auto why = barred(entry, row))
            fail(store, row, *why);
        else if (row.state == State::Works && !stays(store, entry, row))
            unmake(store, row);
    }
}

std::optional<GroupOut::Why> Groups::Sending::barred(const Entry &entry,
                                                     const GroupOut &row) const {
    const Group &shown = entry.group;
    if (shown.settled.closed)
        return GroupOut::Why::Closed;
    // A hide and an unhide are the owner's and the admins', what else is said any member's.
    const bool may = isFolding(row) ? isBoss(shown) : shown.settled.list.members.count(shown.me);
    if (!shown.receives || !may || !holdsIdentity(entry))
        return GroupOut::Why::Gone;
    if (!whereTo(entry, row, now_))
        return GroupOut::Why::Public;
    return {};
}

bool Groups::Sending::stays(const GroupStore &store, const Entry &entry,
                            const GroupOut &row) const {
    // It goes where the row goes now and is less than a day old. One from a clock far ahead is made
    // anew too.
    const int64_t made = madeAt(row);
    return store.hasJob(row.job) && row.chan == whereTo(entry, row, now_) && now_ - made < kDay &&
           made - now_ < kAhead;
}

void Groups::Sending::queue(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    const Group &shown = entry.group;
    // What counts against the writer's limits beside what has come back: their rows that are out,
    // wherever they stand, and those that are in work ahead of the one at hand. What is in work
    // behind it does not, so that what was said first goes first.
    Tally counted;
    const auto moment = [this](const GroupOut &row) { return std::min(madeAt(row), now_); };
    for (const GroupOut &row : rows)
        if (isMessage(row) && row.state == State::Out)
            counted.add(*row.cmd, moment(row));
    int64_t latest[2] = {}; // the latest `sent` ahead, of chats and of posts, in seconds
    // Whether one ahead, of chats and of posts, has no room or is left for the next tick. Those
    // behind it keep no object, so that none goes before it. Nor do they get one: they find no
    // room either, or this tick has made its ten.
    bool blocked[2] = {};
    std::optional<group::Place> place;
    // By their numbers, so that what was said first goes first.
    for (GroupOut &row : rows) {
        if (!row.cmd ||
            (row.state != State::Waits && row.state != State::Works && row.state != State::Out))
            continue;
        // A request has a gate of its own, and goes once.
        if (row.cmd == group::Cmd::Request) {
            if (row.state != State::Out && mayAsk(entry, groups_.caughtUp_))
                queueSaid(store, entry, row, rows);
            continue;
        }
        // Only a leave to the coordinator goes while the program has not caught up.
        const auto to = whereTo(entry, row, now_);
        if (!caughtUp(entry) && !toCoordinator(row, to))
            continue;
        // Nothing goes into the chan of a silent group. All but an `asks` have been told so.
        if (entry.turn.silent && (!to || !to->empty())) {
            if (row.cmd == group::Cmd::Asks)
                waitForMembers(store, row);
            continue;
        }
        if (isStatement(row) || isFolding(row) || row.cmd == group::Cmd::Asks) {
            if (row.state != State::Out)
                queueSaid(store, entry, row, rows);
            continue;
        }
        if (!isMessage(row))
            continue; // an order
        const bool post = row.cmd == group::Cmd::Post;
        int64_t &last = latest[post];
        bool &behind = blocked[post];
        // What was made by a clock far ahead says nothing about the order.
        const auto follow = [&] {
            if (madeAt(row) < now_ + kAhead)
                last = std::max(last, madeAt(row));
        };
        if (row.state == State::Out) {
            follow();
            continue;
        }
        const std::string body = store.outAt(row.row).value().body;
        const auto message = group::readMessage(body);
        // Line 7 of a row with `sent`. A body that no program takes is not counted: no object can
        // be made of it.
        const auto full = [&](int64_t sent) -> std::optional<int64_t> {
            if (!message)
                return {};
            if (!place)
                place.emplace(group::placeOf(shown.book, shown.settled,
                                             group::currentOf(shown.book).chan, shown.me,
                                             isBoss(shown)));
            return fullUntil(*message, shown.me, sent, now_, *place, [&](int64_t at) {
                group::Taken taken =
                    store.taken(shown.address, shown.me, row.cmd == group::Cmd::Post, at);
                counted.addTo(taken, *row.cmd, at);
                return taken;
            });
        };
        if (row.state == State::Works) {
            // It keeps its object only in its order, and only while the others would take it.
            if (!behind && madeAt(row) >= last && !full(madeAt(row))) {
                counted.add(*row.cmd, moment(row));
                follow();
                wake(entry, madeAt(row) + kDay); // it is a day old then
                continue;
            }
            unmake(store, row);
        }
        if (putOff(entry, row))
            continue;
        if (const auto until = full(now_)) {
            if (*until == 0) {
                fail(store, row, Why::Long);
            } else {
                hold(store, row, Why::Room, *until);
                wake(entry, *until);
                behind = true;
            }
            continue;
        }
        if (make(store, entry, row, body, last, rows)) {
            counted.add(*row.cmd, moment(row));
            follow();
        } else if (row.why == Why::None) {
            behind = true; // left for the next tick
        }
    }
}

void Groups::Sending::queueSaid(GroupStore &store, Entry &entry, GroupOut &row,
                                const std::vector<GroupOut> &rows) {
    // statement() has done this for a statement.
    if (isFolding(row))
        sayAnew(store, entry, row);
    if (row.state == GroupOut::State::Works) {
        if (stays(store, entry, row)) {
            wake(entry, madeAt(row) + kDay); // it is a day old then
            return;
        }
        unmake(store, row);
    }
    if (!putOff(entry, row))
        make(store, entry, row, row.body, 0, rows);
}

bool Groups::Sending::putOff(Entry &entry, const GroupOut &row) const {
    // It was not taken or not made: nothing is tried before the time for it.
    if (row.why != GroupOut::Why::Later || !pending(row.next))
        return false;
    wake(entry, row.next);
    return true;
}

bool Groups::Sending::make(GroupStore &store, Entry &entry, GroupOut &row, const std::string &body,
                           int64_t ahead, const std::vector<GroupOut> &rows) {
    if (made_ == kMaking) {
        // This tick has made its share: the row waits for its turn, and the next one looks again.
        hold(store, row, GroupOut::Why::None, 0);
        entry.turn.marked = true;
        return false;
    }
    ++made_;
    const bool message = isMessage(row);
    // A chat and a post get this moment as their `sent`. What else is said keeps its time.
    int64_t sent = message ? stamp(ahead) : 0;
    const auto to = whereTo(entry, row, now_);
    auto said = group::readMessage(body);
    const Identity *sender = (row.cmd == group::Cmd::Asks && entry.serverMode && entry.coordinator)
                                 ? &*entry.coordinator
                                 : identityOf(vault_, entry.group.me);
    // Whom the object is for, and what opens it: the chan, or the coordinator, whose key that
    // opens is not here.
    std::vector<GroupStore::Chan> chans;
    const GroupStore::Chan *chan = nullptr;
    const ChanKey *key = nullptr;
    std::optional<PublicIdentity> coordinator;
    if (to && to->empty()) {
        coordinator = coordinatorOf(store, entry);
    } else if (to) {
        chans = store.chans(entry.group.address);
        const auto kept = std::find_if(chans.begin(), chans.end(),
                                       [&to](const auto &one) { return one.address == *to; });
        if (const auto found = entry.chans.find(*to);
            kept != chans.end() && found != entry.chans.end()) {
            chan = &*kept;
            key = &found->second;
        }
    }
    const auto attempt = [&]() -> std::optional<Made> {
        if (!said || !sender)
            return {};
        if (message)
            said->time = sent;
        const int64_t expires = (message ? sent / 1000 : now_) + group::lifeOf(*row.cmd);
        try {
            if (coordinator)
                return objectOf(*said, expires, *sender, *coordinator, nullptr);
            if (chan) {
                const IdentityRef opens{chan->address, true, key->keys.data()};
                return objectOf(*said, expires, *sender, recipientOf(*chan), &opens);
            }
        } catch (const std::exception &) {
            // What cannot be made concerns its row alone.
        }
        return {};
    };
    const auto taken = [&](const Bytes &id) {
        return store.known(id) || std::any_of(rows.begin(), rows.end(), [&](const GroupOut &other) {
                   return other.row != row.row && other.message == id;
               });
    };
    std::optional<Made> made = attempt();
    // The same words at the same moment are one message to everybody. Where the id of a chat or a
    // post is that of another one, the next millisecond makes them two.
    while (message && made && taken(made->id)) {
        ++sent;
        made = attempt();
    }
    if (!made) {
        hold(store, row, GroupOut::Why::Later, now_ + kHour);
        wake(entry, row.next);
        return false;
    }
    if (message)
        groups_.lastSent_ = sent;
    NetworkJob job;
    job.kind = "group";
    job.address = std::to_string(row.row);
    job.payload = std::move(made->object);
    job.expires = made->expires;
    row.job = mailbox_.addJob(std::move(job));
    row.state = GroupOut::State::Works;
    row.why = GroupOut::Why::None;
    row.next = 0;
    row.chan = *to;
    row.message = std::move(made->id);
    row.expires = made->expires;
    store.setOut(row);
    wake(entry, madeAt(row) + kDay); // it is a day old then
    return true;
}

void Groups::Sending::unmake(GroupStore &store, GroupOut &row) {
    endJob(mailbox_, groups_.root_, row);
    row.state = GroupOut::State::Waits;
    store.setOut(row);
}

void Groups::Sending::hold(GroupStore &store, GroupOut &row, GroupOut::Why why, int64_t next) {
    if (row.why == why && row.next == next)
        return; // only news is written
    row.why = why;
    row.next = next;
    store.setOut(row);
}

void Groups::Sending::fail(GroupStore &store, GroupOut &row, GroupOut::Why why) {
    endJob(mailbox_, groups_.root_, row);
    row.state = GroupOut::State::Failed;
    row.why = why;
    row.next = 0;
    store.setOut(row);
}

void Groups::Sending::wake(Entry &entry, int64_t when) {
    if (!entry.turn.next || when < *entry.turn.next)
        entry.turn.next = when;
}

int64_t Groups::Sending::stamp(int64_t ahead) const {
    // This moment, but later than every one that this run of the program has given, so that what
    // was said first stays first. One that lies far ahead is from a wrong clock and does not count.
    int64_t sent = now_ * 1000;
    if (groups_.lastSent_ >= sent && groups_.lastSent_ < sent + kAhead * 1000)
        sent = groups_.lastSent_ + 1;
    // Also after the second of what is ahead of it in the outbox, which holds the order when the
    // program has been started again and the clock has stepped back.
    if (ahead > sent / 1000)
        sent = ahead * 1000 + 999;
    return sent;
}
} // namespace bmc
