#include "group_json.h"
#include <algorithm>
#include <array>
#include <bmc/bot_trailer.h>
#include <bmc/group_message.h>
#include <bmc/text.h>
#include <cstring>
#include <utility>

namespace bmc::group {
namespace {
// What `cmd` says, in the order of Cmd.
constexpr std::array<std::string_view, 16> kCommands{
    "chat",   "post", "add",     "remove", "ban", "unban", "leave", "hide",
    "unhide", "asks", "request", "accept", "key", "owner", "state", "order"};
static_assert(kCommands.size() == size_t(Cmd::Order) + 1);

// In bytes: the id of a statement or an order, the id of a message, the token of an invite, the
// SHA-256 of a state's body and its content key.
constexpr size_t kId = 8, kMessageId = 32, kToken = 16, kSha256 = 32, kContentKey = 32;
constexpr size_t kMaxShown = 100; // messages of one `unhide`
constexpr size_t kMaxWords = 500; // code points

// --- reading ------------------------------------------------------------------------------------

// Puts what was read where it goes; false when nothing was read.
template <class T> bool take(std::optional<T> read, T &to) {
    if (!read)
        return false;
    to = std::move(*read);
    return true;
}

std::optional<std::string> readString(const json::Value &value) {
    if (!value.isString())
        return {};
    return value.toString();
}
std::optional<bool> readBool(const json::Value &value) {
    if (!value.isBool())
        return {};
    return value.toBool();
}
std::optional<int64_t> readTime(const json::Value &value) {
    return readNumber(value, 1, kMaxNumber);
}
// The `name` of an order: "" for none.
std::optional<std::string> readNameOrNone(const json::Value &value) {
    if (value.equalsString(""))
        return std::string();
    return readGroupName(value);
}
std::optional<std::string> readDoorOrNone(const json::Value &value) {
    if (value.equalsString(""))
        return std::string();
    return readDoorObject(value);
}
std::optional<std::string> readDoorCheckerOrNone(const json::Value &value) {
    if (!value.isString())
        return {};
    auto code = value.toString();
    if (code.size() > kMaxDoorCheckerBytes)
        return {};
    return code;
}
std::optional<std::vector<std::string>> readAddresses(const json::Value &value) {
    if (!value.isArray())
        return {};
    std::vector<std::string> addresses;
    for (const auto &item : value.items()) {
        auto address = readAddress(item);
        if (!address)
            return {};
        addresses.push_back(std::move(*address));
    }
    return addresses;
}
std::optional<Undo> readUndo(const json::Value &value) {
    Undo undo;
    if (!take(readAddress(value.at("admin")), undo.admin) ||
        !take(readTime(value.at("since")), undo.since) ||
        !take(readAddresses(value.at("except")), undo.except))
        return {};
    return undo;
}

// `id` and `time`: of the statements, of `hide` and `unhide`, and of orders.
bool readIdAndTime(const json::Value &doc, Message &message) {
    return take(readBytes(doc.at("id"), kId), message.id) &&
           take(readTime(doc.at("time")), message.time);
}
// Somebody and their public keys, which have to make the address.
bool readPerson(const json::Value &doc, Message &message) {
    return take(readAddress(doc.at("address")), message.address) &&
           take(readPublicKey(doc.at("signing")), message.keys.signing) &&
           take(readPublicKey(doc.at("encryption")), message.keys.encryption) &&
           keysMake(message.address, message.keys);
}
// What a chat and a post have alike.
bool readWritten(const json::Value &doc, Message &message) {
    return doc.at("format").equalsString("markdown") &&
           take(readTime(doc.at("sent")), message.time) &&
           take(readString(doc.at("body")), message.body);
}
bool readPost(const json::Value &doc, Message &message) {
    return readWritten(doc, message) && take(readString(doc.at("subject")), message.subject) &&
           message.subject.find_first_of("\r\n") == std::string::npos &&
           !(text::isBlank(message.subject) && text::isBlank(message.body));
}
// The ids of messages: 1 to `most` of them.
bool readIds(const json::Value &value, size_t most, std::vector<Bytes> &ids) {
    const auto records = readRecords(value, kMessageId);
    if (!records || records->empty() || records->size() > most * kMessageId)
        return false;
    for (size_t at = 0; at < records->size(); at += kMessageId)
        ids.push_back(bytesOf(ByteView(*records).subspan(at, kMessageId)));
    return true;
}
bool readWords(const json::Value &doc, Message &message) {
    return take(readString(doc.at("words")), message.words) && !text::isBlank(message.words) &&
           codePoints(message.words) <= kMaxWords;
}
// A request or `asks` carries either non-blank `words` (without a door) or a `values` JSON object
// (at most 2000 bytes, with optional `words`).
bool readRequestContent(const json::Value &doc, Message &message) {
    const auto &vals = doc.at("values");
    if (vals.isUndefined())
        return readWords(doc, message);
    if (!vals.isObject())
        return false;
    std::string compact = compactJson(vals);
    if (compact.size() > kMaxDoorValuesBytes)
        return false;
    message.values = std::move(compact);
    if (const auto &w = doc.at("words"); !w.isUndefined()) {
        if (!take(readString(w), message.words) || codePoints(message.words) > kMaxWords)
            return false;
    }
    return true;
}
bool readOptionalNote(const json::Value &doc, Message &message) {
    const auto &n = doc.at("note");
    if (n.isUndefined())
        return true;
    return take(readString(n), message.note) && codePoints(message.note) <= kMaxCheckNote;
}
// Into memory that is wiped when it goes. json::parse keeps a copy that cannot be wiped, as it does
// of a state's keys.
bool readContentKey(const json::Value &value, Secret &to) {
    auto bytes = readBytes(value, kContentKey);
    if (!bytes)
        return false;
    const Wiped<Bytes> key{std::move(*bytes)};
    to = Secret(kContentKey);
    std::memcpy(to.data(), key.value.data(), kContentKey);
    return true;
}

// The members of an order may be left out. Each of these is false when its member is there and is
// not what it should be.
template <class T>
bool asked(const json::Value &value, std::optional<T> &to,
           std::optional<T> (*read)(const json::Value &)) {
    if (value.isUndefined())
        return true;
    to = read(value);
    return to.has_value();
}
bool askedTags(const json::Value &value, std::vector<Tag> &to) { // one or more
    return value.isUndefined() || (take(readTags(value), to) && !to.empty());
}
bool askedTrue(const json::Value &value, bool &to) { // only ever true
    if (value.isUndefined())
        return true;
    to = value.toBool(); // false also for what is no boolean
    return to;
}
bool readOrder(const json::Value &doc, Order &order) {
    const auto &takeOver = doc.at("takeOver");
    const bool whole =
        asked(doc.at("admins"), order.admins, readAddresses) &&
        asked(doc.at("name"), order.name, readNameOrNone) &&
        asked(doc.at("about"), order.about, readString) &&
        asked(doc.at("requests"), order.requests, readBool) &&
        asked(doc.at("history"), order.history, readBool) &&
        asked(doc.at("limits"), order.limits, readLimits) &&
        asked(doc.at("kind"), order.kind, readKind) && askedTags(doc.at("allow"), order.allow) &&
        askedTags(doc.at("refuse"), order.refuse) && asked(doc.at("undo"), order.undo, readUndo) &&
        (takeOver.isUndefined() || take(readBytes(takeOver, kSha256), order.takeOver)) &&
        askedTrue(doc.at("changeKey"), order.changeKey) &&
        askedTrue(doc.at("close"), order.close) &&
        asked(doc.at("door"), order.doorCard, readDoorOrNone) &&
        asked(doc.at("doorChecker"), order.doorChecker, readDoorCheckerOrNone);
    // An order asks for something.
    return whole && (order.admins || order.name || order.about || order.requests || order.history ||
                     order.limits || order.kind || !order.allow.empty() || !order.refuse.empty() ||
                     order.undo || !order.takeOver.empty() || order.changeKey || order.close ||
                     order.doorCard || order.doorChecker);
}

// The members of the message's command.
bool readMembers(const json::Value &doc, Message &message) {
    switch (message.cmd) {
    case Cmd::Chat:
        return readWritten(doc, message) && !text::isBlank(message.body);
    case Cmd::Post:
        return readPost(doc, message);
    case Cmd::Add:
        return readIdAndTime(doc, message) && readPerson(doc, message);
    case Cmd::Remove:
    case Cmd::Ban:
    case Cmd::Unban:
        return readIdAndTime(doc, message) && take(readAddress(doc.at("address")), message.address);
    case Cmd::Leave:
        return readIdAndTime(doc, message);
    case Cmd::Hide:
        return readIdAndTime(doc, message) && readIds(doc.at("messages"), 1, message.messages);
    case Cmd::Unhide:
        return readIdAndTime(doc, message) &&
               readIds(doc.at("messages"), kMaxShown, message.messages);
    case Cmd::Asks:
        return readPerson(doc, message) && readRequestContent(doc, message) &&
               take(readTime(doc.at("until")), message.until) && readOptionalNote(doc, message);
    case Cmd::Request:
        return readRequestContent(doc, message);
    case Cmd::Accept:
        return take(readBytes(doc.at("token"), kToken), message.token);
    case Cmd::Key:
        return take(readBytes(doc.at("state"), kSha256), message.state) &&
               readContentKey(doc.at("key"), message.key);
    case Cmd::Owner:
        return take(readTitle(doc.at("title")), message.title);
    case Cmd::State:
        return take(readBytes(doc.at("object")), message.object) && !message.object.empty();
    case Cmd::Order:
        return readIdAndTime(doc, message) && readOrder(doc, message.order);
    }
    return false;
}

// --- writing ------------------------------------------------------------------------------------

std::string undoJson(const Undo &undo) {
    ObjectWriter object;
    object.text("admin", undo.admin);
    object.number("since", undo.since);
    object.raw("except", textList(undo.except));
    return object.take();
}

// What is asked for, in the order in which docs/groups.md names it.
void writeOrder(ObjectWriter &to, const Order &order) {
    if (order.admins)
        to.raw("admins", textList(*order.admins));
    if (order.name)
        to.text("name", *order.name);
    if (order.about)
        to.text("about", *order.about);
    if (order.requests)
        to.boolean("requests", *order.requests);
    if (order.history)
        to.boolean("history", *order.history);
    if (order.limits)
        to.raw("limits", limitsJson(*order.limits));
    if (order.kind)
        to.text("kind", kindName(*order.kind));
    if (!order.allow.empty())
        to.bytes("allow", tagBytes(order.allow));
    if (!order.refuse.empty())
        to.bytes("refuse", tagBytes(order.refuse));
    if (order.undo)
        to.raw("undo", undoJson(*order.undo));
    if (!order.takeOver.empty())
        to.bytes("takeOver", order.takeOver);
    if (order.changeKey)
        to.boolean("changeKey", true);
    if (order.close)
        to.boolean("close", true);
    if (order.doorCard) {
        if (order.doorCard->empty())
            to.text("door", "");
        else
            to.raw("door", doorJson(*order.doorCard));
    }
    if (order.doorChecker) {
        refuseUnless(order.doorChecker->size() <= kMaxDoorCheckerBytes,
                     "door checker of more than 16,384 bytes");
        to.text("doorChecker", *order.doorChecker);
    }
}

// The members of the message's command, in the order of the table in docs/groups.md.
void writeMembers(ObjectWriter &to, const Message &message) {
    const auto idAndTime = [&] {
        to.bytes("id", message.id);
        to.number("time", message.time);
    };
    const auto person = [&] {
        to.text("address", message.address);
        to.bytes("signing", message.keys.signing);
        to.bytes("encryption", message.keys.encryption);
    };
    switch (message.cmd) {
    case Cmd::Chat:
    case Cmd::Post:
        to.number("sent", message.time);
        to.text("format", "markdown");
        if (message.cmd == Cmd::Post)
            to.text("subject", message.subject);
        to.text("body", message.body);
        break;
    case Cmd::Add:
        idAndTime();
        person();
        break;
    case Cmd::Remove:
    case Cmd::Ban:
    case Cmd::Unban:
        idAndTime();
        to.text("address", message.address);
        break;
    case Cmd::Leave:
        idAndTime();
        break;
    case Cmd::Hide:
    case Cmd::Unhide: {
        idAndTime();
        Bytes ids;
        for (const auto &id : message.messages) {
            // Ids of other lengths could add up to whole ones, which a reader takes.
            refuseUnless(id.size() == kMessageId, "an id of a message has 32 bytes");
            append(ids, id);
        }
        to.bytes("messages", ids);
        break;
    }
    case Cmd::Asks:
        person();
        if (message.values.empty()) {
            to.text("words", message.words);
        } else {
            const auto parsed = json::parse(message.values);
            refuseUnless(parsed && parsed->isObject(), "request values must be a JSON object");
            const std::string canonical = compactJson(*parsed);
            refuseUnless(canonical.size() <= kMaxDoorValuesBytes,
                         "request values exceed 2000 bytes");
            if (!message.words.empty())
                to.text("words", message.words);
            to.raw("values", canonical);
        }
        to.number("until", message.until);
        if (!message.note.empty())
            to.text("note", message.note);
        break;
    case Cmd::Request:
        if (message.values.empty()) {
            to.text("words", message.words);
        } else {
            const auto parsed = json::parse(message.values);
            refuseUnless(parsed && parsed->isObject(), "request values must be a JSON object");
            const std::string canonical = compactJson(*parsed);
            refuseUnless(canonical.size() <= kMaxDoorValuesBytes,
                         "request values exceed 2000 bytes");
            if (!message.words.empty())
                to.text("words", message.words);
            to.raw("values", canonical);
        }
        break;
    case Cmd::Accept:
        to.bytes("token", message.token);
        break;
    case Cmd::Key:
        to.bytes("state", message.state);
        to.bytes("key", ByteView(message.key.data(), message.key.size()));
        break;
    case Cmd::Owner:
        to.text("title", message.title);
        break;
    case Cmd::State:
        to.bytes("object", message.object);
        break;
    case Cmd::Order:
        idAndTime();
        writeOrder(to, message.order);
        break;
    }
}
} // namespace

std::optional<Message> readMessage(std::string_view body) {
    const auto doc = json::parse(body);
    if (!doc || !isDocument(*doc, "group"))
        return {};
    // "" for what is no string, which is no command.
    const auto cmd = std::find(kCommands.begin(), kCommands.end(), doc->at("cmd").toString());
    if (cmd == kCommands.end())
        return {};
    Message message;
    message.cmd = Cmd(cmd - kCommands.begin());
    if (!take(readAddress(doc->at("group")), message.group) || !readMembers(*doc, message))
        return {};
    return message;
}

std::string writeMessage(const Message &message) {
    refuseUnless(size_t(message.cmd) < kCommands.size(), "no such command");
    ObjectWriter object;
    startDocument(object, "group");
    object.text("cmd", kCommands[size_t(message.cmd)]);
    object.text("group", message.group);
    writeMembers(object, message);
    // The text of a `key` message holds the content key: wiped if it goes no further.
    Wiped<std::string> written{object.take()};
    // Nobody sends what others will not take: the writer reads its own work.
    refuseUnless(readMessage(written.value).has_value(), "a reader would refuse this message");
    return std::move(written.value);
}

std::optional<Invite> readInvite(std::string_view body) {
    const auto trailer = splitBotTrailer(body);
    if (!trailer || trailer->id != "group")
        return {};
    const auto doc = json::parse(trailer->json);
    if (!doc || !doc->at("v").equalsNumber(1) || !doc->at("cmd").equalsString("invite"))
        return {};
    Invite invite;
    const auto &name = doc->at("name"); // left out when the group has none
    if (!take(readAddress(doc->at("group")), invite.group) ||
        !take(readTitle(doc->at("title")), invite.title) ||
        !take(readKind(doc->at("kind")), invite.kind) ||
        !take(readBytes(doc->at("token"), kToken), invite.token) ||
        (!name.isUndefined() && !take(readGroupName(name), invite.name)))
        return {};
    return invite;
}

std::string writeInvite(const Invite &invite) {
    ObjectWriter object;
    object.number("v", 1);
    object.text("cmd", "invite");
    object.text("group", invite.group);
    object.text("title", invite.title);
    if (!invite.name.empty())
        object.text("name", invite.name);
    object.text("kind", kindName(invite.kind));
    object.bytes("token", invite.token);
    auto line = "group: " + object.take();
    refuseUnless(readInvite(line).has_value(), "a reader would refuse this invite");
    return line;
}

std::optional<Recover> readRecover(std::string_view body) {
    const auto doc = json::parse(body);
    if (!doc || !isDocument(*doc, "group-recover"))
        return {};
    const auto created = readNumber(doc->at("created"), 0, kMaxNumber);
    const auto rev = readNumber(doc->at("rev"), 0, kMaxNumber);
    // Both name a state; 0 and 0 ask for any.
    if (!created || !rev || (*created == 0) != (*rev == 0))
        return {};
    return Recover{*created, *rev};
}

std::string writeRecover(const Recover &recover) {
    ObjectWriter object;
    startDocument(object, "group-recover");
    object.number("created", recover.created);
    object.number("rev", recover.rev);
    auto written = object.take();
    refuseUnless(readRecover(written).has_value(), "a reader would refuse this recover");
    return written;
}
} // namespace bmc::group
