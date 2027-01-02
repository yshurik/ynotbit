// One call of Delivery::scan() for the groups of a mailbox (groups.h): the states and messages that
// come in, what was dropped and may be said now, what of the chat and the posts is taken, folded or
// hidden, and the passes over what the scan had left behind before a group or a key came.
#include <algorithm>
#include <bmc/chat_format.h>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/group_lines.h>
#include <bmc/group_rules.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <bmc/nickbot.h>
#include <bmc/vault.h>
#include <chrono>
#include <cstring>
#include <exception>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

namespace bmc {
namespace {
constexpr int64_t kDay = 86400; // in seconds
// What waits to be stored is bounded by the bytes of its objects.
constexpr size_t kMaxWaiting = 4 * 1024 * 1024;
// How many objects a pass takes between two looks at the clock.
constexpr int kPassStep = 256;
// How many dropped objects are read again in one go.
constexpr int kReadBack = 256;
// How many `leave`s of one person are kept (docs/groups.md).
constexpr int kKeptLeaves = 100;

// Whether the key of a chan is tried on an object that expires then: while the group has not left
// the chan, and for what expires at most the longest life of a message and 7 days after it did.
bool tried(const std::optional<int64_t> &left, int64_t expires) {
    return !left || expires <= *left + group::lifeOf(group::Cmd::Add) + 7 * kDay;
}
// What has a `time` that has to fit its object: a statement, a hide, an unhide, or a remote order.
bool isDated(group::Cmd cmd) {
    return (cmd >= group::Cmd::Add && cmd <= group::Cmd::Unhide) || cmd == group::Cmd::Order;
}
// What is judged when the statements have come to rest.
bool waitsForList(group::Cmd cmd) {
    return cmd == group::Cmd::Chat || cmd == group::Cmd::Post || cmd == group::Cmd::Hide ||
           cmd == group::Cmd::Unhide || cmd == group::Cmd::Asks || cmd == group::Cmd::Request;
}
// The private encryption key of an identity. Nothing for none, as when the vault has none and a
// group is only read.
ByteView encryptionKeyOf(const Identity *identity) {
    if (!identity)
        return {};
    return {identity->keys.data() + 32, 32};
}
// What a broadcast of a group holds, as the network brings it and as a member gives it back: a
// state, as `me` can open it, or a question about a newer one.
struct Held {
    std::optional<group::State> state;
    std::optional<group::Recover> recover;
};
// Nullopt for what is no broadcast of this coordinator with an empty subject. Tries `me` first
// and falls back to `coordinator` keys (used by a server or coordinator holding the wrap).
std::optional<Held> heldBy(const Identity *me, const Identity *coordinator,
                           const std::string &coordinatorAddr, ByteView object) {
    const auto read = Wire::decodeBroadcast(object, coordinatorAddr);
    if (!read || !read->message.subject.empty())
        return {};
    Held held;
    held.state = group::readState(read->message.body, coordinatorAddr, {encryptionKeyOf(me), {}});
    if ((!held.state || !held.state->opened) && coordinator) {
        if (auto opened = group::readState(read->message.body, coordinatorAddr,
                                           {encryptionKeyOf(coordinator), {}}))
            held.state = std::move(*opened);
    }
    if (!held.state)
        held.recover = group::readRecover(read->message.body);
    return held;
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
        // Working out the chan of a public group takes a search, so it is done once for each. Only
        // the chan of a public group follows from the numbers of its state.
        for (const auto &chan : store.chans(coordinator))
            if (chan.open && chan.created == state.created && chan.number == state.number)
                return chan.address;
        const Identity chan = group::publicChan(coordinator, state.created, state.number);
        made = GroupStore::Chan{chan.address,
                                state.created,
                                state.number,
                                copyOf({chan.keys.data() + 32, 32}),
                                group::publicKeys(chan).signing,
                                {},
                                true};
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
    // Letters are noted too, also in a mailbox without groups (letter()).
    if (!groups_.entries_.empty() || groups_.takesLetters_)
        groups_.note(mailbox_, now_);
}

Groups::Reading::~Reading() {
    // After an exception the batch of the scan rolls back, and memory says more than the rows. A
    // group that has come in (comeIn()) is not in memory.
    if (came_ || std::uncaught_exceptions() > exceptions_)
        groups_.forget();
}

const std::vector<std::pair<std::string, std::string>> &Groups::Reading::awaited() {
    if (!awaited_) {
        awaited_.emplace();
        // A mailbox without a group has no rows to read.
        if (!groups_.entries_.empty())
            *awaited_ = GroupStore(mailbox_).awaited();
    }
    return *awaited_;
}

const std::string *Groups::Reading::wanted(ByteView object) {
    if (!marks_) {
        marks_.emplace();
        for (const auto &[person, group] : awaited()) {
            const Bytes mark = Wire::pubkeyMarkOf(person);
            old_ = old_ || mark.size() < 32; // a tag is longer than the hash of an older one
            marks_->emplace(mark, person);
        }
    }
    // The hash of the keys of an older object is worked out only while somebody without a tag is
    // waited for.
    const auto header = Wire::header(object);
    if (marks_->empty() || !header || (header->version < 4 && !old_))
        return nullptr;
    const auto found = marks_->find(Wire::pubkeyMark(object));
    return found == marks_->end() ? nullptr : &found->second;
}

void Groups::Reading::found(const std::string &address) {
    for (const auto &[person, group] : awaited())
        if (person == address)
            groups_.mark(group);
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
    ReadingNote &note = groups_.note(mailbox_, now_);
    note.begin(object.hash);
    auto held = heldBy(identityOf(vault_, entry->group.me),
                       entry->serverMode ? coordinatorKeys(*entry, vault_) : nullptr, coordinator,
                       object.payload);
    note.end();
    if (!held)
        return false;
    if (held->recover)
        noteQuestion(coordinator, *held->recover, header.expires);
    if (!held->state)
        return held->recover.has_value();
    waiting_.push_back(
        {coordinator, header.expires - group::kStateLife, std::move(*held->state), object.payload});
    waitingBytes_ += object.payload.size();
    if (full())
        workIn();
    return true;
}

bool Groups::Reading::message(const CachedObject &object, const ObjectHeader &header) {
    reached_ = std::max(reached_, object.sequence);
    if (groups_.entries_.empty())
        return false;
    if (groups_.skipped_.count(object.hash))
        return true; // nobody else reads it either
    // The keys of one group: its chans, then its coordinator's.
    const auto tryKeys = [&](Entry &entry) {
        for (const auto &[chan, key] : entry.chans)
            if (tried(key.left, header.expires)) {
                const Hearing heard =
                    hear(entry, chan, {chan, true, key.keys.data()}, object, header);
                if (heard != Hearing::Shut)
                    return heard;
            }
        const Identity *coordinator = coordinatorKeys(entry, vault_);
        return coordinator ? hear(entry, {}, *coordinator, object, header) : Hearing::Shut;
    };
    // A group can name the chan of another group as its own, so a key that opens a message does
    // not say whose it is. What names another group goes on to the next one.
    bool opened = false;
    for (auto &[address, entry] : groups_.entries_) {
        const Hearing heard = tryKeys(entry);
        if (heard == Hearing::Ours)
            return true;
        opened = opened || heard == Hearing::Elsewhere;
    }
    return opened;
}

Groups::Reading::Hearing Groups::Reading::hear(Entry &entry, const std::string &chan,
                                               const IdentityRef &key, const CachedObject &object,
                                               const ObjectHeader &header) {
    auto read = Wire::decodeMessage(object.payload, key);
    if (!read)
        return Hearing::Shut;
    // Nobody writes anonymously: what the chan's own address says is nothing.
    const std::string sender = read->sender.address;
    if (sender == chan)
        return Hearing::Ours;
    const std::string &coordinator = entry.group.address;
    ReadingNote &note = groups_.note(mailbox_, now_);
    note.begin(object.hash);
    auto message = group::readMessage(read->message.body);
    // What a member gives back to the coordinator (`chan` is empty then) holds a state, which is
    // read under the same note, as the broadcast of it is.
    std::optional<Held> given;
    if (message && message->cmd == group::Cmd::State && chan.empty() &&
        message->group == coordinator && read->message.subject.empty())
        given = heldBy(identityOf(vault_, entry.group.me),
                       entry.serverMode ? coordinatorKeys(entry, vault_) : nullptr, coordinator,
                       message->object);
    note.end();
    if (message && message->group != coordinator)
        return Hearing::Elsewhere;
    wrote_[{coordinator, sender}] = read->sender.encryptionKey;
    if (!message || !read->message.subject.empty()) {
        // A nickbot reply to the group's coordinator arrives as a chat message; keep it in Service
        // so NickClient receives the registration answer without unread counts or sounds.
        if (chan.empty() && sender != coordinator) {
            ChatPayload payload;
            if (parseChatMessage(read->message.subject, read->message.body, &payload) ==
                    ChatParseResult::Chat &&
                nickbot::parseTrailer(payload.body))
                mailbox_.store(hex(read->id), sender, coordinator, read->message.subject,
                               read->message.body, -1, "Service", object.hash, hex(read->id));
        }
        return Hearing::Ours; // passed over
    }
    // One whose `time` does not fit its object counts in no program at any time: nothing of it is
    // kept.
    if (isDated(message->cmd) && !group::timeFits(message->cmd, message->time, header.expires))
        return Hearing::Ours;
    // What the program sent itself has come back: its row in the outbox may be done with.
    if (sender == entry.group.me)
        entry.turn.marked = true;
    if (message->cmd == group::Cmd::State) {
        // The state that it gives back is read with the others. Nothing else is kept of it, and in
        // a chan it is nothing.
        if (given && given->state) {
            const int64_t published =
                Wire::header(message->object)->expires - group::kStateLife; // as it is signed
            waiting_.push_back({coordinator, published, std::move(*given->state),
                                std::move(message->object), sender});
            waitingBytes_ += waiting_.back().object.size();
        }
    } else {
        heard_.push_back({coordinator, chan, sender, std::move(*message), std::move(read->id),
                          object.hash, header.expires, object.received, object.sequence,
                          object.payload.size()});
        waitingBytes_ += object.payload.size();
    }
    if (full() && !working_)
        workIn();
    return Hearing::Ours;
}

bool Groups::Reading::full() const {
    return waitingBytes_ > kMaxWaiting;
}

void Groups::Reading::workIn() {
    working_ = true;
    takeIn();
    GroupStore store(mailbox_);
    // What was dropped and may be said now is read again, a slice each time. The statements come
    // first: one of them can let others say something, so they come back round after round until
    // none is left that may be said or the slice is used up. Then comes the rest.
    int left = kReadBack;
    while (readBack(store, true, left))
        takeIn();
    readBack(store, false, left);
    for (auto &[address, entry] : groups_.entries_)
        entry.ask = entry.ask && mayBeReadAgain(store, entry);
    // The list has come to rest, and what is left does not change it.
    judgeMessages(store);
    working_ = false;
}

void Groups::Reading::takeIn() {
    if (waiting_.empty() && heard_.empty())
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
        tryKeys(store, found->second, waiting); // one of them may open its box
        if (!waiting.sentBy.empty() && !takesGivenBack(store, waiting))
            continue;
        dated_.insert(waiting.address); // also by a copy that changes nothing
        overtake(store, found->second, waiting);
        if (keep(store, shown, waiting, passed))
            states.insert(waiting.address);
        if (untitled && !shown.title.empty())
            titled.insert(waiting.address);
    }
    std::set<std::string> newerStates;
    for (const auto &address : states) {
        Entry &entry = groups_.entries_.at(address);
        const auto was =
            entry.group.state ? std::optional(group::versionOf(*entry.group.state)) : std::nullopt;
        remember(entry);
        groups_.remake(store, entry);
        changed_.insert(address);
        if ((entry.group.state && (!was || *was != group::versionOf(*entry.group.state))) ||
            (entry.newest && entry.newest->closed))
            newerStates.insert(address);
    }
    noteAside(store, newerStates);
    waiting_.clear();
    // With the first title the owner's program can open what was sent to the coordinator, so what
    // was passed is looked through for it.
    for (const auto &address : titled) {
        Entry &entry = groups_.entries_.at(address);
        if (coordinatorKeys(entry, vault_)) {
            entry.letters = {0, passed};
            store.setLetters(address, entry.letters);
        }
    }
    // Then the statements, so that the rest is judged by the list with them.
    std::set<std::string> stated;
    std::set<std::pair<std::string, std::string>> leavers; // group and person
    for (const Heard &heard : heard_)
        if (group::isStatement(heard.message.cmd) &&
            keepStatement(store, groups_.entries_.at(heard.group), heard)) {
            stated.insert(heard.group);
            if (heard.message.cmd == group::Cmd::Leave)
                leavers.emplace(heard.group, heard.sender);
        }
    // Only the last one matters for the list, and nobody can keep a person from saying more.
    for (const auto &[address, person] : leavers)
        store.trimLeaves(address, person, kKeptLeaves);
    for (const auto &address : stated) {
        remember(groups_.entries_.at(address));
        groups_.resettle(store, groups_.entries_.at(address));
        changed_.insert(address);
    }
    // Remote owner orders addressed directly to a server coordinator.
    for (const Heard &heard : heard_) {
        if (heard.message.cmd != group::Cmd::Order || !heard.chan.empty())
            continue;
        Entry &entry = groups_.entries_.at(heard.group);
        if (!entry.serverMode || !entry.group.state || entry.group.settled.closed)
            continue;
        if (heard.sender != entry.group.state->list.owner)
            continue;
        if (now_ - heard.arrived > group::kStateLife)
            continue;
        const group::Tag tag = group::tagOf(heard.sender, heard.message.id);
        const auto &applied = entry.group.book.state.applied;
        if (std::find(applied.begin(), applied.end(), tag) != applied.end())
            continue;
        bool exists = false;
        for (const auto &row : store.outs(heard.group)) {
            if (row.cmd != group::Cmd::Order)
                continue;
            if (const auto prev = group::readMessage(row.body);
                prev && group::tagOf(heard.sender, prev->id) == tag) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;
        GroupOut out;
        out.group = heard.group;
        out.cmd = group::Cmd::Order;
        out.kind = entry.group.settled.list.kind;
        out.person = heard.sender;
        out.body = group::writeMessage(heard.message);
        out.time = std::min(heard.message.time, heard.arrived * 1000);
        out.state = GroupOut::State::Waits;
        store.addOut(out);
        groups_.mark(heard.group);
    }
    // Of the rest only what the list judges means something, and of what was sent to the
    // coordinator only a request to get in. Those go on waiting.
    std::erase_if(heard_, [](const Heard &heard) {
        const group::Cmd cmd = heard.message.cmd;
        return !waitsForList(cmd) || (heard.chan.empty() && cmd != group::Cmd::Request);
    });
    waitingBytes_ = 0;
    for (const Heard &heard : heard_)
        waitingBytes_ += heard.bytes;
}

// A state that a member gives back is taken when its box opens here and it is here already, or is
// newer than the newest one here. Anything else is dropped.
bool Groups::Reading::takesGivenBack(const GroupStore &store, const Waiting &waiting) const {
    if (!waiting.state.opened)
        return false;
    const auto rows = store.states(waiting.address);
    const GroupStore::StateRow *newest = newestRows(rows).first;
    const group::Version version = group::versionOf(waiting.state);
    return !newest || group::newer(version, newest->seen.version) ||
           std::any_of(rows.begin(), rows.end(), [&](const GroupStore::StateRow &row) {
               return row.seen.version == version;
           });
}

void Groups::Reading::judgeMessages(GroupStore &store) {
    using group::Cmd;
    // In the order in which the node got them.
    std::stable_sort(heard_.begin(), heard_.end(),
                     [](const Heard &a, const Heard &b) { return a.sequence < b.sequence; });
    // A group whose slice left statements behind has a list that has not come to rest: nothing else
    // of it is judged now.
    std::set<std::string_view> unrested;
    for (const auto &[address, entry] : groups_.entries_)
        if (entry.ask && statementsWait(store, entry))
            unrested.insert(address);
    const auto setAside = [&](const Heard &heard) {
        store.drop(heard.group,
                   {heard.object, heard.sender, heard.message.cmd, heard.chan, heard.arrived});
        changed_.insert(heard.group);
    };
    // What the hides and unhides of this call name. Who has hidden each is worked out once, when
    // all of them are stored: many can name one message.
    std::set<std::pair<std::string, Bytes>> named;
    // How many wait to get into each group that has been counted.
    std::map<std::string, size_t> counted;
    // placeOf() walks through all that was said about a person, so it is made once for each sender
    // in a chan, however many messages they sent. The names point into heard_.
    std::map<std::tuple<std::string_view, std::string_view, std::string_view>, group::Place> places;
    for (const Heard &heard : heard_) {
        Entry &entry = groups_.entries_.at(heard.group);
        const Group &shown = entry.group;
        const Cmd cmd = heard.message.cmd;
        // A message is taken or folded once, whatever object it comes in again.
        if (store.known(heard.id))
            continue;
        if (unrested.count(heard.group)) {
            setAside(heard); // the next call reads it after the statements
            continue;
        }
        // While no state is listed there is no list to judge by.
        auto verdict = group::Verdict::Drop;
        if (shown.state) {
            const std::tuple<std::string_view, std::string_view, std::string_view> who{
                heard.group, heard.chan, heard.sender};
            auto place = places.find(who);
            if (place == places.end())
                place = places
                            .emplace(who, group::placeOf(shown.book, shown.settled, heard.chan,
                                                         heard.sender,
                                                         isBoss(shown) || entry.serverMode))
                            .first;
            verdict = group::judge(
                group::arrivalOf(heard.message, heard.sender, heard.expires, heard.arrived),
                place->second, [&](int64_t moment) {
                    return store.taken(heard.group, heard.sender, cmd == Cmd::Post, moment);
                });
        }
        if (verdict == group::Verdict::Drop) {
            // Set aside for when its sender may say it. What else is against it is for good.
            if (!may(entry, heard.sender, cmd))
                setAside(heard);
        } else if (cmd == Cmd::Chat || cmd == Cmd::Post) {
            keepMessage(store, entry, heard, verdict);
        } else if (cmd == Cmd::Asks || cmd == Cmd::Request) {
            keepRequest(store, entry, heard, counted);
            // The program that runs the group passes a request on (Sending::passOn()), and says
            // nothing more about somebody while an `asks` about them runs: until its object ends,
            // or its request if that is earlier, so that their next request does not wait.
            if (coordinatorKeys(entry, vault_)) {
                if (cmd == Cmd::Asks)
                    store.hearAsks(heard.group, heard.message.address,
                                   std::min(heard.expires, heard.message.until));
                groups_.mark(heard.group);
            }
        } else {
            keepHide(store, heard, named);
        }
    }
    // Of those that were named the ones that are here show it now, the others when they come.
    for (const auto &[address, id] : named)
        if (const std::string author = store.authorOf(address, id); !author.empty())
            store.setHiddenBy(
                address, id,
                group::hiddenBy(store.hidings(address, id), author,
                                groups_.entries_.at(address).group.settled.list.owner));
    // A key is kept of everybody on the list who writes. Who is asked for may have written.
    for (const auto &[who, key] : wrote_) {
        const auto &[address, sender] = who;
        if (groups_.entries_.at(address).group.settled.list.members.count(sender)) {
            store.setKey(address, sender, group::compressed(key));
            found(sender);
        }
    }
    heard_.clear();
    wrote_.clear();
    waitingBytes_ = 0;
}

void Groups::Reading::keepMessage(GroupStore &store, const Entry &entry, const Heard &heard,
                                  group::Verdict verdict) {
    GroupMessage message = messageOf(heard);
    if (verdict != group::Verdict::Take) { // folded
        store.addFold(heard.group, message.id, message.object, heard.chan, message.author,
                      message.time / 1000 / kDay, message.post, verdict == group::Verdict::Former,
                      message.time);
        return;
    }
    // Not unread: what had come before the group was opened here, and what somebody with an
    // identity of this vault wrote, perhaps on another computer.
    message.unread = message.arrived >= entry.openedAt && !identityOf(vault_, message.author);
    message.hiddenBy = group::hiddenBy(store.hidings(heard.group, message.id), message.author,
                                       entry.group.settled.list.owner);
    store.addMessage(heard.group, message);
    ++stored_;
}

void Groups::Reading::keepHide(GroupStore &store, const Heard &heard,
                               std::set<std::pair<std::string, Bytes>> &named) {
    const group::Message &said = heard.message;
    store.addHide(heard.group, heard.id,
                  {said.cmd == group::Cmd::Hide, heard.sender, said.time,
                   group::tagOf(heard.sender, said.id)},
                  said.messages);
    hides_.insert(heard.group);
    for (const Bytes &id : said.messages)
        named.emplace(heard.group, id);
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
    row.sentBy = waiting.sentBy; // written with a new row only
    std::optional<GroupStore::Chan> chan;
    row.seen.chan = chanOf(store, shown.address, state, chan);
    row.content = std::move(state.contentKey);
    bool changed = store.addState(shown.address, row, state.list.members, waiting.object);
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
    // Of what was sent to the coordinator only a leave counts.
    if (!statement || (heard.chan.empty() && statement->act != group::Cmd::Leave))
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
    return true;
}

bool Groups::Reading::readBack(GroupStore &store, bool statements, int &left) {
    // A statement takes little and is stored right after its round, which may bring 4 MB. The rest
    // waits until the list has come to rest, so it ends where more than that waits.
    const size_t most = statements ? waitingBytes_ + kMaxWaiting : kMaxWaiting;
    const int before = left;
    for (auto &[address, entry] : groups_.entries_) {
        if (!entry.ask)
            continue;
        for (const auto &[sender, cmd] : store.droppedOf(address)) {
            if (group::isStatement(cmd) != statements || !may(entry, sender, cmd))
                continue;
            // One at a time, so that nothing is taken that is not read.
            while (left > 0 && waitingBytes_ <= most) {
                const auto rows = store.takeDropped(address, sender, cmd, 1);
                if (rows.empty())
                    break;
                --left;
                again(entry, rows.front());
            }
        }
    }
    return left < before;
}

bool Groups::Reading::statementsWait(const GroupStore &store, const Entry &entry) {
    const auto who = store.droppedOf(entry.group.address);
    return std::any_of(who.begin(), who.end(), [&entry](const auto &one) {
        return group::isStatement(one.second) && may(entry, one.first, one.second);
    });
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
        if (const Identity *coordinator = coordinatorKeys(entry, vault_))
            hear(entry, {}, *coordinator, *object, *header);
    } else if (const auto found = entry.chans.find(dropped.chan);
               found != entry.chans.end() && tried(found->second.left, header->expires)) {
        hear(entry, found->first, {found->first, true, found->second.keys.data()}, *object,
             *header);
    }
}

void Groups::Reading::forgetOld(GroupStore &store, Entry &entry) {
    const int64_t before = group::currentOf(entry.group.book).last - group::kKept;
    const auto &statements = entry.group.book.statements;
    if (std::none_of(statements.begin(), statements.end(), [before](const auto &seen) {
            return seen.statement.time < before * 1000 && seen.statement.arrived < before;
        }))
        return;
    store.forgetStatements(entry.group.address, before * 1000);
    const bool asked = entry.ask;
    groups_.resettle(store, entry);
    entry.ask = asked; // what is forgotten lets nobody say more
}

void Groups::Reading::remember(const Entry &entry) {
    const auto [noted, fresh] = before_.try_emplace(entry.group.address);
    // A list can have a thousand members, so it is copied only where one is about to change.
    if (fresh && entry.group.state)
        noted->second = group::Settled{entry.group.settled.list, {}, entry.group.settled.closed};
}

void Groups::Reading::tellChanges(GroupStore &store) {
    for (const auto &[address, was] : before_)
        if (was) // nothing to say without a list before
            tellLines(store, groups_.entries_.at(address), *was);
    before_.clear();
}

void Groups::tellLines(GroupStore &store, const Entry &entry, const group::Settled &was) {
    // Nothing to say either where the state cannot be read now.
    if (!entry.group.state)
        return;
    const std::string &address = entry.group.address;
    for (auto line : group::linesBetween(was, entry.group.book, entry.group.settled)) {
        const auto last =
            line.person.empty() ? std::nullopt : store.lastLineTime(address, line.person);
        if (!last) {
            // Of the group, and of somebody of whom nothing is told yet, what was before the group
            // was opened here is not told: how the first pass was cut into slices must not show.
            if (line.time < entry.openedAt * 1000)
                continue;
        } else if (line.time < *last) {
            // The last line about somebody says what the list says about them, so a change is told
            // after what was told of them before. What is older than that has not brought it
            // about.
            line.time = *last;
            line.by.clear();
        }
        store.addLine(address, line);
    }
}

int Groups::Reading::settle() {
    if (groups_.entries_.empty())
        return 0;
    workIn();
    GroupStore store(mailbox_);
    // Only a state moves the time that decides what is old.
    for (const auto &address : dated_)
        if (Entry &entry = groups_.entries_.at(address); entry.group.state)
            forgetOld(store, entry);
    dated_.clear();
    for (const auto &address : changed_)
        store.trimDropped(address);
    changed_.clear();
    // Only now, with all messages judged: one that came in the same step as its hide is here.
    for (const auto &address : hides_)
        store.trimHides(address);
    hides_.clear();
    tellChanges(store);
    // How far the store has been read with these groups, in the commit of what was read. Only when
    // it has moved, so that an idle step writes nothing.
    if (const int64_t checkpoint = mailbox_.checkpoint(); groups_.readTo_ != checkpoint) {
        store.setReadTo(checkpoint);
        groups_.readTo_ = checkpoint;
    }
    for (auto &[address, entry] : groups_.entries_)
        entry.group.catchingUp = stillReading(entry);
    return std::exchange(stored_, 0);
}

int Groups::Reading::catchUp(int budgetMs) {
    if (groups_.entries_.empty()) {
        comeIn(); // the first group of this mailbox may
        return 0;
    }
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
            const Identity *coordinator = coordinatorKeys(entry, vault_);
            entry.letters = !coordinator
                                ? GroupPass{}
                                : walk(entry.letters, [&](const auto &object, const auto &header) {
                                      if (readable(object, header))
                                          hear(entry, {}, *coordinator, object, header);
                                  });
            store.setLetters(address, entry.letters);
        }
    }
    const int stored = settle();
    answerQuestions(store); // by the states as all of the step has left them
    comeIn();
    return stored;
}
} // namespace bmc
