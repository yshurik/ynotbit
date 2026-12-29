// The node's status.json: the counters the app shows, the port the node ended up listening on,
// whether it has caught up with the network and how far off the clock is. A file that is missing,
// half-written or foreign reads as nothing known, and the reader keeps whatever it had.
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc {
// One connected peer of the node's, as peers.json lists them.
struct NodePeer {
    std::string address; // IP:port, or name:port of a bootstrap host reached by name
    std::string agent;   // the client it says it is
    bool outgoing = false, tls = false;
    int64_t seconds = 0; // how long it has been connected
    int64_t objects = 0; // objects it has sent
};
// Nothing when the text is no list. An entry that is no object or names no address is skipped;
// a member of another type reads as empty or zero.
std::optional<std::vector<NodePeer>> parsePeers(std::string_view text);
// peers.json, read whole (up to a megabyte); empty when it cannot be read.
std::vector<NodePeer> readPeers(const std::filesystem::path &file);

struct NodeStatus {
    int64_t time = 0; // the "time" the node wrote it, seconds since the epoch
    int peers = 0;
    int pending = 0;
    int64_t objects = 0;
    int64_t objectBytes = 0;
    int establishedOutgoing = 0;
    int pendingOutgoing = 0;
    int establishedIncoming = 0;
    int knownAddresses = 0;
    int eligibleAddresses = 0;
    int64_t attempts = 0;
    int64_t setupTimeouts = 0;
    int64_t rejections = 0;
    int listenPort = 0;
    // The outgoing peers that have told what they have, and whether the node has caught up with
    // the network: what was there to be had when it connected has come.
    int lists = 0;
    bool caughtUp = false;
    // How far this computer's clock is ahead of those of the peers, in seconds (negative:
    // behind), 0 until somebody has told. While nobody tells, it keeps its last value: a wrong
    // clock is not right because the peers that said so are gone. More than an hour and a half
    // either way, and caughtUp is false.
    int64_t clockOff = 0;

    // Nothing when the text is no object, or has no "objects" member at all: that is the app's
    // "the node has not said anything yet". A member of another type reads as zero, as
    // QJsonValue::toInteger does.
    static std::optional<NodeStatus> parse(std::string_view text);
    // The first 4096 bytes of the file; nothing when it cannot be opened.
    static std::optional<NodeStatus> fromFile(const std::filesystem::path &file);
    // The app calls a status this old "unavailable"; the node writes one a second.
    bool fresh(int64_t now, int64_t maxAge = 10) const {
        return time > 0 && now - time <= maxAge;
    }
};
} // namespace bmc
