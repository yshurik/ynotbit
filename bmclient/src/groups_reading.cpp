// One call of Delivery::scan() for the groups of a mailbox (groups.h): the states that come in, and
// the passes over what the scan had left behind before a group or a key came.
#include <algorithm>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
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
// What waits for settle() is bounded by the bytes of its objects.
constexpr size_t kMaxWaiting = 4 * 1024 * 1024;
// How many objects a pass takes between two looks at the clock.
constexpr int kPassStep = 256;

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

void Groups::Reading::takeIn() {
    if (waiting_.empty())
        return;
    GroupStore store(mailbox_);
    // The scan has passed what the checkpoint says, or what it has given here.
    const int64_t passed = std::max(mailbox_.checkpoint(), reached_);
    std::set<std::string> changed;
    for (auto &waiting : waiting_) {
        const auto found = groups_.entries_.find(waiting.address);
        if (found != groups_.entries_.end() && keep(store, found->second.group, waiting, passed))
            changed.insert(waiting.address);
    }
    waiting_.clear();
    waitingBytes_ = 0;
    for (const auto &address : changed)
        groups_.remake(store, groups_.entries_.at(address));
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

int Groups::Reading::settle() {
    takeIn();
    return 0; // no message of a group is read yet
}

int Groups::Reading::catchUp(int budgetMs) {
    if (groups_.entries_.empty())
        return 0;
    const auto started = std::chrono::steady_clock::now();
    const auto late = [&] {
        return std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(budgetMs);
    };
    GroupStore store(mailbox_);
    for (auto &[address, entry] : groups_.entries_) {
        GroupPass &pass = entry.pass;
        if (!pass.isOpen())
            continue;
        do {
            const auto batch = cache_.after(pass.from, kPassStep);
            if (batch.empty())
                pass.from = pass.to;
            for (const auto &object : batch) {
                if (object.sequence > pass.to) {
                    pass.from = pass.to;
                    break;
                }
                pass.from = object.sequence;
                if (const auto header = Wire::header(object.payload); header && header->type == 3)
                    broadcast(object, *header);
            }
        } while (pass.isOpen() && !late());
        if (!pass.isOpen())
            pass = {};
        store.setPass(address, pass);
        if (late())
            break;
    }
    // Until the messages in the chans are read (the next task removes this), there is nothing to
    // look through them for, so their passes end at once.
    for (const auto &[address, entry] : groups_.entries_)
        for (const auto &chan : store.chans(address))
            if (chan.pass.isOpen())
                store.setPass(address, chan.address, {});
    const int stored = settle();
    for (auto &[address, entry] : groups_.entries_)
        entry.group.catchingUp = stillReading(store, address, entry.pass, entry.letters);
    return stored;
}
} // namespace bmc
