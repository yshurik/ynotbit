// What goes out to the groups of a mailbox (groups.h): what the user says is taken into the outbox,
// made into an object once the program has caught up with the network, and handed to the node
// through a job of the kind "group". The row goes when the message has come back.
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
#include <utility>
#include <vector>

namespace bmc {
namespace {
constexpr int64_t kDay = 86400, kHour = 3600; // in seconds
// A clock can be wrong by this much and still be taken.
constexpr int64_t kAhead = 3 * kHour;
// How long one tick makes objects.
constexpr std::chrono::milliseconds kMaking{50};

// What a job of the kind "group" says of its row; 0, which no row has, for anything else.
int64_t rowOf(const NetworkJob &job) {
    return std::strtoll(job.address.c_str(), nullptr, 10);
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
    entries_.at(group).turn.marked = true;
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
    load(mailbox);
    const auto row = GroupStore(mailbox).outAt(rowOf(job));
    if (!row || (row->state != GroupOut::State::Works && row->state != GroupOut::State::Out))
        return false;
    const auto found = entries_.find(row->group);
    if (found == entries_.end())
        return false;
    const Group &shown = found->second.group;
    return caughtUp_ && !shown.catchingUp && Sending::chanFor(shown, *row) == row->chan;
}

void Groups::handedOver(Mailbox &mailbox, const NetworkJob &job, int64_t now) {
    GroupStore store(mailbox);
    auto row = store.outAt(rowOf(job));
    if (!row)
        return;
    row->state = GroupOut::State::Out;
    row->why = GroupOut::Why::None;
    row->out = now;
    row->outTo = row->chan;
    row->body.clear(); // setOut() keeps the one that is stored
    store.setOut(*row);
    if (const auto found = entries_.find(row->group); found != entries_.end())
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

bool Groups::Sending::due(const Entry &entry) const {
    const Turn &turn = entry.turn;
    // A clock that steps back must not hold everything back until it is where it was.
    return turn.marked || turn.caughtUp != caughtUp(entry) || now_ < turn.looked ||
           (turn.next && now_ >= *turn.next);
}

void Groups::Sending::look(GroupStore &store, Entry &entry) {
    entry.turn = {false, caughtUp(entry), now_, std::nullopt};
    // By their numbers, so that what was said first goes first. Only a chat and a post go out so
    // far.
    for (GroupOut &row : store.outs(entry.group.address))
        if (row.cmd == group::Cmd::Chat || row.cmd == group::Cmd::Post)
            message(store, entry, row);
}

void Groups::Sending::message(GroupStore &store, Entry &entry, GroupOut &row) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    const Group &shown = entry.group;
    // The first line that fits.
    if (row.state == State::Failed)
        return;
    if (row.state == State::Out) {
        // It is back, in the chat, or it is lost an hour after it went out.
        if (store.known(row.message))
            store.removeOut(row.row);
        else if (now_ < row.out + kHour)
            wake(entry, row.out + kHour);
        else if (caughtUp(entry))
            fail(store, row, Why::Lost);
        return;
    }
    if (!caughtUp(entry)) {
        // An object that is worked on goes on being worked on.
        if (row.state == State::Waits && row.why != Why::Network) {
            row.why = Why::Network;
            store.setOut(row);
        }
        return;
    }
    if (shown.settled.closed)
        return fail(store, row, Why::Closed);
    if (!shown.receives || !shown.settled.list.members.count(shown.me) ||
        !identityOf(vault_, shown.me))
        return fail(store, row, Why::Gone);
    const auto chan = chanFor(shown, row);
    if (!chan)
        return fail(store, row, Why::Public);
    if (row.state == State::Works) {
        // When the object was made follows from how long it lives. It stays while it goes where the
        // row goes now and is less than a day old; one from a clock far ahead is made anew too.
        const int64_t made = row.expires - group::lifeOf(*row.cmd);
        if (store.hasJob(row.job) && row.chan == *chan && now_ - made < kDay &&
            made - now_ < kAhead) {
            wake(entry, made + kDay);
            return;
        }
        endJob(row);
        row.state = State::Waits;
        store.setOut(row);
    }
    if (row.next > now_) {
        wake(entry, row.next);
        return;
    }
    // The writer's limits (docs/groups.md, "Limits") stand here, ahead of the object: a row
    // without room waits.
    if (until_ && std::chrono::steady_clock::now() >= *until_) {
        // The time of this tick is up: it waits for its turn, and the next tick looks again.
        if (row.why != Why::None) {
            row.why = Why::None;
            store.setOut(row);
        }
        entry.turn.marked = true;
        return;
    }
    make(store, entry, row, *chan);
}

void Groups::Sending::make(GroupStore &store, Entry &entry, GroupOut &row,
                           const std::string &chan) {
    if (!until_)
        until_ = std::chrono::steady_clock::now() + kMaking;
    const std::string body = store.outAt(row.row).value().body;
    const auto chans = store.chans(entry.group.address);
    const auto kept = std::find_if(chans.begin(), chans.end(),
                                   [&chan](const auto &one) { return one.address == chan; });
    const auto key = entry.chans.find(chan);
    const int64_t sent = stamp();
    std::optional<Made> made;
    try {
        if (kept != chans.end() && key != entry.chans.end())
            made = objectOf(body, sent, *identityOf(vault_, entry.group.me), *kept,
                            {chan, true, key->second.keys.data()});
    } catch (const std::exception &) {
        // What cannot be made concerns its row alone.
    }
    if (!made) {
        row.why = GroupOut::Why::Later;
        row.next = now_ + kHour;
        store.setOut(row);
        wake(entry, row.next);
        return;
    }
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
}

void Groups::Sending::endJob(GroupOut &row) {
    if (row.job.empty())
        return;
    Delivery::removeSpooled(groups_.root_, row.job);
    mailbox_.removeJob(row.job);
    row.job.clear();
}

void Groups::Sending::fail(GroupStore &store, GroupOut &row, GroupOut::Why why) {
    endJob(row);
    row.state = GroupOut::State::Failed;
    row.why = why;
    row.next = 0;
    store.setOut(row);
}

void Groups::Sending::wake(Entry &entry, int64_t when) {
    if (!entry.turn.next || when < *entry.turn.next)
        entry.turn.next = when;
}

int64_t Groups::Sending::stamp() {
    // This moment, but later than every one that this run of the program has given, so that what
    // was said first stays first. One that lies far ahead is from a wrong clock and does not count.
    int64_t sent = now_ * 1000;
    if (groups_.lastSent_ >= sent && groups_.lastSent_ < sent + kAhead * 1000)
        sent = groups_.lastSent_ + 1;
    groups_.lastSent_ = sent;
    return sent;
}
} // namespace bmc
