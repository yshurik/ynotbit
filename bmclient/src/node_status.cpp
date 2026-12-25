// The status.json the relay bridge writes, read back without Qt: the keys of
// src/relay_bridge.cpp's status object, one for one.
#include <bmc/json.h>
#include <bmc/node_status.h>
#include <fstream>

namespace bmc {
namespace {
int counter(const json::Value &document, std::string_view key) {
    return int(document.at(key).toInteger());
}
} // namespace

std::optional<std::vector<NodePeer>> parsePeers(std::string_view text) {
    const auto document = json::parse(text);
    if (!document || !document->isArray())
        return std::nullopt;
    std::vector<NodePeer> peers;
    for (const auto &entry : document->items()) {
        NodePeer peer;
        peer.address = entry.at("address").toString();
        if (peer.address.empty())
            continue;
        peer.agent = entry.at("agent").toString();
        peer.outgoing = entry.at("outgoing").toBool();
        peer.tls = entry.at("tls").toBool();
        peer.seconds = entry.at("seconds").toInteger();
        peer.objects = entry.at("objects").toInteger();
        peers.push_back(std::move(peer));
    }
    return peers;
}

std::vector<NodePeer> readPeers(const std::filesystem::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::string text(1 << 20, '\0');
    in.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(in.gcount()));
    return parsePeers(text).value_or(std::vector<NodePeer>());
}

std::optional<NodeStatus> NodeStatus::parse(std::string_view text) {
    const auto document = json::parse(text);
    if (!document || !document->isObject() || document->at("objects").isUndefined())
        return std::nullopt;
    NodeStatus status;
    status.time = document->at("time").toInteger();
    status.peers = counter(*document, "peers");
    status.pending = counter(*document, "pending");
    status.objects = document->at("objects").toInteger();
    status.objectBytes = document->at("object_bytes").toInteger();
    status.establishedOutgoing = counter(*document, "established_outgoing");
    status.pendingOutgoing = counter(*document, "pending_outgoing");
    status.establishedIncoming = counter(*document, "established_incoming");
    status.knownAddresses = counter(*document, "known_addresses");
    status.eligibleAddresses = counter(*document, "eligible_addresses");
    status.attempts = document->at("attempts").toInteger();
    status.setupTimeouts = document->at("setup_timeouts").toInteger();
    status.rejections = document->at("rejections").toInteger();
    status.listenPort = counter(*document, "listen_port");
    status.lists = counter(*document, "lists");
    status.caughtUp = document->at("caught_up").toBool();
    status.clockOff = document->at("clock_off").toInteger();
    return status;
}

std::optional<NodeStatus> NodeStatus::fromFile(const std::filesystem::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::string text(4096, '\0');
    in.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(in.gcount()));
    return parse(text);
}
} // namespace bmc
