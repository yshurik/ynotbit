// One call of Delivery::scan() for the groups of a mailbox (groups.h): the states and messages that
// come in, what was dropped and may be said now, and the passes over what the scan had left behind
// before a group or a key came.
#include <algorithm>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/group_rules.h>
#include <bmc/group_title.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <chrono>
#include <cstring>
#include <exception>
#include <optional>
#include <utility>

namespace bmc {
namespace {
constexpr int64_t kDay = 86400; // in seconds
// What waits for settle() is bounded by the bytes of its objects.
constexpr size_t kMaxWaiting = 4 * 1024 * 1024;
// How many objects a pass takes between two looks at the clock.
constexpr int kPassStep = 256;
// How many dropped objects one settle() reads again.
constexpr int kReadBack = 256;
// Statements from longer than this before the P of the newest listed state are forgotten. The list
// passes them over from 28 days on (docs/groups.md, "The list"); 7 more are a margin.
constexpr int64_t kKept = 35 * kDay;

// Whether the key of a chan is tried on an object that expires then: while the group has not left
// the chan, and for what expires at most the longest life of a message and 7 days after it did.
bool tried(const std::optional<int64_t> &left, int64_t expires) {
    return !left || expires <= *left + group::lifeOf(group::Cmd::Add) + 7 * kDay;
}
// The private encryption key of the identity with this address. Nothing when the vault has none, as
// when a group is only read.
ByteView encryptionKeyOf(const Vault &vault, const std::string &address) {
    for (const auto &identity : vault.identities())
        if (identity.address == address)
            return {identity.keys.data() + 32, 32};
    return {};
}
Secret copyOf(ByteView key) {
    Secret copy(key.size());
    std::memcpy(copy.data(), key.data(), key.size());
    return copy;
}
// The address of the chan that a state names, empty when its box stayed closed. `made` gets the
// keys of a chan that may have to be added.
std::string chanOf(const GroupStore &store, const std::string &coordinator,
                   const group::State &state, std::optional<GroupStore::Chan> &made) {
    if (state.list.kind == group::Kind::Public) {
        // Working out the chan of a public group takes a search, so it is done once for each.
        for (const auto &chan : store.chans(coordinator))
            if (chan.created == state.created && chan.number == state.number)
                return chan.address;
        const Identity chan = group::publicChan(coordinator, state.created, state.number);
        made = GroupStore::Chan{chan.address,
                                state.created,
                                state.number,
                                copyOf({chan.keys.data() + 32, 32}),
                                group::publicKeys(chan).signing,
                                {}};
        return chan.address;
    }
    if (!state.chan)
        return {};
    // A private state brings the keys, and two with one number may name two chans.
    const ByteView key{state.chan->key.data(), state.chan->key.size()};
    const auto address = group::addressOf({state.chan->signing, group::publicKey(key)});
    made = GroupStore::Chan{address,     state.created,       state.number,
                            copyOf(key), state.chan->signing, {}};
    return address;
}
} // namespace

Groups::Reading::Reading(Groups &groups, Cache &cache, Mailbox &mailbox, const Vault &vault,
                         int64_t now)
    : groups_(groups), cache_(cache), mailbox_(mailbox), vault_(vault), now_(now),
      exceptions_(std::uncaught_exceptions()) {
    groups_.load(mailbox_);
    // Before the batch of the scan, so that what is skipped stays skipped if the batch rolls back.
    if (!groups_.entries_.empty())
        groups_.note(mailbox_, now_);
}

Groups::Reading::~Reading() {
    // After an exception the batch of the scan rolls back, and memory says more than the rows.
    if (std::uncaught_exceptions() > exceptions_)
        groups_.forget();
}

bool Groups::Reading::broadcast(const CachedObject &object, const ObjectHeader &header) {
    reached_ = std::max(reached_, object.sequence);
    if (groups_.entries_.empty())
        return false;
    Entry *entry = groups_.ofBroadcast(object.payload);
    if (!entry)
        return false;
    if (groups_.skipped_.count(object.hash))
        return true; // nobody else reads it either
    const std::string &coordinator = entry->group.address;
    const auto read = Wire::decodeBroadcast(object.payload, coordinator);
    // A state and a group-recover are broadcasts with an empty subject.
    if (!read || !read->message.subject.empty())
        return false;
    ReadingNote &note = groups_.note(mailbox_, now_);
    note.begin(object.hash);
    auto state = group::readState(read->message.body, coordinator,
                                  {encryptionKeyOf(vault_, entry->group.me), {}});
    const bool recover = !state && group::readRecover(read->message.body);
    note.end();
    if (!state)
        return recover; // nothing is done with it yet
    waiting_.push_back(
        {coordinator, header.expires - group::kStateLife, std::move(*state), object.payload});
    waitingBytes_ += object.payload.size();
    if (waitingBytes_ > kMaxWaiting)
        takeIn();
    return true;
}

bool Groups::Reading::message(const CachedObject &object, const ObjectHeader &header) {
    reached_ = std::max(reached_, object.sequence);
    if (groups_.entries_.empty())
        return false;
    if (groups_.skipped_.count(object.hash))
        return true; // nobody else reads it either
    for (auto &[address, entry] : groups_.entries_) {
        for (const auto &[chan, key] : entry.chans)
            if (tried(key.left, header.expires) &&
                hear(entry, chan, {chan, true, key.keys.data()}, object, header))
                return true;
        if (const Identity *coordinator = coordinatorKeys(entry);
            coordinator && hear(entry, {}, *coordinator, object, header))
            return true;
    }
    return false;
}

bool Groups::Reading::hear(Entry &entry, const std::string &chan, const IdentityRef &key,
                           const CachedObject &object, const ObjectHeader &header) {
    auto read = Wire::decodeMessage(object.payload, key);
    if (!read)
        return false;
    // Whatever it says, it is the group's. Nobody writes anonymously: what the chan's own address
    // says is nothing.
    const std::string sender = read->sender.address;
    if (sender == chan)
        return true;
    const std::string &coordinator = entry.group.address;
    wrote_[{coordinator, sender}] = read->sender.encryptionKey;
    ReadingNote &note = groups_.note(mailbox_, now_);
    note.begin(object.hash);
    auto message = group::readMessage(read->message.body);
    note.end();
    if (!message || !read->message.subject.empty() || message->group != coordinator)
        return true; // passed over
    heard_.push_back({coordinator, chan, sender, std::move(*message), std::move(read->id),
                      object.hash, header.expires, object.received});
    waitingBytes_ += object.payload.size();
    if (waitingBytes_ > kMaxWaiting)
        takeIn();
    return true;
}

const Identity *Groups::Reading::coordinatorKeys(Entry &entry) {
    const Group &shown = entry.group;
    if (!shown.state || shown.state->list.owner != shown.me)
        return nullptr;
    // The owner and the title give them. Working them out is a search, made once.
    if (!entry.sought && group::titleFault(shown.title) == group::TitleFault::None)
        for (const auto &identity : vault_.identities())
            if (identity.address == shown.me) {
                entry.sought = true;
                Identity made = group::coordinatorOf(identity, shown.title);
                if (made.address == shown.address)
                    entry.coordinator = std::move(made);
            }
    return entry.coordinator ? &*entry.coordinator : nullptr;
}

void Groups::Reading::takeIn() {
    if (waiting_.empty() && heard_.empty() && wrote_.empty())
        return;
    GroupStore store(mailbox_);
    // The scan has passed what the checkpoint says, or what it has given here.
    const int64_t passed = std::max(mailbox_.checkpoint(), reached_);
    // The states first: they say who may say what the messages say.
    std::set<std::string> states, titled;
    for (auto &waiting : waiting_) {
        const auto found = groups_.entries_.find(waiting.address);
        if (found == groups_.entries_.end())
            continue;
        Group &shown = found->second.group;
        const bool untitled = shown.title.empty();
        if (keep(store, shown, waiting, passed))
            states.insert(waiting.address);
        if (untitled && !shown.title.empty())
            titled.insert(waiting.address);
    }
    waiting_.clear();
    for (const auto &address : states) {
        groups_.remake(store, groups_.entries_.at(address));
        changed_.insert(address);
    }
    // With the first title the owner's program can open what was sent to the coordinator, so what
    // was passed is looked through for it.
    for (const auto &address : titled) {
        Entry &entry = groups_.entries_.at(address);
        if (coordinatorKeys(entry)) {
            entry.letters = {0, passed};
            store.setLetters(address, entry.letters);
        }
    }
    // Then the statements, so that the rest is judged by the list with them.
    std::set<std::string> stated;
    for (const Heard &heard : heard_)
        if (keepStatement(store, groups_.entries_.at(heard.group), heard))
            stated.insert(heard.group);
    for (const auto &address : stated) {
        groups_.resettle(store, groups_.entries_.at(address));
        changed_.insert(address);
    }
    for (const Heard &heard : heard_) {
        using group::Cmd;
        const Cmd cmd = heard.message.cmd;
        // Of the rest only a chat, a post, a hide or an unhide into a chan means something, and
        // what of them may be said is read by nobody yet.
        if (heard.chan.empty() ||
            (cmd != Cmd::Chat && cmd != Cmd::Post && cmd != Cmd::Hide && cmd != Cmd::Unhide))
            continue;
        if (!may(groups_.entries_.at(heard.group), heard.sender, cmd)) {
            store.drop(heard.group, {heard.object, heard.sender, cmd, heard.chan, heard.arrived});
            changed_.insert(heard.group);
        }
    }
    // A key is kept of everybody on the list who writes.
    for (const auto &[who, key] : wrote_) {
        const auto &[address, sender] = who;
        if (groups_.entries_.at(address).group.settled.list.members.count(sender))
            store.setKey(address, sender, group::compressed(key));
    }
    heard_.clear();
    wrote_.clear();
    waitingBytes_ = 0;
}

bool Groups::Reading::keep(GroupStore &store, Group &shown, Waiting &waiting, int64_t passed) {
    group::State &state = waiting.state;
    GroupStore::StateRow row;
    row.seen.version = group::versionOf(state);
    row.seen.number = state.number;
    row.seen.listed = state.list.kind == group::Kind::Public || state.opened;
    row.seen.closed = state.closed;
    row.seen.first = row.seen.last = waiting.published;
    row.requests = state.requests;
    std::vector<std::string> members;
    if (row.seen.listed)
        for (const auto &[address, member] : state.list.members)
            members.push_back(address);
    std::optional<GroupStore::Chan> chan;
    row.seen.chan = chanOf(store, shown.address, state, chan);
    row.content = std::move(state.contentKey);
    bool changed = store.addState(shown.address, row, members, waiting.object);
    if (chan) {
        chan->pass = {0, passed}; // everything before here was passed without the key
        store.addChan(shown.address, *chan);
    }
    // The first title that is stored here stays, whatever a later state says.
    if (shown.title.empty() && !state.title.empty()) {
        store.setTitle(shown.address, state.title);
        shown.title = state.title;
        changed = true;
    }
    return changed;
}

bool Groups::Reading::keepStatement(GroupStore &store, Entry &entry, const Heard &heard) {
    const auto statement = group::statementOf(heard.message, heard.sender, heard.arrived);
    // Of what was sent to the coordinator only a leave counts. And a statement whose time does not
    // fit its object counts in no program at any time: nothing of it is kept.
    if (!statement || (heard.chan.empty() && statement->act != group::Cmd::Leave) ||
        !group::timeFits(statement->act, statement->time, heard.expires))
        return false;
    const std::string &address = entry.group.address;
    const bool isNew = !store.known(heard.id);
    if (isNew && !may(entry, heard.sender, statement->act)) {
        store.drop(address,
                   {heard.object, heard.sender, statement->act, heard.chan, heard.arrived});
        changed_.insert(address);
        return false;
    }
    if (!store.addStatement(address, heard.id, {*statement, heard.expires, heard.chan}))
        return false;
    if (statement->act == group::Cmd::Add) {
        entry.added.insert(statement->address);
        store.setKey(address, statement->address, statement->key);
    }
    fresh_ = fresh_ || isNew;
    return true;
}

void Groups::Reading::readBack(GroupStore &store, Entry &entry, int &left) {
    entry.ask = false;
    const std::string &address = entry.group.address;
    for (const auto &[sender, cmd] : store.droppedOf(address))
        if (left > 0 && may(entry, sender, cmd)) {
            const auto rows = store.takeDropped(address, sender, cmd, left);
            left -= int(rows.size());
            for (const auto &row : rows)
                again(entry, row);
        }
    if (left <= 0)
        entry.ask = true; // there may be more
}

void Groups::Reading::again(Entry &entry, const GroupStore::Dropped &dropped) {
    // What the node has no more is gone.
    auto object = cache_.object(dropped.object);
    if (!object || groups_.skipped_.count(object->hash))
        return;
    // It arrived when the node got it first: the store may have been made anew since.
    object->received = std::min(object->received, dropped.arrived);
    const auto header = Wire::header(object->payload);
    if (!header)
        return;
    if (dropped.chan.empty()) {
        if (const Identity *coordinator = coordinatorKeys(entry))
            hear(entry, {}, *coordinator, *object, *header);
    } else if (const auto found = entry.chans.find(dropped.chan);
               found != entry.chans.end() && tried(found->second.left, header->expires)) {
        hear(entry, found->first, {found->first, true, found->second.keys.data()}, *object,
             *header);
    }
}

void Groups::Reading::forgetOld(GroupStore &store, Entry &entry) {
    const int64_t before = (group::currentOf(entry.group.book).last - kKept) * 1000;
    const auto &statements = entry.group.book.statements;
    if (std::none_of(statements.begin(), statements.end(),
                     [before](const auto &seen) { return seen.statement.time < before; }))
        return;
    store.forgetStatements(entry.group.address, before);
    groups_.resettle(store, entry);
}

int Groups::Reading::settle() {
    takeIn();
    if (groups_.entries_.empty())
        return 0;
    GroupStore store(mailbox_);
    // What was dropped and may be said now is read again, a slice in each call. A statement among
    // it can let others say something, so this goes on while a statement comes that was not there
    // before. Each one comes so only once, so it ends.
    int left = kReadBack;
    do {
        fresh_ = false;
        for (auto &[address, entry] : groups_.entries_)
            if (entry.ask && left > 0)
                readBack(store, entry, left);
        takeIn();
    } while (fresh_ && left > 0);
    for (const auto &address : changed_) {
        Entry &entry = groups_.entries_.at(address);
        if (entry.group.state)
            forgetOld(store, entry);
        store.trimDropped(address);
    }
    changed_.clear();
    for (auto &[address, entry] : groups_.entries_)
        entry.group.catchingUp = stillReading(store, address, entry.pass, entry.letters) ||
                                 (entry.ask && mayBeReadAgain(store, entry));
    return 0; // no chat or post of a group is stored yet
}

int Groups::Reading::catchUp(int budgetMs) {
    if (groups_.entries_.empty())
        return 0;
    const auto started = std::chrono::steady_clock::now();
    const auto late = [&] {
        return std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(budgetMs);
    };
    // Goes through a pass, a step at a time while there is time, and gives what is left of it. The
    // first step of all is made whatever the time.
    bool stepped = false;
    const auto walk = [&](GroupPass pass, const auto &each) {
        while (pass.isOpen() && !(stepped && late())) {
            stepped = true;
            const auto batch = cache_.after(pass.from, kPassStep);
            if (batch.empty())
                pass.from = pass.to;
            for (const auto &object : batch) {
                if (object.sequence > pass.to) {
                    pass.from = pass.to;
                    break;
                }
                pass.from = object.sequence;
                if (const auto header = Wire::header(object.payload))
                    each(object, *header);
            }
        }
        return pass.isOpen() ? pass : GroupPass{};
    };
    // Whether the object is a message that a group's keys may be tried on, as the scan does it.
    const auto readable = [&](const CachedObject &object, const ObjectHeader &header) {
        return header.type == 2 && !groups_.skipped_.count(object.hash) &&
               Wire::acknowledgmentToken(object.payload).empty();
    };
    GroupStore store(mailbox_);
    for (auto &[address, entry] : groups_.entries_) {
        if (entry.pass.isOpen()) {
            entry.pass = walk(entry.pass, [&](const auto &object, const auto &header) {
                if (header.type == 3)
                    broadcast(object, header);
            });
            // What it finds is stored by settle(), and a new chan of it is looked through from the
            // next call on.
            store.setPass(address, entry.pass);
        }
        for (auto &[chan, key] : entry.chans) {
            if (!key.pass.isOpen())
                continue;
            const auto rest = walk(key.pass, [&](const auto &object, const auto &header) {
                if (readable(object, header) && tried(key.left, header.expires))
                    hear(entry, chan, {chan, true, key.keys.data()}, object, header);
            });
            store.setPass(address, chan, rest);
            key.pass = rest;
        }
        if (entry.letters.isOpen()) {
            // Without the coordinator's keys there is nothing to look for.
            const Identity *coordinator = coordinatorKeys(entry);
            entry.letters = !coordinator
                                ? GroupPass{}
                                : walk(entry.letters, [&](const auto &object, const auto &header) {
                                      if (readable(object, header))
                                          hear(entry, {}, *coordinator, object, header);
                                  });
            store.setLetters(address, entry.letters);
        }
    }
    return settle();
}
} // namespace bmc
