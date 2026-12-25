// What goes out to the groups of a mailbox (groups.h): what the user says is taken into the outbox,
// made into an object once the program has caught up with the network and there is room for it in
// the limits, and handed to the node through a job of the kind "group". The row goes when the
// message has come back.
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
constexpr int64_t kDay = 86400, kHour = 3600; // in seconds
// A clock can be wrong by this much and still be taken.
constexpr int64_t kAhead = 3 * kHour;
// How many objects one tick makes at most, over all groups. A count and no time, so that every
// computer does the same.
constexpr int kMaking = 10;

// What a job of the kind "group" says of its row; 0, which no row has, for anything else.
int64_t rowOf(const NetworkJob &job) {
    return std::strtoll(job.address.c_str(), nullptr, 10);
}
bool isMessage(const GroupOut &row) {
    return row.cmd == group::Cmd::Chat || row.cmd == group::Cmd::Post;
}
// When the object of a row was made, in seconds: it follows from how long it lives.
int64_t madeAt(const GroupOut &row) {
    return row.expires - group::lifeOf(*row.cmd);
}
// The row's job goes, if it has one, with what the node would still send of it.
void endJob(Mailbox &mailbox, const std::string &root, GroupOut &row) {
    if (row.job.empty())
        return;
    Delivery::removeSpooled(root, row.job);
    mailbox.removeJob(row.job);
    row.job.clear();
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

// What the others would do with a chat or a post whose object has `sent` (seconds). judge() says
// it, so that no rule of the limits is written a second time. nullopt: they take it. 0: it is
// longer than the group takes. Else the hour or the day is full, until then.
std::optional<int64_t> fullUntil(const group::Message &message, const std::string &author,
                                 int64_t sent, int64_t now, const group::Place &place,
                                 const std::function<group::Taken(int64_t moment)> &taken) {
    const int64_t expires = sent + group::lifeOf(message.cmd);
    // It arrives now at the earliest.
    group::Arrival arrival = group::arrivalOf(message, author, expires, now);
    arrival.sent = sent * 1000;
    const int64_t moment = group::momentOf(message.cmd, arrival.sent, expires, now);
    const auto verdict = [&](group::Taken counted) {
        return group::judge(arrival, place, [counted](int64_t) { return counted; });
    };
    // With less than nothing taken only the length can be against it, also where a limit is 0.
    if (verdict({-1, -1}) == group::Verdict::Over)
        return 0;
    const group::Taken counted = taken(moment);
    if (verdict(counted) == group::Verdict::Take)
        return {};
    const int64_t span = verdict({-1, counted.day}) == group::Verdict::Over ? kDay : kHour;
    return (moment / span + 1) * span;
}

struct Made {
    Bytes object, id; // the id as DecodedEnvelope::id has it
    int64_t expires = 0;
};
// The object of a chat or a post with `sent`, from the sender into the chan. nullopt for a body
// that no program would take; throws for keys that are none, as only a damaged mailbox has them.
std::optional<Made> objectOf(const std::string &body, int64_t sent, const Identity &sender,
                             const GroupStore::Chan &chan, const IdentityRef &opens) {
    auto message = group::readMessage(body);
    if (!message)
        return {};
    message->time = sent;
    // A chan takes what is written into it without acknowledgments, with the network's least work.
    const PublicIdentity to{
        chan.address,
        group::uncompressed(chan.signing),
        group::uncompressed(group::publicKey({chan.key.data(), chan.key.size()})),
        1000,
        1000,
        0,
        true};
    Made made;
    made.expires = sent / 1000 + group::lifeOf(message->cmd);
    made.object = Wire::encodeMessage(sender, to, "", group::writeMessage(*message), made.expires);
    auto read = Wire::decodeMessage(made.object, opens);
    if (!read)
        return {};
    made.id = std::move(read->id);
    return made;
}
} // namespace

int64_t Groups::send(Mailbox &mailbox, const Vault &vault, const std::string &group,
                     group::Message message, int64_t nowMs) {
    if (message.cmd != group::Cmd::Chat && message.cmd != group::Cmd::Post)
        throw Error(Code::Argument, "only a chat and a post are sent to a group this way");
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !shown->state)
        throw Error(Code::State, "the group is not open here, or has no state yet");
    if (shown->settled.closed)
        throw Error(Code::State, "the group is closed");
    if (!shown->receives || !shown->settled.list.members.count(shown->me) ||
        !identityOf(vault, shown->me))
        throw Error(Code::State, "only a member of the group can write to it");
    message.group = group;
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
        if (row.cmd && row.state != GroupOut::State::Done)
            if (auto whole = store.outAt(row.row)) // with its body
                found.push_back(std::move(*whole));
    return found;
}

bool Groups::cancel(Mailbox &mailbox, const Vault &, int64_t row) {
    GroupStore store(mailbox);
    auto found = store.outAt(row);
    if (!found || !isMessage(*found) ||
        (found->state != GroupOut::State::Waits && found->state != GroupOut::State::Works &&
         found->state != GroupOut::State::Failed))
        return false;
    Mailbox::Batch batch(mailbox);
    endJob(mailbox, root_, *found);
    store.removeOut(row);
    batch.commit();
    mark(found->group); // what it has counted is free again
    return true;
}

int64_t Groups::again(Mailbox &mailbox, const Vault &vault, int64_t row, int64_t nowMs) {
    GroupStore store(mailbox);
    const auto failed = store.outAt(row);
    if (!failed || !isMessage(*failed) || failed->state != GroupOut::State::Failed)
        return 0;
    const Group *shown = find(mailbox, vault, failed->group);
    if (!shown)
        return 0;
    // The user says the same text now, to the group as it is now: in a row of its own, so that its
    // place in the order is that of what is said now.
    GroupOut fresh;
    fresh.group = failed->group;
    fresh.cmd = failed->cmd;
    fresh.kind = shown->settled.list.kind;
    fresh.body = failed->body;
    fresh.time = nowMs;
    Mailbox::Batch batch(mailbox);
    store.removeOut(row);
    const int64_t added = store.addOut(fresh);
    batch.commit();
    mark(failed->group);
    return added;
}

void Groups::tick(Cache &, Mailbox &mailbox, const Vault &vault, int64_t now, bool caughtUp) {
    // As in find(): neither a closed mailbox nor a locked vault leaves keys or lists in memory.
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        return;
    }
    load(mailbox); // ahead of the next line: it forgets what memory had
    caughtUp_ = caughtUp;
    try {
        Sending(*this, mailbox, vault, now).run();
    } catch (...) {
        forget(); // the batch has rolled back, and memory may be ahead of the mailbox
        throw;
    }
}

bool Groups::mayGo(Mailbox &mailbox, const NetworkJob &job) {
    load(mailbox);  // ahead of the next line: it forgets what memory had of another mailbox
    if (!caughtUp_) // nothing goes then, and no row has to be read to say it
        return false;
    const auto row = GroupStore(mailbox).outAt(rowOf(job));
    if (!row || row->job != job.id ||
        (row->state != GroupOut::State::Works && row->state != GroupOut::State::Out))
        return false;
    const auto found = entries_.find(row->group);
    if (found == entries_.end())
        return false;
    const Group &shown = found->second.group;
    return !shown.catchingUp && Sending::chanFor(shown, *row) == row->chan;
}

void Groups::handedOver(Mailbox &mailbox, const NetworkJob &job, int64_t now) {
    GroupStore store(mailbox);
    auto row = store.outAt(rowOf(job));
    if (!row || row->job != job.id)
        return;
    row->state = GroupOut::State::Out;
    row->why = GroupOut::Why::None;
    row->out = now;
    row->outTo = row->chan;
    row->body.clear(); // setOut() keeps the one that is stored
    store.setOut(*row);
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
    row->body.clear();
    store.setOut(*row);
    mark(row->group);
}

void Groups::mark(const std::string &group) {
    if (const auto found = entries_.find(group); found != entries_.end())
        found->second.turn.marked = true;
}

std::optional<std::string> Groups::Sending::chanFor(const Group &shown, const GroupOut &row) {
    // Nothing of the private time goes into a public chan.
    if (!shown.state ||
        (shown.settled.list.kind == group::Kind::Public && row.kind != group::Kind::Public))
        return {};
    return group::currentOf(shown.book).chan;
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
    return turn.marked || turn.caughtUp != caughtUp(entry) ||
           turn.identity != holdsIdentity(entry) || now_ < turn.looked ||
           (turn.next && now_ >= *turn.next);
}

bool Groups::Sending::pending(int64_t next) const {
    // One more than a day ahead is from a wrong clock, and has come.
    return next > now_ && next - now_ <= kDay;
}

void Groups::Sending::look(GroupStore &store, Entry &entry) {
    entry.turn = {false, caughtUp(entry), holdsIdentity(entry), now_, std::nullopt};
    auto rows = store.outs(entry.group.address);
    // First what each row is by itself, so that only what is left then is counted: what has come
    // back is gone, and what cannot go at all has failed.
    for (GroupOut &row : rows)
        settle(store, entry, row);
    if (caughtUp(entry))
        queue(store, entry, rows);
}

void Groups::Sending::settle(GroupStore &store, Entry &entry, GroupOut &row) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    // It is back, in the chat, or a lost one has come after all.
    if (isMessage(row) &&
        (row.state == State::Out || (row.state == State::Failed && row.why == Why::Lost)) &&
        store.known(row.message)) {
        store.removeOut(row.row);
        row.state = State::Done; // it is gone, and takes no part in what follows
        return;
    }
    // Stopped between handedOver() and the writing of the file: the node never had the object.
    if (row.state == State::Out && store.jobState(row.job) == "ready" &&
        !Delivery::inSpool(groups_.root_, row.job)) {
        row.state = State::Works;
        row.out = 0;
        row.outTo.clear();
        store.setOut(row);
    }
    // Only a chat and a post go out so far.
    if (!isMessage(row))
        return;
    if (row.state == State::Out) {
        // It is lost an hour after it went out. A time far ahead is from a wrong clock, and long
        // ago.
        if (row.out - now_ <= kAhead && now_ < row.out + kHour)
            wake(entry, row.out + kHour);
        else if (caughtUp(entry))
            fail(store, row, Why::Lost);
    } else if (row.state == State::Waits && !caughtUp(entry)) {
        // It waits for the network, unless there is a time that it waits for.
        if (pending(row.next))
            wake(entry, row.next);
        else
            hold(store, row, Why::Network, 0);
    } else if ((row.state == State::Waits || row.state == State::Works) && caughtUp(entry)) {
        if (const auto why = barred(entry, row))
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
    if (!shown.receives || !shown.settled.list.members.count(shown.me) || !holdsIdentity(entry))
        return GroupOut::Why::Gone;
    if (!chanFor(shown, row))
        return GroupOut::Why::Public;
    return {};
}

bool Groups::Sending::stays(const GroupStore &store, const Entry &entry,
                            const GroupOut &row) const {
    // It goes where the row goes now and is less than a day old. One from a clock far ahead is made
    // anew too.
    const int64_t made = madeAt(row);
    return store.hasJob(row.job) && row.chan == chanFor(entry.group, row) && now_ - made < kDay &&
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
        if (!isMessage(row) ||
            (row.state != State::Waits && row.state != State::Works && row.state != State::Out))
            continue;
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
    const std::string &chan = group::currentOf(entry.group.book).chan;
    const auto chans = store.chans(entry.group.address);
    const auto kept = std::find_if(chans.begin(), chans.end(),
                                   [&chan](const auto &one) { return one.address == chan; });
    const auto key = entry.chans.find(chan);
    int64_t sent = stamp(ahead);
    std::optional<Made> made;
    const auto taken = [&](const Bytes &id) {
        return store.known(id) || std::any_of(rows.begin(), rows.end(), [&](const GroupOut &other) {
                   return other.row != row.row && other.message == id;
               });
    };
    try {
        if (kept != chans.end() && key != entry.chans.end()) {
            const auto next = [&] {
                return objectOf(body, sent, *identityOf(vault_, entry.group.me), *kept,
                                {chan, true, key->second.keys.data()});
            };
            // The same words at the same moment are one message to everybody. Where the id is
            // that of another one, the next millisecond makes them two.
            for (made = next(); made && taken(made->id); made = next())
                ++sent;
        }
    } catch (const std::exception &) {
        // What cannot be made concerns its row alone.
    }
    if (!made) {
        hold(store, row, GroupOut::Why::Later, now_ + kHour);
        wake(entry, row.next);
        return false;
    }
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
    row.chan = chan;
    row.message = std::move(made->id);
    row.expires = made->expires;
    store.setOut(row);
    wake(entry, sent / 1000 + kDay); // it is a day old then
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
