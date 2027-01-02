// What a program reads of its groups. The rows of the mailbox (group_store.h) are what counts.
// Memory is made from them, so it can be dropped and made again at any time.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/group_rules.h>
#include <bmc/group_title.h>
#include <bmc/groups.h>
#include <bmc/hash.h>
#include <bmc/mailbox.h>
#include <bmc/path.h>
#include <bmc/vault.h>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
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

// Reads only the open part of a state broadcast (works for private groups whose box stays closed).
std::optional<group::State> openStateOf(const std::string &coordinator, const Bytes &object) {
    if (object.empty())
        return {};
    const auto read = Wire::decodeBroadcast(object, coordinator);
    if (!read)
        return {};
    return group::readState(read->message.body, coordinator);
}
} // namespace

Groups::Groups(std::string root) : root_(std::move(root)) {}

void Groups::setDoorChecker(DoorChecker checker) {
    doorChecker_ = std::move(checker);
}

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

void Groups::checkPart(Mailbox &mailbox, const Vault &vault, const std::string &group,
                       const std::string &me, int64_t now) {
    load(mailbox);
    GroupStore store(mailbox);
    for (const auto &identity : vault.identities())
        if (identity.address != me && onList(group, identity.address))
            throw Error(Code::State, "another identity of this vault is in the group");
    for (const auto &[row, other] : store.joined(group))
        if (other != me && identityOf(vault, other))
            throw Error(Code::State, "another identity of this vault has joined the group");
    for (const auto &other : store.answered(group, now))
        if (other != me && identityOf(vault, other))
            throw Error(Code::State, "another identity of this vault has answered an invite");
    // What is said here is signed by the identity that takes part, so it goes with it.
    const auto found = entries_.find(group);
    if (found == entries_.end() || found->second.group.me == me ||
        !identityOf(vault, found->second.group.me))
        return;
    for (const GroupOut &row : store.outs(group)) {
        // Its answer may still let that one in, and then both would be.
        if (row.cmd == group::Cmd::Request && row.state != GroupOut::State::Failed)
            throw Error(Code::State, "another identity of this vault has asked to get in");
        if (row.cmd == group::Cmd::Leave &&
            (row.state == GroupOut::State::Waits || row.state == GroupOut::State::Works) &&
            !Sending::others(found->second, row, group::readMessage(row.body)))
            throw Error(Code::State, "another identity of this vault has still to leave the group");
    }
}

void Groups::takePart(Mailbox &mailbox, const std::string &group, const std::string &me,
                      int64_t now) {
    load(mailbox);
    GroupStore store(mailbox);
    // What the scan has passed is read again, by the passes of the group: a state that stayed
    // closed to `me`, or to nobody, opens with the key of `me`.
    const GroupPass unread{0, mailbox.checkpoint()};
    const auto found = entries_.find(group);
    if (found == entries_.end()) {
        store.add({group, me, "", now, unread, unread});
        return;
    }
    const Group &shown = found->second.group;
    if (shown.me != me && !shown.me.empty())
        dropSaid(mailbox, store, group);
    store.setMe(group, me);
    store.setPass(group, unread);
    store.setLetters(group, unread);
}

void Groups::dropSaid(Mailbox &mailbox, GroupStore &store, const std::string &group) {
    using State = GroupOut::State;
    for (GroupOut &row : store.outs(group)) {
        // An order for a state is the owner's, and nobody else takes their place.
        if (!row.cmd || row.cmd == group::Cmd::Order || row.state == State::Failed)
            continue;
        const bool statement = Sending::isStatement(row);
        const bool waiting = row.state == State::Waits || row.state == State::Works;
        const bool request = row.cmd == group::Cmd::Request;
        // A chat, a post or a hide that is out is signed already: it comes back, or is lost. A
        // request does neither.
        if (!waiting && !statement && !request)
            continue;
        Sending::endJob(mailbox, root_, row);
        // A statement that others have heard goes without a word: it would be said again, with the
        // new identity. So does a request that is out. Its writer is gone from the vault
        // (checkPart()), nobody waits for its answer, and it would count as one of the new one.
        if ((statement && (!waiting || row.out || row.earlier)) || (request && !waiting)) {
            store.removeOut(row.row);
            continue;
        }
        row.state = State::Failed;
        row.why = GroupOut::Why::Gone;
        row.next = 0;
        row.body.clear(); // setOut() keeps the one that is stored
        store.setOut(row);
    }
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

std::vector<GroupMessage> Groups::unfold(Cache &cache, Mailbox &mailbox, const Vault &vault,
                                         const std::string &group, const GroupFold &fold) {
    if (!find(mailbox, vault, group))
        return {};
    const Entry &entry = entries_.at(group);
    GroupStore store(mailbox);
    std::vector<GroupMessage> found;
    // The scan has read these objects before without harm, so no note is made of them here.
    for (const auto &folded : store.foldedObjects(group, fold)) {
        const auto key = entry.chans.find(folded.chan);
        const auto object = cache.object(folded.object);
        if (key == entry.chans.end() || !object)
            continue;
        const auto header = Wire::header(object->payload);
        auto read =
            Wire::decodeMessage(object->payload, {folded.chan, true, key->second.keys.data()});
        if (!header || !read)
            continue;
        auto said = group::readMessage(read->message.body);
        if (!said)
            continue;
        found.push_back(
            messageOf({group, folded.chan, read->sender.address, std::move(*said),
                       std::move(read->id), folded.object, header->expires, object->received}));
        GroupMessage &message = found.back();
        // As it was folded: the node may have got the object anew since.
        message.time = folded.time;
        message.hiddenBy = group::hiddenBy(store.hidings(group, message.id), message.author,
                                           entry.group.settled.list.owner);
    }
    return found;
}

GroupMessage Groups::messageOf(const Heard &heard) {
    const group::Message &said = heard.message;
    const int64_t moment = group::momentOf(said.cmd, said.time, heard.expires, heard.arrived);
    GroupMessage message;
    message.post = said.cmd == group::Cmd::Post;
    message.author = heard.sender;
    message.subject = said.subject;
    message.body = said.body;
    // Where the moment is that of the sender's own time, its milliseconds stay.
    message.time = moment == said.time / 1000 ? said.time : moment * 1000;
    message.arrived = heard.arrived;
    message.id = heard.id;
    message.object = heard.object;
    return message;
}

void Groups::forget() {
    entries_.clear();
    skipped_.clear();
    loaded_ = 0;
    readTo_.reset();
    caughtUp_ = false; // until the next tick says so again
}

bool Groups::catchingUp() const {
    return std::any_of(entries_.begin(), entries_.end(),
                       [](const auto &entry) { return entry.second.group.catchingUp; });
}

const Identity *Groups::identityOf(const Vault &vault, const std::string &address) {
    for (const auto &identity : vault.identities())
        if (identity.address == address)
            return &identity;
    return nullptr;
}

bool Groups::stillReading(const Entry &entry) {
    return entry.ask || entry.pass.isOpen() || entry.letters.isOpen() ||
           std::any_of(entry.chans.begin(), entry.chans.end(),
                       [](const auto &chan) { return chan.second.pass.isOpen(); });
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
        entry.openedAt = row.added;
        if (const auto *srv = serverFor(row.address)) {
            Identity copy;
            copy.address = srv->coordinator.address;
            copy.label = srv->coordinator.label;
            copy.chan = srv->coordinator.chan;
            std::memcpy(copy.keys.data(), srv->coordinator.keys.data(), copy.keys.size());
            entry.coordinator = std::move(copy);
            entry.sought = true;
            entry.serverMode = true;
        }
        remake(store, entry);
        // What a call has left to be read again is read by the next.
        entry.ask = entry.ask && mayBeReadAgain(store, entry);
        entry.group.catchingUp = stillReading(entry);
    }
    // A mailbox without a group asks for nothing more.
    if (!entries_.empty())
        for (const auto &[name, time] : mailbox.settings(std::string(kSkip)))
            skipped_.insert(name.substr(kSkip.size()));
    loaded_ = mailbox.timesOpened();
}

std::pair<const GroupStore::StateRow *, const GroupStore::StateRow *>
Groups::newestRows(const std::vector<GroupStore::StateRow> &states) {
    const GroupStore::StateRow *newest = nullptr, *listed = nullptr;
    for (const auto &row : states) {
        if (!newest || group::newer(row.seen.version, newest->seen.version))
            newest = &row;
        if (row.seen.listed && (!listed || group::newer(row.seen.version, listed->seen.version)))
            listed = &row;
    }
    return {newest, listed};
}

void Groups::remake(const GroupStore &store, Entry &entry) {
    Group &shown = entry.group;
    shown.state.reset();
    shown.receives = false;
    shown.book = {};
    shown.settled = {};
    shown.hasNewest = false;
    shown.newestClosed = false;
    shown.newestRequests = false;
    shown.newestKind = group::Kind::Private;
    shown.newestName.clear();
    shown.newestAbout.clear();
    shown.doorCard.clear();
    entry.newest.reset();
    entry.added.clear();
    entry.back.clear();
    const auto rows = store.states(shown.address);
    const auto [newest, listed] = newestRows(rows);
    // Without a state that can be read the group is as if none had come.
    if (listed)
        shown.state = stateOf(shown.address, *listed, store.stateObject(listed->id));
    // A request goes by the newest state, also by one that stays closed here.
    if (newest) {
        entry.newest = Newest{newest->seen.closed, newest->requests,
                              newest->seen.listed && shown.state ? shown.state->list.kind
                                                                 : group::Kind::Private};
        shown.hasNewest = true;
        shown.newestClosed = newest->seen.closed;
        shown.newestRequests = newest->requests;
        shown.newestKind = entry.newest->kind;
        if (shown.state && listed && newest->id == listed->id) {
            shown.newestName = shown.state->name;
            shown.newestAbout = shown.state->about;
            shown.doorCard = shown.state->doorCard;
        } else if (const auto open = openStateOf(shown.address, store.stateObject(newest->id))) {
            shown.newestKind = open->list.kind;
            shown.newestName = open->name;
            shown.newestAbout = open->about;
            shown.doorCard = open->doorCard;
        }
    }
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
    }
    // The keys of its chans, and since when the group has left each.
    for (const auto &chan : store.chans(shown.address)) {
        const auto [found, fresh] = entry.chans.try_emplace(chan.address);
        ChanKey &key = found->second;
        // A key of another length, as only a damaged mailbox has it, stays zero and opens
        // nothing; the passes of the chan end like any other.
        if (fresh && chan.key.size() == 32)
            std::memcpy(key.keys.data() + 32, chan.key.data(), 32);
        key.pass = chan.pass;
        key.left = shown.state ? group::leftAt(shown.book, chan.address) : std::nullopt;
        key.open = chan.open;
    }
    resettle(store, entry); // behind the chans: what is said here goes into one of them
    shown.catchingUp = stillReading(entry);
    entry.turn.marked = true; // what waits to go out is looked at again
}

void Groups::resettle(const GroupStore &store, Entry &entry) {
    Group &shown = entry.group;
    // There is no list to go by when the listed state cannot be read, and nothing here may keep
    // the rest of the mail from coming in.
    if (!shown.state)
        return;
    shown.book.statements = store.statements(shown.address);
    entry.back.clear();
    for (const auto &seen : shown.book.statements)
        if (seen.statement.author == shown.me)
            entry.back.insert(seen.statement.tag);
    Sending::addSaid(store, entry); // what is said here counts here at once
    // So do the owner's answers in their program, whose outbox alone has orders.
    shown.settled =
        group::settle(shown.book, group::answersOf(givenBy(shown.me, store.outs(shown.address))));
    entry.added.clear();
    for (const auto &seen : shown.book.statements)
        if (seen.statement.act == group::Cmd::Add)
            entry.added.insert(seen.statement.address);
    entry.ask = true;         // who may say what can be another now
    entry.turn.marked = true; // and who may send what
}

bool Groups::may(const Entry &entry, const std::string &sender, group::Cmd cmd) {
    using group::Cmd;
    const Group &shown = entry.group;
    if (!shown.state)
        return false; // while no state is listed, nobody may say anything
    const group::List &list = shown.settled.list;
    const auto among = [&sender](const std::vector<std::string> &admins) {
        return std::find(admins.begin(), admins.end(), sender) != admins.end();
    };
    switch (cmd) {
    case Cmd::Add:
    case Cmd::Remove:
    case Cmd::Ban:
    case Cmd::Unban:
        // Also an admin whom a statement has put out since: the list says what comes of it.
        return sender == shown.book.state.owner || among(shown.book.state.admins);
    case Cmd::Leave:
        return shown.book.once.count(sender) || list.members.count(sender) ||
               entry.added.count(sender);
    case Cmd::Hide:
    case Cmd::Unhide:
        return sender == list.owner || among(list.admins);
    case Cmd::Chat:
    case Cmd::Post:
        return list.members.count(sender);
    case Cmd::Asks:
        return list.kind == group::Kind::Private &&
               (sender == list.owner || sender == shown.address);
    case Cmd::Request:
        // Anybody may ask. Only the programs of the owner, the admins and a server coordinator
        // take it.
        return isBoss(shown) || entry.serverMode;
    default:
        return false;
    }
}

bool Groups::mayBeReadAgain(const GroupStore &store, const Entry &entry) {
    const auto who = store.droppedOf(entry.group.address);
    return std::any_of(who.begin(), who.end(),
                       [&entry](const auto &one) { return may(entry, one.first, one.second); });
}

bool Groups::isBoss(const Group &shown) {
    const group::List &list = shown.settled.list;
    return shown.state &&
           (shown.me == list.owner ||
            std::find(list.admins.begin(), list.admins.end(), shown.me) != list.admins.end());
}

const Identity *Groups::coordinatorIdentity(Mailbox &mailbox, const Vault &vault,
                                            const std::string &address) {
    load(mailbox);
    const auto found = entries_.find(address);
    return found == entries_.end() ? nullptr : coordinatorKeys(found->second, vault);
}

const Identity *Groups::coordinatorKeys(Entry &entry, const Vault &vault) {
    if (entry.serverMode)
        return entry.coordinator ? &*entry.coordinator : nullptr;
    const Group &shown = entry.group;
    // Before the first state the owner and the title are all there is of the group.
    if (shown.state && shown.state->list.owner != shown.me)
        return nullptr;
    // The owner and the title give them. Working them out is a search, made once.
    if (!entry.sought && group::titleFault(shown.title) == group::TitleFault::None)
        for (const auto &identity : vault.identities())
            if (identity.address == shown.me) {
                entry.sought = true;
                Identity made = group::coordinatorOf(identity, shown.title);
                if (made.address == shown.address)
                    entry.coordinator = std::move(made);
            }
    return entry.coordinator ? &*entry.coordinator : nullptr;
}

const Groups::ServerConfig *Groups::serverFor(const std::string &group) const {
    const auto found = servers_.find(group);
    return found == servers_.end() ? nullptr : &found->second;
}

std::optional<Bytes> Groups::pendingServerTarget(const Mailbox &mailbox, const std::string &group) {
    const std::string raw = mailbox.setting(std::string(kServerTarget) + group);
    if (raw.empty())
        return {};
    if (raw == "none")
        return Bytes{};
    if (raw.size() == 16) {
        try {
            return unhex(raw);
        } catch (const Error &) {
        }
    }
    return {};
}

Groups::ServerState Groups::evaluateServer(Mailbox &mailbox, const ServerConfig &srv,
                                           const Group &shown, const GroupStore::StateRow *newest,
                                           bool caughtUp) const {
    if (shown.settled.closed || (newest && newest->seen.closed))
        return ServerState::Stopped;
    const std::string activeKey =
        std::string(kServerActive) + shown.address + ":" + hex(srv.server);
    const bool wasActive = mailbox.setting(activeKey) == "1";
    if (shown.state && shown.receives && shown.state->server == srv.server) {
        if (!wasActive)
            mailbox.setSetting(activeKey, "1");
        return ServerState::Running;
    }
    if (wasActive)
        return ServerState::Stopped;
    if (shown.state && newest && group::newer(newest->seen.version, srv.baseVersion)) {
        if (!shown.state->server.empty() && shown.state->server != srv.server)
            return ServerState::Stopped;
        if (caughtUp && shown.state->server.empty())
            return ServerState::Stopped;
    }
    return ServerState::Waiting;
}

void Groups::attachServer(Mailbox &mailbox, const group::ServerFile &file, int64_t now) {
    GroupStore store(mailbox);
    const auto header = Wire::header(file.state);
    const auto read = Wire::decodeBroadcast(file.state, file.group);
    if (!header || !read || !read->message.subject.empty())
        throw Error(Code::Argument, "coordinator file does not hold a valid state broadcast");
    const ByteView encKey(file.coordinator.keys.data() + 32, 32);
    const auto st = group::readState(read->message.body, file.group, {encKey, {}});
    if (!st || !st->opened)
        throw Error(Code::Argument, "coordinator keys cannot open the state in the file");

    Identity coordCopy;
    coordCopy.address = file.coordinator.address;
    coordCopy.label = file.coordinator.label;
    coordCopy.chan = file.coordinator.chan;
    std::memcpy(coordCopy.keys.data(), file.coordinator.keys.data(), coordCopy.keys.size());
    servers_[file.group] = ServerConfig{std::move(coordCopy), file.server, group::versionOf(*st)};
    const GroupPass passed{0, mailbox.checkpoint()};
    store.add({file.group, "", file.title, now, passed, passed});
    forget();
    load(mailbox);

    // Seed the file's state if the mailbox does not have any state yet so the server can open the
    // group's chans and verify the owner right away while waiting for a state naming its file.
    if (store.states(file.group).empty()) {
        Cache emptyCache(root_);
        Vault emptyVault;
        Mailbox::Batch batch(mailbox);
        Reading reading(*this, emptyCache, mailbox, emptyVault, now);
        CachedObject obj;
        obj.hash = hex(hash(Digest::Sha256, file.state));
        obj.payload = file.state;
        obj.received = now;
        obj.sequence = 0;
        reading.broadcast(obj, *header);
        reading.settle();
        batch.commit();
        forget();
        load(mailbox);
    }
}

Groups::ServerState Groups::serverState(Mailbox &mailbox, const Vault &vault,
                                        const std::string &group) {
    const auto *srv = serverFor(group);
    if (!srv)
        return ServerState::None;
    const Group *shown = find(mailbox, vault, group);
    if (!shown)
        return ServerState::Waiting;
    const auto rows = GroupStore(mailbox).states(group);
    const auto [newest, _] = newestRows(rows);
    return evaluateServer(mailbox, *srv, *shown, newest, caughtUp_ && !shown->catchingUp);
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
} // namespace bmc
