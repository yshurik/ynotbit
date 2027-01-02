// The state of a group (docs/groups.md, "The state"): the broadcast in which the coordinator says
// what the group is and who is in it. Part of it stands in the clear, part in a box that only some
// can open. It comes from the network, so a reader believes nothing it has not checked.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/identity.h>
#include <bmc/secret.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
enum class Kind { Private, Public };
using Tag = uint64_t; // the first 8 bytes of SHA-256(author || id), big-endian

// A state lives exactly this long, so its expiry says when it was made: P of docs/groups.md.
constexpr int64_t kStateLife = 28 * 86400;

// How many a state has room for: members, the banned, the tags in `applied`, the admins and the
// text about the group.
constexpr size_t kMaxPrivateMembers = 200, kMaxPublicMembers = 1000;
constexpr size_t kMaxBanned = 500, kMaxApplied = 2000;
constexpr size_t kMaxAdmins = 10;
constexpr size_t kMaxAbout = 500; // code points
constexpr size_t kMaxDoorCardBytes = 8192;
constexpr size_t kMaxDoorCheckerBytes = 16384;
constexpr size_t kMaxDoorQuestions = 5;

// Whether `cardJson` is a valid door card: plain blocks only (no board, picture or image), at
// most 5 question inputs (field, choice, check), and at most kMaxDoorCardBytes bytes.
bool validDoorCard(std::string_view cardJson);

// What each person and admin may do in a day. The values here are those of a new group.
struct Limits {
    struct Part {
        int64_t hour, day, first, bytes;
        bool operator==(const Part &) const = default;
    };
    Part chat{120, 1000, 100, 4096}, post{5, 20, 3, 261000};
    int64_t add = 50, removePercent = 10, removeMin = 20; // for one admin and one day
    int64_t keyChanges = 6;
    bool operator==(const Limits &) const = default;
};
struct Member {
    int day = 0;    // of joining, since 1970-01-01
    std::string by; // who let them in; empty in a public group whose box is closed
    Bytes key;      // the public encryption key; empty where the state tells none
    bool operator==(const Member &) const = default;
};
// The list, and what else of a state the rules need (group_rules.h).
struct List {
    Kind kind = Kind::Private;
    bool history = false; // private groups: newcomers may read what was written before
    std::string owner;
    std::vector<std::string> admins;       // without the owner
    std::map<std::string, Member> members; // by address, as `banned`, which says who banned them
    std::optional<std::map<std::string, std::string>> banned; // nullopt: the box is closed
    Limits limits;
    std::vector<Tag> applied, held;
    bool operator==(const List &) const = default;
};
struct Restored {
    int64_t rev = 0;
    Bytes sha256;
    int64_t next = 0;
    bool operator==(const Restored &) const = default;
};
struct ChanKeys {
    Secret key{32}; // the private encryption key
    Bytes signing;  // the public signing key
};
struct State {
    int64_t created = 0, rev = 0, number = 0;
    bool closed = false, requests = false;
    std::string name, title, about;
    std::optional<Restored> restored;
    OwnerRecord owner;
    List list;                    // in a private group whose box is closed only `kind` is known
    std::optional<ChanKeys> chan; // of a private group, from the box
    Bytes server;                 // 8 bytes when a server runs the group
    std::string doorCard;         // open compact JSON of the door's card; empty when none
    std::string doorChecker;      // optional JS checker inside the box; empty when none
    // What readState() adds, and writeState() does not look at.
    bool opened = false;
    Secret contentKey; // 32 bytes when the box was opened: what a `key` message carries
    Bytes sha256;      // of the body
};

// What opens the box: the private encryption key of somebody it is wrapped for, or the content key.
struct Opener {
    ByteView reader, content; // 32 bytes, or nothing
};
// The caller has checked who sent the broadcast, and `coordinator` is that sender: a private state
// whose box stays closed does not show whose it is.
// nullopt for what is no state of this coordinator, for one with anything wrong, and when `content`
// does not open the box. A `reader` it is not wrapped for gets the state with the box closed.
std::optional<State> readState(std::string_view body, std::string_view coordinator,
                               const Opener &opener = {});
// The body of the broadcast. The box is wrapped for the coordinator and for the owner, the admins
// or members whose key is known: whoever has none cannot open it. Throws Error(Argument) for more
// than docs/groups.md lets a writer put in (of `held` only the size of the body is bounded) and for
// what readState() would refuse.
std::string writeState(const State &state, IdentityRef coordinator, const Seal &seal);

// Which state of its coordinator it is.
struct Version {
    int64_t created = 0, rev = 0;
    Bytes sha256; // of the body
    bool operator==(const Version &) const = default;
};
Version versionOf(const State &state);
// Which of two counts (docs/groups.md, "Which state is newer"). newer(State, State) goes by it.
bool newer(const Version &a, const Version &b);
bool newer(const State &a, const State &b);
// Whether the group has gone on without `mine`.
bool goneOnWithout(const State &current, const State &mine);
} // namespace bmc::group
