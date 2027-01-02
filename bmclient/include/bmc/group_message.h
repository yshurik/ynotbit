// The messages of a group (docs/groups.md, "Messages"): what its people and the coordinator tell
// each other, the invite in a letter and the group-recover broadcast. All of it comes from anybody
// on the network, so a reader believes nothing it has not checked, and it throws nothing.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_keys.h>
#include <bmc/group_state.h>
#include <bmc/secret.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
enum class Cmd {
    Chat,
    Post,
    Add,
    Remove,
    Ban,
    Unban,
    Leave,
    Hide,
    Unhide,
    Asks,
    Request,
    Accept,
    Key,
    Owner,
    State,
    Order // stays the last one: the outbox's rows are checked against it (group_store_out.cpp)
};
// Whether a command says who is in a group: add, remove, ban, unban and leave, which stand
// together above.
constexpr bool isStatement(Cmd cmd) {
    return cmd >= Cmd::Add && cmd <= Cmd::Leave;
}
struct Undo {
    std::string admin;
    int64_t since = 0; // seconds
    std::vector<std::string> except;
};
constexpr size_t kMaxDoorValuesBytes = 2000;
constexpr size_t kMaxCheckNote = 500; // code points

// What the owner asks of a coordinator on a server. What is not set is not asked for.
struct Order {
    std::optional<std::vector<std::string>> admins;
    std::optional<std::string> name, about; // name: "" for none
    std::optional<bool> requests, history;
    std::optional<Limits> limits;
    std::optional<Kind> kind;
    std::vector<Tag> allow, refuse;
    std::optional<Undo> undo;
    Bytes takeOver; // 32 bytes, or nothing
    bool changeKey = false, close = false;
    std::optional<std::string> doorCard;    // "": clear door; else compact door card JSON
    std::optional<std::string> doorChecker; // "": clear checker; else JS source (<= 16 KiB)
};
// One message of a group. Only what its command has is set (the table in docs/groups.md).
struct Message {
    Cmd cmd = Cmd::Chat;
    std::string group; // the coordinator's address
    Bytes id;          // 8 bytes
    int64_t time = 0;  // `time`, or `sent` of a chat and a post: milliseconds
    std::string subject, body;
    std::string address;         // whom it is about
    PublicKeys keys;             // of `address`
    std::vector<Bytes> messages; // 32 bytes each
    std::string words;
    std::string values; // compact JSON object <= 2000 bytes (door form answers)
    std::string note;   // optional checker note on `asks` (<= 500 code points)
    int64_t until = 0;  // seconds
    Bytes token, state, object;
    Secret key{0}; // the content key of `state`: 32 bytes, or none
    std::string title;
    Order order;
};
// nullopt for what is no message of a group and for one with anything wrong. It does not know who
// sent the message or to which group it came: the caller compares `group` with that.
std::optional<Message> readMessage(std::string_view body);
// Throws Error(Argument) for what readMessage() would refuse. The text of a `key` message holds the
// content key, so the caller wipes it.
std::string writeMessage(const Message &message);

struct Invite {
    std::string group, title, name; // name: "" for none
    Kind kind = Kind::Private;
    Bytes token; // 16 bytes
};
std::optional<Invite> readInvite(std::string_view body); // from the last line of a letter
// That line. Throws as writeMessage() does.
std::string writeInvite(const Invite &invite);

// A coordinator that asks its members for a newer state than the one it names, or for any.
struct Recover {
    int64_t created = 0, rev = 0; // both 0 for any
};
std::optional<Recover> readRecover(std::string_view body);
// Throws as writeMessage() does.
std::string writeRecover(const Recover &recover);
} // namespace bmc::group
