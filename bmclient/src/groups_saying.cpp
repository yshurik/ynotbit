// Statements: what an owner and an admin say about the list of a group, and a member who leaves,
// and how they and the hides are said (groups.h). A statement counts here at once and goes out,
// also when a state has it already; then again every 14 days and in every new chan until a state
// has taken it in. It keeps its id and its time, so that it stays one statement. Only one that
// was said by a clock far ahead is said anew.
#include "groups_sending.h"
#include <algorithm>
#include <bmc/delivery.h>
#include <bmc/error.h>
#include <bmc/group_chan.h>
#include <bmc/mailbox.h>
#include <bmc/random.h>
#include <bmc/vault.h>
#include <utility>

namespace bmc {
// The id of a statement, a hide, an unhide or an order: of this message alone.
void giveId(group::Message &message) {
    message.id.assign(8, 0);
    randomBytes(message.id.data(), message.id.size());
}

namespace {
// A statement that was handed over less than this ago does not go out again.
constexpr int64_t kAgain = 14 * kDay;
// How long after the group has left its private chan a statement of that time still goes there.
constexpr int64_t kNotice = 7 * kDay;

// Whether the two name one message.
bool share(const std::vector<Bytes> &a, const std::vector<Bytes> &b) {
    return std::any_of(a.begin(), a.end(), [&b](const Bytes &id) {
        return std::find(b.begin(), b.end(), id) != b.end();
    });
}
// Whom a statement is about: a leave is about who says it.
const std::string &about(const group::Message &said, const std::string &author) {
    return said.cmd == group::Cmd::Leave ? author : said.address;
}
} // namespace

std::optional<std::string> Groups::Sending::whereTo(const Entry &entry, const GroupOut &row,
                                                    std::optional<int64_t> now) {
    const Group &shown = entry.group;
    // A request goes by the newest state, which a stranger cannot open: to the coordinator of a
    // private group, and into the chan of a public one, unless it was written in the private time.
    if (row.cmd == group::Cmd::Request) {
        if (!entry.newest)
            return {};
        if (entry.newest->kind == group::Kind::Private)
            return std::string();
        if (row.kind != group::Kind::Public || !shown.state)
            return {};
        return group::currentOf(shown.book).chan;
    }
    // A state that is given back goes to the coordinator, whose it is, in a group of either kind.
    if (row.cmd == group::Cmd::State)
        return std::string();
    // A remote order goes from the owner directly to the coordinator running on a server.
    if (row.cmd == group::Cmd::Order) {
        if (shown.state && !shown.state->server.empty())
            return std::string();
        return {};
    }
    if (!shown.state)
        return {};
    // The kind as the state has it: no statement changes it, and the book may not be settled yet.
    const bool isPublic = shown.book.state.kind == group::Kind::Public;
    if (isPublic && row.cmd == group::Cmd::Leave)
        return std::string(); // to the coordinator
    if (!isPublic || row.kind == group::Kind::Public)
        return group::currentOf(shown.book).chan;
    // It was written while the group was private, and nothing of that time goes into a public
    // chan. A statement still goes where the members of that time are, for a while.
    if (!isStatement(row))
        return {};
    std::string chan = formerChan(entry);
    if (chan.empty())
        return {};
    if (now) {
        const auto left = group::leftAt(shown.book, chan);
        if (!left || *now - *left > kNotice)
            return {};
    }
    return chan;
}

std::string Groups::Sending::formerChan(const Entry &entry) {
    const group::SeenState *last = nullptr;
    for (const group::SeenState &state : entry.group.book.states) {
        // The chan of a public group tells which states were public. All others were private.
        const auto key = entry.chans.find(state.chan);
        if (key != entry.chans.end() && key->second.open)
            continue;
        if (!last || group::newer(state.version, last->version))
            last = &state;
    }
    return last ? last->chan : std::string();
}

bool Groups::Sending::toCoordinator(const GroupOut &row, const std::optional<std::string> &to) {
    return (row.cmd == group::Cmd::Leave || row.cmd == group::Cmd::Order) && to && to->empty();
}

group::SeenStatement Groups::Sending::saidAt(const Entry &entry, const GroupOut &row,
                                             group::Statement statement) {
    group::SeenStatement seen;
    statement.arrived = row.time / 1000;
    seen.statement = std::move(statement);
    seen.expires = row.time / 1000 + group::lifeOf(*row.cmd);
    seen.chan = whereTo(entry, row, std::nullopt).value_or("");
    return seen;
}

void Groups::Sending::addSaid(const GroupStore &store, Entry &entry) {
    const std::string &me = entry.group.me;
    for (const GroupOut &row : store.outs(entry.group.address)) {
        if (!isStatement(row) || row.state == GroupOut::State::Failed)
            continue;
        const auto said = group::readMessage(row.body);
        if (!said)
            continue; // as only a damaged mailbox has it
        auto statement = group::statementOf(*said, me, row.time / 1000);
        // What has come back stands in the book already.
        if (!statement || entry.back.count(statement->tag))
            continue;
        entry.group.book.statements.push_back(saidAt(entry, row, std::move(*statement)));
    }
}

bool Groups::Sending::others(const Entry &entry, const GroupOut &row,
                             const std::optional<group::Message> &said) {
    return row.out || row.earlier ||
           (said && entry.back.count(group::tagOf(entry.group.me, said->id)));
}

int64_t Groups::Sending::timeOf(const GroupStore &store, const Entry &entry,
                                const group::Message &message, int64_t nowMs, int64_t lastSent,
                                std::optional<int64_t> number) {
    // This moment, but later than what this run of the program has given and than all that is
    // known about the same: the clock of another computer that is some minutes ahead must not
    // make an add after a remove do nothing. What lies far ahead is from a wrong clock, which
    // nobody takes, and does not count.
    int64_t time = nowMs;
    const int64_t far = nowMs + kAhead * 1000;
    const auto after = [&time, far](int64_t known) {
        if (known >= time && known < far)
            time = known + 1;
    };
    after(lastSent);
    const bool folding = message.cmd == group::Cmd::Hide || message.cmd == group::Cmd::Unhide;
    const std::string &me = entry.group.me;
    if (folding) {
        for (const Bytes &id : message.messages)
            for (const group::Hiding &said : store.hidings(entry.group.address, id))
                after(said.time);
    } else {
        for (const auto &seen : entry.group.book.statements)
            if (seen.statement.address == about(message, me))
                after(seen.statement.time);
    }
    // Those of the outbox too, also the failed ones: they are known here. Of the rows behind
    // `number`, the earliest time that one has for the same, and how many of them have the time of
    // a wrong clock and are said anew later.
    int64_t first = far, wrong = 0;
    for (const GroupOut &row : store.outs(entry.group.address)) {
        if (folding ? !isFolding(row) : !isStatement(row))
            continue;
        const auto said = group::readMessage(row.body);
        if (!said || !(folding ? share(said->messages, message.messages)
                               : about(*said, me) == about(message, me)))
            continue;
        after(said->time);
        if (!number || row.row <= *number)
            continue;
        if (said->time < far)
            first = std::min(first, said->time);
        else
            ++wrong;
    }
    // What was said last stays the last word. Room is left for those of a wrong clock in between.
    return first < far ? std::min(time, first - 1 - wrong) : time;
}

Groups::Sending::Standing Groups::Sending::standingOf(const Entry &entry) {
    const group::Book &book = entry.group.book;
    const std::vector<group::Fate> &fates = entry.group.settled.fates;
    Standing standing;
    for (size_t i = 0; i < book.statements.size() && i < fates.size(); ++i) {
        const group::Statement &said = book.statements[i].statement;
        if (said.author == entry.group.me)
            standing.own.try_emplace(said.tag, fates[i], &said);
        if (fates[i] != group::Fate::Counts && fates[i] != group::Fate::Waits)
            continue;
        const auto [found, fresh] = standing.earliest.try_emplace(said.address, &said);
        if (!fresh && group::later(*found->second, said))
            found->second = &said;
    }
    return standing;
}

bool Groups::Sending::statement(GroupStore &store, Entry &entry, GroupOut &row,
                                const Standing &standing) {
    using State = GroupOut::State;
    using Why = GroupOut::Why;
    using group::Fate;
    if (row.state == State::Failed)
        return false;
    const Group &shown = entry.group;
    const auto to = whereTo(entry, row, now_);
    // A leave to the coordinator goes also while the program has not caught up.
    if (!caughtUp(entry) && !toCoordinator(row, to)) {
        if (row.state == State::Waits)
            waitForNetwork(store, entry, row);
        return false;
    }
    // Nothing is judged and nothing fails while the group is silent: that waits for a state.
    if (entry.turn.silent && !toCoordinator(row, to)) {
        waitForMembers(store, row);
        return false;
    }
    const auto said = group::readMessage(row.body);
    const bool handed = others(entry, row, said);
    // From longer than its life before the newest state, no list goes by it any more.
    const int64_t time = (said ? said->time : row.time) / 1000;
    if (shown.state && time < group::newestOf(shown.book).last - group::lifeOf(*row.cmd)) {
        if (handed)
            remove(store, row);
        else
            fail(store, row, Why::Old);
        return true;
    }
    const group::Tag tag = said ? group::tagOf(shown.me, said->id) : group::Tag();
    // What has become of it, and whether an earlier statement about the same person counts or
    // waits.
    std::optional<Fate> fate;
    bool earlierCounts = false;
    if (const auto own = standing.own.find(tag); said && own != standing.own.end()) {
        fate = own->second.first;
        const group::Statement &mine = *own->second.second;
        const auto found = standing.earliest.find(mine.address);
        earlierCounts = found != standing.earliest.end() && group::later(mine, *found->second);
    }
    // A state has it: done, refused, held back, or a leave of who is not on it any more. Not one
    // that is done while an earlier word about the same person counts or waits: without it that
    // word would have its way, here and with everybody else.
    const auto &held = shown.book.state.held;
    const bool had = (fate == Fate::Done && !earlierCounts) || fate == Fate::Refused ||
                     (fate == Fate::Waits && std::count(held.begin(), held.end(), tag)) ||
                     (row.cmd == group::Cmd::Leave && fate == Fate::Ignored &&
                      !shown.settled.list.members.count(shown.me));
    if (had && handed) {
        done(store, row);
        return false;
    }
    if (had && fate == Fate::Refused) {
        fail(store, row, Why::Gone);
        return true;
    }
    // Any other goes out once all the same, for nobody else has heard it. The state that has it
    // can lose against one that the owner's other computer made at the same moment.
    std::optional<Why> why;
    if (shown.settled.closed)
        why = Why::Closed;
    // A leave to the coordinator needs no list that is open here.
    else if ((!shown.receives && !toCoordinator(row, to)) || !holdsIdentity(entry))
        why = Why::Gone;
    else if (!to)
        why = Why::Public;
    else if (fate == Fate::Ignored && row.cmd != group::Cmd::Leave) {
        // A copy heard back in a chan that a winning state had already left is dropped by judge()
        // there. It is gone only when it was judged in `*to` or its author may not ask in the
        // state's list.
        const auto &admins = shown.book.state.admins;
        const bool mayAsk = shown.me == shown.book.state.owner ||
                            std::count(admins.begin(), admins.end(), shown.me);
        const bool inTo = std::any_of(shown.book.statements.begin(), shown.book.statements.end(),
                                      [&](const group::SeenStatement &seen) {
                                          return seen.statement.author == shown.me &&
                                                 seen.statement.tag == tag && seen.chan == *to;
                                      });
        if (!mayAsk || inTo)
            why = Why::Gone;
    }
    if (why) {
        if (handed) {
            stayOut(store, row); // others have it
            return false;
        }
        // What a state has is there: the row goes, and nothing has failed.
        if (had)
            remove(store, row);
        else
            fail(store, row, *why);
        return true;
    }
    // It was said by a wrong clock, and nobody has taken it.
    if (sayAnew(store, entry, row))
        return true;
    if (row.out && row.out - now_ <= kAhead && now_ - row.out < kAgain && row.outTo == *to) {
        stayOut(store, row);
        wake(entry, row.out + kAgain);
        return false;
    }
    // A chan that the group has left takes it only for a while: a look is due when that ends.
    if (const auto left = group::leftAt(shown.book, *to); left && *left + kNotice >= now_)
        wake(entry, *left + kNotice + 1);
    // It goes out, with its id and its time, in a new object. The one before is Delivery's.
    if (row.state == State::Out || row.state == State::Done) {
        row.state = State::Waits;
        row.why = Why::None;
        row.next = 0;
        row.job.clear();
        store.setOut(row);
    }
    return false;
}

bool Groups::Sending::sayAnew(GroupStore &store, Entry &entry, GroupOut &row) {
    // Not before, and not by a clock that is hours behind the newest state: a computer that
    // starts with its clock in 1970 must not rewrite anything.
    if (!caughtUp(entry) || !entry.group.state ||
        group::newestOf(entry.group.book).last - now_ >= kAhead)
        return false;
    auto said = group::readMessage(row.body);
    const int64_t far = (now_ + kAhead) * 1000;
    if (!said || said->time < far)
        return false;
    if (isStatement(row)) {
        store.removeStatement(entry.group.address, entry.group.me,
                              group::tagOf(entry.group.me, said->id));
        // Its line was told with the time of the wrong clock, and every later one about the same
        // person would be told there too.
        store.moveLines(entry.group.address, about(*said, entry.group.me), far, now_ * 1000);
    }
    // The job of one that has gone out is Delivery's.
    if (row.state == GroupOut::State::Works)
        endJob(mailbox_, groups_.root_, row);
    row.job.clear();
    giveId(*said);
    said->time = timeOf(store, entry, *said, now_ * 1000, groups_.lastSent_, row.row);
    // It can be older than what this run has given since: the last time given does not go back
    // for it. One of a wrong clock does not stay.
    if (said->time > groups_.lastSent_ || groups_.lastSent_ >= far)
        groups_.lastSent_ = said->time;
    row.body = group::writeMessage(*said);
    row.time = now_ * 1000;
    row.state = GroupOut::State::Waits;
    row.why = GroupOut::Why::None;
    row.next = 0;
    row.out = 0;
    row.outTo.clear();
    row.earlier = false;
    store.setOut(row);
    return true;
}

std::optional<PublicIdentity> Groups::Sending::coordinatorOf(const GroupStore &store,
                                                             const Entry &entry) {
    const auto rows = store.states(entry.group.address);
    const auto [newest, listed] = newestRows(rows);
    // The newest state keeps its broadcast, and so does the newest listed one.
    for (const GroupStore::StateRow *row : {newest, listed}) {
        if (!row)
            continue;
        const auto read = Wire::decodeBroadcast(store.stateObject(row->id), entry.group.address);
        // The network's least work, and no acknowledgment.
        if (read)
            return PublicIdentity{entry.group.address,
                                  read->sender.signingKey,
                                  read->sender.encryptionKey,
                                  1000,
                                  1000,
                                  0,
                                  false};
    }
    return {};
}

void Groups::Sending::stayOut(GroupStore &store, GroupOut &row) {
    using State = GroupOut::State;
    if (row.state == State::Out && row.why == GroupOut::Why::None)
        return; // a job that it has is Delivery's
    if (row.state == State::Works)
        endJob(mailbox_, groups_.root_, row);
    row.state = State::Out;
    row.why = GroupOut::Why::None;
    row.next = 0;
    store.setOut(row);
}

void Groups::Sending::done(GroupStore &store, GroupOut &row) {
    if (row.state == GroupOut::State::Done)
        return;
    // An object that the node has not taken yet still has to go: a word that the list shows from
    // the start is done at the first look after its handover, and nobody has heard it then.
    if (row.state != GroupOut::State::Out || !Delivery::inSpool(groups_.root_, row.job))
        endJob(mailbox_, groups_.root_, row);
    row.state = GroupOut::State::Done;
    row.why = GroupOut::Why::None;
    row.next = 0;
    store.setOut(row);
}

void Groups::Sending::remove(GroupStore &store, GroupOut &row) {
    endJob(mailbox_, groups_.root_, row);
    store.removeOut(row.row);
    row.state = GroupOut::State::Done; // it is gone, and takes no part in what follows
}

int64_t Groups::say(Mailbox &mailbox, Entry &entry, group::Message message, int64_t nowMs) {
    const Group &shown = entry.group;
    GroupStore store(mailbox);
    if (message.cmd == group::Cmd::Hide || message.cmd == group::Cmd::Unhide) {
        if (!isBoss(shown))
            throw Error(Code::State, "only the owner and the admins hide messages for everybody");
        const std::string &owner = shown.settled.list.owner;
        if (message.cmd == group::Cmd::Hide && shown.me != owner)
            for (const Bytes &id : message.messages)
                if (store.authorOf(shown.address, id) == owner)
                    throw Error(Code::State, "only the owner hides what the owner wrote");
    }
    // It keeps its id and its time however often it goes out.
    giveId(message);
    message.time = Sending::timeOf(store, entry, message, nowMs, lastSent_);
    GroupOut out;
    out.group = shown.address;
    out.cmd = message.cmd;
    out.kind = shown.settled.list.kind;
    if (message.cmd >= group::Cmd::Add && message.cmd <= group::Cmd::Unban)
        out.person = message.address;
    out.body = group::writeMessage(message); // throws for what no program takes
    out.time = nowMs;
    const auto statement = group::statementOf(message, shown.me, nowMs / 1000);
    if (statement) {
        if (group::shows(shown.settled.list, *statement))
            throw Error(Code::State, "the list of the group says this already");
        // What would become of it, in the book as it would be.
        group::Book book = shown.book;
        book.statements.push_back(Sending::saidAt(entry, out, *statement));
        const group::Settled would =
            group::settle(book, group::answersOf(givenBy(shown.me, store.outs(shown.address))));
        if (would.fates.back() != group::Fate::Waits && !group::shows(would.list, *statement))
            throw Error(Code::State, "the list of the group does not let this be done");
    }
    const group::Settled was{shown.settled.list, {}, shown.settled.closed};
    int64_t row = 0;
    try {
        Mailbox::Batch batch(mailbox);
        row = store.addOut(out);
        if (statement) {
            resettle(store, entry);
            tellLines(store, entry, was);
        }
        batch.commit();
    } catch (...) {
        forget(); // the batch has rolled back, and memory may be ahead of the mailbox
        throw;
    }
    lastSent_ = message.time;
    mark(out.group);
    return row;
}

bool Groups::unsay(Mailbox &mailbox, const Vault &vault, GroupOut &row) {
    if (!find(mailbox, vault, row.group))
        return false;
    Entry &entry = entries_.at(row.group);
    // What others have goes on counting for them, so it cannot be taken back.
    if (Sending::others(entry, row, group::readMessage(row.body)))
        return false;
    const group::Settled was{entry.group.settled.list, {}, entry.group.settled.closed};
    try {
        GroupStore store(mailbox);
        Mailbox::Batch batch(mailbox);
        // A state that is worked on may have it, and one that is out was made with it.
        if (!dropState(mailbox, store, row.group, row.time / 1000))
            return false;
        Sending::endJob(mailbox, root_, row);
        store.removeOut(row.row);
        resettle(store, entry);
        tellLines(store, entry, was);
        batch.commit();
    } catch (...) {
        forget();
        throw;
    }
    mark(row.group);
    return true;
}
} // namespace bmc
