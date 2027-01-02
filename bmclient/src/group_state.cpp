#include "group_json.h"
#include <algorithm>
#include <array>
#include <bmc/card.h>
#include <bmc/group_state.h>
#include <bmc/hash.h>
#include <bmc/wire.h>
#include <cstring>
#include <map>
#include <secp256k1.h>
#include <set>
#include <utility>
extern "C" {
#include "config.h"
#include "ntb-address.h"
}

namespace bmc::group {
namespace {
// What a writer keeps to (docs/groups.md, "The state") is the room that group_state.h gives and
// this size. A reader takes what is there. `held` has no total: the 100 for each admin are the
// rules' to keep (group_rules.h), and tags of an older state may stay in front of those for 28
// days. The size of the body bounds it.
constexpr size_t kMaxBody = 190000;

// The records of the lists, in bytes. An address in them is its version and then the 20 bytes of
// its hash, a day takes 2 and a place in `by` 1.
constexpr size_t kAddress = 21, kPublicKey = 33;
constexpr size_t kPublicMember = kAddress + 2;                   // day
constexpr size_t kPrivateMember = kAddress + kPublicKey + 2 + 1; // key, day, place
constexpr size_t kBan = kAddress + 1;                            // place
constexpr size_t kPlaces = 256;                                  // the names that `by` can hold
constexpr size_t kLeastBox = 24 + 16;                            // a nonce and a tag around nothing

// An address as the lists put it in order: by the hash, and by the version where two hashes are the
// same. So the hash comes first here, and the version first in a record.
using Rank = std::array<uint8_t, kAddress>;
Rank rankOfRecord(ByteView record) {
    Rank rank;
    std::memcpy(rank.data(), record.data() + 1, 20);
    rank[20] = record[0];
    return rank;
}
// "" for a version that no list holds.
std::string addressOfRank(const Rank &rank) {
    const uint8_t version = rank[20];
    if (version < 2 || version > 4)
        return {};
    ntb_address address{version, 1, {}};
    std::memcpy(address.ripe, rank.data(), 20);
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&address, text);
    return text;
}
Rank rankOfAddress(const std::string &text) {
    ntb_address address{};
    refuseUnless(Wire::validAddress(text) && ntb_address_decode(&address, text.c_str()),
                 "not an address of a list");
    Rank rank;
    std::memcpy(rank.data(), address.ripe, 20);
    rank[20] = address.version;
    return rank;
}

std::string associatedData(std::string_view coordinator, const State &state) {
    return std::string(coordinator) + ':' + std::to_string(state.created) + ':' +
           std::to_string(state.rev) + ':' + std::to_string(state.number);
}

// --- reading ------------------------------------------------------------------------------------

struct Entry {
    std::string address;
    Bytes rest; // what the list says of it
};
// The records of a list, `size` bytes each, in the order of the lists and so nobody twice.
std::optional<std::vector<Entry>> readList(const json::Value &value, size_t size) {
    const auto records = readRecords(value, size);
    if (!records)
        return {};
    std::vector<Entry> entries;
    Rank last{};
    for (size_t at = 0; at < records->size(); at += size) {
        const auto record = ByteView(*records).subspan(at, size);
        const auto rank = rankOfRecord(record);
        auto address = addressOfRank(rank);
        if (address.empty() || (!entries.empty() && rank <= last))
            return {};
        last = rank;
        entries.push_back({std::move(address), bytesOf(record.subspan(kAddress))});
    }
    return entries;
}

// The title and the text about the group: in the clear, or in the box of a private group that has
// no name.
bool readTitleAndAbout(const json::Value &from, State &state) {
    const auto title = readTitle(from.at("title"));
    const auto &about = from.at("about");
    if (!title || !about.isString())
        return false;
    state.title = *title;
    state.about = about.toString();
    return true;
}

// What stands in the clear for a group of either kind.
bool readHead(const json::Value &doc, State &state) {
    const auto created = readNumber(doc.at("created"), 1, kMaxNumber);
    const auto rev = readNumber(doc.at("rev"), 1, kMaxNumber);
    const auto number = readNumber(doc.at("number"), 1, kMaxNumber);
    const auto kind = readKind(doc.at("kind"));
    const auto &closed = doc.at("closed");
    const auto &requests = doc.at("requests");
    if (!isDocument(doc, "group-state") || !created || !rev || !number || !kind ||
        !closed.isBool() || !requests.isBool())
        return false;
    state.created = *created;
    state.rev = *rev;
    state.number = *number;
    state.list.kind = *kind;
    state.closed = closed.toBool();
    state.requests = requests.toBool();
    if (const auto &name = doc.at("name"); !name.isUndefined()) {
        const auto read = readGroupName(name);
        if (!read)
            return false;
        state.name = *read;
    }
    if (const auto &gap = doc.at("restored"); !gap.isUndefined()) {
        const auto named = readNumber(gap.at("rev"), 1, kMaxNumber);
        const auto sha256 = readBytes(gap.at("sha256"), 32);
        const auto next = readNumber(gap.at("next"), 1, kMaxNumber);
        if (!named || !sha256 || !next)
            return false;
        state.restored = Restored{*named, *sha256, *next};
    }
    if (const auto &door = doc.at("door"); !door.isUndefined()) {
        const auto card = readDoorObject(door);
        if (!card)
            return false;
        state.doorCard = *card;
    }
    // A private group without a name has them in the box instead.
    return (*kind == Kind::Private && state.name.empty()) || readTitleAndAbout(doc, state);
}

// What a public group has in the clear and a private one in the box, but for the members.
bool readShared(const json::Value &from, std::string_view coordinator, State &state) {
    const auto &record = from.at("owner");
    const auto owner = readAddress(record.at("address"));
    const auto signing = readPublicKey(record.at("signing"));
    const auto encryption = readPublicKey(record.at("encryption"));
    const auto signature = readBytes(record.at("signature"), 64);
    const auto &admins = from.at("admins");
    const auto limits = readLimits(from.at("limits"));
    const auto applied = readTags(from.at("applied"));
    const auto held = readTags(from.at("held"));
    if (!owner || !signing || !encryption || !signature || !admins.isArray() || !limits ||
        !applied || !held)
        return false;
    state.owner = {*owner, {*signing, *encryption}, *signature};
    if (!ownerSigned(state.owner, coordinator, state.created))
        return false;
    state.list.owner = *owner;
    std::set<std::string> seen{*owner}; // the owner is not one of them, and nobody is twice
    for (const auto &item : admins.items()) {
        const auto admin = readAddress(item);
        if (!admin || !seen.insert(*admin).second)
            return false;
        state.list.admins.push_back(*admin);
    }
    state.list.limits = *limits;
    state.list.applied = *applied;
    state.list.held = *held;
    return true;
}

bool ownerAndAdminsIn(const List &list) {
    return list.members.count(list.owner) &&
           std::all_of(list.admins.begin(), list.admins.end(),
                       [&list](const auto &admin) { return list.members.count(admin) > 0; });
}

// `by`: who let members in and who banned, the owner first and nobody twice.
std::optional<std::vector<std::string>> readBy(const json::Value &value, const std::string &owner) {
    if (!value.isArray() || value.items().size() > kPlaces)
        return {};
    std::vector<std::string> by;
    std::set<std::string> seen;
    for (const auto &item : value.items()) {
        const auto name = readAddress(item);
        if (!name || !seen.insert(*name).second)
            return {};
        by.push_back(*name);
    }
    if (by.empty() || by.front() != owner)
        return {};
    return by;
}

// The banned, and who banned each. Nobody banned is a member.
bool readBanned(const json::Value &value, const std::vector<std::string> &by, List &list) {
    const auto entries = readList(value, kBan);
    if (!entries)
        return false;
    auto &banned = list.banned.emplace();
    for (const auto &entry : *entries) {
        const size_t place = entry.rest[0];
        if (place >= by.size() || list.members.count(entry.address))
            return false;
        banned[entry.address] = by[place];
    }
    return true;
}

bool readServer(const json::Value &box, State &state) {
    const auto &value = box.at("server");
    if (value.isUndefined())
        return true;
    auto server = readBytes(value, 8);
    if (!server)
        return false;
    state.server = std::move(*server);
    return true;
}

bool readDoorChecker(const json::Value &box, State &state) {
    const auto &value = box.at("doorChecker");
    if (value.isUndefined())
        return true;
    if (!value.isString())
        return false;
    auto code = value.toString();
    if (code.size() > kMaxDoorCheckerBytes)
        return false;
    state.doorChecker = std::move(code);
    return true;
}

// `members`: those in the clear, in the order of their list, which `letIn` follows.
bool readPublicBox(const json::Value &box, const std::vector<Entry> &members, State &state) {
    const auto by = readBy(box.at("by"), state.list.owner);
    const auto letIn = readBytes(box.at("letIn"), members.size()); // a place for each
    if (!by || !letIn)
        return false;
    for (size_t i = 0; i < members.size(); ++i) {
        const size_t place = (*letIn)[i];
        if (place >= by->size())
            return false;
        state.list.members[members[i].address].by = (*by)[place];
    }
    return readBanned(box.at("banned"), *by, state.list) && readServer(box, state) &&
           readDoorChecker(box, state);
}

bool readPrivateBox(const json::Value &box, std::string_view coordinator, State &state) {
    const auto &chan = box.at("chan");
    auto secret = readBytes(chan.at("key"), 32);
    if (!secret)
        return false;
    const Wiped<Bytes> key{std::move(*secret)};
    const auto signing = readPublicKey(chan.at("signing"));
    if (!signing || !secp256k1_ec_seckey_verify(secp256k1_context_static, key.value.data()) ||
        !readShared(box, coordinator, state))
        return false;
    auto &keys = state.chan.emplace();
    std::memcpy(keys.key.data(), key.value.data(), 32);
    keys.signing = *signing;

    const auto by = readBy(box.at("by"), state.list.owner);
    const auto members = readList(box.at("members"), kPrivateMember);
    const auto &history = box.at("history");
    if (!by || !members || !history.isBool())
        return false;
    state.list.history = history.toBool();
    for (const auto &member : *members) {
        const auto rest = ByteView(member.rest);
        const auto memberKey = rest.first(kPublicKey);
        const size_t place = rest[kPublicKey + 2];
        // 33 zeros stand for a key that the coordinator does not have.
        const bool none =
            std::all_of(memberKey.begin(), memberKey.end(), [](uint8_t byte) { return !byte; });
        if ((!none && !isPublicKey(memberKey)) || place >= by->size())
            return false;
        state.list.members[member.address] = {int(getBE(rest.subspan(kPublicKey, 2))), (*by)[place],
                                              none ? Bytes() : bytesOf(memberKey)};
    }
    return ownerAndAdminsIn(state.list) && readBanned(box.at("banned"), *by, state.list) &&
           (!state.name.empty() || readTitleAndAbout(box, state)) && readServer(box, state) &&
           readDoorChecker(box, state);
}

// The content key that the opener brings, or the one the wraps hold for its private key. Empty when
// it has neither.
Secret contentKeyOf(const Opener &opener, ByteView wraps, std::string_view associated) {
    if (!opener.content.empty()) {
        Secret key(opener.content.size()); // the box does not open with one of another size
        std::memcpy(key.data(), opener.content.data(), key.size());
        return key;
    }
    if (!opener.reader.empty())
        if (auto key = unwrapKey(wraps, associated, opener.reader))
            return std::move(*key);
    return Secret();
}

// --- writing ------------------------------------------------------------------------------------

std::string ownerJson(const OwnerRecord &record) {
    ObjectWriter object;
    object.text("address", record.address);
    object.bytes("signing", record.keys.signing);
    object.bytes("encryption", record.keys.encryption);
    object.bytes("signature", record.signature);
    return object.take();
}
std::string restoredJson(const Restored &restored) {
    ObjectWriter object;
    object.number("rev", restored.rev);
    object.bytes("sha256", restored.sha256);
    object.number("next", restored.next);
    return object.take();
}

// The lists of a state as they are written.
struct Records {
    Bytes members, letIn, banned; // `letIn` for a public group only
    std::vector<std::string> by;
};
Records recordsOf(const State &state) {
    const bool isPublic = state.list.kind == Kind::Public;
    std::map<Rank, const Member *> members;
    for (const auto &[address, member] : state.list.members)
        members[rankOfAddress(address)] = &member;
    std::map<Rank, const std::string *> banned;
    for (const auto &[address, who] : *state.list.banned)
        banned[rankOfAddress(address)] = &who;

    Records records;
    // The owner first, then the others in the order in which the lists name them. A place is one
    // byte, so whoever finds none counts as the owner.
    records.by = {state.owner.address};
    const auto place = [&by = records.by](const std::string &name) -> uint8_t {
        const auto at = std::find(by.begin(), by.end(), name);
        if (at != by.end())
            return uint8_t(at - by.begin());
        if (by.size() == kPlaces)
            return 0;
        by.push_back(name);
        return uint8_t(by.size() - 1);
    };
    const auto putAddress = [](Bytes &to, const Rank &rank) {
        to.push_back(rank[20]);
        append(to, ByteView(rank).first(20));
    };
    for (const auto &[rank, member] : members) {
        refuseUnless(member->day >= 0 && member->day <= 0xffff, "a day of more than two bytes");
        putAddress(records.members, rank);
        if (!isPublic) {
            refuseUnless(member->key.empty() || member->key.size() == kPublicKey,
                         "a public key has 33 bytes");
            if (member->key.empty())
                records.members.resize(records.members.size() + kPublicKey); // zeros
            else
                append(records.members, member->key);
        }
        putBE(records.members, uint64_t(member->day), 2);
        (isPublic ? records.letIn : records.members).push_back(place(member->by));
    }
    for (const auto &[rank, who] : banned) {
        putAddress(records.banned, rank);
        records.banned.push_back(place(*who));
    }
    return records;
}
} // namespace

bool validDoorCard(std::string_view cardJson) {
    if (cardJson.empty() || cardJson.size() > kMaxDoorCardBytes)
        return false;
    const auto parsed = parseCard(cardJson);
    if (!parsed || parsed.card->hasUnknown)
        return false;
    size_t questions = 0;
    const auto checkBlocks = [&](const auto &self, const std::vector<CardBlock> &blocks) -> bool {
        for (const auto &block : blocks) {
            switch (block.type) {
            case CardBlockType::Board:
            case CardBlockType::Picture:
            case CardBlockType::Image:
                return false;
            case CardBlockType::Field:
            case CardBlockType::Choice:
            case CardBlockType::Check:
                if (++questions > kMaxDoorQuestions)
                    return false;
                break;
            case CardBlockType::Row:
                if (!self(self, block.children))
                    return false;
                break;
            default:
                break;
            }
        }
        return true;
    };
    return checkBlocks(checkBlocks, parsed.card->blocks);
}

std::optional<State> readState(std::string_view body, std::string_view coordinator,
                               const Opener &opener) {
    const auto doc = json::parse(body);
    State state;
    if (!doc || !readHead(*doc, state))
        return {};
    const auto wraps = readBytes(doc->at("wraps"));
    const auto box = readBytes(doc->at("box"));
    if (!wraps || !wrapsWhole(*wraps) || !box || box->size() < kLeastBox)
        return {};
    const bool isPublic = state.list.kind == Kind::Public;
    std::vector<Entry> members; // of a public group, in the order of their list
    if (isPublic) {
        auto read = readList(doc->at("members"), kPublicMember);
        if (!read || !readShared(*doc, coordinator, state))
            return {};
        for (const auto &member : *read)
            state.list.members[member.address].day = int(getBE(member.rest));
        if (!ownerAndAdminsIn(state.list))
            return {};
        members = std::move(*read);
    }
    const auto associated = associatedData(coordinator, state);
    auto contentKey = contentKeyOf(opener, *wraps, associated);
    if (contentKey.size()) {
        auto text = openBox(*box, contentKey, associated);
        if (!text)
            return {};
        const Wiped<std::string> inside{std::move(*text)};
        // json::parse copies the chan's key into values that cannot be wiped. Every member has that
        // key, so this is accepted.
        const auto opened = json::parse(inside.value);
        if (!opened || !(isPublic ? readPublicBox(*opened, members, state)
                                  : readPrivateBox(*opened, coordinator, state)))
            return {};
        state.opened = true;
        state.contentKey = std::move(contentKey);
    }
    state.sha256 = hash(Digest::Sha256, view(body));
    return state;
}

std::string writeState(const State &state, IdentityRef coordinator, const Seal &seal) {
    const List &list = state.list;
    const bool isPublic = list.kind == Kind::Public;
    // What a writer keeps to and what it cannot write as asked. All else readState() checks, which
    // reads the work below.
    refuseUnless(list.banned.has_value(), "the box of this state was not opened");
    refuseUnless(list.members.size() <= (isPublic ? kMaxPublicMembers : kMaxPrivateMembers),
                 "too many members");
    refuseUnless(list.admins.size() <= kMaxAdmins, "more than 10 admins");
    refuseUnless(list.banned->size() <= kMaxBanned, "more than 500 banned");
    refuseUnless(list.applied.size() <= kMaxApplied, "more than 2000 applied");
    refuseUnless(codePoints(state.about) <= kMaxAbout, "about of more than 500 characters");
    refuseUnless(state.doorCard.empty() || validDoorCard(state.doorCard), "invalid door card");
    refuseUnless(state.doorChecker.size() <= kMaxDoorCheckerBytes,
                 "door checker of more than 16,384 bytes");
    refuseUnless(list.owner == state.owner.address, "the list and the record name two owners");
    refuseUnless(isPublic || state.chan.has_value(), "a private group takes the keys of its chan");
    const auto records = recordsOf(state);
    auto admins = list.admins;
    std::sort(admins.begin(), admins.end(),
              [](const auto &a, const auto &b) { return rankOfAddress(a) < rankOfAddress(b); });

    const auto owner = ownerJson(state.owner);
    const auto adminList = textList(admins);
    const auto limits = limitsJson(list.limits);
    const auto applied = tagBytes(list.applied), held = tagBytes(list.held);
    const auto titleAndAbout = [&state](ObjectWriter &to) {
        to.text("title", state.title);
        to.text("about", state.about);
    };

    ObjectWriter box;
    if (isPublic) {
        box.bytes("letIn", records.letIn);
    } else {
        ObjectWriter chan;
        chan.bytes("key", ByteView(state.chan->key.data(), state.chan->key.size()));
        chan.bytes("signing", state.chan->signing);
        const Wiped<std::string> keys{chan.take()};
        box.raw("chan", keys.value);
        box.raw("owner", owner);
        box.raw("admins", adminList);
        box.bytes("members", records.members);
    }
    box.bytes("banned", records.banned);
    box.raw("by", textList(records.by));
    if (!isPublic) {
        box.boolean("history", list.history);
        box.raw("limits", limits);
        box.bytes("applied", applied);
        box.bytes("held", held);
        if (state.name.empty())
            titleAndAbout(box);
    }
    if (!state.server.empty())
        box.bytes("server", state.server);
    if (!state.doorChecker.empty())
        box.text("doorChecker", state.doorChecker);
    const Wiped<std::string> inside{box.take()};

    // Who gets the content key: the coordinator, and the members of a private group or the owner
    // and admins of a public one, as far as their keys are known.
    std::vector<Bytes> readers{publicKey(ByteView(coordinator.keys + 32, 32))};
    if (!isPublic) {
        for (const auto &[address, member] : list.members)
            if (!member.key.empty())
                readers.push_back(member.key);
    } else {
        readers.push_back(state.owner.keys.encryption);
        for (const auto &admin : admins) {
            const auto member = list.members.find(admin);
            if (member != list.members.end() && !member->second.key.empty())
                readers.push_back(member->second.key);
        }
    }

    const auto associated = associatedData(coordinator.address, state);
    ObjectWriter body;
    startDocument(body, "group-state");
    body.number("created", state.created);
    body.number("rev", state.rev);
    body.number("number", state.number);
    body.text("kind", kindName(list.kind));
    body.boolean("closed", state.closed);
    body.boolean("requests", state.requests);
    if (!state.name.empty())
        body.text("name", state.name);
    if (isPublic || !state.name.empty())
        titleAndAbout(body);
    if (state.restored)
        body.raw("restored", restoredJson(*state.restored));
    if (!state.doorCard.empty())
        body.raw("door", doorJson(state.doorCard));
    if (isPublic) {
        body.raw("owner", owner);
        body.raw("admins", adminList);
        body.bytes("members", records.members);
        body.raw("limits", limits);
        body.bytes("applied", applied);
        body.bytes("held", held);
    }
    body.bytes("wraps", wrapKey(seal.contentKey, seal.ephemeral, associated, readers));
    body.bytes("box", sealBox(inside.value, seal, associated));
    auto written = body.take();
    refuseUnless(written.size() <= kMaxBody, "a state of more than 190,000 bytes");
    // Nobody publishes what others will not take: the coordinator reads its own work.
    const auto read =
        readState(written, coordinator.address, {ByteView(coordinator.keys + 32, 32), {}});
    refuseUnless(read && read->opened, "a reader would refuse this state");
    return written;
}

Version versionOf(const State &state) {
    return {state.created, state.rev, state.sha256};
}

bool newer(const Version &a, const Version &b) {
    if (a.created != b.created)
        return a.created > b.created;
    if (a.rev != b.rev)
        return a.rev > b.rev;
    return a.sha256 < b.sha256;
}

bool newer(const State &a, const State &b) {
    return newer(versionOf(a), versionOf(b));
}

bool goneOnWithout(const State &current, const State &mine) {
    const auto &gap = current.restored;
    if (!gap || mine.created != current.created)
        return false;
    // Newer than the state named there.
    return newer(versionOf(mine), {current.created, gap->rev, gap->sha256}) &&
           !(mine.restored && mine.restored->next == gap->next);
}
} // namespace bmc::group
