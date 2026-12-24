// Who asks to get into a group (docs/groups.md, "Messages" and "What a program takes from the
// chan"), and whether the key of its chan has got out (section 10 of
// docs/superpowers/specs/2026-12-18-group-chats-design.md). GroupStore keeps the rows. What they
// mean is here.
#include <algorithm>
#include <bmc/group_book.h>
#include <bmc/group_chan.h>
#include <bmc/group_message.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <set>
#include <string_view>
#include <utility>

namespace bmc {
namespace {
constexpr int64_t kDay = 86400; // in seconds
// While this many wait to get into a group, nobody else is taken.
constexpr size_t kMostWaiting = 200;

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
    const auto out = group::wentOutAt(shown.book, shown.settled, row.person);
    return !out || *out < row.until - group::lifeOf(group::Cmd::Request);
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

std::string Groups::words(Cache &cache, Mailbox &mailbox, const Vault &vault,
                          const std::string &group, const GroupRequest &request) {
    if (!find(mailbox, vault, group))
        return {};
    Entry &entry = entries_.at(group);
    const auto object = cache.object(request.object);
    if (!object)
        return {};
    // What the object says for this person, if `key` opens it: a request that they have signed, or
    // an `asks` about them. Words are never blank, so nothing means it says nothing for them.
    const auto read = [&](const IdentityRef &key) -> std::string {
        const auto opened = Wire::decodeMessage(object->payload, key);
        if (!opened)
            return {};
        auto said = group::readMessage(opened->message.body);
        if (!said)
            return {};
        const bool theirs = said->cmd == group::Cmd::Request
                                ? opened->sender.address == request.person
                                : said->cmd == group::Cmd::Asks && said->address == request.person;
        return theirs ? std::move(said->words) : std::string();
    };
    for (const auto &[chan, key] : entry.chans)
        if (auto words = read({chan, true, key.keys.data()}); !words.empty())
            return words;
    const Identity *coordinator = coordinatorKeys(entry, vault);
    return coordinator ? read(*coordinator) : std::string();
}

void Groups::refuse(Mailbox &mailbox, const std::string &group, const std::string &person) {
    GroupStore(mailbox).refuseRequest(group, person);
}

void Groups::refuseAll(Mailbox &mailbox, const std::string &group) {
    GroupStore(mailbox).refuseRequests(group);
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
