#include <algorithm>
#include <bmc/error.h>
#include <bmc/group_keys.h>
#include <bmc/group_seal.h>
#include <bmc/random.h>
#include <cstring>
#include <secp256k1.h>
#include <secp256k1_ecdh.h>
#include <sodium.h>
#include <utility>

namespace bmc::group {
namespace {
// XChaCha20-Poly1305: a key of 32 bytes, a nonce of 24 and a tag of 16.
constexpr size_t kKey = crypto_aead_xchacha20poly1305_ietf_KEYBYTES;
constexpr size_t kNonce = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
constexpr size_t kTag = crypto_aead_xchacha20poly1305_ietf_ABYTES;
constexpr size_t kPoint = 33;          // E, a public key
constexpr size_t kEntry = kKey + kTag; // the content key, sealed for one reader

// The point of a public key; false for anything else.
bool parsePoint(secp256k1_pubkey &point, ByteView key) {
    // Only kPoint bytes go to the library, which ends the program on a null pointer.
    return key.size() == kPoint &&
           secp256k1_ec_pubkey_parse(secp256k1_context_static, &point, key.data(), key.size()) == 1;
}
// E as a point, if these are whole wraps: E and one entry or more.
bool readWraps(ByteView wraps, secp256k1_pubkey &ephemeral) {
    return wraps.size() >= kPoint + kEntry && (wraps.size() - kPoint) % kEntry == 0 &&
           parsePoint(ephemeral, wraps.first(kPoint));
}

// The hash step of the key agreement: the x coordinate as it is, to be hashed with the rest.
int onlyX(unsigned char *out, const unsigned char *x32, const unsigned char *, void *) {
    std::memcpy(out, x32, 32);
    return 1;
}
// k of docs/groups.md is the first 32 bytes of what this gives: SHA-512("ynotbit group wrap v1" ||
// E || P || x), x the x coordinate of `secret` times `point`. The writer multiplies e by P, a
// reader its own private key by E, and both get the same x.
Secret wrappingKey(const unsigned char *secret, const secp256k1_pubkey &point,
                   ByteView ephemeralPublic, ByteView readerPublic) {
    Secret x(32), digest(crypto_hash_sha512_BYTES);
    if (!secp256k1_ecdh(secp256k1_context_static, x.data(), &point, secret, onlyX, nullptr))
        throw Error(Code::Internal, "key agreement failed");
    crypto_hash_sha512_state sha;
    crypto_hash_sha512_init(&sha);
    for (const auto part : {view("ynotbit group wrap v1"), ephemeralPublic, readerPublic,
                            ByteView(x.data(), x.size())})
        crypto_hash_sha512_update(&sha, part.data(), part.size());
    crypto_hash_sha512_final(&sha, digest.data());
    sodium_memzero(&sha, sizeof sha);
    return digest;
}
} // namespace

Seal Seal::draw() {
    Seal seal;
    randomBytes(seal.contentKey.data(), seal.contentKey.size());
    randomBytes(seal.nonce.data(), seal.nonce.size());
    // e has to be a private key: not 0 and below the order of the curve.
    do
        randomBytes(seal.ephemeral.data(), seal.ephemeral.size());
    while (!secp256k1_ec_seckey_verify(secp256k1_context_static, seal.ephemeral.data()));
    return seal;
}

Bytes wrapKey(const Secret &contentKey, const Secret &ephemeral, std::string_view associated,
              const std::vector<Bytes> &readers) {
    if (contentKey.size() != kKey || readers.empty())
        throw Error(Code::Argument, "wraps take a content key of 32 bytes and a reader or more");
    const Bytes ephemeralPublic = publicKey(ByteView(ephemeral.data(), ephemeral.size())); // E
    // Every k is used once, so its nonce can be all zeros.
    const unsigned char nonce[kNonce] = {};
    std::vector<Bytes> entries;
    for (const auto &reader : readers) {
        secp256k1_pubkey point;
        if (!parsePoint(point, reader))
            throw Error(Code::Argument, "a reader's key is not a public key");
        const auto k = wrappingKey(ephemeral.data(), point, ephemeralPublic, reader);
        Bytes entry(kEntry);
        crypto_aead_xchacha20poly1305_ietf_encrypt(entry.data(), nullptr, contentKey.data(),
                                                   contentKey.size(), view(associated).data(),
                                                   associated.size(), nullptr, nonce, k.data());
        entries.push_back(std::move(entry));
    }
    // In the order of their bytes, which says nothing about whose they are.
    std::sort(entries.begin(), entries.end());
    Bytes wraps = ephemeralPublic;
    for (const auto &entry : entries)
        append(wraps, entry);
    return wraps;
}

bool wrapsWhole(ByteView wraps) {
    secp256k1_pubkey ephemeral;
    return readWraps(wraps, ephemeral);
}

std::optional<Secret> unwrapKey(ByteView wraps, std::string_view associated, ByteView secret) {
    secp256k1_pubkey ephemeral;
    if (!readWraps(wraps, ephemeral) || secret.size() != 32 ||
        !secp256k1_ec_seckey_verify(secp256k1_context_static, secret.data()))
        return {};
    // k is worked out once. Nothing says which entry is for this key, so every one is tried.
    const auto k = wrappingKey(secret.data(), ephemeral, wraps.first(kPoint), publicKey(secret));
    const unsigned char nonce[kNonce] = {};
    Secret contentKey(kKey);
    for (auto entry = wraps.subspan(kPoint); !entry.empty(); entry = entry.subspan(kEntry))
        if (crypto_aead_xchacha20poly1305_ietf_decrypt(
                contentKey.data(), nullptr, nullptr, entry.data(), kEntry, view(associated).data(),
                associated.size(), nonce, k.data()) == 0)
            return contentKey;
    return {};
}

Bytes sealBox(std::string_view text, const Seal &seal, std::string_view associated) {
    if (seal.contentKey.size() != kKey || seal.nonce.size() != kNonce)
        throw Error(Code::Argument, "a box takes a content key of 32 bytes and a nonce of 24");
    Bytes box = seal.nonce;
    box.resize(kNonce + text.size() + kTag);
    crypto_aead_xchacha20poly1305_ietf_encrypt(
        box.data() + kNonce, nullptr, view(text).data(), text.size(), view(associated).data(),
        associated.size(), nullptr, seal.nonce.data(), seal.contentKey.data());
    return box;
}

std::optional<std::string> openBox(ByteView box, const Secret &contentKey,
                                   std::string_view associated) {
    if (contentKey.size() != kKey || box.size() < kNonce + kTag)
        return {};
    const auto sealed = box.subspan(kNonce);
    std::string text(sealed.size() - kTag, '\0');
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(reinterpret_cast<unsigned char *>(text.data()),
                                                   nullptr, nullptr, sealed.data(), sealed.size(),
                                                   view(associated).data(), associated.size(),
                                                   box.data(), contentKey.data()) != 0)
        return {};
    return text; // moved, not copied: no second copy of what may hold keys
}
} // namespace bmc::group
