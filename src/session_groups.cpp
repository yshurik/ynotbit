// Group methods of Session: thin Qt bridge over bmc::Groups and bmc::GroupStore, keeping mutes,
// unread counts, duplicate-name disambiguation, pending +name registration from the coordinator
// address, and event notifications.
#include "appbox_client.h"
#include "coolname.h"
#include "nick_client.h"
#include "qt_bridge.h"
#include "session.h"
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/card.h>
#include <bmc/clock.h>
#include <bmc/group_keys.h>
#include <bmc/group_next.h>
#include <bmc/group_store.h>
#include <bmc/group_title.h>
#include <bmc/hash.h>
#include <bmc/nickbot.h>
#include <bmc/text.h>
#include <bmc/wire.h>
#include <map>

namespace bm {
namespace {
void check(bool ok, const QString &message) {
    if (!ok)
        throw std::runtime_error(message.toStdString());
}
QString q(const std::string &s) {
    return bridge::fromStd(s);
}
std::string st(const QString &s) {
    return bridge::toStd(s);
}
QString hexQ(bmc::ByteView bytes) {
    return q(bmc::hex(bytes));
}
bmc::Bytes fromHexQ(const QString &text) {
    const auto raw = QByteArray::fromHex(text.toLatin1());
    return bmc::Bytes(reinterpret_cast<const unsigned char *>(raw.constData()),
                      reinterpret_cast<const unsigned char *>(raw.constData()) + raw.size());
}

const QString kRegisterNamePrefix = "group-register-name:";
const QString kMuteChatPrefix = "group-mute-chat:";
const QString kMutePostsPrefix = "group-mute-posts:";
const QString kMutePersonPrefix = "group-mute-person:";
const QString kLeakWarnedPrefix = "group-leak-warned:";
const QString kMismatchPrefix = "group-name-mismatch:";

QString cmdName(bmc::group::Cmd cmd) {
    using C = bmc::group::Cmd;
    switch (cmd) {
    case C::Chat:
        return "chat";
    case C::Post:
        return "post";
    case C::Add:
        return "add";
    case C::Remove:
        return "remove";
    case C::Ban:
        return "ban";
    case C::Unban:
        return "unban";
    case C::Leave:
        return "leave";
    case C::Hide:
        return "hide";
    case C::Unhide:
        return "unhide";
    case C::Asks:
        return "asks";
    case C::Request:
        return "request";
    case C::Accept:
        return "accept";
    case C::Key:
        return "key";
    case C::Owner:
        return "owner";
    case C::State:
        return "state";
    case C::Order:
        return "order";
    }
    return {};
}

QString outStateName(bmc::GroupOut::State state) {
    using S = bmc::GroupOut::State;
    switch (state) {
    case S::Waits:
        return "waits";
    case S::Works:
        return "works";
    case S::Out:
        return "out";
    case S::Done:
        return "done";
    case S::Failed:
        return "failed";
    }
    return {};
}

QString outWhyName(bmc::GroupOut::Why why) {
    using W = bmc::GroupOut::Why;
    switch (why) {
    case W::None:
        return "none";
    case W::Network:
        return "network";
    case W::Room:
        return "room";
    case W::Later:
        return "later";
    case W::Public:
        return "public";
    case W::Gone:
        return "gone";
    case W::Closed:
        return "closed";
    case W::Long:
        return "long";
    case W::Old:
        return "old";
    case W::Lost:
        return "lost";
    case W::Crowd:
        return "crowd";
    case W::Exists:
        return "exists";
    case W::NoAnswer:
        return "noAnswer";
    case W::Members:
        return "members";
    }
    return {};
}

QString changeName(bmc::group::Change change) {
    using C = bmc::group::Change;
    switch (change) {
    case C::Added:
        return "added";
    case C::Removed:
        return "removed";
    case C::Left:
        return "left";
    case C::Banned:
        return "banned";
    case C::Unbanned:
        return "unbanned";
    case C::Appointed:
        return "appointed";
    case C::Dismissed:
        return "dismissed";
    case C::Limits:
        return "limits";
    case C::Public:
        return "public";
    case C::Private:
        return "private";
    case C::Closed:
        return "closed";
    }
    return {};
}

QVariantMap limitsToMap(const bmc::group::Limits &l) {
    return {{"chatHour", qint64(l.chat.hour)},
            {"chatDay", qint64(l.chat.day)},
            {"chatFirst", qint64(l.chat.first)},
            {"chatBytes", qint64(l.chat.bytes)},
            {"postHour", qint64(l.post.hour)},
            {"postDay", qint64(l.post.day)},
            {"postFirst", qint64(l.post.first)},
            {"postBytes", qint64(l.post.bytes)},
            {"add", qint64(l.add)},
            {"removePercent", qint64(l.removePercent)},
            {"removeMin", qint64(l.removeMin)},
            {"keyChanges", qint64(l.keyChanges)}};
}

bool isBossOf(const bmc::group::List &list, const std::string &who) {
    return who == list.owner ||
           std::find(list.admins.begin(), list.admins.end(), who) != list.admins.end();
}

bool isBannedIn(const bmc::group::List &list, const std::string &who) {
    return list.banned && list.banned->count(who) > 0;
}

// Base display name for an address before group duplicate disambiguation.
QString baseNameFor(const QString &address, const QHash<QString, QString> &names,
                    const QHash<QString, NickInfo> &nicks) {
    const auto local = names.value(address);
    const auto shown =
        shownName(address, local == address ? QString() : local, nicks.value(address));
    if (!shown.empty())
        return shown.plain();
    const auto generated = addressTitle(address);
    return generated.isEmpty() ? address : generated;
}

// Disambiguates duplicate names inside one group by appending the last 6 chars of the address.
QHash<QString, QString> disambiguatedNames(const QSet<QString> &people,
                                           const QHash<QString, QString> &names,
                                           const QHash<QString, NickInfo> &nicks) {
    QHash<QString, QString> base;
    QHash<QString, int> counts;
    for (const auto &p : people) {
        const auto label = baseNameFor(p, names, nicks);
        base.insert(p, label);
        counts[label.toLower()] += 1;
    }
    QHash<QString, QString> result;
    for (auto it = base.cbegin(); it != base.cend(); ++it) {
        if (counts.value(it.value().toLower()) > 1 && it.key().size() > 6)
            result.insert(it.key(), QString("%1 (…%2)").arg(it.value(), it.key().right(6)));
        else
            result.insert(it.key(), it.value());
    }
    return result;
}
} // namespace

QStringList Session::ownedOpenGroups(const QString &address) const {
    QStringList owned;
    if (!mailboxOpen() || !unlocked())
        return owned;
    try {
        bmc::GroupStore store(*mailboxCore_);
        for (const auto &row : store.groups()) {
            const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, row.address);
            if (!g)
                continue;
            const bool owns = (g->state && g->state->list.owner == st(address)) ||
                              (!g->state && g->me == st(address) &&
                               client_->groups().coordinatorIdentity(*mailboxCore_, *vaultCore_,
                                                                     row.address) != nullptr);
            if (owns) {
                const QString label = !g->title.empty() ? q(g->title) : q(row.address);
                owned << label;
            }
        }
    } catch (...) {
    }
    return owned;
}

int Session::groupUnreadTotal() const {
    if (!mailboxOpen() || !unlocked())
        return 0;
    int total = 0;
    try {
        bmc::GroupStore store(*mailboxCore_);
        for (const auto &row : store.groups()) {
            const auto addr = q(row.address);
            if (!isGroupMuted(addr, false))
                total += store.unread(row.address, false);
            if (!isGroupMuted(addr, true))
                total += store.unread(row.address, true);
        }
    } catch (...) {
    }
    return total;
}

void Session::flushPendingGroupNames() {
    if (!mailboxOpen() || !unlocked())
        return;
    try {
        const auto pending = mailboxCore_->settings(st(kRegisterNamePrefix));
        for (const auto &[key, value] : pending) {
            if (value.empty())
                continue;
            const auto groupAddr = q(key).mid(kRegisterNamePrefix.size());
            const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(groupAddr));
            if (!g || !g->state)
                continue;
            // First state exists: now register +name from the coordinator's address.
            mailbox_.setSetting(q(key), {});
            nicks_->registerGroupName(groupAddr, q(value));
        }
    } catch (...) {
    }
}

void Session::checkGroupEvents() {
    if (!mailboxOpen() || !unlocked())
        return;
    try {
        const auto now = bmc::now();
        bmc::GroupStore store(*mailboxCore_);
        quint64 maxSeq = seenGroupSeq_;
        bool newUnmuted = false;
        for (const auto &row : store.groups()) {
            const auto addr = q(row.address);
            const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, row.address);
            // Followers get unread counts, never notifications (Section 13).
            const bool notifyMessages = g && g->state && g->settled.list.members.count(g->me) > 0;
            for (const bool post : {false, true}) {
                const auto msgs = store.messages(row.address, post);
                for (const auto &m : msgs) {
                    if (quint64(m.seq) > maxSeq) {
                        maxSeq = quint64(m.seq);
                        if (arrivalsPrimed_ && notifyMessages && m.unread &&
                            !isGroupMuted(addr, post) && !isGroupPersonMuted(addr, q(m.author)))
                            newUnmuted = true;
                    }
                }
            }
            const auto reqs =
                client_->groups().waiting(*mailboxCore_, *vaultCore_, row.address, now);
            const bool hasVisibleReq = std::any_of(
                reqs.begin(), reqs.end(), [](const bmc::GroupRequest &r) { return !r.setAside; });
            if (!hasVisibleReq) {
                groupReqNotified_.remove(addr);
            } else if (arrivalsPrimed_ && !groupReqNotified_.contains(addr)) {
                groupReqNotified_.insert(addr);
                emit incomingGroupRequest(addr);
            }
            const auto leaked =
                client_->groups().leaked(*mailboxCore_, *vaultCore_, row.address, now);
            if (leaked > 0 && !groupLeakWarned(addr, leaked)) {
                markGroupLeakWarned(addr, leaked);
                emit groupKeyLeaked(addr, leaked);
            }
        }
        seenGroupSeq_ = maxSeq;
        if (newUnmuted)
            emit incomingChat();
    } catch (...) {
    }
}

QString Session::groupDisplayName(const QString &group, const QString &person) const {
    if (!mailboxOpen() || person.isEmpty())
        return person;
    const auto localNames = names();
    const auto nickMap = nicks_->nicknames();
    QSet<QString> people{person};
    try {
        if (const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(group));
            g && g->state) {
            for (const auto &[addr, _] : g->settled.list.members)
                people.insert(q(addr));
            if (g->settled.list.banned)
                for (const auto &[addr, _] : *g->settled.list.banned)
                    people.insert(q(addr));
        }
    } catch (...) {
    }
    return disambiguatedNames(people, localNames, nickMap).value(person, person);
}

QVariantList Session::groups() const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked())
        return result;
    try {
        const auto now = bmc::now();
        bmc::GroupStore store(*mailboxCore_);
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        for (const auto &row : store.groups()) {
            const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, row.address);
            if (!g)
                continue;
            const auto addr = q(row.address);
            const auto chats = store.messages(row.address, false);
            const auto posts = store.messages(row.address, true);
            qint64 lastTime = row.added * 1000;
            QString lastPreview, lastAuthor;
            const auto consider = [&](const bmc::GroupMessage &m) {
                if (m.time >= lastTime) {
                    lastTime = m.time;
                    lastAuthor = q(m.author);
                    lastPreview = m.post && !m.subject.empty() ? q(m.subject) : q(m.body);
                }
            };
            if (!chats.empty())
                consider(chats.back());
            if (!posts.empty())
                consider(posts.back());
            const int unreadChat = store.unread(row.address, false);
            const int unreadPosts = store.unread(row.address, true);
            const bool hasState = g->state != nullptr;
            const bool isOwner =
                (hasState && g->state->list.owner == g->me) ||
                (!hasState && client_->groups().coordinatorIdentity(*mailboxCore_, *vaultCore_,
                                                                    row.address) != nullptr);
            const bool isAdmin =
                hasState && std::find(g->settled.list.admins.begin(), g->settled.list.admins.end(),
                                      g->me) != g->settled.list.admins.end();
            const bool isMember = hasState && g->settled.list.members.count(g->me) > 0;
            const bool becamePrivate =
                hasState && g->settled.list.kind == bmc::group::Kind::Public && !g->receives;
            const bool isPublic =
                hasState && g->settled.list.kind == bmc::group::Kind::Public && g->receives;
            const bool isFollower = hasState && isPublic && !isMember;
            const QString gName = hasState ? q(g->state->name) : q(g->newestName);
            const qint64 published =
                hasState && !g->book.states.empty() ? bmc::group::currentOf(g->book).last : 0;
            const int silentDays =
                published > 0 && now > published ? int((now - published) / 86400) : 0;
            const auto reqs =
                client_->groups().waiting(*mailboxCore_, *vaultCore_, row.address, now);
            int visibleReqCount = 0;
            int setAsideCount = 0;
            for (const auto &r : reqs)
                if (r.setAside)
                    ++setAsideCount;
                else
                    ++visibleReqCount;
            const auto invitedList =
                client_->groups().invited(*mailboxCore_, *vaultCore_, row.address, now);
            const auto sent = client_->groups().sentBack(*mailboxCore_, *vaultCore_, row.address);
            const auto leaked =
                client_->groups().leaked(*mailboxCore_, *vaultCore_, row.address, now);

            // Count waiting over-limit statements (collapsed by author+tag).
            QSet<QString> waitTags;
            for (size_t i = 0; i < g->settled.fates.size() && i < g->book.statements.size(); ++i) {
                if (g->settled.fates[i] == bmc::group::Fate::Waits) {
                    const auto &s = g->book.statements[i].statement;
                    waitTags.insert(q(s.author) + ":" + QString::number(qulonglong(s.tag)));
                }
            }
            const int waitingCount = visibleReqCount + waitTags.size() + (sent.has_value() ? 1 : 0);

            QString displayAuthor;
            if (!lastAuthor.isEmpty())
                displayAuthor = baseNameFor(lastAuthor, localNames, nickMap);

            const bool serverRun = hasState && !g->state->server.empty();
            const bool runsHere =
                !serverRun && client_->groups().coordinatorIdentity(*mailboxCore_, *vaultCore_,
                                                                    row.address) != nullptr;
            const int serverSilentDays = serverRun ? silentDays : 0;

            QVariantMap item{
                {"address", addr},
                {"title", q(g->title)},
                {"name", gName},
                {"nameConfirmed", !gName.isEmpty() && nicks_->isGroupNameConfirmed(addr, gName)},
                {"about", hasState ? q(g->state->about) : q(g->newestAbout)},
                {"me", q(g->me)},
                {"meLabel", baseNameFor(q(g->me), localNames, nickMap)},
                {"owner", hasState ? q(g->state->list.owner) : QString()},
                {"isOwner", isOwner},
                {"isAdmin", isAdmin},
                {"isBoss", isOwner || isAdmin},
                {"isMember", isMember},
                {"isPublic", isPublic},
                {"becamePrivate", becamePrivate},
                {"kind", isPublic ? QString("public") : QString("private")},
                {"isFollower", isFollower},
                {"receives", g->receives},
                {"catchingUp", g->catchingUp},
                {"closed", g->settled.closed || (hasState ? g->state->closed : g->newestClosed)},
                {"requests", hasState ? g->book.requests : g->newestRequests},
                {"history", hasState ? g->settled.list.history : false},
                {"hasState", hasState},
                {"hasNewest", g->hasNewest},
                {"doorCard", q(g->doorCard)},
                {"doorChecker", hasState ? q(g->state->doorChecker) : QString()},
                {"setAsideCount", setAsideCount},
                {"rev", hasState ? qint64(g->state->rev) : qint64(0)},
                {"number", hasState ? qint64(g->state->number) : qint64(0)},
                {"published", published},
                {"memberCount", hasState ? int(g->settled.list.members.size()) : 0},
                {"adminCount", hasState ? int(g->settled.list.admins.size()) : 0},
                {"bannedCount",
                 hasState && g->settled.list.banned ? int(g->settled.list.banned->size()) : 0},
                {"unreadChat", unreadChat},
                {"unreadPosts", unreadPosts},
                {"unreadTotal", unreadChat + unreadPosts},
                {"waitingCount", waitingCount},
                {"invitedCount", int(invitedList.size())},
                {"hasSentBack", sent.has_value()},
                {"leakedChan", qint64(leaked)},
                {"lastTime", lastTime},
                {"lastPreview", lastPreview},
                {"lastAuthor", displayAuthor},
                {"mutedChat", isGroupMuted(addr, false)},
                {"mutedPosts", isGroupMuted(addr, true)},
                {"due", g->due ? qint64(*g->due) : qint64(0)},
                {"hasDue", g->due.has_value()},
                {"asked", g->asked ? qint64(*g->asked) : qint64(-1)},
                {"isSilent", g->asked.has_value()},
                {"sentBy", q(g->sentBy)},
                {"sentByName",
                 g->sentBy.empty() ? QString() : baseNameFor(q(g->sentBy), localNames, nickMap)},
                {"full", g->full},
                {"ownerSilentDays", silentDays},
                {"serverRun", serverRun},
                {"serverHex", serverRun ? hexQ(g->state->server) : QString()},
                {"serverSilentDays", serverSilentDays},
                {"runsHere", runsHere},
                {"stateSha256", hasState ? hexQ(g->state->sha256) : QString()},
                {"nameMismatch", groupNameMismatchWarning(addr)},
            };
            result << item;
        }
        std::stable_sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
            return a.toMap()["lastTime"].toLongLong() > b.toMap()["lastTime"].toLongLong();
        });
    } catch (...) {
    }
    return result;
}

QVariantMap Session::groupInfo(const QString &address) const {
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return {};
    try {
        const auto all = groups();
        QVariantMap info;
        for (const auto &v : all)
            if (v.toMap()["address"].toString() == address) {
                info = v.toMap();
                break;
            }
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        if (!g)
            return info;
        bmc::GroupStore store(*mailboxCore_);
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        const bool hasState = g->state != nullptr;

        // Gather every person we will display to disambiguate duplicate names.
        QSet<QString> allPeople;
        if (hasState) {
            for (const auto &[addr, _] : g->settled.list.members)
                allPeople.insert(q(addr));
            for (const auto &[addr, _] : g->state->list.members)
                allPeople.insert(q(addr));
            if (g->settled.list.banned)
                for (const auto &[addr, _] : *g->settled.list.banned)
                    allPeople.insert(q(addr));
        }
        const auto disp = disambiguatedNames(allPeople, localNames, nickMap);

        // Track the latest switch between Private and Public (Section 9).
        qint64 switchedToPublicAt = 0, switchedToPrivateAt = 0;
        for (const auto &line : store.lines(st(address))) {
            if (line.change == bmc::group::Change::Public)
                switchedToPublicAt = std::max<qint64>(switchedToPublicAt, line.time);
            else if (line.change == bmc::group::Change::Private)
                switchedToPrivateAt = std::max<qint64>(switchedToPrivateAt, line.time);
        }
        bool hasWrittenSincePublicSwitch = false;
        if (switchedToPublicAt > 0 && !g->me.empty()) {
            for (const auto &m : store.messages(st(address), false))
                if (m.author == g->me && m.time >= switchedToPublicAt)
                    hasWrittenSincePublicSwitch = true;
            for (const auto &m : store.messages(st(address), true))
                if (m.author == g->me && m.time >= switchedToPublicAt)
                    hasWrittenSincePublicSwitch = true;
        }
        info["switchedToPublicAt"] = switchedToPublicAt;
        info["switchedToPrivateAt"] = switchedToPrivateAt;
        info["hasWrittenSincePublicSwitch"] = hasWrittenSincePublicSwitch;

        // Who has written at least one signed message in this group (chat, post, or statement).
        QSet<QString> writers;
        for (const auto &m : store.messages(st(address), false))
            writers.insert(q(m.author));
        for (const auto &m : store.messages(st(address), true))
            writers.insert(q(m.author));
        for (const auto &s : g->book.statements)
            writers.insert(q(s.statement.author));

        QVariantList members, banned;
        QStringList removedReading;
        if (hasState) {
            info["limits"] = limitsToMap(g->settled.list.limits);
            const auto &list = g->settled.list;
            for (const auto &[addr, mem] : list.members) {
                const auto qa = q(addr);
                const bool own = addr == list.owner;
                const bool adm =
                    std::find(list.admins.begin(), list.admins.end(), addr) != list.admins.end();
                members << QVariantMap{
                    {"address", qa},
                    {"displayName", disp.value(qa, qa)},
                    {"role", own ? "owner" : (adm ? "admin" : "member")},
                    {"day", mem.day},
                    {"by", q(mem.by)},
                    {"byName", mem.by.empty() ? QString() : disp.value(q(mem.by), q(mem.by))},
                    {"hasWritten", own || writers.contains(qa)},
                    {"keyMissing", list.kind == bmc::group::Kind::Private && mem.key.empty()},
                    {"muted", isGroupPersonMuted(address, qa)},
                    {"isMe", addr == g->me},
                };
            }
            if (list.banned) {
                for (const auto &[addr, by] : *list.banned) {
                    const auto qa = q(addr);
                    banned << QVariantMap{
                        {"address", qa},
                        {"displayName", disp.value(qa, qa)},
                        {"by", q(by)},
                        {"byName", by.empty() ? QString() : disp.value(q(by), q(by))},
                    };
                }
            }
            // Members in state->list who are no longer in settled.list can still read until key
            // rotation.
            if (list.kind == bmc::group::Kind::Private) {
                for (const auto &[addr, _] : g->state->list.members)
                    if (!list.members.count(addr))
                        removedReading << disp.value(q(addr), q(addr));
            }
        }
        // Sort members: owner first, then admins, then members alphabetically.
        std::stable_sort(members.begin(), members.end(), [](const QVariant &a, const QVariant &b) {
            const auto ma = a.toMap(), mb = b.toMap();
            const auto rank = [](const QString &r) {
                return r == "owner" ? 0 : (r == "admin" ? 1 : 2);
            };
            const int ra = rank(ma["role"].toString()), rb = rank(mb["role"].toString());
            if (ra != rb)
                return ra < rb;
            return ma["displayName"].toString().compare(mb["displayName"].toString(),
                                                        Qt::CaseInsensitive) < 0;
        });

        // Waiting over-limit admin statements, collapsed by (author, tag).
        struct WaitGroup {
            QString author, act;
            quint64 tag = 0;
            qint64 arrived = 0;
            QStringList targets, targetNames;
        };
        QMap<QString, WaitGroup> grouped;
        for (size_t i = 0; i < g->settled.fates.size() && i < g->book.statements.size(); ++i) {
            if (g->settled.fates[i] != bmc::group::Fate::Waits)
                continue;
            const auto &s = g->book.statements[i].statement;
            const QString key = q(s.author) + ":" + QString::number(qulonglong(s.tag));
            auto &wg = grouped[key];
            if (wg.author.isEmpty()) {
                wg.author = q(s.author);
                wg.act = cmdName(s.act);
                wg.tag = quint64(s.tag);
                wg.arrived = s.arrived;
            }
            const auto target = q(s.address);
            if (!wg.targets.contains(target)) {
                wg.targets << target;
                wg.targetNames << disp.value(target, baseNameFor(target, localNames, nickMap));
            }
        }
        QVariantList waitingStatements;
        for (auto it = grouped.cbegin(); it != grouped.cend(); ++it) {
            const auto &wg = it.value();
            waitingStatements << QVariantMap{
                {"author", wg.author},
                {"authorName", disp.value(wg.author, baseNameFor(wg.author, localNames, nickMap))},
                {"act", wg.act},
                {"tag", qulonglong(wg.tag)},
                {"arrived", wg.arrived},
                {"count", wg.targets.size()},
                {"targets", wg.targets},
                {"targetNames", wg.targetNames},
            };
        }

        // Admin daily usage heads-up for current user if they are an admin (not owner).
        if (hasState && info["isAdmin"].toBool()) {
            const qint64 today = bmc::now() / 86400;
            int addsToday = 0, removesToday = 0;
            QSet<quint64> seenTags;
            for (size_t i = 0; i < g->book.statements.size(); ++i) {
                const auto &s = g->book.statements[i].statement;
                if (s.author != g->me || s.arrived / 86400 != today)
                    continue;
                if (seenTags.contains(s.tag))
                    continue;
                seenTags.insert(s.tag);
                if (s.act == bmc::group::Cmd::Add)
                    ++addsToday;
                else if (s.act == bmc::group::Cmd::Remove || s.act == bmc::group::Cmd::Ban)
                    ++removesToday;
            }
            const auto &lim = g->settled.list.limits;
            const qint64 removeCap = std::max<qint64>(
                lim.removeMin,
                (qint64(g->settled.list.members.size()) * lim.removePercent + 99) / 100);
            info["adminAddsToday"] = addsToday;
            info["adminAddLimit"] = qint64(lim.add);
            info["adminRemovesToday"] = removesToday;
            info["adminRemoveLimit"] = removeCap;
        }

        // Detect whether another identity's pending rows failed because the owner took over.
        bool tookOverOtherIdentity = false;
        for (const auto &out : client_->groups().outgoing(*mailboxCore_, st(address))) {
            if (out.state == bmc::GroupOut::State::Failed && out.why == bmc::GroupOut::Why::Gone &&
                !out.person.empty() && out.person != g->me) {
                tookOverOtherIdentity = true;
                break;
            }
        }

        info["members"] = members;
        info["banned"] = banned;
        info["removedReading"] = removedReading;
        info["waitingStatements"] = waitingStatements;
        info["tookOverOtherIdentity"] = tookOverOtherIdentity;
        return info;
    } catch (...) {
        return {};
    }
}

QVariantList Session::groupMessages(const QString &address, bool post) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        bmc::GroupStore store(*mailboxCore_);
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        const auto msgs = store.messages(st(address), post);
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        QSet<QString> people;
        if (g && g->state)
            for (const auto &[addr, _] : g->settled.list.members)
                people.insert(q(addr));
        for (const auto &m : msgs) {
            people.insert(q(m.author));
            if (!m.hiddenBy.empty())
                people.insert(q(m.hiddenBy));
        }
        const auto disp = disambiguatedNames(people, localNames, nickMap);

        // Pending outgoing hides take effect visually at once on the sender's screen.
        QSet<QString> pendingHides;
        for (const auto &out : client_->groups().outgoing(*mailboxCore_, st(address))) {
            if (out.cmd == bmc::group::Cmd::Hide && out.state != bmc::GroupOut::State::Failed) {
                if (const auto parsed = bmc::group::readMessage(out.body))
                    for (const auto &id : parsed->messages)
                        pendingHides.insert(hexQ(id));
            }
        }

        for (const auto &m : msgs) {
            const auto author = q(m.author);
            const auto idHex = hexQ(m.id);
            const bool isBoss = g && g->state && isBossOf(g->settled.list, m.author);
            const bool pendingHide = pendingHides.contains(idHex);
            const QString hiddenBy =
                !m.hiddenBy.empty() ? q(m.hiddenBy) : (pendingHide && g ? q(g->me) : QString());
            result << QVariantMap{
                {"seq", qint64(m.seq)},
                {"post", m.post},
                {"author", author},
                {"authorName", disp.value(author, author)},
                {"authorIsBoss", isBoss},
                {"isMe", g && m.author == g->me},
                {"subject", q(m.subject)},
                {"body", q(m.body)},
                {"time", qint64(m.time)},
                {"arrived", qint64(m.arrived)},
                {"unread", m.unread},
                {"hiddenBy", hiddenBy},
                {"hiddenByName", hiddenBy.isEmpty() ? QString() : disp.value(hiddenBy, hiddenBy)},
                {"pendingHide", pendingHide},
                {"idHex", idHex},
                {"muted", isGroupPersonMuted(address, author)},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupFolds(const QString &address) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        bmc::GroupStore store(*mailboxCore_);
        for (const auto &f : store.folds(st(address))) {
            const auto author = q(f.author);
            result << QVariantMap{
                {"author", author},     {"authorName", groupDisplayName(address, author)},
                {"day", qint64(f.day)}, {"post", f.post},
                {"former", f.former},   {"count", f.count},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupUnfold(const QString &address, const QVariantMap &foldMap, int limit) {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        bmc::GroupFold fold;
        fold.author = st(foldMap["author"].toString());
        fold.day = foldMap["day"].toLongLong();
        fold.post = foldMap["post"].toBool();
        fold.former = foldMap["former"].toBool();
        fold.count = foldMap["count"].toInt();
        const auto unfolded = client_->groups().unfold(client_->cache(), *mailboxCore_, *vaultCore_,
                                                       st(address), fold);
        const int cap = std::max(1, limit);
        int n = 0;
        for (const auto &m : unfolded) {
            if (n++ >= cap)
                break;
            result << QVariantMap{
                {"author", q(m.author)},   {"authorName", groupDisplayName(address, q(m.author))},
                {"subject", q(m.subject)}, {"body", q(m.body)},
                {"time", qint64(m.time)},  {"post", m.post},
            };
        }
    } catch (const std::exception &e) {
        error_ = errorText(e);
        emit changed();
    }
    return result;
}

QVariantList Session::groupLines(const QString &address) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        bmc::GroupStore store(*mailboxCore_);
        for (const auto &line : store.lines(st(address))) {
            const auto person = q(line.person);
            const auto by = q(line.by);
            result << QVariantMap{
                {"change", changeName(line.change)},
                {"person", person},
                {"personName", person.isEmpty() ? QString() : groupDisplayName(address, person)},
                {"by", by},
                {"byName", by.isEmpty() ? QString() : groupDisplayName(address, by)},
                {"time", qint64(line.time)},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupOutgoing(const QString &address) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        for (const auto &out : client_->groups().outgoing(*mailboxCore_, st(address))) {
            QString subject, body, words;
            if (out.cmd) {
                if (const auto parsed = bmc::group::readMessage(out.body)) {
                    subject = q(parsed->subject);
                    body = q(parsed->body);
                    words = q(parsed->words);
                }
            }
            const bool canCancel =
                out.state == bmc::GroupOut::State::Failed ||
                (out.state != bmc::GroupOut::State::Out && out.out == 0 && !out.earlier);
            const bool canRetry =
                out.state == bmc::GroupOut::State::Failed &&
                (out.cmd == bmc::group::Cmd::Chat || out.cmd == bmc::group::Cmd::Post ||
                 out.cmd == bmc::group::Cmd::Request);
            const bool otherIdentity = g && !out.person.empty() && out.person != g->me;
            result << QVariantMap{
                {"row", qint64(out.row)},
                {"cmd", out.cmd ? cmdName(*out.cmd) : QString("state")},
                {"person", q(out.person)},
                {"subject", subject},
                {"body", body},
                {"words", words},
                {"time", qint64(out.time)},
                {"state", outStateName(out.state)},
                {"why", outWhyName(out.why)},
                {"next", qint64(out.next)},
                {"canCancel", canCancel},
                {"canRetry", canRetry && !otherIdentity},
                {"otherIdentity", otherIdentity},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupInvitations() const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked())
        return result;
    try {
        const auto now = bmc::now();
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        QSet<QString> openTitles;
        bmc::GroupStore store(*mailboxCore_);
        for (const auto &row : store.groups())
            if (!row.title.empty())
                openTitles.insert(q(row.title).trimmed().toLower());
        for (const auto &inv : client_->groups().invitations(*mailboxCore_, *vaultCore_)) {
            const auto groupAddr = q(inv.group);
            const auto inviter = q(inv.inviter);
            const auto gName = q(inv.name);
            const QString stateStr = inv.state == bmc::GroupInvitation::State::Joined    ? "joined"
                                     : inv.state == bmc::GroupInvitation::State::NoRight ? "noRight"
                                                                                         : "waits";
            const auto *existing = client_->groups().find(*mailboxCore_, *vaultCore_, inv.group);
            const bool alreadyMember =
                existing && existing->receives && existing->settled.list.members.count(inv.me) > 0;
            const bool dupTitle = !inv.title.empty() &&
                                  openTitles.contains(q(inv.title).trimmed().toLower()) &&
                                  existing == nullptr;
            result << QVariantMap{
                {"row", qint64(inv.row)},
                {"group", groupAddr},
                {"title", q(inv.title)},
                {"name", gName},
                {"nameConfirmed",
                 !gName.isEmpty() && nicks_->isGroupNameConfirmed(groupAddr, gName)},
                {"kind", inv.kind == bmc::group::Kind::Public ? "public" : "private"},
                {"me", q(inv.me)},
                {"meLabel", baseNameFor(q(inv.me), localNames, nickMap)},
                {"inviter", inviter},
                {"inviterName", baseNameFor(inviter, localNames, nickMap)},
                {"inviterIsContact", isContact(inviter)},
                {"subject", q(inv.subject)},
                {"words", q(inv.words)},
                {"until", qint64(inv.until)},
                {"expired", inv.until <= now},
                {"state", stateStr},
                {"received", inv.received},
                {"duplicateTitle", dupTitle},
                {"alreadyMember", alreadyMember},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupInvited(const QString &address) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        for (const auto &inv :
             client_->groups().invited(*mailboxCore_, *vaultCore_, st(address), bmc::now())) {
            const auto person = q(inv.person);
            result << QVariantMap{
                {"person", person},
                {"personName", baseNameFor(person, localNames, nickMap)},
                {"until", qint64(inv.until)},
                {"received", inv.received},
            };
        }
    } catch (...) {
    }
    return result;
}

QVariantList Session::groupRequests(const QString &address) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return result;
    try {
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        // Map question IDs to readable labels (and option labels) from the group's door card.
        QHash<QString, QString> qLabels;
        QHash<QString, QHash<QString, QString>> qOptions;
        QStringList qOrder;
        if (const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
            g && !g->doorCard.empty()) {
            if (const auto parsed = bmc::parseCard(g->doorCard); parsed) {
                const auto collect = [&](const auto &self,
                                         const std::vector<bmc::CardBlock> &blocks) -> void {
                    for (const auto &b : blocks) {
                        if (b.type == bmc::CardBlockType::Row) {
                            self(self, b.children);
                        } else if (b.type == bmc::CardBlockType::Field ||
                                   b.type == bmc::CardBlockType::Choice ||
                                   b.type == bmc::CardBlockType::Check) {
                            const QString id = q(b.id);
                            qOrder << id;
                            qLabels[id] = q(b.label.empty() ? b.id : b.label);
                            for (const auto &opt : b.options)
                                qOptions[id][q(opt.id)] = q(opt.text);
                        }
                    }
                };
                collect(collect, parsed.card->blocks);
            }
        }
        const auto formatValue = [&](const QString &key, const QVariant &val) -> QString {
            const auto &opts = qOptions.value(key);
            if (val.typeId() == QMetaType::Bool)
                return val.toBool() ? tr("Yes") : tr("No");
            if (val.typeId() == QMetaType::QVariantList || val.typeId() == QMetaType::QStringList) {
                QStringList parts;
                for (const auto &v : val.toList()) {
                    const QString s = v.toString();
                    parts << opts.value(s, s);
                }
                return parts.join(QStringLiteral(", "));
            }
            const QString s = val.toString();
            return opts.value(s, s);
        };
        for (const auto &req :
             client_->groups().waiting(*mailboxCore_, *vaultCore_, st(address), bmc::now())) {
            const auto person = q(req.person);
            const auto words = client_->groups().words(client_->cache(), *mailboxCore_, *vaultCore_,
                                                       st(address), req);
            const auto valuesJson = client_->groups().requestValues(client_->cache(), *mailboxCore_,
                                                                    *vaultCore_, st(address), req);
            QVariantMap valuesMap;
            QStringList answerLines;
            if (!valuesJson.empty()) {
                const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(valuesJson));
                if (doc.isObject()) {
                    valuesMap = doc.object().toVariantMap();
                    QStringList keys = qOrder;
                    for (auto it = valuesMap.cbegin(); it != valuesMap.cend(); ++it)
                        if (!keys.contains(it.key()))
                            keys << it.key();
                    for (const auto &k : keys) {
                        if (!valuesMap.contains(k))
                            continue;
                        const QString ans = formatValue(k, valuesMap.value(k));
                        if (ans.isEmpty())
                            continue;
                        answerLines << QStringLiteral("%1: %2").arg(qLabels.value(k, k), ans);
                    }
                }
            }
            result << QVariantMap{
                {"person", person},
                {"personName", baseNameFor(person, localNames, nickMap)},
                {"until", qint64(req.until)},
                {"object", q(req.object)},
                {"words", q(words)},
                {"values", valuesMap},
                {"answersText", answerLines.join('\n')},
                {"setAside", req.setAside},
                {"note", q(req.note)},
            };
        }
    } catch (...) {
    }
    return result;
}

QString Session::groupRequestWords(const QString &address, const QString &person) const {
    if (!mailboxOpen() || !unlocked() || address.isEmpty() || person.isEmpty())
        return {};
    try {
        for (const auto &req :
             client_->groups().waiting(*mailboxCore_, *vaultCore_, st(address), bmc::now())) {
            if (req.person == st(person))
                return q(client_->groups().words(client_->cache(), *mailboxCore_, *vaultCore_,
                                                 st(address), req));
        }
    } catch (...) {
    }
    return {};
}

QVariantMap Session::groupSentBack(const QString &address) const {
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return {};
    try {
        const auto sent = client_->groups().sentBack(*mailboxCore_, *vaultCore_, st(address));
        if (!sent)
            return {};
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        const auto disp = [&](const std::string &a) {
            return baseNameFor(q(a), localNames, nickMap);
        };
        QStringList addedMembers, removedMembers, addedAdmins, removedAdmins, addedBanned,
            removedBanned;
        if (g && g->state) {
            const auto &cur = g->settled.list;
            const auto &alt = sent->state.list;
            for (const auto &[a, _] : alt.members)
                if (!cur.members.count(a))
                    addedMembers << disp(a);
            for (const auto &[a, _] : cur.members)
                if (!alt.members.count(a))
                    removedMembers << disp(a);
            for (const auto &a : alt.admins)
                if (std::find(cur.admins.begin(), cur.admins.end(), a) == cur.admins.end())
                    addedAdmins << disp(a);
            for (const auto &a : cur.admins)
                if (std::find(alt.admins.begin(), alt.admins.end(), a) == alt.admins.end())
                    removedAdmins << disp(a);
            if (alt.banned)
                for (const auto &[a, _] : *alt.banned)
                    if (!isBannedIn(cur, a))
                        addedBanned << disp(a);
            if (cur.banned)
                for (const auto &[a, _] : *cur.banned)
                    if (!isBannedIn(alt, a))
                        removedBanned << disp(a);
        }
        return {{"sender", q(sent->sender)},
                {"senderName", disp(sent->sender)},
                {"published", qint64(sent->published)},
                {"rev", qint64(sent->state.rev)},
                {"memberCount", int(sent->state.list.members.size())},
                {"canTakeOver", sent->canTakeOver},
                {"sha256Hex", hexQ(sent->state.sha256)},
                {"addedMembers", addedMembers},
                {"removedMembers", removedMembers},
                {"addedAdmins", addedAdmins},
                {"removedAdmins", removedAdmins},
                {"addedBanned", addedBanned},
                {"removedBanned", removedBanned}};
    } catch (...) {
        return {};
    }
}

qint64 Session::groupLeakedChan(const QString &address) const {
    if (!mailboxOpen() || !unlocked() || address.isEmpty())
        return 0;
    try {
        return qint64(
            client_->groups().leaked(*mailboxCore_, *vaultCore_, st(address), bmc::now()));
    } catch (...) {
        return 0;
    }
}

QVariantList Session::groupUndoableStatements(const QString &address, const QString &admin) const {
    QVariantList result;
    if (!mailboxOpen() || !unlocked() || address.isEmpty() || admin.isEmpty())
        return result;
    try {
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        if (!g || !g->state)
            return result;
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        QSet<QString> seen;
        for (size_t i = 0; i < g->book.statements.size() && i < g->settled.fates.size(); ++i) {
            const auto fate = g->settled.fates[i];
            // Words that never counted are left out of since/except.
            if (fate != bmc::group::Fate::Counts && fate != bmc::group::Fate::Done)
                continue;
            const auto &s = g->book.statements[i].statement;
            if (s.author != st(admin) || s.act == bmc::group::Cmd::Leave)
                continue;
            const QString uniq = cmdName(s.act) + ":" + q(s.address) + ":" +
                                 QString::number(qint64(s.arrived / 86400));
            if (seen.contains(uniq))
                continue;
            seen.insert(uniq);
            const auto target = q(s.address);
            result << QVariantMap{
                {"act", cmdName(s.act)},
                {"person", target},
                {"personName", baseNameFor(target, localNames, nickMap)},
                {"arrived", qint64(s.arrived)},
                {"day", qint64(s.arrived / 86400)},
            };
        }
        std::stable_sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
            return a.toMap()["arrived"].toLongLong() > b.toMap()["arrived"].toLongLong();
        });
    } catch (...) {
    }
    return result;
}

QVariantMap Session::groupPreviewUndo(const QString &address, const QString &admin,
                                      qint64 sinceSeconds, const QStringList &exceptPeople,
                                      bool alsoDismiss) const {
    if (!mailboxOpen() || !unlocked() || address.isEmpty() || admin.isEmpty())
        return {};
    try {
        const auto *g = client_->groups().find(*mailboxCore_, *vaultCore_, st(address));
        if (!g || !g->state)
            return {};
        const auto now = bmc::now();
        bmc::GroupStore store(*mailboxCore_);
        bmc::group::Known known;
        known.people = store.people(st(address));

        // Include existing non-failed orders so the preview matches what planNext() will actually
        // produce.
        std::vector<bmc::group::Given> given;
        for (const auto &row : client_->groups().outgoing(*mailboxCore_, st(address))) {
            if (row.cmd != bmc::group::Cmd::Order || row.state == bmc::GroupOut::State::Failed)
                continue;
            if (const auto parsed = bmc::group::readMessage(row.body)) {
                bmc::group::Given one;
                one.made = {row.time, bmc::group::tagOf(g->state->list.owner, parsed->id)};
                one.order = parsed->order;
                one.done = row.state == bmc::GroupOut::State::Done;
                one.given = row.time / 1000;
                given.push_back(std::move(one));
            }
        }
        const auto before = bmc::group::planNext(*g->state, g->book, given, known, now);

        // Append the candidate Undo order (and optional dismiss).
        bmc::group::Order undoOrder;
        bmc::group::Undo u;
        u.admin = st(admin);
        u.since = sinceSeconds;
        for (const auto &p : exceptPeople)
            u.except.push_back(st(p));
        undoOrder.undo = std::move(u);
        if (alsoDismiss) {
            auto admins = before.list.admins;
            std::erase(admins, st(admin));
            undoOrder.admins = std::move(admins);
        }
        bmc::group::Given synth;
        synth.made = {now * 1000 + 1, bmc::group::Tag(0x554e444f50524556ULL)};
        synth.order = std::move(undoOrder);
        synth.given = now;
        given.push_back(std::move(synth));

        const auto after = bmc::group::planNext(*g->state, g->book, given, known, now);

        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        const auto label = [&](const std::string &a) {
            return baseNameFor(q(a), localNames, nickMap);
        };
        QStringList willReturn, willRemove, willBan, willUnban;
        for (const auto &[a, _] : after.list.members)
            if (!before.list.members.count(a))
                willReturn << label(a);
        for (const auto &[a, _] : before.list.members)
            if (!after.list.members.count(a))
                willRemove << label(a);
        if (after.list.banned)
            for (const auto &[a, _] : *after.list.banned)
                if (!isBannedIn(before.list, a))
                    willBan << label(a);
        if (before.list.banned)
            for (const auto &[a, _] : *before.list.banned)
                if (!isBannedIn(after.list, a))
                    willUnban << label(a);
        return {{"willReturn", willReturn},
                {"willRemove", willRemove},
                {"willBan", willBan},
                {"willUnban", willUnban}};
    } catch (...) {
        return {};
    }
}

QString Session::groupCoordinatorAddress(const QString &owner, const QString &title) const {
    if (!unlocked() || owner.isEmpty() || title.trimmed().isEmpty())
        return {};
    try {
        if (bmc::group::titleFault(st(title)) != bmc::group::TitleFault::None)
            return {};
        for (const auto &i : vaultCore_->identities())
            if (!i.chan && q(i.address) == owner)
                return q(bmc::group::coordinatorOf(i, st(title)).address);
    } catch (...) {
    }
    return {};
}

QVariantMap Session::parseInboxInvite(const QString &letterHash) const {
    if (!mailboxOpen() || letterHash.isEmpty())
        return {};
    try {
        const auto m = mailbox_.message(letterHash);
        const auto body = st(m.body);
        const auto inv = bmc::group::readInvite(body);
        if (!inv)
            return {};
        const auto split = bmc::splitBotTrailer(body);
        const auto localNames = names();
        const auto nickMap = nicks_->nicknames();
        const auto groupAddr = q(inv->group);
        const auto gName = q(inv->name);
        return {
            {"hash", letterHash},
            {"group", groupAddr},
            {"title", q(inv->title)},
            {"name", gName},
            {"nameConfirmed", !gName.isEmpty() && nicks_->isGroupNameConfirmed(groupAddr, gName)},
            {"kind", inv->kind == bmc::group::Kind::Public ? "public" : "private"},
            {"me", m.to},
            {"meLabel", baseNameFor(m.to, localNames, nickMap)},
            {"inviter", m.from},
            {"inviterName", baseNameFor(m.from, localNames, nickMap)},
            {"subject", m.subject},
            {"words", split ? q(split->words) : m.body},
            {"tokenHex", hexQ(inv->token)},
            {"received", m.received},
        };
    } catch (...) {
        return {};
    }
}

QString Session::groupCreate(const QString &owner, const QString &title, const QString &name,
                             const QString &about, bool requests, bool history, bool isPublic) {
    QString created;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Order wishes;
        wishes.kind = isPublic ? bmc::group::Kind::Public : bmc::group::Kind::Private;
        if (!name.trimmed().isEmpty())
            wishes.name = st(name.trimmed());
        if (!about.trimmed().isEmpty())
            wishes.about = st(about.trimmed());
        wishes.requests = requests;
        if (!isPublic)
            wishes.history = history;
        created =
            q(client_->groups().create(*mailboxCore_, *vaultCore_, st(owner), st(title.trimmed()),
                                       std::move(wishes), bmc::now() * 1000));
        // Defer +name registration until the first state exists, and always send from the
        // coordinator's address (never from the owner's own identity).
        if (!name.trimmed().isEmpty())
            mailbox_.setSetting(kRegisterNamePrefix + created, name.trimmed());
        unreadAt_.reset();
        emit groupsChanged();
    });
    return created;
}

bool Session::groupOpen(const QString &address, const QString &me) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        client_->groups().open(*mailboxCore_, st(address.trimmed()), st(me.trimmed()), bmc::now());
        unreadAt_.reset();
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

QString Session::groupRestore(const QString &owner, const QString &title) {
    QString addr;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        addr = q(client_->groups().restore(*mailboxCore_, *vaultCore_, st(owner),
                                           st(title.trimmed()), bmc::now()));
        unreadAt_.reset();
        emit groupsChanged();
    });
    return addr;
}

bool Session::groupRemove(const QString &address) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->groups().remove(*mailboxCore_, st(address));
        mailbox_.setSetting(kRegisterNamePrefix + address, {});
        unreadAt_.reset();
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

qint64 Session::groupSendChat(const QString &address, const QString &body) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Message msg;
        msg.cmd = bmc::group::Cmd::Chat;
        msg.body = st(body);
        row = qint64(client_->groups().send(*mailboxCore_, *vaultCore_, st(address), std::move(msg),
                                            bmc::now() * 1000));
        emit groupsChanged();
    });
    return row;
}

qint64 Session::groupSendPost(const QString &address, const QString &subject, const QString &body) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Message msg;
        msg.cmd = bmc::group::Cmd::Post;
        msg.subject = st(subject.trimmed());
        msg.body = st(body);
        row = qint64(client_->groups().send(*mailboxCore_, *vaultCore_, st(address), std::move(msg),
                                            bmc::now() * 1000));
        emit groupsChanged();
    });
    return row;
}

qint64 Session::groupSendStatement(const QString &address, const QString &cmd,
                                   const QString &person) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Message msg;
        if (cmd == "remove")
            msg.cmd = bmc::group::Cmd::Remove;
        else if (cmd == "ban")
            msg.cmd = bmc::group::Cmd::Ban;
        else if (cmd == "unban")
            msg.cmd = bmc::group::Cmd::Unban;
        else if (cmd == "leave")
            msg.cmd = bmc::group::Cmd::Leave;
        else
            check(false, tr("Unknown group action"));
        if (msg.cmd != bmc::group::Cmd::Leave)
            msg.address = st(person.trimmed());
        row = qint64(client_->groups().send(*mailboxCore_, *vaultCore_, st(address), std::move(msg),
                                            bmc::now() * 1000));
        emit groupsChanged();
    });
    return row;
}

qint64 Session::groupHideMessage(const QString &address, const QString &idHex, bool hide) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Message msg;
        msg.cmd = hide ? bmc::group::Cmd::Hide : bmc::group::Cmd::Unhide;
        msg.messages.push_back(fromHexQ(idHex));
        row = qint64(client_->groups().send(*mailboxCore_, *vaultCore_, st(address), std::move(msg),
                                            bmc::now() * 1000));
        emit groupsChanged();
    });
    return row;
}

qint64 Session::groupSendOrder(const QString &address, const bmc::group::Order &order) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        bmc::group::Message msg;
        msg.cmd = bmc::group::Cmd::Order;
        msg.order = order;
        row = qint64(client_->groups().send(*mailboxCore_, *vaultCore_, st(address), std::move(msg),
                                            bmc::now() * 1000));
        emit groupsChanged();
    });
    return row;
}

bool Session::groupCancelOutgoing(qint64 row) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        ok = client_->groups().cancel(*mailboxCore_, *vaultCore_, row);
        unreadAt_.reset();
        emit groupsChanged();
    });
    return ok;
}

qint64 Session::groupRetryOutgoing(qint64 row) {
    qint64 nextRow = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        nextRow =
            qint64(client_->groups().again(*mailboxCore_, *vaultCore_, row, bmc::now() * 1000));
        emit groupsChanged();
    });
    return nextRow;
}

bool Session::groupInvite(const QString &address, const QString &person, const QString &subject,
                          const QString &words) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        client_->groups().invite(*mailboxCore_, *vaultCore_, st(address), st(person.trimmed()),
                                 st(subject.trimmed()), st(words), bmc::now() * 1000);
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupUninvite(const QString &address, const QString &person) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->groups().uninvite(*mailboxCore_, st(address), st(person));
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupJoinInvitation(qint64 row) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        const auto all = client_->groups().invitations(*mailboxCore_, *vaultCore_);
        const auto it =
            std::find_if(all.begin(), all.end(), [row](const auto &i) { return i.row == row; });
        check(it != all.end(), tr("Invitation not found"));
        client_->groups().join(*mailboxCore_, *vaultCore_, *it, bmc::now() * 1000);
        unreadAt_.reset();
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupDeclineInvitation(qint64 row) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto all = client_->groups().invitations(*mailboxCore_, *vaultCore_);
        const auto it =
            std::find_if(all.begin(), all.end(), [row](const auto &i) { return i.row == row; });
        if (it != all.end()) {
            client_->groups().decline(*mailboxCore_, *it);
            ok = true;
            emit groupsChanged();
        }
    });
    return ok;
}

bool Session::groupDeclineAllStrangers() {
    bool any = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        for (const auto &inv : client_->groups().invitations(*mailboxCore_, *vaultCore_)) {
            if (inv.state == bmc::GroupInvitation::State::Waits && !isContact(q(inv.inviter))) {
                client_->groups().decline(*mailboxCore_, inv);
                any = true;
            }
        }
        if (any)
            emit groupsChanged();
    });
    return any;
}

bool Session::groupJoinFromInboxLetter(const QString &letterHash) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        const auto m = mailbox_.message(letterHash);
        const auto inv = bmc::group::readInvite(st(m.body));
        check(inv.has_value(), tr("This letter does not contain a valid group invitation"));
        const auto now = bmc::now();
        bmc::GroupStore store(*mailboxCore_);
        bmc::GroupStore::Invitation row;
        row.me = st(m.to);
        row.group = inv->group;
        row.inviter = st(m.from);
        row.token = inv->token;
        row.title = inv->title;
        row.name = inv->name;
        row.kind = inv->kind;
        row.until = m.received + bmc::GroupStore::kAnswerable;
        row.sha = bmc::hash(bmc::Digest::Sha256, bmc::view(st(m.subject) + "\n" + st(m.body)));
        row.subject = st(m.subject);
        const auto split = bmc::splitBotTrailer(st(m.body));
        row.words = split ? split->words : st(m.body);
        store.addInvitation(row);
        const auto all = client_->groups().invitations(*mailboxCore_, *vaultCore_);
        const auto it = std::find_if(all.begin(), all.end(), [&](const auto &item) {
            return item.group == inv->group && item.inviter == st(m.from) && item.me == st(m.to);
        });
        check(it != all.end(), tr("Invitation could not be opened"));
        client_->groups().join(*mailboxCore_, *vaultCore_, *it, now * 1000);
        unreadAt_.reset();
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

qint64 Session::groupAskToJoin(const QString &address, const QString &me, const QString &words) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        row = qint64(client_->groups().ask(*mailboxCore_, *vaultCore_, st(address.trimmed()),
                                           st(me.trimmed()), st(words), bmc::now() * 1000));
        unreadAt_.reset();
        emit groupsChanged();
    });
    return row;
}

qint64 Session::groupAskToJoinDoor(const QString &address, const QString &me,
                                   const QVariantMap &values) {
    qint64 row = 0;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        const QByteArray compact =
            QJsonDocument(QJsonObject::fromVariantMap(values)).toJson(QJsonDocument::Compact);
        check(size_t(compact.size()) <= bmc::group::kMaxDoorValuesBytes,
              tr("Your answers exceed the 2000-byte limit."));
        row = qint64(client_->groups().ask(*mailboxCore_, *vaultCore_, st(address.trimmed()),
                                           st(me.trimmed()), "", bmc::now() * 1000,
                                           compact.toStdString()));
        unreadAt_.reset();
        emit groupsChanged();
    });
    return row;
}

QVariantMap Session::testGroupDoorChecker(const QString &code, const QVariantMap &sampleValues) {
    QJsonObject reqObj;
    reqObj["from"] = QStringLiteral("BM-2cTestApplicantAddress");
    reqObj["values"] = QJsonObject::fromVariantMap(sampleValues);
    reqObj["time"] = qint64(bmc::now());
    reqObj["contact"] = false;

    QJsonObject cmd;
    cmd["cmd"] = QStringLiteral("check");
    cmd["code"] = code;
    cmd["req"] = reqObj;

    const auto reply = appbox().request(cmd);
    if (!reply.ok)
        return {{"ok", false}, {"error", reply.error}};
    if (!reply.body.value("ok").toBool())
        return {{"ok", false}, {"error", reply.body.value("error").toString()}};
    return {
        {"ok", true},
        {"show", reply.body.value("show").toBool(true)},
        {"note", reply.body.value("note").toString()},
    };
}

bool Session::groupAllowRequest(const QString &address, const QString &person) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        client_->groups().allow(client_->cache(), *mailboxCore_, *vaultCore_, st(address),
                                st(person), bmc::now() * 1000);
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupRefuseRequest(const QString &address, const QString &person) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->groups().refuse(*mailboxCore_, st(address), st(person));
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupRefuseAllRequests(const QString &address) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->groups().refuseAll(*mailboxCore_, st(address));
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

bool Session::groupKeepList(const QString &address) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->groups().keepList(*mailboxCore_, st(address));
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

QString Session::groupExportServerFile(const QString &address) {
    QString json;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        json =
            q(client_->groups().serve(*mailboxCore_, *vaultCore_, st(address), bmc::now() * 1000));
        emit groupsChanged();
    });
    return json;
}

bool Session::groupRunCoordinatorHere(const QString &address) {
    bool ok = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(unlocked(), tr("Unlock a vault first"));
        client_->groups().runHere(*mailboxCore_, *vaultCore_, st(address), bmc::now() * 1000);
        ok = true;
        emit groupsChanged();
    });
    return ok;
}

void Session::markGroupRead(const QString &address, bool post) {
    if (!mailboxOpen() || address.isEmpty())
        return;
    try {
        bmc::GroupStore store(*mailboxCore_);
        if (store.unread(st(address), post) > 0) {
            store.markRead(st(address), post);
            unreadAt_.reset();
            emit groupsChanged();
            emit changed();
        }
    } catch (...) {
    }
}

void Session::markGroupWaitingOpened(const QString &address) {
    groupReqNotified_.remove(address);
}

bool Session::groupLeakWarned(const QString &address, qint64 chanNumber) const {
    if (!mailboxOpen() || address.isEmpty() || chanNumber <= 0)
        return false;
    return mailbox_.setting(kLeakWarnedPrefix + address).toLongLong() >= chanNumber;
}

void Session::markGroupLeakWarned(const QString &address, qint64 chanNumber) {
    if (!mailboxOpen() || address.isEmpty() || chanNumber <= 0)
        return;
    try {
        mailbox_.setSetting(kLeakWarnedPrefix + address, QString::number(chanNumber));
    } catch (...) {
    }
}

bool Session::isGroupMuted(const QString &address, bool post) const {
    if (!mailboxOpen() || address.isEmpty())
        return false;
    return mailbox_.setting((post ? kMutePostsPrefix : kMuteChatPrefix) + address) == "1";
}

void Session::setGroupMuted(const QString &address, bool post, bool muted) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setSetting((post ? kMutePostsPrefix : kMuteChatPrefix) + address,
                            muted ? "1" : "");
        unreadAt_.reset();
        emit groupsChanged();
    });
}

bool Session::isGroupPersonMuted(const QString &address, const QString &person) const {
    if (!mailboxOpen() || address.isEmpty() || person.isEmpty())
        return false;
    return mailbox_.setting(kMutePersonPrefix + address + ":" + person) == "1";
}

void Session::setGroupPersonMuted(const QString &address, const QString &person, bool muted) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setSetting(kMutePersonPrefix + address + ":" + person, muted ? "1" : "");
        emit groupsChanged();
    });
}

QString Session::groupNameMismatchWarning(const QString &address) const {
    if (!mailboxOpen() || address.isEmpty())
        return {};
    return mailbox_.setting(kMismatchPrefix + address);
}

void Session::setGroupNameMismatchWarning(const QString &address, const QString &warning) {
    if (!mailboxOpen() || address.isEmpty())
        return;
    try {
        mailbox_.setSetting(kMismatchPrefix + address, warning);
        emit groupsChanged();
    } catch (...) {
    }
}
} // namespace bm
