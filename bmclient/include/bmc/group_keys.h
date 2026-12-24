// The keys of a group and the record that says who owns it (docs/groups.md, "Keys" and "The owner's
// signature"). Every member's program has to work out the same.
#pragma once
#include <bmc/bytes.h>
#include <bmc/identity.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
// The group's own address. Everything here is worked out as docs/groups.md says, "Keys".
Identity coordinatorOf(IdentityRef owner, std::string_view title);
// `members`: all addresses on the list, the owner's among them, in any order.
Identity privateChan(IdentityRef coordinator, int64_t created, int64_t number,
                     std::vector<std::string> members);
Identity publicChan(std::string_view coordinator, int64_t created, int64_t number);

struct PublicKeys {
    Bytes signing, encryption; // 33 bytes each (compressed)
    bool operator==(const PublicKeys &) const = default;
};
Bytes publicKey(ByteView secret); // of 32 bytes; throws if they are no private key
PublicKeys publicKeys(IdentityRef identity);
// The 33 bytes of a public key that Wire gives with 65; throws for what is no public key.
Bytes compressed(ByteView point);
// The 65 bytes that Wire wants of a public key of 33. Throws Error(Argument) for what is none.
Bytes uncompressed(ByteView key);
// Whether 33 bytes are a public key: a point of the curve.
bool isPublicKey(ByteView key);
// The version 4 address of two public keys. A member finds the address of a private chan so.
std::string addressOf(const PublicKeys &keys);
// Whether they are the keys of this address, of any version.
bool keysMake(std::string_view address, const PublicKeys &keys);

struct OwnerRecord {
    std::string address;
    PublicKeys keys;
    Bytes signature; // 64 bytes, r and s
    bool operator==(const OwnerRecord &) const = default;
};
OwnerRecord signOwner(IdentityRef owner, std::string_view coordinator, int64_t created);
bool ownerSigned(const OwnerRecord &record, std::string_view coordinator, int64_t created);
} // namespace bmc::group
