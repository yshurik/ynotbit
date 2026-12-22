// The messages of a group, the invite and the group-recover, written and read (docs/groups.md,
// "Messages"), against the test vectors.
#include "group_vectors.h"
#include <bmc/bytes.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/json.h>
#include <bmc/test.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace bmc::group;
using bmc::base64;
using bmc::Bytes;
using bmc::unhex;
using bmc::test::groupPerson;
using bmc::test::groupVectors;
using bmc::test::replaced;
namespace json = bmc::json;

namespace {
constexpr std::string_view kGroup = "BM-2cV3e28G8jQqSwXmtFzSetGNxzBZBCXR2E"; // of the vectors
constexpr int64_t kTime = 1797552000250;                                     // of their messages
// The limits of a new group, as a document has them.
constexpr std::string_view kLimits = R"({"chat":{"hour":120,"day":1000,"first":100,"bytes":4096},)"
                                     R"("post":{"hour":5,"day":20,"first":3,"bytes":261000},)"
                                     R"("admin":{"add":50,"removePercent":10,"removeMin":20},)"
                                     R"("keyChanges":6})";

// The texts of a good list of the vectors: "messages", "invites" or "recovers".
std::vector<std::string> goodTexts(const char *list) {
    std::vector<std::string> texts;
    for (const auto &text : groupVectors().at("messages").at(list).items())
        texts.push_back(text.toString());
    CHECK(!texts.empty());
    return texts;
}
// The last line of a text: all that writeInvite() gives of a letter with words above it.
std::string lastLine(const std::string &text) {
    return text.substr(text.rfind('\n') + 1); // all of it when there is no line break
}

// A text read and written again; nullopt when the reader refuses it.
std::optional<std::string> againMessage(std::string_view body) {
    const auto read = readMessage(body);
    return read ? std::optional(writeMessage(*read)) : std::nullopt;
}
std::optional<std::string> againInvite(std::string_view body) {
    const auto read = readInvite(body);
    return read ? std::optional(writeInvite(*read)) : std::nullopt;
}
std::optional<std::string> againRecover(std::string_view body) {
    const auto read = readRecover(body);
    return read ? std::optional(writeRecover(*read)) : std::nullopt;
}
struct Reader {
    const char *list; // of the vectors
    std::optional<std::string> (*again)(std::string_view);
};
constexpr Reader kMessages{"messages", againMessage}, kInvites{"invites", againInvite},
    kRecovers{"recovers", againRecover};
constexpr Reader kReaders[] = {kMessages, kInvites, kRecovers};

void taken(const Reader &reader, const std::string &text) {
    if (!reader.again(text))
        bmc::test::fail(__FILE__, __LINE__, "refused: " + text);
}
void refused(const Reader &reader, const std::string &text) {
    if (reader.again(text))
        bmc::test::fail(__FILE__, __LINE__, "taken: " + text);
}
// `text` with this value for the member `name`. What stood there is left under a name that nobody
// knows.
std::string with(const std::string &text, const std::string &name, const std::string &value) {
    const auto member = "\"" + name + "\":";
    return replaced(text, member, member + value + ",\"was\":");
}
std::string undoJson(const std::string &admin, const std::string &since,
                     const std::string &except) {
    return "{\"admin\":\"" + admin + "\",\"since\":" + since + ",\"except\":" + except + "}";
}

// A message of the vectors, by its row.
Message vectorMessage(size_t row) {
    auto read = readMessage(goodTexts("messages").at(row));
    CHECK(read.has_value());
    return std::move(*read);
}
// Whether a writer says that it was asked for something that no reader takes.
bool refusedToWrite(const std::function<void()> &write) {
    try {
        write();
    } catch (const bmc::Error &error) {
        return error.code() == bmc::Code::Argument;
    }
    return false;
}
} // namespace

TEST(group_message_round) {
    for (const auto &reader : kReaders)
        for (const auto &text : goodTexts(reader.list))
            CHECK_EQ(reader.again(text).value_or("refused"), lastLine(text));
}

TEST(group_message_parts) {
    const auto texts = goodTexts("messages");
    const auto ben = groupPerson("ben");
    const auto dave = groupPerson("dave");

    const auto chat = readMessage(texts.at(0));
    CHECK(chat && chat->cmd == Cmd::Chat);
    CHECK_EQ(chat->group, kGroup);
    CHECK_EQ(chat->time, kTime);
    CHECK_EQ(chat->body, std::string("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, *all*\n"
                                     "\"\xE2\x80\x9C\xE2\x80\x9D\" \\ \t."));

    const auto add = readMessage(texts.at(2));
    CHECK(add && add->cmd == Cmd::Add);
    CHECK_EQ(add->id, Bytes({0, 1, 2, 3, 4, 5, 6, 7}));
    CHECK_EQ(add->time, kTime);
    CHECK_EQ(add->address, dave.address);
    CHECK(add->keys == publicKeys(dave));

    const auto asks = readMessage(texts.at(9));
    CHECK(asks && asks->cmd == Cmd::Asks);
    CHECK_EQ(asks->address, dave.address);
    CHECK(asks->keys == publicKeys(dave));
    CHECK_EQ(asks->words, std::string("I write a client.\nMay I join?"));
    CHECK_EQ(asks->until, int64_t(1798156800));

    const auto order = readMessage(texts.at(16));
    CHECK(order && order->cmd == Cmd::Order);
    CHECK_EQ(order->id, Bytes({0, 1, 2, 3, 4, 5, 6, 7}));
    CHECK_EQ(order->time, kTime);
    const Order &asked = order->order;
    CHECK(asked.admins == std::vector<std::string>{ben.address});
    CHECK(asked.name == std::string("+friends"));
    CHECK(asked.about == std::string(""));
    CHECK(asked.requests == false);
    CHECK(asked.history == true);
    CHECK(asked.limits == Limits{});
    CHECK(asked.kind == Kind::Public);
    CHECK(asked.allow == std::vector<Tag>(2, 0));
    CHECK(asked.refuse == std::vector<Tag>{0x0001020304050607});
    CHECK(asked.undo.has_value());
    CHECK_EQ(asked.undo->admin, ben.address);
    CHECK_EQ(asked.undo->since, int64_t(1797552000));
    CHECK(asked.undo->except == std::vector<std::string>{dave.address});
    CHECK_EQ(asked.takeOver,
             unhex("4ba69735ca53765ed6a709edb56c6ea236b7193a3b29a6b390c346f0f4340e4e"));
    CHECK(asked.changeKey && asked.close);
}

TEST(group_message_refused) {
    for (const auto &reader : kReaders) {
        const auto &rows = groupVectors().at("badMessages").at(reader.list).items();
        CHECK(!rows.empty());
        for (const auto &row : rows)
            if (reader.again(row.at("text").toString()))
                bmc::test::fail(__FILE__, __LINE__, "taken: " + row.at("why").toString());
    }
}

// A member that nobody knows changes nothing.
TEST(group_message_later) {
    for (const auto &reader : kReaders)
        for (const auto &text : goodTexts(reader.list)) {
            auto more = text;
            more.insert(more.find('{') + 1, "\"later\":{\"a\":[null]},");
            CHECK_EQ(reader.again(more).value_or("refused"), lastLine(text));
        }
}

TEST(group_message_any_order) {
    const auto read = readMessage(
        "{\"cmd\":\"leave\",\"group\":\"BM-2cV3e28G8jQqSwXmtFzSetGNxzBZBCXR2E\",\"time\":"
        "1797552000250,\"id\":\"AAECAwQFBgc=\",\"version\":1,\"type\":\"group\",\"app\":"
        "\"ynotbit\"}");
    CHECK(read && read->cmd == Cmd::Leave);
    CHECK_EQ(read->group, kGroup);
    CHECK_EQ(read->time, kTime);
    CHECK_EQ(read->id, Bytes({0, 1, 2, 3, 4, 5, 6, 7}));
}

// A limit above the highest counts as the highest.
TEST(group_message_limits_capped) {
    const auto read = readMessage(replaced(goodTexts("messages").at(16), "\"chat\":{\"hour\":120",
                                           "\"chat\":{\"hour\":5000"));
    CHECK(read && read->order.limits);
    CHECK_EQ(read->order.limits->chat.hour, int64_t(1200));
}

// "If a member you do know is missing or is not what this document says, do not believe the
// document at all": every member of every good one in turn.
TEST(group_message_missing) {
    const std::set<std::string> common{"app", "type", "version", "cmd", "group", "id", "time"};
    for (const auto &reader : kReaders)
        for (const auto &text : goodTexts(reader.list)) {
            const auto doc = json::parse(std::string_view(text).substr(text.find('{')));
            CHECK(doc.has_value());
            const bool order = doc->at("cmd").equalsString("order");
            for (const auto &name : doc->keys()) {
                refused(reader, with(text, name, "null"));
                // An invite may leave out the name, and an order any of what it asks.
                if ((order && !common.count(name)) || name == "name")
                    continue;
                refused(reader, replaced(text, "\"" + name + "\":", "\"not " + name + "\":"));
            }
        }
}

// Edges of the checks that no vector stands on.
TEST(group_message_edges) {
    const auto texts = goodTexts("messages");
    const auto &chat = texts.at(0), &post = texts.at(1), &remove = texts.at(3), &hide = texts.at(7),
               &unhide = texts.at(8), &asks = texts.at(9), &request = texts.at(10),
               &accept = texts.at(11), &key = texts.at(12), &order = texts.at(16);
    const auto bytesJson = [](size_t size) { return json::quote(base64(Bytes(size, 1))); };

    refused(kMessages, with(chat, "app", "\"other\""));
    taken(kMessages, with(chat, "sent", "9007199254740991"));
    refused(kMessages, with(chat, "sent", "9007199254740992"));
    refused(kMessages, with(post, "subject", "\"a\\rb\""));
    taken(kMessages, with(post, "subject", "\"\""));
    taken(kMessages, with(post, "body", "\"\""));
    refused(kMessages, with(remove, "address", "\"BM-friends\""));
    refused(kMessages, with(hide, "messages", "\"\""));
    refused(kMessages, with(hide, "messages", bytesJson(31)));
    taken(kMessages, with(unhide, "messages", bytesJson(100 * 32)));
    refused(kMessages, with(asks, "until", "0"));
    std::string words; // 500 characters of two bytes each
    for (int i = 0; i < 500; ++i)
        words += "\xD0\xB6";
    taken(kMessages, with(request, "words", json::quote(words)));
    refused(kMessages, with(accept, "token", bytesJson(17)));
    refused(kMessages, with(key, "state", bytesJson(31)));

    // What stands in the members of an order.
    const auto ben = groupPerson("ben").address;
    refused(kMessages, with(order, "admins", "{}"));
    refused(kMessages, with(order, "admins", "[\"BM-friends\"]"));
    refused(kMessages, with(order, "name", "\"@friends\""));
    refused(kMessages, with(order, "limits", "{}"));
    refused(kMessages, with(order, "allow", bytesJson(9)));
    refused(kMessages, with(order, "refuse", "\"\""));
    refused(kMessages, with(order, "takeOver", bytesJson(31)));
    refused(kMessages, with(order, "changeKey", "false"));
    taken(kMessages, with(order, "undo", undoJson(ben, "1", "[]")));
    refused(kMessages, with(order, "undo", undoJson("BM-friends", "1", "[]")));
    refused(kMessages, with(order, "undo", undoJson(ben, "0", "[]")));
    refused(kMessages, with(order, "undo", undoJson(ben, "1", "{}")));
    refused(kMessages, with(order, "undo", undoJson(ben, "1", "[\"BM-friends\"]")));

    refused(kInvites, with(goodTexts("invites").at(0), "name", "\"\""));

    const auto recover = goodTexts("recovers").at(1); // it names a state
    refused(kRecovers, with(recover, "app", "\"other\""));
    refused(kRecovers, with(recover, "created", "0")); // a rev without a state
    refused(kRecovers, with(recover, "created", "-1"));
    refused(kRecovers, with(recover, "rev", "-1"));
    taken(kRecovers, with(recover, "created", "9007199254740991"));
    refused(kRecovers, with(recover, "created", "9007199254740992"));
    taken(kRecovers, with(recover, "rev", "9007199254740991"));
    refused(kRecovers, with(recover, "rev", "9007199254740992"));
}

// An order asks for at least one thing, and each of them will do on its own.
TEST(group_message_order_members) {
    const auto one = goodTexts("messages").at(15); // it asks for a new chan key, and nothing else
    const auto eight = json::quote(base64(Bytes(8, 1)));
    const std::string members[] = {"\"admins\":[]",
                                   "\"name\":\"\"",
                                   "\"name\":\"+friends\"",
                                   "\"about\":\"\"",
                                   "\"requests\":true",
                                   "\"history\":false",
                                   "\"limits\":" + std::string(kLimits),
                                   "\"kind\":\"private\"",
                                   "\"allow\":" + eight,
                                   "\"refuse\":" + eight,
                                   "\"undo\":" + undoJson(groupPerson("ben").address, "1", "[]"),
                                   "\"takeOver\":" + json::quote(base64(Bytes(32, 1))),
                                   "\"close\":true"};
    for (const auto &member : members) {
        const auto order = replaced(one, "\"changeKey\":true", member);
        CHECK_EQ(againMessage(order).value_or("refused"), order);
    }
}

TEST(group_message_wrong) {
    auto chat = vectorMessage(0);
    chat.body = " \n";
    CHECK(refusedToWrite([&] { writeMessage(chat); }));
    auto add = vectorMessage(2);
    add.keys = publicKeys(groupPerson("ben")); // not dave's
    CHECK(refusedToWrite([&] { writeMessage(add); }));
    auto order = vectorMessage(15);
    order.order.changeKey = false; // an order for nothing
    CHECK(refusedToWrite([&] { writeMessage(order); }));
    auto accept = vectorMessage(11);
    accept.token.pop_back(); // 15 bytes
    CHECK(refusedToWrite([&] { writeMessage(accept); }));
    // A reader would take these for two ids of 32 bytes.
    auto unhide = vectorMessage(8);
    unhide.messages = {Bytes(31, 1), Bytes(33, 2)};
    CHECK(refusedToWrite([&] { writeMessage(unhide); }));
    // Nothing set: every command lacks something.
    for (int cmd = 0; cmd <= int(Cmd::Order); ++cmd) {
        Message empty;
        empty.cmd = Cmd(cmd);
        empty.group = kGroup;
        CHECK(refusedToWrite([&] { writeMessage(empty); }));
    }
    auto unknown = vectorMessage(6);
    unknown.cmd = Cmd(int(Cmd::Order) + 1);
    CHECK(refusedToWrite([&] { writeMessage(unknown); }));

    auto invite = readInvite(goodTexts("invites").at(0));
    CHECK(invite.has_value());
    invite->token.pop_back();
    CHECK(refusedToWrite([&] { writeInvite(*invite); }));
    CHECK(refusedToWrite([] { writeRecover({1797552000, 0}); }));
}

TEST(group_message_damaged) {
    std::mt19937 random(1);
    for (const auto &reader : kReaders)
        for (const auto &text : goodTexts(reader.list)) {
            for (size_t size = 0; size < text.size(); ++size) {
                const auto cut = std::string_view(text).substr(0, size);
                CHECK(!readMessage(cut) && !readInvite(cut) && !readRecover(cut));
            }
            for (int i = 0; i < 200; ++i) {
                auto changed = text;
                const size_t at = random() % changed.size();
                changed[at] = char(uint8_t(changed[at]) + 1 + random() % 255);
                // Whatever it says, it throws nothing.
                readMessage(changed);
                readInvite(changed);
                readRecover(changed);
            }
        }
}
