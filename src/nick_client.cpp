#include "nick_client.h"
#include "coolname.h"
#include "qt_bridge.h"
#include "session.h"
#include "updates.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>
#include <QSet>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/nickbot.h>
#include <bmc/records.h>
#include <bmc/wire.h>
#include <exception>

namespace bm {
namespace {
namespace nb = bmc::nickbot;
// Seconds. A lookup goes out at the next tick. The messages of a check of the whole book are ten
// seconds apart, so that a long address book is no burst.
constexpr qint64 kCheckSpacing = 10;
constexpr qint64 kAnswerWait = nb::kLookupTtlSeconds + 300;
constexpr qint64 kRegistrationWait = bmc::kChatTtlSeconds;
constexpr int kServiceBatch = 50;

const QString kListSetting = "nickbots:list", kEnabledSetting = "nickbots:enabled",
              kRegistrationSetting = "nickreg:", kVouchedBySetting = "nickbot:",
              kGroupRegistrationSetting = "groupnickreg:", kGroupConfirmedSetting = "groupnickok:";
// What the vault calls the chan lookups go out from. The label is how the app knows its own chan
// from one the user joined with the same phrase.
const char *const kLaneLabel = "nickbot lookups";

QString q(const std::string &s) {
    return bridge::fromStd(s);
}
std::string st(const QString &s) {
    return bridge::toStd(s);
}
// The vault's identity at the lane's address, whoever made it, or null.
const bmc::Identity *laneIdentity(const bmc::Vault &vault) {
    for (const auto &i : vault.identities())
        if (i.address == nb::kAnonymousAddress)
            return &i;
    return nullptr;
}
bool madeByTheApp(const bmc::Identity &i) {
    return i.chan && i.label == bmc::channelName(kLaneLabel);
}
// A nickname the app takes, for an identity or a contact. A group's is not one: the app has no
// groups yet, and an address has one nickname, so an identity that took "+friends" would lose its
// own.
std::optional<nb::Nick> acceptedNick(const QString &text) {
    const auto n = nb::parseNick(st(text));
    return n && n->sigil != nb::Sigil::Group ? n : std::nullopt;
}
std::optional<nb::Nick> acceptedGroupName(const QString &text) {
    const auto n = nb::parseNick(st(text.trimmed()));
    return n && n->sigil == nb::Sigil::Group ? n : std::nullopt;
}
// The nickbot's answer in this chat, if it can be the answer to a registration the app asked for.
// An answer about a group cannot: the app asks for no group, so the user typed that command.
std::optional<nb::Reply> registrationAnswer(const bmc::ChatMessage &m) {
    if (m.outgoing)
        return {};
    auto reply = nb::parseTrailer(m.body);
    if (!reply || reply->cmd != "register" || reply->query.starts_with('+'))
        return {};
    return reply;
}
} // namespace

QColor nickbotColor(int index) {
    static const QColor colors[] = {"#4a8fd6", "#3fa46a", "#c98a1e", "#9a63c9", "#d0584f"};
    return colors[qBound(0, index, 4)];
}

ShownName shownName(const QString &address, const QString &local, const NickInfo &nick) {
    ShownName shown;
    shown.nick = nick.text;
    shown.color = nick.color;
    shown.bot = nick.bot;
    // A nickname says more than a name made up from the address; and one that repeats it says
    // nothing new.
    const bool generated = local.isEmpty() || local == address || local == addressTitle(address);
    shown.local = nick.text.isEmpty()                 ? local
                  : (generated || local == nick.text) ? QString()
                                                      : local;
    return shown;
}
QString ShownName::plain() const {
    return nick.isEmpty() ? local : local.isEmpty() ? nick : nick + " · " + local;
}
QString ShownName::html() const {
    QString out;
    if (!nick.isEmpty()) {
        const auto text = nick.toHtmlEscaped();
        out = color >= 0
                  ? "<span style=\"color:" + nickbotColor(color).name() + "\">" + text + "</span>"
                  : text;
    }
    if (!local.isEmpty())
        out += (out.isEmpty() ? QString() : QString(" · ")) + local.toHtmlEscaped();
    return out;
}

NickClient::NickClient(Session &session) : QObject(&session), session_(session) {}

qint64 NickClient::now() const {
    return clock_ ? clock_() : QDateTime::currentSecsSinceEpoch();
}
void NickClient::setClockForTesting(std::function<qint64()> now) {
    clock_ = std::move(now);
}
QString NickClient::setting(const QString &name) const {
    return session_.mailboxOpen() ? q(session_.coreMailbox().setting(st(name))) : QString();
}
void NickClient::setSetting(const QString &name, const QString &value) {
    if (session_.mailboxOpen())
        session_.coreMailbox().setSetting(st(name), st(value));
}

// --- the list ---------------------------------------------------------------------------------

QList<Nickbot> NickClient::bots() const {
    QList<Nickbot> list;
    const auto text = setting(kListSetting);
    if (text.isEmpty()) {
        for (const auto &d : updates::defaultNickbots())
            list.push_back({d.address, d.label});
        return list;
    }
    const auto doc = QJsonDocument::fromJson(text.toUtf8());
    for (const auto &v : doc.array()) {
        const auto o = v.toObject();
        list.push_back({o["address"].toString(), o["label"].toString()});
    }
    return list;
}

bool NickClient::setBots(const QList<Nickbot> &bots, QString *problem) {
    const auto refuse = [&](const QString &why) {
        if (problem)
            *problem = why;
        return false;
    };
    if (!session_.mailboxOpen())
        return refuse(tr("Open a mailbox first"));
    if (bots.size() > bmc::nickbot::kMaxBots)
        return refuse(tr("Up to five nickbots can be listed"));
    QSet<QString> seen;
    QJsonArray array;
    for (const auto &b : bots) {
        const auto address = b.address.trimmed();
        if (!bmc::Wire::validAddress(st(address)))
            return refuse(tr("That is not a valid Bitmessage address"));
        if (seen.contains(address))
            return refuse(tr("That nickbot is listed twice"));
        seen << address;
        for (const auto &i : session_.coreVault().identities())
            if (q(i.address) == address)
                return refuse(tr("That is one of your own addresses"));
        array.push_back(QJsonObject{{"address", address}, {"label", b.label.trimmed()}});
    }
    // An empty list is a list: the user has no nickbot, which is not "never set".
    setSetting(kListSetting,
               bots.isEmpty()
                   ? QString("[]")
                   : QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    emit changed();
    return true;
}

int NickClient::botIndex(const QString &address) const {
    const auto list = bots();
    for (int i = 0; i < list.size(); ++i)
        if (list[i].address == address)
            return i;
    return -1;
}

bool NickClient::enabled() const {
    return setting(kEnabledSetting) != "0";
}
void NickClient::setEnabled(bool on) {
    setSetting(kEnabledSetting, on ? "1" : "0");
    emit changed();
}

// --- the lane ---------------------------------------------------------------------------------

// The lane is a chan of the vault, not a setting of one mailbox: a vault has many mailboxes, and
// each of them has to find the one chan. It is the app's when it has the label the app gave it; the
// same address under another label was joined by the user.
QString NickClient::laneAddress() const {
    const auto *lane = laneIdentity(session_.coreVault());
    return lane && madeByTheApp(*lane) ? q(lane->address) : QString();
}

bool NickClient::laneIsTheUsers() const {
    const auto *lane = laneIdentity(session_.coreVault());
    return lane && !madeByTheApp(*lane);
}

QString NickClient::ensureLane(QString *problem) {
    const auto fail = [&](const QString &why) {
        if (problem)
            *problem = why;
        return QString();
    };
    if (!session_.mailboxOpen() || !session_.unlocked())
        return fail(tr("Open a mailbox first"));
    if (const auto lane = laneAddress(); !lane.isEmpty())
        return lane;
    if (laneIsTheUsers())
        return fail(
            tr("You have joined the chan “anonymous” yourself, so nicknames cannot be looked up "
               "through it. Leave it first."));
    const auto lane = q(std::string(nb::kAnonymousAddress));
    try {
        session_.coreVault().addChannel(std::string(nb::kAnonymousPhrase), kLaneLabel, st(lane));
    } catch (const std::exception &e) {
        return fail(Session::errorText(e));
    }
    setLaneInDelivery();
    return lane;
}

void NickClient::setLaneInDelivery() {
    std::set<std::string> addresses;
    if (const auto lane = laneAddress(); !lane.isEmpty())
        addresses.insert(st(lane));
    session_.coreClient().delivery().setServiceAddresses(std::move(addresses));
}

// --- asking -----------------------------------------------------------------------------------

// Whether a lookup to this nickbot (empty: the default) can be made; if so, *resolved is its
// address.
QString NickClient::problemWith(const QString &bot, QString *resolved) {
    if (!session_.mailboxOpen())
        return tr("Open a mailbox first");
    if (!enabled())
        return tr("Nicknames are turned off in Settings");
    const auto list = bots();
    if (list.isEmpty())
        return tr("No nickbot is listed");
    if (bot.isEmpty()) {
        *resolved = list.first().address;
    } else if (botIndex(bot) < 0) {
        return tr("That nickbot is not in your list");
    } else {
        *resolved = bot;
    }
    QString problem;
    if (ensureLane(&problem).isEmpty())
        return problem;
    return {};
}

QString NickClient::ask(Pending pending, int later) {
    for (const auto *list : {&queue_, &waiting_})
        for (const auto &p : *list)
            if (p.bot == pending.bot && p.key == pending.key)
                return {}; // the same question is already out
    pending.due = now() + later;
    queue_.push_back(std::move(pending));
    return {};
}

QString NickClient::lookupAddress(const QString &text, const QString &bot) {
    const auto n = acceptedNick(text);
    if (!n)
        return tr(
            "That is not a valid nickname. A nickname is @, / or # followed by a name of 3 to "
            "32 characters: a letter, then letters, digits, _ or -.");
    QString resolved;
    if (const auto problem = problemWith(bot, &resolved); !problem.isEmpty())
        return problem;
    return ask(
        {resolved, "address", q(nb::keyOfAddressRequest(*n)), q(nb::addressRequest(*n)), {}, 0, 0});
}

QString NickClient::lookupGroupAddress(const QString &text, const QString &bot) {
    const auto n = acceptedGroupName(text);
    if (!n)
        return tr("That is not a valid group name. A group name is + followed by 3 to 32 "
                  "characters: a letter, then letters, digits, _ or -.");
    QString resolved;
    if (const auto problem = problemWith(bot, &resolved); !problem.isEmpty())
        return problem;
    return ask(
        {resolved, "address", q(nb::keyOfAddressRequest(*n)), q(nb::addressRequest(*n)), {}, 0, 0});
}

QString NickClient::lookupNicknames(const QStringList &addresses, const QString &bot) {
    if (addresses.isEmpty())
        return tr("Enter an address");
    std::vector<std::string> asked;
    for (const auto &a : addresses) {
        if (!bmc::Wire::validAddress(st(a.trimmed())))
            return tr("That is not a valid Bitmessage address");
        asked.push_back(st(a.trimmed()));
    }
    QString resolved;
    if (const auto problem = problemWith(bot, &resolved); !problem.isEmpty())
        return problem;
    for (const auto &batch : nb::nicknameBatches(asked)) {
        QStringList list;
        for (const auto &a : batch)
            list << q(a);
        const auto problem = ask({resolved, "nickname", q(nb::keyOfNicknameRequest(batch)),
                                  q(nb::nicknameRequest(batch)), list, 0, 0});
        if (!problem.isEmpty())
            return problem;
    }
    return {};
}

QString NickClient::search(const QString &text, const QString &bot) {
    const auto asked = text.trimmed();
    nb::Term term;
    // The app has no groups to look for: a + at the start is refused like any other odd character.
    switch (asked.startsWith('+') ? nb::TermResult::Syntax : nb::parseTerm(st(asked), &term)) {
    case nb::TermResult::TooShort:
        return tr("Search for at least %1 letters, digits, _ or -").arg(nb::kMinTerm);
    case nb::TermResult::Syntax:
        return tr("A search term is letters, digits, _ and - only");
    case nb::TermResult::Ok:
        break;
    }
    QString resolved;
    if (const auto problem = problemWith(bot, &resolved); !problem.isEmpty())
        return problem;
    return ask({resolved,
                "search",
                q(nb::keyOfSearchRequest(term)),
                q(nb::searchRequest(term)),
                {},
                0,
                0});
}

bool NickClient::asking(const QString &address) const {
    for (const auto *list : {&queue_, &waiting_})
        for (const auto &p : *list)
            if (p.kind == "nickname" && p.addresses.contains(address))
                return true;
    return false;
}

void NickClient::finish(const Pending &p, const QVariantMap &result) {
    emit lookupFinished(p.kind, p.key, p.bot, result);
    // The last message of a check: the pages that show it are told, as they are of any other
    // change.
    if (p.check && !checking())
        emit changed();
}

void NickClient::sendDue() {
    const auto lane = laneAddress();
    if (queue_.isEmpty() || lane.isEmpty())
        return;
    const auto t = now();
    for (int i = 0; i < queue_.size();) {
        const auto p = queue_[i];
        if (p.due > t) {
            ++i;
            continue;
        }
        queue_.removeAt(i);
        try {
            session_.coreClient().sendServiceChat(st(lane), st(p.bot), st(p.command),
                                                  nb::kLookupTtlSeconds, bmc::now());
        } catch (const std::exception &e) {
            finish(p, {{"error", "send"}, {"text", Session::errorText(e)}});
            continue;
        }
        auto sent = p;
        sent.sent = t;
        waiting_.push_back(sent);
    }
}

void NickClient::expire() {
    const auto t = now();
    for (int i = 0; i < waiting_.size();) {
        if (t - waiting_[i].sent > kAnswerWait) {
            const auto p = waiting_.takeAt(i);
            finish(p, {{"error", "timeout"}});
        } else {
            ++i;
        }
    }
}

// --- answers ----------------------------------------------------------------------------------

void NickClient::processService() {
    if (!session_.mailboxOpen())
        return;
    const auto lane = laneAddress();
    for (const auto &m : session_.coreMailbox().takeService(kServiceBatch)) {
        const auto bot = q(m.from);
        if (botIndex(bot) < 0)
            continue; // anybody can write to the chan: only a listed nickbot is believed
        bmc::ChatPayload payload;
        if (bmc::parseChatMessage(m.subject, m.body, &payload) != bmc::ChatParseResult::Chat)
            continue;
        const auto reply = nb::parseTrailer(payload.body);
        if (!reply)
            continue;
        if (!lane.isEmpty() && q(m.to) == lane)
            apply(*reply, bot);
        else if (reply->cmd == "register" || reply->cmd == "unregister")
            applyGroupReply(q(m.to), *reply, bot);
    }
}

bool NickClient::known(const QString &address) const {
    // Contacts, and the senders the Subscriptions page lists: it asks about those from the feed.
    if (session_.isContact(address) || session_.isBroadcastSource(address))
        return true;
    for (const auto &i : session_.coreVault().identities())
        if (q(i.address) == address)
            return true;
    return false;
}

// A nickname set by hand or built in is confirmed by a nickbot, never replaced by one.
bool NickClient::learn(const QString &address, const QString &nick, const QString &bot) {
    if (!known(address) || !acceptedNick(nick))
        return false;
    const auto have = setting(updates::kNicknameSetting + address);
    const auto vouched = setting(kVouchedBySetting + address);
    if (!have.isEmpty() && vouched.isEmpty() && have != nick)
        return false;
    if (have == nick && vouched == bot)
        return false;
    setSetting(updates::kNicknameSetting + address, nick);
    setSetting(kVouchedBySetting + address, bot);
    return true;
}

// The nickbot has no nickname for the address: one it vouched for earlier goes.
bool NickClient::forget(const QString &address, const QString &bot) {
    if (!known(address))
        return false;
    if (setting(kVouchedBySetting + address) != bot)
        return false;
    setSetting(updates::kNicknameSetting + address, {});
    setSetting(kVouchedBySetting + address, {});
    return true;
}

void NickClient::apply(const nb::Reply &reply, const QString &bot) {
    bool changedBook = false;
    QVariantMap result;
    QString kind;
    if (reply.cmd == "address") {
        kind = "address";
        const bool found = reply.found.value_or(false);
        result = {{"found", found}, {"nick", q(reply.nick)}, {"address", q(reply.address)}};
        if (reply.ok && found && !reply.nick.empty() && !reply.address.empty()) {
            if (reply.nick.front() == '+')
                confirmGroupName(q(reply.address), q(reply.nick), bot);
            else
                changedBook = learn(q(reply.address), q(reply.nick), bot);
        }
    } else if (reply.cmd == "nickname") {
        kind = "nickname";
        QVariantList list;
        for (const auto &entry : reply.byAddress) {
            QStringList nicks;
            for (const auto &n : entry.nicks)
                nicks << q(n);
            list << QVariantMap{{"address", q(entry.address)}, {"nicks", nicks}};
            changedBook |= nicks.isEmpty() ? forget(q(entry.address), bot)
                                           : learn(q(entry.address), nicks.first(), bot);
        }
        result = {{"results", list}};
    } else if (reply.cmd == "search") {
        kind = "search";
        QVariantList hits;
        for (const auto &h : reply.hits) {
            hits << QVariantMap{{"nick", q(h.nick)}, {"address", q(h.address)}};
            changedBook |= learn(q(h.address), q(h.nick), bot);
        }
        result = {{"hits", hits}, {"more", reply.more}};
    }
    if (!reply.ok && !kind.isEmpty())
        result["error"] = q(reply.error);
    // The question this answers.
    const auto key = nb::keyOfReply(reply);
    int at = -1;
    for (int i = 0; i < waiting_.size() && at < 0; ++i)
        if (waiting_[i].bot == bot && (key ? waiting_[i].key == q(*key) : waiting_[i].kind == kind))
            at = i;
    if (at >= 0 && !kind.isEmpty() && (key || !reply.ok)) {
        const auto p = waiting_.takeAt(at);
        finish(p, result);
    }
    if (changedBook)
        emit changed();
}

// --- registration -----------------------------------------------------------------------------

// The id of the newest chat the nickbot has sent this identity, or empty: what came before a
// registration is not its answer.
static QString newestFromBot(Session &session, const QString &identity, const QString &bot) {
    const auto chats = session.coreMailbox().chatMessages(st(identity), st(bot), 30);
    for (auto it = chats.rbegin(); it != chats.rend(); ++it)
        if (!it->outgoing)
            return q(it->id);
    return {};
}

QString NickClient::registrationProblem() const {
    if (!session_.mailboxOpen())
        return tr("Open a mailbox first");
    if (!enabled())
        return tr("Nicknames are turned off in Settings");
    if (bots().isEmpty())
        return tr("No nickbot is listed");
    return {};
}

QString NickClient::registerNickname(const QString &identity, const QString &text,
                                     const QString &bot) {
    if (!session_.mailboxOpen())
        return tr("Open a mailbox first");
    const auto n = acceptedNick(text);
    if (!n)
        return tr(
            "That is not a valid nickname. A nickname is @, / or # followed by a name of 3 to "
            "32 characters: a letter, then letters, digits, _ or -.");
    bool own = false;
    for (const auto &i : session_.coreVault().identities())
        own = own || (!i.chan && q(i.address) == identity);
    if (!own)
        return tr("Choose one of your identities");
    if (const auto problem = registrationProblem(); !problem.isEmpty())
        return problem;
    const auto list = bots();
    QString resolved = list.first().address;
    if (!bot.isEmpty()) {
        if (botIndex(bot) < 0)
            return tr("That nickbot is not in your list");
        resolved = bot;
    }
    const auto after = newestFromBot(session_, identity, resolved);
    // The client directly, not Session::sendChat: that one is a no-op inside another attempt(), and
    // would leave this looking as if it had worked.
    QString id;
    try {
        id = q(session_.coreClient().sendChat(st(identity), st(resolved), nb::registerRequest(*n),
                                              bmc::now()));
    } catch (const std::exception &e) {
        return Session::errorText(e);
    }
    QJsonObject state{{"bot", resolved},      {"nick", q(n->text())}, {"state", "waiting"},
                      {"error", ""},          {"chat", id},           {"after", after},
                      {"sent", double(now())}};
    setSetting(kRegistrationSetting + identity,
               QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
    emit changed();
    return {};
}

QVariantMap NickClient::registration(const QString &identity) const {
    const auto text = setting(kRegistrationSetting + identity);
    if (text.isEmpty())
        return {{"state", "none"}};
    return QJsonDocument::fromJson(text.toUtf8()).object().toVariantMap();
}

void NickClient::registerWhenAMailboxOpens(const QString &identity, const QString &nick) {
    for (auto &r : toRegister_)
        if (r.first == identity) {
            r.second = nick;
            return;
        }
    toRegister_.push_back({identity, nick});
}

QStringList NickClient::waitingForAMailbox() const {
    QStringList identities;
    for (const auto &r : toRegister_)
        identities << r.first;
    return identities;
}

void NickClient::applyGroupReply(const QString &group, const nb::Reply &reply, const QString &bot) {
    if (group.isEmpty())
        return;
    const auto text = setting(kGroupRegistrationSetting + group);
    if (text.isEmpty())
        return;
    auto state = QJsonDocument::fromJson(text.toUtf8()).object();
    if (state["state"].toString() != "waiting" || state["bot"].toString() != bot)
        return;
    const QString action = state["action"].toString("register");
    if (q(reply.cmd) != action)
        return;
    if (reply.ok) {
        if (action == "unregister") {
            state["state"] = "none";
            state["nick"] = "";
            state["error"] = "";
            clearGroupNameConfirmation(group);
        } else {
            state["state"] = "registered";
            if (!reply.nick.empty())
                state["nick"] = q(reply.nick);
            state["error"] = "";
            confirmGroupName(group, state["nick"].toString(), bot);
        }
    } else {
        state["state"] = "refused";
        state["error"] = q(reply.error);
    }
    setSetting(kGroupRegistrationSetting + group,
               QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
    emit changed();
}

QString NickClient::registerGroupName(const QString &group, const QString &text,
                                      const QString &bot) {
    if (!session_.mailboxOpen())
        return tr("Open a mailbox first");
    const auto n = acceptedGroupName(text);
    if (!n)
        return tr("That is not a valid group name. A group name is + followed by 3 to 32 "
                  "characters: a letter, then letters, digits, _ or -.");
    if (const auto problem = registrationProblem(); !problem.isEmpty())
        return problem;
    const auto list = bots();
    QString resolved = list.first().address;
    if (!bot.isEmpty()) {
        if (botIndex(bot) < 0)
            return tr("That nickbot is not in your list");
        resolved = bot;
    }
    QString id;
    try {
        id = q(session_.coreClient().sendCoordinatorChat(st(group), st(resolved),
                                                         nb::registerRequest(*n), bmc::now()));
    } catch (const std::exception &e) {
        return Session::errorText(e);
    }
    QJsonObject state{{"bot", resolved},      {"nick", q(n->text())}, {"state", "waiting"},
                      {"action", "register"}, {"error", ""},          {"chat", id},
                      {"sent", double(now())}};
    setSetting(kGroupRegistrationSetting + group,
               QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
    emit changed();
    return {};
}

QString NickClient::unregisterGroupName(const QString &group, const QString &text,
                                        const QString &bot) {
    if (!session_.mailboxOpen())
        return tr("Open a mailbox first");
    const auto n = acceptedGroupName(text);
    if (!n)
        return tr("That is not a valid group name. A group name is + followed by 3 to 32 "
                  "characters: a letter, then letters, digits, _ or -.");
    if (const auto problem = registrationProblem(); !problem.isEmpty())
        return problem;
    const auto list = bots();
    QString resolved = list.first().address;
    if (!bot.isEmpty()) {
        if (botIndex(bot) < 0)
            return tr("That nickbot is not in your list");
        resolved = bot;
    }
    QString id;
    try {
        id = q(session_.coreClient().sendCoordinatorChat(st(group), st(resolved),
                                                         nb::unregisterRequest(*n), bmc::now()));
    } catch (const std::exception &e) {
        return Session::errorText(e);
    }
    clearGroupNameConfirmation(group);
    QJsonObject state{{"bot", resolved},        {"nick", q(n->text())}, {"state", "waiting"},
                      {"action", "unregister"}, {"error", ""},          {"chat", id},
                      {"sent", double(now())}};
    setSetting(kGroupRegistrationSetting + group,
               QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
    emit changed();
    return {};
}

QVariantMap NickClient::groupRegistration(const QString &group) const {
    const auto text = setting(kGroupRegistrationSetting + group);
    if (text.isEmpty())
        return {{"state", "none"}};
    return QJsonDocument::fromJson(text.toUtf8()).object().toVariantMap();
}

bool NickClient::isGroupNameConfirmed(const QString &group, const QString &name) const {
    const auto n = acceptedGroupName(name);
    if (!n || group.isEmpty())
        return false;
    const auto saved = setting(kGroupConfirmedSetting + group);
    if (saved.isEmpty())
        return false;
    const auto parts = saved.split('\t');
    if (parts.size() < 2)
        return false;
    return parts[0] == q(n->key()) && botIndex(parts[1]) >= 0;
}

void NickClient::confirmGroupName(const QString &group, const QString &name, const QString &bot) {
    const auto n = acceptedGroupName(name);
    if (!n || group.isEmpty() || bot.isEmpty())
        return;
    setSetting(kGroupConfirmedSetting + group, q(n->key()) + '\t' + bot);
    emit changed();
}

void NickClient::clearGroupNameConfirmation(const QString &group) {
    if (!group.isEmpty())
        setSetting(kGroupConfirmedSetting + group, {});
}

void NickClient::checkGroupRegistrations() {
    if (!session_.mailboxOpen())
        return;
    for (const auto &[name, text] :
         session_.coreMailbox().settings(st(kGroupRegistrationSetting))) {
        auto state = QJsonDocument::fromJson(q(text).toUtf8()).object();
        if (state["state"].toString() != "waiting")
            continue;
        const qint64 sent = qint64(state["sent"].toDouble());
        if (now() - sent > kRegistrationWait) {
            state["state"] = "noanswer";
            setSetting(q(name),
                       QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
            emit changed();
        }
    }
}

void NickClient::checkRegistrations() {
    if (!session_.mailboxOpen())
        return;
    for (const auto &[name, text] : session_.coreMailbox().settings(st(kRegistrationSetting))) {
        auto state = QJsonDocument::fromJson(q(text).toUtf8()).object();
        if (state["state"].toString() != "waiting")
            continue;
        const auto identity = q(name).mid(kRegistrationSetting.size());
        const auto bot = state["bot"].toString();
        const auto after = state["after"].toString();
        const qint64 sent = qint64(state["sent"].toDouble());
        QString verdict;
        // What the nickbot has said since the request, oldest first; the first word on it is the
        // answer.
        const auto chats = session_.coreMailbox().chatMessages(st(identity), st(bot), 30);
        bool past = after.isEmpty();
        for (const auto &m : chats) {
            if (!past) {
                past = q(m.id) == after;
                continue;
            }
            const auto reply = registrationAnswer(m);
            if (!reply)
                continue;
            if (reply->ok) {
                state["state"] = "registered";
                if (!reply->nick.empty())
                    state["nick"] = q(reply->nick);
                state["error"] = "";
                learn(identity, state["nick"].toString(), bot);
            } else {
                state["state"] = "refused";
                state["error"] = q(reply->error);
            }
            verdict = state["state"].toString();
            break;
        }
        // The id was not in the window: everything in it is newer.
        if (verdict.isEmpty() && !past) {
            for (const auto &m : chats) {
                const auto reply = registrationAnswer(m);
                if (!reply)
                    continue;
                state["state"] = reply->ok ? "registered" : "refused";
                state["error"] = reply->ok ? "" : q(reply->error);
                if (reply->ok && !reply->nick.empty())
                    state["nick"] = q(reply->nick);
                if (reply->ok)
                    learn(identity, state["nick"].toString(), bot);
                verdict = state["state"].toString();
                break;
            }
        }
        if (verdict.isEmpty() && now() - sent > kRegistrationWait) {
            state["state"] = "noanswer";
            verdict = "noanswer";
        }
        if (!verdict.isEmpty()) {
            setSetting(q(name),
                       QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)));
            emit changed();
        }
    }
}

// --- checking the book ------------------------------------------------------------------------

int NickClient::checkContacts(QString *problem) {
    return check(
        [this] {
            QStringList addresses;
            for (const auto &c : session_.coreMailbox().contacts())
                addresses << q(c.address);
            return addresses;
        },
        tr("There are no contacts to check"), true, problem);
}

// The chans are left out: a nickname for one is not asked for from here. An address to a message:
// whoever reads the shared chan would see in a message of several that one person holds them all.
int NickClient::checkIdentities(QString *problem) {
    return check(
        [this] {
            QStringList addresses;
            for (const auto &i : session_.coreVault().identities())
                if (!i.chan)
                    addresses << q(i.address);
            return addresses;
        },
        tr("There are no identities to check"), false, problem);
}

// `whom` is called only when a check can be made: it needs the mailbox.
int NickClient::check(const std::function<QStringList()> &whom, const QString &none, bool together,
                      QString *problem) {
    const auto refuse = [&](const QString &why) {
        if (problem)
            *problem = why;
        return 0;
    };
    if (checking())
        return refuse(tr("A check is already under way"));
    if (const auto why = registrationProblem(); !why.isEmpty())
        return refuse(why);
    const auto addresses = whom();
    if (addresses.isEmpty())
        return refuse(none);
    QString resolved;
    if (const auto why = problemWith({}, &resolved); !why.isEmpty())
        return refuse(why);
    std::vector<std::string> asked;
    for (const auto &a : addresses)
        asked.push_back(st(a));
    auto batches = nb::nicknameBatches(asked);
    if (!together) {
        decltype(batches) alone;
        for (const auto &batch : batches)
            for (const auto &a : batch)
                alone.push_back({a});
        batches = std::move(alone);
    }
    int later = 0;
    for (const auto &batch : batches) {
        QStringList list;
        for (const auto &a : batch)
            list << q(a);
        Pending p{resolved,
                  "nickname",
                  q(nb::keyOfNicknameRequest(batch)),
                  q(nb::nicknameRequest(batch)),
                  list,
                  0,
                  0,
                  true};
        ask(std::move(p), later);
        later += kCheckSpacing;
    }
    return int(addresses.size());
}

bool NickClient::checking() const {
    for (const auto *list : {&queue_, &waiting_})
        for (const auto &p : *list)
            if (p.check)
                return true;
    return false;
}

// --- nicknames on the screen ------------------------------------------------------------------

QHash<QString, NickInfo> NickClient::nicknames() const {
    QHash<QString, NickInfo> all;
    if (!session_.mailboxOpen())
        return all;
    QHash<QString, QString> vouched;
    for (const auto &[name, value] : session_.coreMailbox().settings(st(kVouchedBySetting)))
        vouched[q(name).mid(kVouchedBySetting.size())] = q(value);
    const auto list = bots();
    for (const auto &[name, value] :
         session_.coreMailbox().settings(st(updates::kNicknameSetting))) {
        if (value.empty())
            continue;
        NickInfo info;
        info.text = q(value);
        const auto address = q(name).mid(updates::kNicknameSetting.size());
        const auto bot = vouched.value(address);
        for (int i = 0; i < list.size() && !bot.isEmpty(); ++i)
            if (list[i].address == bot) {
                info.color = i;
                info.bot = list[i].label.isEmpty() ? bot : list[i].label;
            }
        all.insert(address, info);
    }
    return all;
}

void NickClient::adopt(const QString &address, const QString &nick, const QString &bot) {
    if (learn(address, nick, bot))
        emit changed();
}

NickInfo NickClient::nicknameOf(const QString &address) const {
    NickInfo info;
    info.text = setting(updates::kNicknameSetting + address);
    if (info.text.isEmpty())
        return info;
    const auto bot = setting(kVouchedBySetting + address);
    const auto list = bots();
    for (int i = 0; i < list.size() && !bot.isEmpty(); ++i)
        if (list[i].address == bot) {
            info.color = i;
            info.bot = list[i].label.isEmpty() ? bot : list[i].label;
        }
    return info;
}

// --- words ------------------------------------------------------------------------------------

QString NickClient::suggestNick(const QString &name) {
    if (name.startsWith("BM-"))
        return {}; // an address is no name
    QString out;
    for (const auto c : name.toLower()) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (plain)
            out += c;
        else if (!out.endsWith('_'))
            out += '_';
    }
    while (!out.isEmpty() && !(out[0] >= 'a' && out[0] <= 'z'))
        out.remove(0, 1);
    out = out.left(nb::kMaxName);
    while (out.endsWith('_') || out.endsWith('-'))
        out.chop(1);
    return out.size() < nb::kMinName ? QString() : "@" + out;
}

QString NickClient::errorText(const QString &code) {
    if (code == "taken")
        return tr("That nickname is taken");
    if (code == "reserved")
        return tr("That nickname is reserved");
    if (code == "syntax")
        return tr("That is not a valid nickname");
    if (code == "rate_limited")
        return tr("Too many changes lately; try again tomorrow");
    if (code == "busy")
        return tr("The nickbot is busy; try again later");
    if (code == "static")
        return tr("That nickname is permanent");
    if (code == "not_chan")
        return tr("A chan's nickname can only be registered from the chan itself");
    if (code == "not_yours")
        return tr("That nickname belongs to another address");
    if (code == "timeout")
        return tr("No answer");
    return tr("The nickbot refused (%1)").arg(code);
}

QString NickClient::withoutTrailer(const QString &text) {
    if (!nb::parseTrailer(st(text)))
        return text;
    auto end = text.size();
    while (end > 0 && text[end - 1].isSpace())
        --end;
    const auto cut = text.lastIndexOf('\n', end - 1);
    return cut < 0 ? QString() : text.left(cut).trimmed();
}

QString NickClient::describe(const QVariantMap &registration) {
    const auto state = registration["state"].toString();
    const auto nick = registration["nick"].toString();
    if (state == "waiting")
        return tr("Asked for %1; waiting for the nickbot").arg(nick);
    if (state == "registered")
        return nick;
    if (state == "refused")
        return tr("%1: %2").arg(nick, errorText(registration["error"].toString()));
    if (state == "noanswer")
        return tr("%1: the nickbot did not answer").arg(nick);
    return tr("No nickname");
}

// --- the session's calls ----------------------------------------------------------------------

void NickClient::tick() {
    if (!session_.mailboxOpen())
        return;
    if (flushRegistrations_) {
        flushRegistrations_ = false;
        const auto pending = toRegister_;
        toRegister_.clear();
        for (const auto &[identity, nick] : pending)
            registerNickname(identity, nick);
    }
    processService();
    expire();
    sendDue();
    checkRegistrations();
    checkGroupRegistrations();
}

void NickClient::mailboxOpened() {
    queue_.clear();
    waiting_.clear();
    setLaneInDelivery();
    // Opening a mailbox happens inside Session::attempt, which refuses a nested one, and sending a
    // chat is one: the registrations asked for before the mailbox existed go on the next tick.
    flushRegistrations_ = !toRegister_.isEmpty();
}

void NickClient::mailboxClosing() {
    queue_.clear();
    waiting_.clear();
}
} // namespace bm
