#include "group_json.h"
#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_title.h>
#include <bmc/nickbot.h>
#include <bmc/text.h>
#include <bmc/wire.h>
#include <cmath>
#include <cstdio>

namespace bmc::group {
namespace {
// The highest a limit may be (docs/groups.md, "Limits").
constexpr Limits kHighest{{1200, 10000, 1000, 16384}, {50, 200, 30, 261000}, 500, 100, 200, 60};
constexpr size_t kTag = 8; // bytes

// A whole number from 0. One above the highest allowed counts as that.
std::optional<int64_t> readLimit(const json::Value &value, int64_t highest) {
    // As a double, for one that is too high for 64 bits is still only too high.
    const double number = value.toDouble(-1);
    if (number < 0 || number != std::floor(number))
        return {};
    return number > double(highest) ? highest : int64_t(number);
}
} // namespace

void refuseUnless(bool ok, const char *what) {
    if (!ok)
        throw Error(Code::Argument, what);
}
size_t codePoints(std::string_view utf8) {
    // Every byte but those that go on with a character.
    return size_t(std::count_if(utf8.begin(), utf8.end(),
                                [](char c) { return (uint8_t(c) & 0xc0) != 0x80; }));
}

std::string truncateCodePoints(std::string_view utf8, size_t maxPoints) {
    size_t pos = 0, count = 0;
    while (pos < utf8.size() && count < maxPoints) {
        const size_t len = text::sequenceLength(utf8.substr(pos));
        pos += len ? len : 1;
        ++count;
    }
    return std::string(utf8.substr(0, pos));
}

std::string compactJson(const json::Value &value) {
    switch (value.type()) {
    case json::Value::Type::Undefined:
    case json::Value::Type::Null:
        return "null";
    case json::Value::Type::Bool:
        return value.toBool() ? "true" : "false";
    case json::Value::Type::Number: {
        const double d = value.toDouble();
        if (!std::isfinite(d))
            return "null";
        const int64_t i = value.toInteger(INT64_MIN);
        if (i != INT64_MIN && double(i) == d)
            return std::to_string(i);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", d);
        return buf;
    }
    case json::Value::Type::String:
        return json::quote(value.toString());
    case json::Value::Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < value.items().size(); ++i) {
            if (i > 0)
                out += ',';
            out += compactJson(value.items()[i]);
        }
        out += ']';
        return out;
    }
    case json::Value::Type::Object: {
        std::string out = "{";
        for (size_t i = 0; i < value.keys().size(); ++i) {
            if (i > 0)
                out += ',';
            out += json::quote(value.keys()[i]);
            out += ':';
            out += compactJson(value.values()[i]);
        }
        out += '}';
        return out;
    }
    }
    return "null";
}

std::string doorJson(std::string_view cardJson) {
    const auto parsed = json::parse(cardJson);
    refuseUnless(parsed && parsed->isObject(), "door card must be a JSON object");
    const std::string canonical = compactJson(*parsed);
    refuseUnless(validDoorCard(canonical), "invalid door card");
    ObjectWriter obj;
    obj.number("v", 1);
    obj.raw("card", canonical);
    return obj.take();
}

std::optional<std::string> readDoorObject(const json::Value &value) {
    if (!value.isObject() || !value.at("v").equalsNumber(1))
        return {};
    const auto &cardVal = value.at("card");
    if (!cardVal.isObject())
        return {};
    std::string cardJson = compactJson(cardVal);
    if (!validDoorCard(cardJson))
        return {};
    return cardJson;
}

ObjectWriter::~ObjectWriter() {
    sodium_memzero(out_.data(), out_.size());
}

void ObjectWriter::add(std::string_view more) {
    // The buffer grows by hand, so that the old one is wiped and not only given back.
    if (out_.size() + more.size() > out_.capacity()) {
        std::string larger;
        larger.reserve(2 * (out_.size() + more.size()));
        larger.append(out_);
        sodium_memzero(out_.data(), out_.size());
        out_.swap(larger);
    }
    out_.append(more);
}

void ObjectWriter::member(std::string_view name) {
    if (out_.size() > 1)
        add(",");
    add(json::quote(name));
    add(":");
}

void ObjectWriter::text(std::string_view name, std::string_view value) {
    member(name);
    add(json::quote(value));
}
void ObjectWriter::number(std::string_view name, int64_t value) {
    member(name);
    add(std::to_string(value));
}
void ObjectWriter::boolean(std::string_view name, bool value) {
    member(name);
    add(value ? "true" : "false");
}
void ObjectWriter::bytes(std::string_view name, ByteView value) {
    const Wiped<std::string> text{base64(value)}; // it may be the chan's key
    member(name);
    add("\"");
    add(text.value); // base64 needs no escapes
    add("\"");
}
void ObjectWriter::raw(std::string_view name, std::string_view json) {
    member(name);
    add(json);
}
std::string ObjectWriter::take() {
    add("}");
    return std::move(out_);
}

std::string textList(const std::vector<std::string> &texts) {
    std::string list = "[";
    for (const auto &text : texts) {
        if (list.size() > 1)
            list += ',';
        list += json::quote(text);
    }
    return list + "]";
}

std::string limitsJson(const Limits &limits) {
    const auto part = [](const Limits::Part &p) {
        ObjectWriter object;
        object.number("hour", p.hour);
        object.number("day", p.day);
        object.number("first", p.first);
        object.number("bytes", p.bytes);
        return object.take();
    };
    ObjectWriter admin;
    admin.number("add", limits.add);
    admin.number("removePercent", limits.removePercent);
    admin.number("removeMin", limits.removeMin);
    ObjectWriter object;
    object.raw("chat", part(limits.chat));
    object.raw("post", part(limits.post));
    object.raw("admin", admin.take());
    object.number("keyChanges", limits.keyChanges);
    return object.take();
}

Bytes tagBytes(const std::vector<Tag> &tags) {
    Bytes records;
    for (const auto tag : tags)
        putBE(records, tag, int(kTag));
    return records;
}

const char *kindName(Kind kind) {
    return kind == Kind::Public ? "public" : "private";
}

void startDocument(ObjectWriter &document, std::string_view type) {
    document.text("app", "ynotbit");
    document.text("type", type);
    document.number("version", 1);
}

std::optional<int64_t> readNumber(const json::Value &value, int64_t min, int64_t max) {
    // min - 1 stands for anything that is no whole number.
    const auto number = value.toInteger(min - 1);
    if (number < min || number > max)
        return {};
    return number;
}

std::optional<Bytes> readBytes(const json::Value &value) {
    if (!value.isString())
        return {};
    const Wiped<std::string> text{value.toString()}; // it may be the chan's key
    return unbase64(text.value);
}
std::optional<Bytes> readBytes(const json::Value &value, size_t length) {
    auto bytes = readBytes(value);
    if (!bytes || bytes->size() != length)
        return {};
    return bytes;
}
std::optional<Bytes> readRecords(const json::Value &value, size_t size) {
    auto bytes = readBytes(value);
    if (!bytes || bytes->size() % size)
        return {};
    return bytes;
}

std::optional<std::string> readAddress(const json::Value &value) {
    auto address = value.toString(); // "" for what is no string, which is no address
    if (!Wire::validAddress(address))
        return {};
    return address;
}
std::optional<Bytes> readPublicKey(const json::Value &value) {
    auto key = readBytes(value);
    if (!key || !isPublicKey(*key))
        return {};
    return key;
}
std::optional<std::string> readTitle(const json::Value &value) {
    auto title = value.toString(); // "" for what is no string, which is no title
    if (titleFault(title) != TitleFault::None)
        return {};
    return title;
}
std::optional<std::string> readGroupName(const json::Value &value) {
    const auto nick = nickbot::parseNick(value.toString());
    if (!nick || nick->sigil != nickbot::Sigil::Group)
        return {};
    return nick->text();
}

std::optional<Limits> readLimits(const json::Value &value) {
    bool whole = true;
    const auto read = [&whole](const json::Value &number, int64_t highest) {
        const auto limit = readLimit(number, highest);
        whole = whole && limit.has_value();
        return limit.value_or(0);
    };
    const auto part = [&read](const json::Value &object, const Limits::Part &highest) {
        return Limits::Part{
            read(object.at("hour"), highest.hour), read(object.at("day"), highest.day),
            read(object.at("first"), highest.first), read(object.at("bytes"), highest.bytes)};
    };
    const auto &admin = value.at("admin");
    Limits limits;
    limits.chat = part(value.at("chat"), kHighest.chat);
    limits.post = part(value.at("post"), kHighest.post);
    limits.add = read(admin.at("add"), kHighest.add);
    limits.removePercent = read(admin.at("removePercent"), kHighest.removePercent);
    limits.removeMin = read(admin.at("removeMin"), kHighest.removeMin);
    limits.keyChanges = read(value.at("keyChanges"), kHighest.keyChanges);
    if (!whole)
        return {};
    return limits;
}

std::optional<std::vector<Tag>> readTags(const json::Value &value) {
    const auto records = readRecords(value, kTag);
    if (!records)
        return {};
    std::vector<Tag> tags;
    for (size_t at = 0; at < records->size(); at += kTag)
        tags.push_back(getBE(ByteView(*records).subspan(at, kTag)));
    return tags;
}
std::optional<Kind> readKind(const json::Value &value) {
    for (const auto kind : {Kind::Private, Kind::Public})
        if (value.equalsString(kindName(kind)))
            return kind;
    return {};
}
bool isDocument(const json::Value &document, std::string_view type) {
    return document.at("app").equalsString("ynotbit") && document.at("type").equalsString(type) &&
           document.at("version").equalsNumber(1);
}
} // namespace bmc::group
