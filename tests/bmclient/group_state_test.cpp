// The state of a group, written and read (docs/groups.md, "The state"), against the test vectors.
#include "group_vectors.h"
#include <algorithm>
#include <array>
#include <bmc/bytes.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/group_state.h>
#include <bmc/hash.h>
#include <bmc/identity.h>
#include <bmc/test.h>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>
extern "C" {
#include "config.h"
#include "ntb-address.h"
}

using namespace bmc::group;
using bmc::base64;
using bmc::Bytes;
using bmc::ByteView;
using bmc::hex;
using bmc::unhex;
using bmc::test::groupPerson;
using bmc::test::groupVectors;
using bmc::test::replaced;
namespace json = bmc::json;

namespace {
constexpr int64_t kCreated = 1797552000; // of the states of the vectors

// The coordinator of the states of the vectors: that of alice's group "Friends".
const bmc::Identity &friends() {
    static const bmc::Identity made = coordinatorOf(groupPerson("alice"), "Friends");
    return made;
}
// The private encryption key of somebody, which is what an opener takes.
ByteView keyOf(const bmc::Identity &who) {
    return {who.keys.data() + 32, 32};
}
std::optional<State> readWith(std::string_view body, const bmc::Identity &who) {
    return readState(body, friends().address, {keyOf(who), {}});
}
// Bytes that a vector has in base64; none where there is nothing.
Bytes fromBase64(const json::Value &value) {
    const auto bytes = bmc::unbase64(value.toString());
    CHECK(bytes.has_value());
    return *bytes;
}
std::string hexOf(const bmc::Secret &secret) {
    return hex(ByteView(secret.data(), secret.size()));
}
// The seal of a vector: its numbers in place of random ones.
Seal sealOf(const json::Value &drawn) {
    Seal seal;
    const auto contentKey = unhex(drawn.at("contentKey").toString());
    const auto ephemeral = unhex(drawn.at("ephemeral").toString());
    CHECK_EQ(contentKey.size(), size_t(32));
    CHECK_EQ(ephemeral.size(), size_t(32));
    std::memcpy(seal.contentKey.data(), contentKey.data(), 32);
    std::memcpy(seal.ephemeral.data(), ephemeral.data(), 32);
    seal.nonce = unhex(drawn.at("nonce").toString());
    return seal;
}
OwnerRecord recordOf(const json::Value &record) {
    return {record.at("address").toString(),
            {fromBase64(record.at("signing")), fromBase64(record.at("encryption"))},
            fromBase64(record.at("signature"))};
}
// The limits of a vector; those of a new group where it has none.
Limits limitsOf(const json::Value &value) {
    if (value.isUndefined())
        return {};
    const auto part = [](const json::Value &p) {
        return Limits::Part{p.at("hour").toInteger(), p.at("day").toInteger(),
                            p.at("first").toInteger(), p.at("bytes").toInteger()};
    };
    const auto &admin = value.at("admin");
    return {part(value.at("chat")),
            part(value.at("post")),
            admin.at("add").toInteger(),
            admin.at("removePercent").toInteger(),
            admin.at("removeMin").toInteger(),
            value.at("keyChanges").toInteger()};
}
std::vector<Tag> tagsOf(const json::Value &tags) {
    std::vector<Tag> made;
    for (const auto &tag : tags.items())
        made.push_back(bmc::getBE(unhex(tag.toString())));
    return made;
}

// A state from what a vector has of it opened. A public state does not tell the keys of its
// members, so those of the people of the vectors are put in.
State stateOf(const json::Value &opened) {
    State state;
    state.created = opened.at("created").toInteger();
    state.rev = opened.at("rev").toInteger();
    state.number = opened.at("number").toInteger();
    state.closed = opened.at("closed").toBool();
    state.requests = opened.at("requests").toBool();
    state.name = opened.at("name").toString();
    state.title = opened.at("title").toString();
    state.about = opened.at("about").toString();
    if (const auto &gap = opened.at("restored"); !gap.isUndefined())
        state.restored = Restored{gap.at("rev").toInteger(), fromBase64(gap.at("sha256")),
                                  gap.at("next").toInteger()};
    state.owner = recordOf(opened.at("owner"));
    List &list = state.list;
    list.kind = opened.at("kind").toString() == "public" ? Kind::Public : Kind::Private;
    list.history = opened.at("history").toBool();
    list.owner = state.owner.address;
    for (const auto &admin : opened.at("admins").items())
        list.admins.push_back(admin.toString());
    for (const auto &row : opened.at("members").items())
        list.members[row.at("address").toString()] = {int(row.at("day").toInteger()),
                                                      row.at("by").toString(),
                                                      fromBase64(row.at("encryption"))};
    const auto &people = groupVectors().at("people");
    if (list.kind == Kind::Public)
        for (const auto &name : people.keys()) {
            const auto member = list.members.find(people.at(name).at("address").toString());
            if (member != list.members.end())
                member->second.key = fromBase64(people.at(name).at("encryptionKey"));
        }
    list.banned.emplace();
    for (const auto &row : opened.at("banned").items())
        (*list.banned)[row.at("address").toString()] = row.at("by").toString();
    list.limits = limitsOf(opened.at("limits"));
    list.applied = tagsOf(opened.at("applied"));
    list.held = tagsOf(opened.at("held"));
    if (const auto &chan = opened.at("chan"); !chan.isUndefined()) {
        auto &keys = state.chan.emplace();
        const auto key = fromBase64(chan.at("key"));
        CHECK_EQ(key.size(), size_t(32));
        std::memcpy(keys.key.data(), key.data(), 32);
        keys.signing = fromBase64(chan.at("signing"));
    }
    state.server = fromBase64(opened.at("server"));
    return state;
}

// Every part of a state against what a vector says a reader sees. What is missing there is empty
// here.
void sameState(const State &state, const json::Value &expected) {
    CHECK_EQ(state.created, expected.at("created").toInteger());
    CHECK_EQ(state.rev, expected.at("rev").toInteger());
    CHECK_EQ(state.number, expected.at("number").toInteger());
    CHECK_EQ(std::string(state.list.kind == Kind::Public ? "public" : "private"),
             expected.at("kind").toString());
    CHECK_EQ(state.closed, expected.at("closed").toBool());
    CHECK_EQ(state.requests, expected.at("requests").toBool());
    CHECK_EQ(state.name, expected.at("name").toString());
    CHECK_EQ(state.title, expected.at("title").toString());
    CHECK_EQ(state.about, expected.at("about").toString());
    CHECK_EQ(state.opened, expected.at("opened").toBool());
    const auto &gap = expected.at("restored");
    CHECK_EQ(state.restored.has_value(), !gap.isUndefined());
    if (state.restored) {
        CHECK_EQ(state.restored->rev, gap.at("rev").toInteger());
        CHECK_EQ(base64(state.restored->sha256), gap.at("sha256").toString());
        CHECK_EQ(state.restored->next, gap.at("next").toInteger());
    }
    const auto &owner = expected.at("owner");
    CHECK_EQ(state.owner.address, owner.at("address").toString());
    CHECK_EQ(base64(state.owner.keys.signing), owner.at("signing").toString());
    CHECK_EQ(base64(state.owner.keys.encryption), owner.at("encryption").toString());
    CHECK_EQ(base64(state.owner.signature), owner.at("signature").toString());

    const List &list = state.list;
    CHECK_EQ(list.owner, owner.at("address").toString());
    CHECK_EQ(list.history, expected.at("history").toBool());
    std::vector<std::string> admins;
    for (const auto &admin : expected.at("admins").items())
        admins.push_back(admin.toString());
    CHECK(list.admins == admins);
    CHECK(list.limits == limitsOf(expected.at("limits")));
    CHECK(list.applied == tagsOf(expected.at("applied")));
    CHECK(list.held == tagsOf(expected.at("held")));
    const auto &members = expected.at("members").items();
    CHECK_EQ(list.members.size(), members.size());
    for (const auto &row : members) {
        const auto member = list.members.find(row.at("address").toString());
        CHECK(member != list.members.end());
        CHECK_EQ(member->second.day, int(row.at("day").toInteger()));
        CHECK_EQ(member->second.by, row.at("by").toString());
        CHECK_EQ(base64(member->second.key), row.at("encryption").toString());
    }
    const auto &banned = expected.at("banned");
    CHECK_EQ(list.banned.has_value(), !banned.isUndefined());
    if (list.banned) {
        CHECK_EQ(list.banned->size(), banned.items().size());
        for (const auto &row : banned.items()) {
            const auto ban = list.banned->find(row.at("address").toString());
            CHECK(ban != list.banned->end());
            CHECK_EQ(ban->second, row.at("by").toString());
        }
    }
    const auto &chan = expected.at("chan");
    CHECK_EQ(state.chan.has_value(), !chan.isUndefined());
    if (state.chan) {
        CHECK_EQ(base64(ByteView(state.chan->key.data(), state.chan->key.size())),
                 chan.at("key").toString());
        CHECK_EQ(base64(state.chan->signing), chan.at("signing").toString());
    }
    CHECK_EQ(base64(state.server), expected.at("server").toString());
}

// An address in numbers: a hash counted from `n`, so that the order of the hashes is not that of
// the text.
std::string countedAddress(uint32_t n) {
    Bytes seed;
    bmc::putBE(seed, n, 4);
    const auto digest = bmc::hash(bmc::Digest::Sha256, seed);
    ntb_address address{4, 1, {}};
    std::memcpy(address.ripe, digest.data(), 20);
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&address, text);
    return text;
}
// An address of this version whose hash is one byte, over and over.
std::string plainAddress(uint8_t version, uint8_t byte) {
    ntb_address address{version, 1, {}};
    std::memset(address.ripe, byte, 20);
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&address, text);
    return text;
}
// Where the lists put an address: by the 20 bytes of the hash, then by the version.
std::array<uint8_t, 21> orderOf(const std::string &address) {
    ntb_address decoded{};
    CHECK(ntb_address_decode(&decoded, address.c_str()));
    std::array<uint8_t, 21> order;
    std::memcpy(order.data(), decoded.ripe, 20);
    order[20] = decoded.version;
    return order;
}
void sortByHash(std::vector<std::string> &addresses) {
    std::sort(addresses.begin(), addresses.end(),
              [](const auto &a, const auto &b) { return orderOf(a) < orderOf(b); });
}

// The smallest state of a kind: alice's group "Friends" with nobody but alice in it.
State smallState(Kind kind) {
    const auto alice = groupPerson("alice");
    const auto keys = publicKeys(alice);
    State state;
    state.created = kCreated;
    state.rev = 17;
    state.number = 8;
    state.name = "+friends";
    state.title = "Friends";
    state.owner = signOwner(alice, friends().address, state.created);
    state.list.kind = kind;
    state.list.owner = alice.address;
    state.list.members[alice.address] = {20000, alice.address, keys.encryption};
    state.list.banned.emplace();
    if (kind == Kind::Private) {
        auto &chan = state.chan.emplace();
        std::memcpy(chan.key.data(), alice.keys.data() + 32, 32);
        chan.signing = keys.signing;
    }
    return state;
}

// The largest state there can be of a kind: as much of everything as a writer keeps to.
State fullState(Kind kind) {
    constexpr int64_t kMax = (int64_t(1) << 53) - 1;
    const bool isPublic = kind == Kind::Public;
    auto state = smallState(kind);
    state.rev = kMax;
    state.number = kMax;
    state.requests = true;
    state.name = "+f" + std::string(31, 'a');
    state.title = "F"; // 64 code points, most of them of four bytes
    for (int i = 0; i < 63; ++i)
        state.title += "\xF0\x9F\x98\x80";
    for (int i = 0; i < 500; ++i)
        state.about += "\xF0\x9F\x98\x80";
    state.restored = Restored{kMax - 2, Bytes(32, 7), kMax - 1};
    state.server = Bytes(8, 9);
    state.list.history = !isPublic;
    state.list.limits = {{1200, 10000, 1000, 16384}, {50, 200, 30, 261000}, 500, 100, 200, 60};

    const std::string owner = state.owner.address;
    const Bytes key = state.list.members.at(owner).key;
    std::vector<std::string> others;
    for (uint32_t i = 0; i < (isPublic ? 999u : 199u); ++i)
        others.push_back(countedAddress(i));
    // The admins are ten of the others, in the order of the lists.
    std::vector<std::string> admins(others.begin(), others.begin() + 10);
    sortByHash(admins);
    state.list.admins = admins;
    for (size_t i = 0; i < others.size(); ++i) {
        const auto &by = i % 11 ? admins[i % 10] : owner;
        const int day = i < 2 ? int(i) * 0xffff : 20000 + int(i); // the first and the last there is
        state.list.members[others[i]] = {day, by, isPublic ? Bytes() : key};
    }
    if (isPublic)
        for (const auto &admin : admins)
            state.list.members[admin].key = key;
    // 500 banned, by 200 different people.
    for (uint32_t i = 0; i < 500; ++i)
        (*state.list.banned)[countedAddress(10000 + i)] = countedAddress(20000 + i % 200);
    for (uint64_t i = 0; i < 2000; ++i)
        state.list.applied.push_back(0xa000000000000000ULL + i);
    for (uint64_t i = 0; i < 1000; ++i)
        state.list.held.push_back(0xb000000000000000ULL + i);
    return state;
}

// What a reader with a key sees of a state that was written.
void readsBack(const State &read, const State &written) {
    CHECK(read.opened);
    CHECK_EQ(read.created, written.created);
    CHECK_EQ(read.rev, written.rev);
    CHECK_EQ(read.number, written.number);
    CHECK_EQ(read.closed, written.closed);
    CHECK_EQ(read.requests, written.requests);
    CHECK_EQ(read.name, written.name);
    CHECK_EQ(read.title, written.title);
    CHECK_EQ(read.about, written.about);
    CHECK(read.restored == written.restored);
    CHECK(read.owner == written.owner);
    CHECK(read.list == written.list);
    CHECK_EQ(read.chan.has_value(), written.chan.has_value());
    if (read.chan) {
        CHECK_EQ(hexOf(read.chan->key), hexOf(written.chan->key));
        CHECK(read.chan->signing == written.chan->signing);
    }
    CHECK(read.server == written.server);
}

// Whether writeState refuses the full state of a kind after one change, as a mistake of the caller.
bool refusedWith(Kind kind, const std::function<void(State &)> &change) {
    auto state = fullState(kind);
    change(state);
    try {
        writeState(state, friends(), Seal::draw());
    } catch (const bmc::Error &e) {
        return e.code() == bmc::Code::Argument;
    }
    return false;
}

// The text of a member of a body that is a string.
std::string valueOf(const std::string &body, const std::string &name) {
    const auto doc = json::parse(body);
    CHECK(doc.has_value());
    CHECK(doc->at(name).isString());
    return doc->at(name).toString();
}
// The text of an object without the first member of this name, whatever its value is.
std::string without(std::string text, const std::string &name) {
    const auto at = text.find("\"" + name + "\":");
    CHECK(at != std::string::npos);
    auto end = at + name.size() + 3;
    bool quoted = false;
    for (int depth = 0; depth > 0 || quoted || (text.at(end) != ',' && text[end] != '}'); ++end) {
        const char c = text.at(end);
        if (quoted && c == '\\')
            ++end;
        else if (c == '"')
            quoted = !quoted;
        else if (!quoted)
            depth += (c == '{' || c == '[') - (c == '}' || c == ']');
    }
    const bool last = text[end] == '}'; // then the comma in front goes too, if there is one
    const auto from = last && text[at - 1] == ',' ? at - 1 : at;
    return text.erase(from, end + (last ? 0 : 1) - from);
}
// What the box of a state is tied to (docs/groups.md, "The wraps and the box").
std::string associatedOf(const std::string &body) {
    const auto doc = json::parse(body);
    CHECK(doc.has_value());
    return friends().address + ":" + std::to_string(doc->at("created").toInteger()) + ":" +
           std::to_string(doc->at("rev").toInteger()) + ":" +
           std::to_string(doc->at("number").toInteger());
}
// The text in the box of a state of the vectors, opened with its own content key.
std::string boxOf(const json::Value &row) {
    const auto body = row.at("body").toString();
    const auto text = openBox(fromBase64(json::parse(body)->at("box")),
                              sealOf(row.at("drawn")).contentKey, associatedOf(body));
    CHECK(text.has_value());
    return *text;
}
// The body of a state of the vectors with its box changed, sealed again with the numbers it was
// made with.
std::string withBox(const json::Value &row, const std::function<std::string(std::string)> &change) {
    const auto body = row.at("body").toString();
    const auto sealed = sealBox(change(boxOf(row)), sealOf(row.at("drawn")), associatedOf(body));
    return replaced(body, valueOf(body, "box"), base64(sealed));
}
} // namespace

TEST(group_state_read) {
    const auto &coordinator = friends();
    const auto dave = groupPerson("dave");
    for (const char *list : {"states", "otherStates"}) {
        CHECK(!groupVectors().at(list).items().empty());
        for (const auto &row : groupVectors().at(list).items()) {
            const auto body = row.at("body").toString();
            const auto sha256 = row.at("sha256").toString();
            const auto reader = groupPerson(row.at("reader").toString());
            for (const auto *who : {&reader, &coordinator}) {
                const auto state = readWith(body, *who);
                CHECK(state.has_value());
                sameState(*state, row.at("opened"));
                CHECK_EQ(hex(state->sha256), sha256);
                CHECK_EQ(state->contentKey.size(), size_t(32));
            }
            for (const auto &state : {readWith(body, dave), readState(body, coordinator.address)}) {
                CHECK(state.has_value());
                sameState(*state, row.at("closed"));
                CHECK_EQ(hex(state->sha256), sha256);
                CHECK_EQ(state->contentKey.size(), size_t(0));
            }
            const auto &drawn = row.at("drawn");
            if (drawn.isUndefined())
                continue;
            const auto state = readWith(body, reader);
            CHECK_EQ(hexOf(state->contentKey), drawn.at("contentKey").toString());
            const auto contentKey = unhex(drawn.at("contentKey").toString());
            const auto again = readState(body, coordinator.address, {{}, contentKey});
            CHECK(again.has_value());
            sameState(*again, row.at("opened"));
        }
    }
}

TEST(group_state_written) {
    const auto &rows = groupVectors().at("states").items();
    CHECK(!rows.empty());
    for (const auto &row : rows)
        CHECK_EQ(writeState(stateOf(row.at("opened")), friends(), sealOf(row.at("drawn"))),
                 row.at("body").toString());
}

TEST(group_state_refused) {
    const auto &rows = groupVectors().at("badStates").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto body = row.at("body").toString();
        const auto why = row.at("why").toString();
        if (readWith(body, friends()))
            bmc::test::fail(__FILE__, __LINE__, "taken with the coordinator's key: " + why);
        const auto closed = readState(body, friends().address);
        if (!row.at("hidden").toBool()) {
            if (closed)
                bmc::test::fail(__FILE__, __LINE__, "taken with no key: " + why);
        } else if (!closed || closed->opened) {
            bmc::test::fail(__FILE__, __LINE__, "not closed with no key: " + why);
        }
    }
}

// Without any one of the things that a state has to say it is refused.
TEST(group_state_needs_everything) {
    const auto &states = groupVectors().at("states").items();
    const auto refused = [](const std::string &changed, const char *name) {
        CHECK(json::parse(changed).has_value());
        if (readWith(changed, friends()))
            bmc::test::fail(__FILE__, __LINE__, std::string("taken without ") + name);
    };
    const auto &open = states.at(2); // a public group
    const auto body = open.at("body").toString();
    for (const char *name :
         {"app",        "type",       "version", "created", "rev",    "number",  "kind",
          "closed",     "requests",   "title",   "about",   "owner",  "address", "signing",
          "encryption", "signature",  "admins",  "members", "limits", "chat",    "hour",
          "day",        "first",      "bytes",   "post",    "admin",  "add",     "removePercent",
          "removeMin",  "keyChanges", "applied", "held",    "wraps",  "box"})
        refused(without(body, name), name);
    const auto inBox = [&](const json::Value &row, const std::vector<const char *> &names) {
        for (const char *name : names)
            refused(withBox(row, [&](std::string text) { return without(text, name); }), name);
    };
    inBox(open, {"letIn", "banned", "by"});
    // A private group; and one without a name, whose title and text stand in the box.
    inBox(states.at(0), {"chan", "key", "signing", "owner", "address", "encryption", "signature",
                         "admins", "members", "banned", "by", "history", "limits", "chat", "post",
                         "admin", "keyChanges", "applied", "held"});
    inBox(states.at(1), {"title", "about"});
    CHECK(readWith(without(body, "name"), friends()).has_value()); // a group may have none
}

// The checks that no vector of badStates runs into.
TEST(group_state_refused_more) {
    const auto &states = groupVectors().at("states").items();
    const auto &named = states.at(2);  // a public group
    const auto &gapped = states.at(1); // a private group without a name, after a gap
    const auto body = named.at("body").toString();
    const auto refused = [](const std::string &changed, const char *why) {
        if (readWith(changed, friends()))
            bmc::test::fail(__FILE__, __LINE__, std::string("taken: ") + why);
    };
    refused(replaced(body, "\"app\":\"ynotbit\"", "\"app\":\"other\""), "another app");
    refused(replaced(body, "\"name\":\"+friends\"", "\"name\":\"@friends\""), "a person's name");
    const auto owner = groupPerson("alice").address;
    const auto admin = "\"admins\":[\"" + groupPerson("ben").address + "\"]";
    refused(replaced(body, admin, "\"admins\":{}"), "admins that are no list");

    // A member who is neither the owner nor an admin: nothing else would miss them.
    const auto members = valueOf(body, "members");
    const auto carol = orderOf(groupPerson("carol").address);
    for (const uint8_t version : {1, 5}) {
        auto records = *bmc::unbase64(members);
        for (size_t at = 0; at < records.size(); at += 23)
            if (std::memcmp(records.data() + at + 1, carol.data(), 20) == 0)
                records[at] = version;
        CHECK(records != *bmc::unbase64(members));
        refused(replaced(body, members, base64(records)), "a member of an unknown version");
    }
    // The owner signs for the time a group was made, so another time takes another signature.
    const auto signature = base64(recordOf(named.at("opened").at("owner")).signature);
    const auto madeAt = [&](int64_t created) {
        const auto record = signOwner(groupPerson("alice"), friends().address, created);
        const auto moved =
            replaced(body, "\"created\":1797552000", "\"created\":" + std::to_string(created));
        return readState(replaced(moved, signature, base64(record.signature)), friends().address);
    };
    CHECK(madeAt(1).has_value());
    CHECK(!madeAt(0));

    const auto gap = [&](const char *rev, const char *next) {
        const auto changed = replaced(gapped.at("body").toString(), "\"restored\":{\"rev\":17",
                                      std::string("\"restored\":{\"rev\":") + rev);
        return replaced(changed, "\"next\":1018", std::string("\"next\":") + next);
    };
    refused(gap("0", "1018"), "a gap after no state");
    refused(gap("17", "0"), "a gap before no state");
    CHECK(readWith(gap("1", "1"), friends()).has_value());

    // Boxes that are sealed right and say something wrong.
    CHECK_EQ(withBox(named, [](std::string text) { return text; }), body);
    const auto inBy = [&](const std::vector<std::string> &names) {
        return withBox(named, [&](std::string text) {
            std::string more;
            for (const auto &name : names)
                more += ",\"" + name + "\"";
            const auto by = text.find("\"by\":[");
            CHECK(by != std::string::npos);
            return text.insert(text.find(']', by), more);
        });
    };
    refused(inBy({"BM-ben"}), "a name in by that is no address");
    refused(inBy({owner}), "a name in by twice");
    // Something else where `by` stands.
    const auto byIs = [&](const std::string &value) {
        return withBox(named, [&](std::string text) {
            const auto at = text.find("\"by\":[") + 5;
            return text.replace(at, text.find(']', at) + 1 - at, value);
        });
    };
    refused(byIs("[]"), "nobody in by");
    const auto box = json::parse(boxOf(named));
    const auto &by = box->at("by").items();
    std::string object; // the same names in the same places, but not as a list
    for (size_t i = 0; i < by.size(); ++i)
        object +=
            std::string(i ? "," : "{") + '"' + std::to_string(i) + "\":\"" + by[i].toString() + '"';
    refused(byIs(object + "}"), "by that is no list");
    std::vector<std::string> strangers;
    for (uint32_t i = 0; by.size() + strangers.size() < 257; ++i)
        strangers.push_back(countedAddress(i));
    refused(inBy(strangers), "257 names in by");
    strangers.pop_back();
    CHECK(readWith(inBy(strangers), friends()).has_value()); // 256 are allowed
    refused(withBox(named,
                    [](std::string text) {
                        const auto at = text.find("\"banned\":\"");
                        const auto end = text.find('"', at + 10);
                        return text.replace(at, end + 1 - at, "\"banned\":null");
                    }),
            "no list of the banned");

    // A place one past the end of `by`, and nothing else wrong: a ban, a member of a private
    // group, a member of a public one.
    const auto pastBy = [&](const json::Value &row, const std::string &list, size_t at) {
        return withBox(row, [&](std::string text) {
            const auto doc = json::parse(text);
            const auto value = doc->at(list).toString();
            auto records = *bmc::unbase64(value);
            records.at(at) = uint8_t(doc->at("by").items().size());
            return replaced(text, "\"" + list + "\":\"" + value,
                            "\"" + list + "\":\"" + base64(records));
        });
    };
    refused(pastBy(named, "banned", 21), "a ban by nobody");
    refused(pastBy(gapped, "members", 56), "a member of a private group let in by nobody");
    refused(pastBy(named, "letIn", 0), "a member of a public group let in by nobody");

    const auto nameless = [&](const std::string &what, const std::string &with) {
        return withBox(gapped, [&](std::string text) { return replaced(text, what, with); });
    };
    const auto key = gapped.at("opened").at("chan").at("key").toString();
    refused(nameless(key, base64(Bytes(31, 1))), "a chan with a short key");
}

TEST(group_state_wrong_content_key) {
    const auto &row = groupVectors().at("states").items().at(0);
    const auto body = row.at("body").toString();
    CHECK(!readState(body, friends().address, {{}, Bytes(32, 0)}));
    const auto contentKey = unhex(row.at("drawn").at("contentKey").toString());
    CHECK(!readState(body, friends().address, {{}, ByteView(contentKey).first(31)}));
    // A content key that does not open the box counts, also with a reader's key that would.
    CHECK(!readState(body, friends().address, {keyOf(friends()), Bytes(32, 0)}));
}

TEST(group_state_of_another_group) {
    const auto &states = groupVectors().at("states").items();
    const auto another = groupVectors().at("coordinators").items().at(2).at("address").toString();
    const auto body = states.at(0).at("body").toString();
    const auto contentKey = unhex(states.at(0).at("drawn").at("contentKey").toString());
    CHECK(!readState(body, another, {{}, contentKey}));
    // A public state says in the clear who its owner is, and the owner signed for one coordinator.
    const auto open = states.at(2).at("body").toString();
    CHECK(!readState(open, another));
    CHECK(!readState(open, another, {keyOf(groupPerson("ben")), {}}));
}

TEST(group_state_chan) {
    const auto &row = groupVectors().at("states").items().at(0);
    const auto state = readWith(row.at("body").toString(), friends());
    CHECK(state && state->chan);
    std::vector<std::string> members;
    for (const auto &[address, member] : state->list.members)
        members.push_back(address);
    const auto chan = privateChan(friends(), state->created, state->number, members);
    const PublicKeys keys{state->chan->signing,
                          publicKey(ByteView(state->chan->key.data(), state->chan->key.size()))};
    CHECK_EQ(addressOf(keys), chan.address);
}

TEST(group_state_full) {
    for (const auto kind : {Kind::Public, Kind::Private}) {
        auto written = fullState(kind);
        // More than 100 for each of the 10 admins: tags of an older state may be waiting too.
        for (uint64_t i = written.list.held.size(); i < 1500; ++i)
            written.list.held.push_back(0xb000000000000000ULL + i);
        const auto seal = Seal::draw();
        const auto body = writeState(written, friends(), seal);
        CHECK(body.size() <= 190000);
        const auto read = readWith(body, friends());
        CHECK(read.has_value());
        CHECK_EQ(hexOf(read->contentKey), hexOf(seal.contentKey));
        // A public state does not tell the members' keys.
        if (kind == Kind::Public)
            for (auto &[address, member] : written.list.members)
                member.key.clear();
        readsBack(*read, written);
        CHECK(readWith(body, groupPerson("alice")).has_value());
    }
}

// A member of a private group whose public key the coordinator does not have (docs/groups.md) has
// 33 zero bytes in its place and no entry in `wraps`: the others open the state.
TEST(group_state_keyless) {
    const auto alice = groupPerson("alice"), ben = groupPerson("ben"), carol = groupPerson("carol");
    auto state = smallState(Kind::Private);
    state.list.members[ben.address] = {20000, alice.address, publicKeys(ben).encryption};
    state.list.members[carol.address] = {20000, alice.address, {}};
    state.list.admins = {carol.address};
    const auto seal = Seal::draw();
    const auto body = writeState(state, friends(), seal);
    // The coordinator, alice and ben: an entry of 48 bytes for each, after E.
    CHECK_EQ(fromBase64(json::parse(body)->at("wraps")).size(), size_t(33 + 3 * 48));
    const auto &coordinator = friends();
    for (const bmc::Identity *who : {&coordinator, &alice, &ben}) {
        const auto read = readWith(body, *who);
        CHECK(read.has_value());
        readsBack(*read, state);
    }
    const auto closed = readWith(body, carol);
    CHECK(closed.has_value() && !closed->opened);

    // In her place stands nothing but zeros: a key that is none is as bad as ever.
    const auto box =
        openBox(fromBase64(json::parse(body)->at("box")), seal.contentKey, associatedOf(body));
    CHECK(box.has_value());
    const auto members = valueOf(*box, "members");
    const auto records = *bmc::unbase64(members);
    CHECK_EQ(records.size(), size_t(3 * 57));
    const auto noKey = [&records](size_t at) {
        return std::all_of(records.begin() + std::ptrdiff_t(at + 21),
                           records.begin() + std::ptrdiff_t(at + 54),
                           [](uint8_t byte) { return !byte; });
    };
    size_t hers = 0;
    while (hers < records.size() && !noKey(hers))
        hers += 57;
    CHECK(hers < records.size());
    // The state with another key in her place.
    const auto with = [&](const std::function<void(Bytes &)> &change) {
        auto other = records;
        change(other);
        const auto sealed =
            sealBox(replaced(*box, members, base64(other)), seal, associatedOf(body));
        return replaced(body, valueOf(body, "box"), base64(sealed));
    };
    CHECK(readWith(with([](Bytes &) {}), coordinator).has_value());
    CHECK(!readWith(with([hers](Bytes &all) {
                        std::fill_n(all.begin() + std::ptrdiff_t(hers + 21), 33, uint8_t(5));
                    }),
                    coordinator));
    CHECK(!readWith(with([hers](Bytes &all) { all[hers + 53] = 1; }), coordinator));
}

// 190,000 bytes are a state, and one more is none.
TEST(group_state_size) {
    auto state = fullState(Kind::Public);
    const auto size = [&] { return writeState(state, friends(), Seal::draw()).size(); };
    state.about.clear();
    state.list.held.clear();
    const size_t tags = (190000 - size() - 100) / 32 * 3; // three take 32 characters
    while (state.list.held.size() < tags)
        state.list.held.push_back(1 + state.list.held.size());
    state.about.assign(190000 - size(), 'a');
    CHECK_EQ(size(), size_t(190000));
    CHECK(refusedWith(Kind::Public, [&](State &more) {
        more.list.held = state.list.held;
        more.about = state.about + 'a';
    }));
}

TEST(group_state_too_much) {
    const auto unchanged = [](State &) {};
    CHECK(!refusedWith(Kind::Private, unchanged));
    CHECK(!refusedWith(Kind::Public, unchanged));
    const auto another = countedAddress(99999);
    const auto oneMore = [&](State &state) {
        const auto &owner = state.owner.address;
        state.list.members[another] = {20000, owner, state.list.members.at(owner).key};
    };
    CHECK(refusedWith(Kind::Private, oneMore)); // 201 members
    CHECK(refusedWith(Kind::Public, oneMore));  // 1001 members
    CHECK(refusedWith(Kind::Private, [&](State &state) { // 201, one of them without a key
        state.list.members[another] = {20000, state.owner.address, {}};
    }));
    CHECK(refusedWith(Kind::Public, [](State &state) {
        state.list.admins.push_back(countedAddress(500)); // an eleventh, a member
    }));
    CHECK(refusedWith(Kind::Public, [&](State &state) {
        (*state.list.banned)[another] = state.owner.address; // 501
    }));
    CHECK(refusedWith(Kind::Public, [](State &state) { state.list.applied.push_back(1); }));
    // `held` has no count of its own: what bounds it is the size of the body.
    CHECK(refusedWith(Kind::Public, [](State &state) { state.list.held.resize(10000); }));
    CHECK(refusedWith(Kind::Private, [](State &state) { state.about += "a"; })); // 501
    CHECK(refusedWith(Kind::Private, [](State &state) { state.title = "two\nlines"; }));
    CHECK(refusedWith(Kind::Public, [](State &state) { state.title = std::string(65, 'a'); }));
    // A key is one of 33 bytes, or none (group_state_keyless).
    CHECK(refusedWith(Kind::Private, [](State &state) {
        state.list.members.at(state.list.admins.at(0)).key = Bytes(32, 2);
    }));
    CHECK(refusedWith(Kind::Private, [](State &state) {
        state.list.members.at(state.list.admins.at(0)).key = Bytes(33, 5);
    }));
    CHECK(refusedWith(Kind::Private, [&](State &state) { state.list.admins.back() = another; }));
    CHECK(refusedWith(Kind::Private, [](State &state) {
        state.list.banned->erase(state.list.banned->begin());
        (*state.list.banned)[state.list.admins.at(0)] = state.owner.address; // a member
    }));

    // What cannot be written as it is asked for.
    CHECK(refusedWith(Kind::Public, [](State &state) { state.list.banned.reset(); }));
    CHECK(refusedWith(Kind::Private, [](State &state) { state.chan.reset(); }));
    CHECK(refusedWith(Kind::Public, [&](State &state) { state.list.owner = another; }));
    for (const int day : {-1, 65536})
        CHECK(refusedWith(Kind::Private, [day](State &state) {
            state.list.members.at(state.list.admins.at(0)).day = day;
        }));
    CHECK(refusedWith(Kind::Private, [](State &state) {
        auto member = state.list.members.extract(countedAddress(50)); // no admin
        member.key() = "BM-ben";
        state.list.members.insert(std::move(member));
    }));
    // What only the reading of its own work finds.
    CHECK(refusedWith(Kind::Public, [](State &state) { state.name = "@friends"; }));
    CHECK(refusedWith(Kind::Public, [](State &state) { state.rev = 0; }));
    CHECK(refusedWith(Kind::Public, [](State &state) { state.list.limits.chat.hour = -1; }));
}

// The lists are in the order of the hashes, and of the versions where two hashes are the same.
TEST(group_state_order) {
    auto state = smallState(Kind::Public);
    const auto owner = state.owner.address;
    const auto low3 = plainAddress(3, 0x10), low4 = plainAddress(4, 0x10),
               high2 = plainAddress(2, 0x20);
    for (const auto &address : {high2, low4, low3})
        state.list.members[address] = {20000, owner, {}};
    state.list.admins = {high2, low4, low3};
    const auto body = writeState(state, friends(), Seal::draw());
    const auto records = bmc::unbase64(valueOf(body, "members"));
    CHECK(records && records->size() == 4 * 23);
    std::vector<std::array<uint8_t, 21>> order;
    for (size_t at = 0; at < records->size(); at += 23) {
        std::array<uint8_t, 21> one;
        std::memcpy(one.data(), records->data() + at + 1, 20);
        one[20] = (*records)[at];
        order.push_back(one);
    }
    CHECK(std::is_sorted(order.begin(), order.end()));
    CHECK(orderOf(low3) < orderOf(low4) && orderOf(low4) < orderOf(high2));
    // So are the admins, whatever order they were given in. As text they would stand otherwise.
    CHECK(high2 < low3);
    CHECK(body.find("\"admins\":[\"" + low3 + "\",\"" + low4 + "\",\"" + high2 + "\"]") !=
          std::string::npos);

    // A list in another order is not believed: two versions of one hash the other way round, and
    // the versions before the hashes.
    const auto reordered = [&](const std::function<bool(const Bytes &, const Bytes &)> &before) {
        std::vector<Bytes> rows;
        for (size_t at = 0; at < records->size(); at += 23)
            rows.emplace_back(records->begin() + at, records->begin() + at + 23);
        std::sort(rows.begin(), rows.end(), before);
        Bytes all;
        for (const auto &row : rows)
            bmc::append(all, row);
        return replaced(body, valueOf(body, "members"), base64(all));
    };
    const auto hashOf = [](const Bytes &row) { return Bytes(row.begin() + 1, row.begin() + 21); };
    CHECK(readWith(reordered([&](const Bytes &a, const Bytes &b) {
                       return std::make_pair(hashOf(a), a[0]) < std::make_pair(hashOf(b), b[0]);
                   }),
                   friends()));
    CHECK(!readWith(reordered([&](const Bytes &a, const Bytes &b) {
                        // The versions change places: the higher one first.
                        return std::make_pair(hashOf(a), b[0]) < std::make_pair(hashOf(b), a[0]);
                    }),
                    friends()));
    CHECK(!readWith(reordered([&](const Bytes &a, const Bytes &b) {
                        return std::make_pair(a[0], hashOf(a)) < std::make_pair(b[0], hashOf(b));
                    }),
                    friends()));
}

TEST(group_state_by) {
    // A public group of the owner and 299 others, each let in by a different stranger.
    auto state = smallState(Kind::Public);
    const auto owner = state.owner.address;
    std::vector<std::string> others;
    for (uint32_t i = 0; i < 299; ++i) {
        const auto member = countedAddress(i);
        state.list.members[member] = {20000, countedAddress(1000 + i), {}};
        others.push_back(member);
    }
    sortByHash(others);
    const auto read = readWith(writeState(state, friends(), Seal::draw()), friends());
    CHECK(read && read->opened);
    CHECK_EQ(read->list.members.at(owner).by, owner);
    // There is room for 255 besides the owner: the first of the list keep who let them in.
    for (size_t i = 0; i < others.size(); ++i)
        CHECK_EQ(read->list.members.at(others[i]).by,
                 i < 255 ? state.list.members.at(others[i]).by : owner);
}

TEST(group_state_damaged) {
    std::mt19937 random(1);
    for (const auto &row : groupVectors().at("states").items()) {
        const auto body = row.at("body").toString();
        for (size_t size = 0; size < body.size(); ++size)
            CHECK(!readWith(std::string_view(body).substr(0, size), friends()));
        for (int i = 0; i < 2000; ++i) {
            auto changed = body;
            const size_t at = random() % changed.size();
            changed[at] = char(uint8_t(changed[at]) + 1 + random() % 255);
            // Whatever it says, it throws nothing.
            readWith(changed, friends());
            readState(changed, friends().address);
        }
    }
}

TEST(group_state_newer) {
    const auto state = [](int64_t created, int64_t rev, uint8_t hash) {
        State made;
        made.created = created;
        made.rev = rev;
        made.sha256 = Bytes(32, hash);
        return made;
    };
    const auto firstIsNewer = [](const State &a, const State &b) {
        return newer(a, b) && !newer(b, a);
    };
    CHECK(firstIsNewer(state(2, 1, 9), state(1, 9, 0))); // `created` before all
    CHECK(firstIsNewer(state(1, 2, 9), state(1, 1, 0))); // then `rev`
    CHECK(firstIsNewer(state(1, 1, 1), state(1, 1, 2))); // then the lower SHA-256
    CHECK(!newer(state(1, 1, 1), state(1, 1, 1)));
}

TEST(group_state_gone_on) {
    const Bytes h(32, 5);
    State current;
    current.created = 1;
    current.rev = 1020;
    current.restored = Restored{17, h, 1018};
    const auto mine = [](int64_t rev, const Bytes &sha256, std::optional<Restored> restored,
                         int64_t created = 1) {
        State made;
        made.created = created;
        made.rev = rev;
        made.sha256 = sha256;
        made.restored = std::move(restored);
        return made;
    };
    const Bytes below(32, 4), above(32, 6);
    CHECK(goneOnWithout(current, mine(18, above, {})));
    CHECK(goneOnWithout(current, mine(17, below, {})));
    CHECK(goneOnWithout(current, mine(1019, h, {})));
    CHECK(goneOnWithout(current, mine(1019, h, Restored{17, h, 1019})));

    CHECK(!goneOnWithout(current, mine(17, h, {})));
    CHECK(!goneOnWithout(current, mine(17, above, {})));
    CHECK(!goneOnWithout(current, mine(16, below, {})));
    CHECK(!goneOnWithout(current, mine(1019, h, Restored{17, h, 1018})));
    CHECK(!goneOnWithout(current, mine(18, above, {}, 2)));
    State without;
    without.created = 1;
    without.rev = 1020;
    CHECK(!goneOnWithout(without, mine(18, above, {})));
}
