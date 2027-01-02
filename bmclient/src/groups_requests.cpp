// Who asks to get into a group (docs/groups.md, "Messages" and "What a program takes from the
// chan"), and whether the key of its chan has got out (section 10 of
// docs/superpowers/specs/2026-12-18-group-chats-design.md). Here is what a program does that asks,
// what the owner's program passes on to the admins, how somebody is let in, and what the rows of
// those who wait mean. GroupStore keeps the rows.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_book.h>
#include <bmc/group_chan.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/mailbox.h>
#include <bmc/vault.h>
#include <set>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
// While this many wait to get into a group, nobody else is taken.
constexpr size_t kMostWaiting = 200;
// So many `asks` a program makes on one day at the most, however many strangers ask.
constexpr int kAsksADay = 20;

// Who is in the group, or known to be banned from it, has nothing to ask for.
bool memberOrBanned(const group::List &list, const std::string &person) {
    return list.members.count(person) || (list.banned && list.banned->count(person));
}
} // namespace

bool Groups::stillWaits(const Group &shown, const GroupStore::RequestRow &row, int64_t now) {
    if (row.refused || row.until <= now || memberOrBanned(shown.settled.list, row.person))
        return false;
    // Who has gone out since they asked had been let in meanwhile: the request is answered. This
    // walks through all that was said, so it is asked last.
    const int64_t asked = row.until - group::lifeOf(group::Cmd::Request);
    return !group::outSince(shown.book, shown.settled, row.person, asked, asked);
}

void Groups::Reading::keepRequest(GroupStore &store, const Entry &entry, const Heard &heard,
                                  std::map<std::string, size_t> &counted) {
    const Group &shown = entry.group;
    // An `asks` names who asks and until when. A `request` is its sender's own, and runs out with
    // its object.
    const bool passedOn = heard.message.cmd == group::Cmd::Asks;
    const GroupStore::RequestRow row{passedOn ? heard.message.address : heard.sender, heard.object,
                                     passedOn ? heard.message.until : heard.expires};
    // judge() drops the request of who needs none, but not what is passed on about them.
    if (memberOrBanned(shown.settled.list, row.person))
        return;
    const auto before = store.request(heard.group, row.person);
    const bool waited = before && stillWaits(shown, *before, now_);
    if (!waited) {
        // This would be one more who waits. Counting them looks at every row, so it is done once
        // for a group and then kept up to date.
        const auto [count, fresh] = counted.try_emplace(heard.group, 0);
        if (fresh)
            for (const auto &other : store.requests(heard.group))
                count->second += stillWaits(shown, other, now_);
        if (count->second >= kMostWaiting)
            return;
    }
    if (!store.addRequest(heard.group, row))
        return;
    store.forgetRequests(heard.group, now_);
    if (!waited && stillWaits(shown, row, now_))
        ++counted[heard.group];
}

std::vector<GroupRequest> Groups::waiting(Mailbox &mailbox, const Vault &vault,
                                          const std::string &group, int64_t now) {
    const Group *shown = find(mailbox, vault, group);
    if (!shown || !isBoss(*shown) || shown->settled.closed)
        return {};
    std::vector<GroupRequest> found;
    for (auto &row : GroupStore(mailbox).requests(group))
        if (stillWaits(*shown, row, now))
            found.push_back({std::move(row.person), row.until, std::move(row.object)});
    return found;
}

std::optional<Groups::Asked> Groups::asked(Cache &cache, Entry &entry, const Vault &vault,
                                           const GroupRequest &request) {
    const auto object = cache.object(request.object);
    if (!object)
        return {};
    // What the object says for this person, if `key` opens it: a request that they have signed, or
    // an `asks` about them.
    const auto read = [&](const IdentityRef &key) -> std::optional<Asked> {
        auto opened = Wire::decodeMessage(object->payload, key);
        if (!opened)
            return {};
        auto said = group::readMessage(opened->message.body);
        if (!said)
            return {};
        if (said->cmd == group::Cmd::Request && opened->sender.address == request.person) {
            const group::PublicKeys keys{group::compressed(opened->sender.signingKey),
                                         group::compressed(opened->sender.encryptionKey)};
            return Asked{std::move(said->words), keys, std::move(opened->sender)};
        }
        if (said->cmd == group::Cmd::Asks && said->address == request.person)
            return Asked{std::move(said->words), said->keys, std::nullopt};
        return {};
    };
    // The coordinator's keys first, in the owner's program: a request to a private group is sent
    // there, and each chan tried in vain costs.
    if (const Identity *coordinator = coordinatorKeys(entry, vault))
        if (auto found = read(*coordinator))
            return found;
    for (const auto &[chan, key] : entry.chans)
        if (auto found = read({chan, true, key.keys.data()}))
            return found;
    return {};
}

std::string Groups::words(Cache &cache, Mailbox &mailbox, const Vault &vault,
                          const std::string &group, const GroupRequest &request) {
    if (!find(mailbox, vault, group))
        return {};
    auto said = asked(cache, entries_.at(group), vault, request);
    return said ? std::move(said->words) : std::string();
}

int64_t Groups::ask(Mailbox &mailbox, const Vault &vault, const std::string &group,
                    const std::string &me, const std::string &words, int64_t nowMs) {
    const Group *shown = find(mailbox, vault, group);
    if (!shown)
        throw Error(Code::State, "the group is not open here");
    const Identity *identity = identityOf(vault, me);
    if (!identity || identity->chan)
        throw Error(Code::Argument, "an identity of the vault that is no chan asks to get in");
    group::Message request;
    request.cmd = group::Cmd::Request;
    request.group = group;
    request.words = words;
    const std::string body = group::writeMessage(request); // throws for words no program takes
    // What the newest state says, which a stranger of a private group cannot open.
    const std::optional<Newest> newest = entries_.at(group).newest;
    if (!newest)
        throw Error(Code::State, "no state of the group is here yet");
    if (newest->closed)
        throw Error(Code::State, "the group is closed");
    if (!newest->requests)
        throw Error(Code::State, "the group takes no requests");
    const int64_t now = nowMs / 1000;
    checkPart(mailbox, vault, group, me, now);
    if (onList(group, me))
        throw Error(Code::State, "this identity is in the group already");
    const bool takesOver = shown->me != me;
    GroupStore store(mailbox);
    // One at a time. With another identity there is none on its way that may still count, as
    // checkPart() refuses while one of this vault is.
    if (!takesOver)
        for (const GroupOut &row : store.outs(group))
            if (row.cmd == group::Cmd::Request && row.state != GroupOut::State::Failed)
                throw Error(Code::State, "a request is on its way");
    GroupOut out;
    out.group = group;
    out.cmd = request.cmd;
    out.kind = newest->kind;
    out.person = me;
    out.body = body;
    out.time = nowMs;
    Mailbox::Batch batch(mailbox);
    // As join() does, it reads the group again from the start: a member on a new computer is found
    // on the list before anything goes out.
    if (takesOver)
        takePart(mailbox, group, me, now);
    // What an earlier request has left goes: it failed, or its writer gave way.
    for (GroupOut &row : store.outs(group))
        if (row.cmd == group::Cmd::Request) {
            Sending::endJob(mailbox, root_, row);
            store.removeOut(row.row);
        }
    const int64_t row = store.addOut(out);
    batch.commit();
    if (takesOver)
        forget(); // memory does not have the group as it is now
    else
        mark(group);
    return row;
}

void Groups::allow(Cache &cache, Mailbox &mailbox, const Vault &vault, const std::string &group,
                   const std::string &person, int64_t nowMs) {
    const int64_t now = nowMs / 1000;
    const auto all = waiting(mailbox, vault, group, now);
    const auto found = std::find_if(all.begin(), all.end(),
                                    [&](const GroupRequest &one) { return one.person == person; });
    if (found == all.end())
        throw Error(Code::State, "they do not wait to get into this group");
    Entry &entry = entries_.at(group);
    // As send() of an add.
    const Group &shown = entry.group;
    if (!shown.receives || !shown.settled.list.members.count(shown.me) ||
        !identityOf(vault, shown.me))
        throw Error(Code::State, "only a member of the group can let somebody in");
    const auto said = asked(cache, entry, vault, *found);
    if (!said)
        throw Error(Code::State, "what they wrote is not here any more");
    group::Message add;
    add.cmd = group::Cmd::Add;
    add.group = group;
    add.address = person;
    add.keys = said->keys;
    // The add and the mark are one commit: they wait no more, also while the add waits for the
    // owner. say() throws when the list does not let it be done.
    Mailbox::Batch batch(mailbox);
    say(mailbox, entry, std::move(add), nowMs);
    try {
        GroupStore(mailbox).refuseRequest(group, person);
        // What their request says about the work that they want, so that a key can go at once.
        if (said->sender)
            Delivery::keepKey(mailbox, *said->sender, now + 28 * kDay);
        batch.commit();
    } catch (...) {
        forget(); // the batch rolls back, and memory has the add
        throw;
    }
}

bool Groups::Sending::mayAsk(const Entry &entry, bool caughtUp) {
    return entry.newest && !entry.group.catchingUp &&
           (entry.newest->kind == group::Kind::Private || caughtUp);
}

void Groups::Sending::settleRequest(GroupStore &store, Entry &entry, GroupOut &row) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    // The first line that fits. Who is on the list has their answer.
    if (groups_.onList(entry.group.address, entry.group.me)) {
        remove(store, row);
        return;
    }
    if (row.state == State::Failed || !entry.newest)
        return;
    if (row.state == State::Out) {
        // An object that ends further ahead than its life is from a wrong clock, and nobody takes
        // it. What has come is read before the request counts as unanswered.
        if (row.expires > now_ &&
            row.expires - now_ <= group::lifeOf(group::Cmd::Request) + kAhead) {
            wake(entry, row.expires);
        } else if (caughtUp(entry)) {
            fail(store, row, Why::NoAnswer);
            return;
        }
    }
    if (entry.newest->closed)
        fail(store, row, Why::Closed);
    else if (!entry.newest->requests || (row.state != State::Out && !holdsIdentity(entry)))
        fail(store, row, Why::Gone);
    else if (row.kind == group::Kind::Private && entry.newest->kind == group::Kind::Public)
        fail(store, row, Why::Public);
    else if (row.state == State::Waits && !mayAsk(entry, groups_.caughtUp_))
        waitForNetwork(store, entry, row);
}

void Groups::Sending::passOn(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows) {
    using State = GroupOut::State;
    const Group &shown = entry.group;
    const std::string &address = shown.address;
    // There is somebody to tell in a private group with admins that this program runs, while it
    // takes requests.
    const std::vector<std::string> &admins = shown.settled.list.admins;
    const auto *srv = entry.serverMode ? groups_.serverFor(address) : nullptr;
    const bool runsHere =
        entry.serverMode
            ? (srv && shown.state && shown.receives && shown.state->server == srv->server)
            : (shown.state && shown.state->server.empty() && holdsIdentity(entry) &&
               coordinatorKeys(entry, vault_));
    const bool wanted =
        entry.newest && entry.newest->kind == group::Kind::Private && !entry.newest->closed &&
        entry.newest->requests &&
        std::any_of(admins.begin(), admins.end(),
                    [&](const std::string &one) { return one != shown.settled.list.owner; }) &&
        runsHere;
    store.forgetAsked(address, now_);
    const auto heard = store.asked(address); // about whom an `asks` still runs
    // A row goes when an `asks` has come back, this one or that of the owner's other computer, and
    // when there is nobody to tell or nothing to tell any more.
    std::set<std::string> kept;
    for (GroupOut &row : rows) {
        if (row.cmd != group::Cmd::Asks || row.state == State::Done)
            continue;
        const auto request = store.request(address, row.person);
        // One that has not gone out goes also when the person has asked once more since: it has
        // their old words and their old end. The same look makes it anew below.
        const auto told = row.state != State::Out ? group::readMessage(row.body) : std::nullopt;
        if (!wanted || row.state == State::Failed || heard.count(row.person) || !request ||
            !stillWaits(shown, *request, now_) || (told && told->until != request->until)) {
            remove(store, row);
            continue;
        }
        if (row.state == State::Out) {
            // Lost an hour after it went out, and another one is made below. A time far ahead is
            // from a wrong clock, and long ago.
            if (row.out - now_ <= kAhead && now_ < row.out + kHour) {
                wake(entry, row.out + kHour);
            } else if (caughtUp(entry)) {
                remove(store, row);
                continue;
            }
        } else if (row.state == State::Waits && !caughtUp(entry)) {
            waitForNetwork(store, entry, row);
        }
        kept.insert(row.person);
    }
    // What goes into the chan waits for the network, and nothing goes into that of a silent group.
    if (!wanted || !caughtUp(entry) || entry.turn.silent)
        return;
    const int64_t day = now_ / kDay;
    int made = store.asksMade(address, day);
    for (const auto &request : store.requests(address)) { // the ones that run out first in front
        if (kept.count(request.person) || request.refused || request.until <= now_)
            continue;
        if (const auto found = heard.find(request.person); found != heard.end()) {
            wake(entry, found->second); // then they can be told of again
            continue;
        }
        if (!stillWaits(shown, request, now_))
            continue;
        if (made >= kAsksADay) {
            wake(entry, (day + 1) * kDay);
            return;
        }
        const auto said =
            asked(cache_, entry, vault_, {request.person, request.until, request.object});
        if (!said)
            continue; // the node has their words no more
        group::Message asks;
        asks.cmd = group::Cmd::Asks;
        asks.group = address;
        asks.address = request.person;
        asks.keys = said->keys;
        asks.words = said->words;
        asks.until = request.until;
        GroupOut row;
        row.group = address;
        row.cmd = asks.cmd;
        row.kind = group::Kind::Private;
        row.person = request.person;
        row.body = group::writeMessage(asks);
        row.time = now_ * 1000;
        row.row = store.addOut(row);
        store.countAsks(address, day);
        ++made;
        rows.push_back(std::move(row)); // queue() makes its object
    }
}

void Groups::refuse(Mailbox &mailbox, const std::string &group, const std::string &person) {
    GroupStore(mailbox).refuseRequest(group, person);
    mark(group); // an `asks` about them does not go out any more
}

void Groups::refuseAll(Mailbox &mailbox, const std::string &group) {
    GroupStore(mailbox).refuseRequests(group);
    mark(group);
}

int64_t Groups::leaked(Mailbox &mailbox, const Vault &vault, const std::string &group,
                       int64_t now) {
    const Group *shown = find(mailbox, vault, group);
    // The chan of a public group is open to anybody, and nobody writes in a closed group.
    if (!shown || !shown->state || shown->settled.list.kind != group::Kind::Private ||
        shown->settled.closed)
        return 0;
    const group::Book &book = shown->book;
    const group::SeenState &current = group::currentOf(book);
    // An `add` that came from this chan was written with its key: whoever it is about has that from
    // somebody, whether or not the `add` has been done.
    std::set<std::string_view> addedHere;
    for (const auto &seen : book.statements)
        if (seen.statement.act == group::Cmd::Add && seen.chan == current.chan)
            addedHere.insert(seen.statement.address);
    const auto maySitThere = [&](const std::string &person) {
        const auto once = book.once.find(person);
        return shown->settled.list.members.count(person) || addedHere.count(person) ||
               (once != book.once.end() && book.states[once->second].chan == current.chan);
    };
    const auto senders = GroupStore(mailbox).droppedSenders(group, current.chan, now - kDay);
    return std::all_of(senders.begin(), senders.end(), maySitThere) ? 0 : current.number;
}
} // namespace bmc
