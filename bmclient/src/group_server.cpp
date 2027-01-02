#include "group_json.h"
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_server.h>
#include <bmc/group_title.h>
#include <bmc/wire.h>
#include <cstring>
#include <secp256k1.h>

namespace bmc::group {
namespace {
constexpr size_t kServerBytes = 8;

bool validKey(ByteView key) {
    return key.size() == 32 && secp256k1_ec_seckey_verify(secp256k1_context_static, key.data());
}

// Rebuilds a coordinator Identity from its 32-byte signing and 32-byte encryption private keys.
std::optional<Identity> identityFromKeys(ByteView signing, ByteView encryption) {
    if (!validKey(signing) || !validKey(encryption))
        return {};
    Identity id;
    id.chan = false;
    std::memcpy(id.keys.data(), signing.data(), 32);
    std::memcpy(id.keys.data() + 32, encryption.data(), 32);
    id.address = addressOf({publicKey(signing), publicKey(encryption)});
    if (id.address.empty())
        return {};
    return id;
}

bool validStateFor(const Identity &coordinator, ByteView stateObj) {
    const auto read = Wire::decodeBroadcast(stateObj, coordinator.address);
    if (!read || !read->message.subject.empty())
        return false;
    const ByteView encKey(coordinator.keys.data() + 32, 32);
    const auto st = readState(read->message.body, coordinator.address, {encKey, {}});
    return st && st->opened;
}
} // namespace

std::string writeServerFile(const ServerFile &file) {
    refuseUnless(file.server.size() == kServerBytes, "server id must be 8 bytes");
    refuseUnless(titleFault(file.title) == TitleFault::None, "invalid group title");
    refuseUnless(file.coordinator.keys.size() == 64, "coordinator keys must be 64 bytes");
    const ByteView signing(file.coordinator.keys.data(), 32);
    const ByteView encryption(file.coordinator.keys.data() + 32, 32);
    const auto rebuilt = identityFromKeys(signing, encryption);
    refuseUnless(rebuilt.has_value(), "invalid coordinator private keys");
    refuseUnless(file.group == rebuilt->address && file.coordinator.address == rebuilt->address,
                 "coordinator keys do not match group address");
    refuseUnless(!file.state.empty() && validStateFor(*rebuilt, file.state),
                 "state broadcast is missing or cannot be opened by the coordinator");

    ObjectWriter doc;
    startDocument(doc, "group-coordinator");
    doc.text("group", file.group);
    doc.text("title", file.title);
    doc.bytes("server", file.server);
    doc.bytes("signing", signing);
    doc.bytes("encryption", encryption);
    doc.bytes("state", file.state);
    return doc.take();
}

std::optional<ServerFile> readServerFile(std::string_view text) {
    const auto doc = json::parse(text);
    if (!doc || !isDocument(*doc, "group-coordinator"))
        return {};
    const auto group = readAddress(doc->at("group"));
    const auto title = readTitle(doc->at("title"));
    const auto server = readBytes(doc->at("server"), kServerBytes);
    auto signingRaw = readBytes(doc->at("signing"), 32);
    auto encryptionRaw = readBytes(doc->at("encryption"), 32);
    const auto state = readBytes(doc->at("state"));
    if (!group || !title || !server || !signingRaw || !encryptionRaw || !state || state->empty())
        return {};
    Wiped<Bytes> signing{std::move(*signingRaw)};
    Wiped<Bytes> encryption{std::move(*encryptionRaw)};
    auto coord = identityFromKeys(signing.value, encryption.value);
    if (!coord || coord->address != *group)
        return {};
    if (!validStateFor(*coord, *state))
        return {};
    ServerFile out;
    out.group = *group;
    out.title = *title;
    out.server = *server;
    out.coordinator = std::move(*coord);
    out.state = *state;
    return out;
}
} // namespace bmc::group
