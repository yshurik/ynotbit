// What a program reads of its groups. The rows of the mailbox (group_store.h) are what counts.
// Memory is made from them, so it can be dropped and made again at any time.
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <bmc/path.h>
#include <bmc/vault.h>
#include <chrono>
#include <cstring>
#include <exception>
#include <filesystem>
#include <optional>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
// A setting "group-skip:<hash>" names a network object that ended the program once.
constexpr std::string_view kSkip = "group-skip:";
// What waits for settle() is bounded by the bytes of its objects.
constexpr size_t kMaxWaiting = 4 * 1024 * 1024;
// How many objects a pass takes between two looks at the clock.
constexpr int kPassStep = 256;

bool isOpen(const GroupPass &pass) {
    return pass.from < pass.to;
}
// Whether something that the scan has passed is still looked through for a group.
bool stillReading(const GroupStore &store, const std::string &address, const GroupPass &pass,
                  const GroupPass &letters) {
    if (isOpen(pass) || isOpen(letters))
        return true;
    const auto chans = store.chans(address);
    return std::any_of(chans.begin(), chans.end(),
                       [](const auto &chan) { return isOpen(chan.pass); });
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
// What readState() gives for the object of a row, with the content key of the row. nullptr for a
// row that cannot be read.
std::shared_ptr<const group::State> stateOf(const std::string &coordinator,
                                            const GroupStore::StateRow &row, const Bytes &object) {
    const auto read = Wire::decodeBroadcast(object, coordinator);
    if (!read)
        return {};
    auto state = group::readState(read->message.body, coordinator,
                                  {{}, {row.content.data(), row.content.size()}});
    // A private state whose box is closed has no list, so it is not what a listed row holds.
    if (!state || (state->list.kind == group::Kind::Private && !state->opened))
        return {};
    return std::make_shared<const group::State>(std::move(*state));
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

Groups::Groups(std::string root) : root_(std::move(root)) {}

bool Groups::open(Mailbox &mailbox, const std::string &address, const std::string &me,
                  int64_t now) {
    GroupStore store(mailbox); // throws Error(State) when the mailbox is closed
    // A coordinator has an address of version 4, and only those have a tag.
    const auto tag = Wire::tagOfAddress(address);
    if (!tag || tag->empty())
        throw Error(Code::Argument, "a group is opened by the address of its coordinator");
    if (!me.empty() && !Wire::validAddress(me))
        throw Error(Code::Argument, "the identity that takes part in a group is an address");
    // What the scan has passed is left to the group's own pass.
    if (!store.add({address, me, "", now, {0, mailbox.checkpoint()}, {}}))
        return false;
    forget(); // what is in memory does not have it yet
    load(mailbox);
    return true;
}

const Groups::Group *Groups::find(Mailbox &mailbox, const Vault &vault,
                                  const std::string &address) {
    // Neither a closed mailbox nor a locked vault leaves keys or lists in memory.
    if (!mailbox.isOpen() || !vault.unlocked()) {
        forget();
        return nullptr;
    }
    load(mailbox);
    const auto found = entries_.find(address);
    return found == entries_.end() ? nullptr : &found->second.group;
}

void Groups::forget() {
    entries_.clear();
    skipped_.clear();
    loaded_ = 0;
}

bool Groups::catchingUp() const {
    return std::any_of(entries_.begin(), entries_.end(),
                       [](const auto &entry) { return entry.second.group.catchingUp; });
}

void Groups::load(Mailbox &mailbox) {
    if (loaded_ == mailbox.timesOpened())
        return;
    forget();
    GroupStore store(mailbox);
    for (const auto &row : store.groups()) {
        Entry &entry = entries_[row.address];
        entry.group.address = row.address;
        entry.group.me = row.me;
        entry.group.title = row.title;
        entry.tag = Wire::tagOfAddress(row.address).value_or(Bytes());
        entry.pass = row.pass;
        entry.letters = row.letters;
        remake(store, entry);
    }
    // A mailbox without a group asks for nothing more.
    if (!entries_.empty())
        for (const auto &[name, time] : mailbox.settings(std::string(kSkip)))
            skipped_.insert(name.substr(kSkip.size()));
    loaded_ = mailbox.timesOpened();
}

void Groups::remake(const GroupStore &store, Entry &entry) {
    Group &shown = entry.group;
    shown.state.reset();
    shown.receives = false;
    shown.book = {};
    shown.settled = {};
    const auto rows = store.states(shown.address);
    const GroupStore::StateRow *newest = nullptr, *listed = nullptr;
    for (const auto &row : rows) {
        if (!newest || group::newer(row.seen.version, newest->seen.version))
            newest = &row;
        if (row.seen.listed && (!listed || group::newer(row.seen.version, listed->seen.version)))
            listed = &row;
    }
    // Without a state that can be read the group is as if none had come.
    if (listed)
        shown.state = stateOf(shown.address, *listed, store.stateObject(listed->id));
    if (shown.state) {
        shown.receives = newest->seen.listed;
        shown.book.coordinator = shown.address;
        shown.book.state = shown.state->list;
        shown.book.requests = newest->requests;
        // The rows name the state that had somebody by its id, the book by its place.
        std::map<int64_t, size_t> places;
        for (const auto &row : rows) {
            places[row.id] = shown.book.states.size();
            shown.book.states.push_back(row.seen);
        }
        // A person whose state is not there, as only a damaged mailbox has it, is passed over:
        // nothing here may keep the rest of the mail from coming in.
        for (const auto &[person, id] : store.once(shown.address))
            if (const auto place = places.find(id); place != places.end())
                shown.book.once[person] = place->second;
        shown.settled = group::settle(shown.book);
    }
    shown.catchingUp = stillReading(store, shown.address, entry.pass, entry.letters);
}

ReadingNote &Groups::note(Mailbox &mailbox, int64_t now) {
    if (noted_ == mailbox.timesOpened())
        return *note_;
    const auto file = path(root_ + "/reading-" + mailbox.keyId());
    std::error_code ignored;
    const bool wasThere = std::filesystem::exists(file, ignored);
    note_ = std::make_unique<ReadingNote>(file);
    // left() makes a file that is not there, and there is nothing to be told by it.
    if (wasThere) {
        if (const auto left = note_->left(); !left.empty()) {
            mailbox.setSetting(std::string(kSkip) + left, std::to_string(now));
            skipped_.insert(left);
            note_->end();
        }
    }
    noted_ = mailbox.timesOpened();
    return *note_;
}

Groups::Entry *Groups::ofBroadcast(ByteView object) {
    const auto tag = Wire::tagOfBroadcast(object);
    if (!tag.empty())
        for (auto &[address, entry] : entries_)
            if (entry.tag == tag)
                return &entry;
    return nullptr;
}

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
        if (!isOpen(pass))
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
        } while (isOpen(pass) && !late());
        if (!isOpen(pass))
            pass = {};
        store.setPass(address, pass);
        if (late())
            break;
    }
    // Until the messages in the chans are read (the next task removes this), there is nothing to
    // look through them for, so their passes end at once.
    for (const auto &[address, entry] : groups_.entries_)
        for (const auto &chan : store.chans(address))
            if (isOpen(chan.pass))
                store.setPass(address, chan.address, {});
    const int stored = settle();
    for (auto &[address, entry] : groups_.entries_)
        entry.group.catchingUp = stillReading(store, address, entry.pass, entry.letters);
    return stored;
}
} // namespace bmc
