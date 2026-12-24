// The keys of a group, the owner's signature, the wraps and the box (docs/groups.md, "Keys",
// "The owner's signature" and "The wraps and the box"), against the test vectors.
#include "group_vectors.h"
#include <algorithm>
#include <bmc/bytes.h>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/hash.h>
#include <bmc/identity.h>
#include <bmc/test.h>
#include <bmc/wire.h>
#include <cstring>
#include <secp256k1.h>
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

namespace {
// Bytes that a vector has in base64.
Bytes fromBase64(const bmc::json::Value &value) {
    const auto bytes = bmc::unbase64(value.toString());
    CHECK(bytes.has_value());
    return *bytes;
}
std::string hexOf(const bmc::Secret &secret) {
    return hex(ByteView(secret.data(), secret.size()));
}
// What a vector says of keys that are worked out: the address and both private keys, and the
// public keys that follow from them.
void checkKeys(const bmc::Identity &made, const bmc::json::Value &row) {
    CHECK_EQ(made.address, row.at("address").toString());
    CHECK_EQ(hex(ByteView(made.keys.data(), 32)), row.at("signing").toString());
    CHECK_EQ(hex(ByteView(made.keys.data() + 32, 32)), row.at("encryption").toString());
    const auto keys = publicKeys(made);
    CHECK_EQ(base64(keys.signing), row.at("signingKey").toString());
    CHECK_EQ(base64(keys.encryption), row.at("encryptionKey").toString());
    CHECK_EQ(addressOf(keys), made.address);
}
// The same point as a compressed public key, written in full: 65 bytes.
Bytes inFull(const Bytes &key) {
    secp256k1_pubkey point;
    CHECK(secp256k1_ec_pubkey_parse(secp256k1_context_static, &point, key.data(), key.size()));
    Bytes full(65);
    size_t length = full.size();
    secp256k1_ec_pubkey_serialize(secp256k1_context_static, full.data(), &length, &point,
                                  SECP256K1_EC_UNCOMPRESSED);
    return full;
}
// The same address in another version.
std::string inVersion(const std::string &address, uint8_t version) {
    ntb_address decoded{};
    CHECK(ntb_address_decode(&decoded, address.c_str()));
    decoded.version = version;
    char text[NTB_ADDRESS_MAX_LENGTH + 1];
    ntb_address_encode(&decoded, text);
    return text;
}
// A signature of this digest by this private key, in 64 bytes, made with the library itself:
// signOwner signs for the owner's own address only.
Bytes signatureBy(const unsigned char *secret, const Bytes &digest) {
    // Making a signature takes a context of its own; checking one does not.
    secp256k1_context *context = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    secp256k1_ecdsa_signature signature;
    const int made =
        secp256k1_ecdsa_sign(context, &signature, digest.data(), secret, nullptr, nullptr);
    secp256k1_context_destroy(context);
    CHECK(made == 1);
    Bytes bytes(64);
    secp256k1_ecdsa_signature_serialize_compact(secp256k1_context_static, bytes.data(), &signature);
    return bytes;
}
// Whether these 64 bytes are a signature over this digest for this public key.
bool verifies(const Bytes &signature, const Bytes &digest, const Bytes &key) {
    secp256k1_pubkey point;
    secp256k1_ecdsa_signature parsed;
    CHECK(secp256k1_ec_pubkey_parse(secp256k1_context_static, &point, key.data(), key.size()));
    CHECK(secp256k1_ecdsa_signature_parse_compact(secp256k1_context_static, &parsed,
                                                  signature.data()));
    return secp256k1_ecdsa_verify(secp256k1_context_static, &parsed, digest.data(), &point) == 1;
}
OwnerRecord recordOf(const bmc::json::Value &record) {
    return {record.at("address").toString(),
            {fromBase64(record.at("signing")), fromBase64(record.at("encryption"))},
            fromBase64(record.at("signature"))};
}
// The seal of the vectors: its numbers in place of random ones.
Seal sealOf(const bmc::json::Value &row) {
    Seal seal;
    const auto contentKey = unhex(row.at("contentKey").toString());
    const auto ephemeral = unhex(row.at("ephemeral").toString());
    CHECK_EQ(contentKey.size(), size_t(32));
    CHECK_EQ(ephemeral.size(), size_t(32));
    std::memcpy(seal.contentKey.data(), contentKey.data(), 32);
    std::memcpy(seal.ephemeral.data(), ephemeral.data(), 32);
    seal.nonce = unhex(row.at("nonce").toString());
    return seal;
}
// The private keys of the readers of the seal.
std::vector<Bytes> secretsOf(const bmc::json::Value &row) {
    std::vector<Bytes> secrets;
    for (const auto &secret : row.at("secrets").items())
        secrets.push_back(unhex(secret.toString()));
    CHECK(!secrets.empty());
    return secrets;
}
// Whether the call is refused as a mistake of the caller.
template <class Call> bool refused(Call call) {
    try {
        call();
    } catch (const bmc::Error &e) {
        return e.code() == bmc::Code::Argument;
    }
    return false;
}
} // namespace

TEST(group_keys_coordinator) {
    const auto &rows = groupVectors().at("coordinators").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto made =
            coordinatorOf(groupPerson(row.at("owner").toString()), row.at("title").toString());
        CHECK(!made.chan);
        checkKeys(made, row);
    }
}

TEST(group_keys_private_chan) {
    const auto coordinator = coordinatorOf(groupPerson("alice"), "Friends");
    const auto &rows = groupVectors().at("privateChans").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto created = row.at("created").toInteger();
        const auto number = row.at("number").toInteger();
        std::vector<std::string> members;
        for (const auto &member : row.at("members").items())
            members.push_back(member.toString());
        const auto made = privateChan(coordinator, created, number, members);
        CHECK(made.chan);
        checkKeys(made, row);
        // The list of members counts, not the order it comes in.
        std::reverse(members.begin(), members.end());
        checkKeys(privateChan(coordinator, created, number, members), row);
    }
}

TEST(group_keys_public_chan) {
    const auto coordinator = coordinatorOf(groupPerson("alice"), "Friends").address;
    const auto &rows = groupVectors().at("publicChans").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto made =
            publicChan(coordinator, row.at("created").toInteger(), row.at("number").toInteger());
        CHECK(made.chan);
        checkKeys(made, row);
    }
}

TEST(group_keys_make_address) {
    const auto &people = groupVectors().at("people");
    CHECK(!people.keys().empty());
    for (const auto &name : people.keys()) {
        const auto &person = people.at(name);
        const auto address = person.at("address").toString();
        const PublicKeys keys{fromBase64(person.at("signingKey")),
                              fromBase64(person.at("encryptionKey"))};
        const auto other = groupPerson(name == "zoe" ? "alice" : "zoe").address;
        CHECK(isPublicKey(keys.signing));
        CHECK(isPublicKey(keys.encryption));
        CHECK(keysMake(address, keys));
        CHECK(!keysMake(address, {keys.encryption, keys.signing}));
        CHECK(!keysMake(other, keys));
        CHECK(!keysMake("BM-ben", keys));
        // An address is written as Bitmessage writes it.
        CHECK(!keysMake(address.substr(3), keys));
        for (const int version : {1, 2, 3, 4, 5})
            CHECK_EQ(keysMake(inVersion(address, uint8_t(version)), keys),
                     version >= 2 && version <= 4);
        const Bytes cut(keys.signing.begin(), keys.signing.begin() + 32);
        CHECK(!isPublicKey(cut));
        CHECK(!keysMake(address, {cut, keys.encryption}));
        CHECK(!keysMake(address, {keys.signing, cut}));
        CHECK(!isPublicKey(inFull(keys.signing)));
        CHECK(!keysMake(address, {inFull(keys.signing), keys.encryption}));
        CHECK(!keysMake(address, {keys.signing, inFull(keys.encryption)}));
    }
    CHECK(!isPublicKey({}));
    CHECK(!isPublicKey(Bytes(33, 0)));
}

TEST(group_keys_owner) {
    const auto &coordinators = groupVectors().at("coordinators").items();
    const auto coordinator = coordinators.at(0).at("address").toString(); // alice's "Friends"
    const auto another = coordinators.at(1).at("address").toString();
    const auto &rows = groupVectors().at("owners").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto created = row.at("created").toInteger();
        const auto record = recordOf(row.at("record"));
        CHECK(signOwner(groupPerson(row.at("owner").toString()), coordinator, created) == record);
        CHECK(ownerSigned(record, coordinator, created));
        // A reader takes the higher s too.
        auto changed = record;
        changed.signature = fromBase64(row.at("otherSignature"));
        CHECK(changed.signature != record.signature);
        CHECK(ownerSigned(changed, coordinator, created));

        CHECK(!ownerSigned(record, another, created));
        CHECK(!ownerSigned(record, coordinator, created + 1));
        changed = record;
        changed.address = groupPerson("zoe").address;
        CHECK(!ownerSigned(changed, coordinator, created));
        changed = record;
        std::swap(changed.keys.signing, changed.keys.encryption);
        CHECK(!ownerSigned(changed, coordinator, created));
        for (size_t i = 0; i < record.signature.size(); ++i) {
            changed = record;
            changed.signature[i] ^= 1;
            CHECK(!ownerSigned(changed, coordinator, created));
        }
        for (const size_t size : {0u, 63u, 65u}) {
            changed = record;
            changed.signature.resize(size);
            CHECK(!ownerSigned(changed, coordinator, created));
        }
        changed = record;
        changed.signature = Bytes(64, 0);
        CHECK(!ownerSigned(changed, coordinator, created));

        // The bytes the owner signs, as the vector has them; the owner's own signature is over
        // them.
        const auto digest = bmc::hash(bmc::Digest::Sha256, unhex(row.at("signed").toString()));
        CHECK(verifies(record.signature, digest, record.keys.signing));
        // Somebody else claims the group: their keys under the owner's address, and their signature
        // over those same bytes. Only one thing is wrong with that record: the keys do not make the
        // address.
        const auto forger = groupPerson("zoe");
        const OwnerRecord forged{record.address, publicKeys(forger),
                                 signatureBy(forger.keys.data(), digest)};
        CHECK(verifies(forged.signature, digest, forged.keys.signing));
        CHECK(!ownerSigned(forged, coordinator, created));
    }
}

TEST(group_keys_writers_refuse) {
    CHECK(refused([] { publicKey(Bytes(32, 0)); }));
    CHECK(refused([] { publicKey(Bytes(32, 0xff)); })); // above the order of the curve
    CHECK(refused([] { publicKey(Bytes(31, 1)); }));
    const auto alice = groupPerson("alice");
    const auto keys = publicKeys(alice);
    CHECK(refused([&] { addressOf({keys.signing, Bytes(33, 0)}); }));
    // The record says the owner's keys make the address; signing for another one would be refused.
    const auto zoe = groupPerson("zoe");
    CHECK(refused(
        [&] { signOwner(bmc::IdentityRef(zoe.address, false, alice.keys.data()), "BM-x", 1); }));
    const auto seal = Seal::draw();
    CHECK(refused([&] { wrapKey(seal.contentKey, seal.ephemeral, "x", {}); }));
    CHECK(refused([&] { wrapKey(seal.contentKey, seal.ephemeral, "x", {Bytes(33, 0)}); }));
    CHECK(refused([&] { wrapKey(seal.contentKey, seal.ephemeral, "x", {inFull(keys.signing)}); }));
    auto shortNonce = Seal::draw();
    shortNonce.nonce.pop_back();
    CHECK(refused([&] { sealBox("text", shortNonce, "x"); }));
    auto shortKey = Seal::draw();
    shortKey.contentKey = bmc::Secret(31);
    CHECK(refused([&] { sealBox("text", shortKey, "x"); }));
}

TEST(group_seal) {
    const auto &row = groupVectors().at("seal");
    const auto seal = sealOf(row);
    const auto associated = row.at("associated").toString();
    std::vector<Bytes> readers;
    for (const auto &reader : row.at("readers").items())
        readers.push_back(fromBase64(reader));
    const auto wraps = wrapKey(seal.contentKey, seal.ephemeral, associated, readers);
    CHECK_EQ(hex(wraps), row.at("wraps").toString());
    CHECK(wrapsWhole(wraps));
    // The entries stand in the order of their bytes, not of the readers.
    std::reverse(readers.begin(), readers.end());
    CHECK_EQ(hex(wrapKey(seal.contentKey, seal.ephemeral, associated, readers)), hex(wraps));

    const auto text = row.at("text").toString();
    const auto box = sealBox(text, seal, associated);
    CHECK_EQ(hex(box), row.at("box").toString());
    for (const auto &secret : secretsOf(row)) {
        const auto key = unwrapKey(wraps, associated, secret);
        CHECK(key.has_value());
        CHECK_EQ(hexOf(*key), row.at("contentKey").toString());
        const auto opened = openBox(box, *key, associated);
        CHECK(opened.has_value());
        CHECK_EQ(*opened, text);
    }
    CHECK(!unwrapKey(wraps, associated, unhex(row.at("stranger").toString())));
    // Nothing can be sealed too.
    const auto nothing = openBox(sealBox("", seal, associated), seal.contentKey, associated);
    CHECK(nothing && nothing->empty());
}

TEST(group_seal_refuses) {
    const auto &row = groupVectors().at("seal");
    const auto seal = sealOf(row);
    const auto associated = row.at("associated").toString();
    const auto another = associated + "0";
    const auto secret = secretsOf(row).at(0);
    const auto wraps = wrapKey(seal.contentKey, seal.ephemeral, associated, {publicKey(secret)});
    CHECK_EQ(wraps.size(), size_t(33 + 48));
    CHECK(unwrapKey(wraps, associated, secret).has_value());
    CHECK(!unwrapKey(wraps, another, secret));
    for (size_t i = 0; i < wraps.size(); ++i) {
        auto changed = wraps;
        changed[i] ^= 1;
        CHECK(!unwrapKey(changed, associated, secret));
    }
    // Keys that are none: a reader gives nothing and does not throw.
    CHECK(!unwrapKey(wraps, associated, Bytes(32, 0)));
    CHECK(!unwrapKey(wraps, associated, Bytes(32, 0xff)));
    CHECK(!unwrapKey(wraps, associated, ByteView(secret).first(31)));
    CHECK(!unwrapKey(wraps, associated, {}));

    const auto box = sealBox(row.at("text").toString(), seal, associated);
    CHECK(openBox(box, seal.contentKey, associated).has_value());
    CHECK(!openBox(box, seal.contentKey, another));
    for (size_t i = 0; i < box.size(); ++i) {
        auto changed = box;
        changed[i] ^= 1;
        CHECK(!openBox(changed, seal.contentKey, associated));
    }
    for (size_t size = 0; size < box.size(); ++size)
        CHECK(!openBox(ByteView(box).first(size), seal.contentKey, associated));
    CHECK(!openBox(box, bmc::Secret(31), associated));

    const auto all = unhex(row.at("wraps").toString());
    for (const size_t size : {0u, 33u, 80u, 82u}) {
        CHECK(!wrapsWhole(ByteView(all).first(size)));
        CHECK(!unwrapKey(ByteView(all).first(size), associated, secret));
    }
    CHECK(wrapsWhole(ByteView(all).first(81)));
    auto noPoint = all;
    std::fill(noPoint.begin(), noPoint.begin() + 33, uint8_t(0));
    CHECK(!wrapsWhole(noPoint));
    CHECK(!unwrapKey(noPoint, associated, secret));
}

TEST(group_seal_draws) {
    const auto one = Seal::draw();
    const auto two = Seal::draw();
    CHECK(hexOf(one.contentKey) != hexOf(two.contentKey));
    CHECK_EQ(one.nonce.size(), size_t(24));
    CHECK(one.nonce != two.nonce);
    CHECK(hexOf(one.ephemeral) != hexOf(two.ephemeral));

    const auto secret = secretsOf(groupVectors().at("seal")).at(0);
    const auto wraps = wrapKey(one.contentKey, one.ephemeral, "x", {publicKey(secret)});
    const auto key = unwrapKey(wraps, "x", secret);
    CHECK(key.has_value());
    const auto opened = openBox(sealBox("{}", one, "x"), *key, "x");
    CHECK(opened.has_value());
    CHECK_EQ(*opened, std::string("{}"));
}

TEST(group_keys_compressed) {
    const auto alice = groupPerson("alice");
    const auto identity = bmc::Wire::publicIdentity(alice);
    CHECK_EQ(identity.encryptionKey.size(), size_t(65));
    CHECK_EQ(compressed(identity.encryptionKey), publicKeys(alice).encryption);
    CHECK_EQ(compressed(identity.signingKey), publicKeys(alice).signing);
    // Anything but the 65 bytes of a point is the caller's mistake.
    CHECK(refused([&] { compressed({}); }));
    CHECK(refused([&] { compressed(publicKeys(alice).encryption); }));
    CHECK(refused([&] { compressed(Bytes(65, 4)); }));
}

TEST(group_keys_uncompressed) {
    for (int i = 1; i <= 100; ++i) {
        const auto key = publicKey(Bytes(32, uint8_t(i)));
        const auto full = uncompressed(key);
        CHECK_EQ(full, inFull(key)); // the 65 bytes of the same point
        CHECK_EQ(compressed(full), key);
    }
    // It is what Wire has of a person.
    const auto alice = groupPerson("alice");
    CHECK_EQ(uncompressed(publicKeys(alice).encryption),
             bmc::Wire::publicIdentity(alice).encryptionKey);
    // Only 33 bytes that are a point of the curve are a key here.
    const auto key = publicKey(Bytes(32, 1));
    CHECK(refused([] { uncompressed({}); }));
    CHECK(refused([] { uncompressed(Bytes(32, 2)); }));
    CHECK(refused([&] { uncompressed(inFull(key)); }));
    // No point: an x above the field's prime, an x without a y, and a first byte that says neither
    // even nor odd.
    Bytes high(33, 0xff);
    high[0] = 2;
    CHECK(refused([&] { uncompressed(high); }));
    Bytes rootless(33, 0);
    rootless[0] = 2;
    rootless[32] = 5;
    CHECK(refused([&] { uncompressed(rootless); }));
    auto marked = key;
    marked[0] = 4;
    CHECK(refused([&] { uncompressed(marked); }));
}
