#include <algorithm>
#include <array>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_title.h>
#include <bmc/hash.h>
#include <bmc/random.h>
#include <bmc/secret.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <secp256k1.h>
extern "C" {
#include "config.h"
#include "ntb-address.h"
}

namespace bmc::group {
namespace {
// One context for the public keys and the signatures, which secp256k1_context_static makes
// neither of. It lives as long as the program, and once it is made nothing changes it, so any
// thread may use it.
const secp256k1_context *context() {
    static const secp256k1_context *const made = [] {
        secp256k1_context *fresh = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
        // Blinds what it does with private keys, as secp256k1.h recommends before it signs.
        Secret seed(32);
        randomBytes(seed.data(), seed.size());
        if (!secp256k1_context_randomize(fresh, seed.data()))
            throw Error(Code::Internal, "the context cannot be randomized");
        return fresh;
    }();
    return made;
}

// A public key as it is written: 33 bytes, compressed.
Bytes compressed(const secp256k1_pubkey &point) {
    Bytes key(33);
    size_t length = key.size();
    secp256k1_ec_pubkey_serialize(context(), key.data(), &length, &point, SECP256K1_EC_COMPRESSED);
    return key;
}
// The point of a written key; false for anything else.
bool parsePoint(secp256k1_pubkey &point, ByteView key) {
    // Only 33 bytes go to the library, which ends the program on a null pointer.
    return key.size() == 33 &&
           secp256k1_ec_pubkey_parse(context(), &point, key.data(), key.size()) == 1;
}

// Bitmessage's address of two points, in this version and stream 1.
ntb_address addressOfPoints(const secp256k1_pubkey &signing, const secp256k1_pubkey &encryption,
                            int version) {
    std::array<uint8_t, 65> s{}, e{};
    size_t length = s.size();
    secp256k1_ec_pubkey_serialize(context(), s.data(), &length, &signing,
                                  SECP256K1_EC_UNCOMPRESSED);
    length = e.size();
    secp256k1_ec_pubkey_serialize(context(), e.data(), &length, &encryption,
                                  SECP256K1_EC_UNCOMPRESSED);
    ntb_address address{};
    // The codec takes each key without the 0x04 in front.
    ntb_address_from_network_keys(&address, uint8_t(version), 1, s.data() + 1, e.data() + 1);
    return address;
}
std::string nameOf(const ntb_address &address) {
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&address, text);
    return text;
}

// docs/groups.md, "Keys". For c = 0, 1, 2, ... HMAC-SHA512(secret, data || c) holds a signing and
// an encryption key. The first c gives the keys whose two halves are private keys and whose
// address has a hash that starts with a zero byte, which takes about 256 tries.
Identity search(ByteView secret, Bytes data, bool chan) {
    const size_t length = data.size();
    // Each try is written over the one before, and the last one stays in the identity, so no try is
    // left in memory.
    Identity identity;
    identity.chan = chan;
    unsigned char *keys = identity.keys.data();
    for (uint32_t c = 0;; ++c) {
        data.resize(length);
        putBE(data, c, 4);
        unsigned int size = 64;
        if (!HMAC(EVP_sha512(), secret.data(), int(secret.size()), data.data(), data.size(), keys,
                  &size))
            throw Error(Code::Internal, "HMAC failed");
        secp256k1_pubkey signing, encryption;
        if (!secp256k1_ec_pubkey_create(context(), &signing, keys) ||
            !secp256k1_ec_pubkey_create(context(), &encryption, keys + 32))
            continue; // one is no private key: 0, or not below the order of the curve
        const auto address = addressOfPoints(signing, encryption, 4);
        if (address.ripe[0] != 0)
            continue;
        identity.address = nameOf(address);
        return identity;
    }
}

// SHA-256 of what the owner signs.
Bytes ownerDigest(std::string_view owner, std::string_view coordinator, int64_t created) {
    Bytes data = bytesOf("ynotbit group owner v1");
    append(data, view(coordinator));
    putBE(data, uint64_t(created), 8);
    append(data, view(owner));
    return hash(Digest::Sha256, data);
}
} // namespace

Identity coordinatorOf(IdentityRef owner, std::string_view title) {
    Bytes data = bytesOf("ynotbit group coordinator v1");
    append(data, view(titleForm(title)));
    return search(ByteView(owner.keys, 64), std::move(data), false);
}

Identity privateChan(IdentityRef coordinator, int64_t created, int64_t number,
                     std::vector<std::string> members) {
    // L: sorted, so that the same members always give the same chan.
    std::sort(members.begin(), members.end());
    Hasher list(Digest::Sha256);
    for (const auto &member : members) {
        list.add(view(member));
        list.add(view("\n"));
    }
    Bytes data = bytesOf("ynotbit group chan v1");
    putBE(data, uint64_t(created), 8);
    putBE(data, uint64_t(number), 8);
    append(data, list.result());
    return search(ByteView(coordinator.keys, 64), std::move(data), true);
}

Identity publicChan(std::string_view coordinator, int64_t created, int64_t number) {
    Bytes data = bytesOf("ynotbit group open chan v1");
    putBE(data, uint64_t(created), 8);
    putBE(data, uint64_t(number), 8);
    return search(view(coordinator), std::move(data), true);
}

Bytes publicKey(ByteView secret) {
    secp256k1_pubkey point;
    if (secret.size() != 32 || !secp256k1_ec_pubkey_create(context(), &point, secret.data()))
        throw Error(Code::Argument, "not a private key: 32 bytes, not 0, below the curve's order");
    return compressed(point);
}

PublicKeys publicKeys(IdentityRef identity) {
    return {publicKey(ByteView(identity.keys, 32)), publicKey(ByteView(identity.keys + 32, 32))};
}

Bytes compressed(ByteView point) {
    secp256k1_pubkey parsed;
    // Only 65 bytes go to the library, which ends the program on a null pointer.
    if (point.size() != 65 ||
        !secp256k1_ec_pubkey_parse(context(), &parsed, point.data(), point.size()))
        throw Error(Code::Argument, "not a public key: 65 bytes, a point of the curve");
    return compressed(parsed);
}

Bytes uncompressed(ByteView key) {
    secp256k1_pubkey point;
    if (!parsePoint(point, key))
        throw Error(Code::Argument, "not a public key: 33 bytes, a point of the curve");
    Bytes full(65);
    size_t length = full.size();
    secp256k1_ec_pubkey_serialize(context(), full.data(), &length, &point,
                                  SECP256K1_EC_UNCOMPRESSED);
    return full;
}

bool isPublicKey(ByteView key) {
    secp256k1_pubkey point;
    return parsePoint(point, key);
}

std::string addressOf(const PublicKeys &keys) {
    secp256k1_pubkey signing, encryption;
    if (!parsePoint(signing, keys.signing) || !parsePoint(encryption, keys.encryption))
        throw Error(Code::Argument, "not a public key: 33 bytes, a point of the curve");
    return nameOf(addressOfPoints(signing, encryption, 4));
}

bool keysMake(std::string_view address, const PublicKeys &keys) {
    secp256k1_pubkey signing, encryption;
    ntb_address decoded{};
    // No address is longer than NTB_ADDRESS_MAX_LENGTH, so longer text is not decoded.
    if (address.size() > NTB_ADDRESS_MAX_LENGTH || !parsePoint(signing, keys.signing) ||
        !parsePoint(encryption, keys.encryption) ||
        !ntb_address_decode(&decoded, std::string(address).c_str()) || decoded.version < 2 ||
        decoded.version > 4)
        return false;
    // Written from the keys again, in its version and stream 1, it has to be the same text: so only
    // an address as Bitmessage writes it is taken.
    return nameOf(addressOfPoints(signing, encryption, decoded.version)) == address;
}

OwnerRecord signOwner(IdentityRef owner, std::string_view coordinator, int64_t created) {
    OwnerRecord record{std::string(owner.address), publicKeys(owner), Bytes(64)};
    if (!keysMake(record.address, record.keys))
        throw Error(Code::Argument, "the owner's keys do not make the owner's address");
    const auto digest = ownerDigest(record.address, coordinator, created);
    secp256k1_ecdsa_signature signature;
    // Without a nonce function the library takes that of RFC 6979, and it writes the lower s.
    if (!secp256k1_ecdsa_sign(context(), &signature, digest.data(), owner.keys, nullptr, nullptr))
        throw Error(Code::Internal, "signing failed");
    secp256k1_ecdsa_signature_serialize_compact(context(), record.signature.data(), &signature);
    return record;
}

bool ownerSigned(const OwnerRecord &record, std::string_view coordinator, int64_t created) {
    secp256k1_ecdsa_signature signature;
    secp256k1_pubkey signing;
    if (record.signature.size() != 64 || !keysMake(record.address, record.keys) ||
        !parsePoint(signing, record.keys.signing) ||
        !secp256k1_ecdsa_signature_parse_compact(context(), &signature, record.signature.data()))
        return false;
    // The library verifies the lower s only, and a record may have either.
    secp256k1_ecdsa_signature_normalize(context(), &signature, &signature);
    const auto digest = ownerDigest(record.address, coordinator, created);
    return secp256k1_ecdsa_verify(context(), &signature, digest.data(), &signing) == 1;
}
} // namespace bmc::group
