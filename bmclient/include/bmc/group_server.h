// The unencrypted coordinator file saved by the owner's app for a headless server (docs/groups.md,
// "Coordinator on a server"). Holds the coordinator's two private keys, the group's title, the
// 8-byte server identifier, and the latest state broadcast object — never the owner's keys.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_state.h>
#include <bmc/identity.h>
#include <optional>
#include <string>
#include <string_view>

namespace bmc::group {
struct ServerFile {
    std::string group;    // coordinator's BM- address
    std::string title;    // permanent title of the group
    Bytes server;         // 8 random bytes naming this server instance
    Identity coordinator; // version 4, stream 1, 64-byte signing + encryption private keys
    Bytes state;          // latest state broadcast object from the network
};

// Serializes the coordinator file as JSON. Throws Error(Argument) for invalid fields or mismatched
// coordinator keys/state.
std::string writeServerFile(const ServerFile &file);

// Parses and strictly validates a coordinator file. Returns nullopt on any syntax, key, address,
// title, server-id, or state-signature mismatch.
std::optional<ServerFile> readServerFile(std::string_view text);
} // namespace bmc::group
