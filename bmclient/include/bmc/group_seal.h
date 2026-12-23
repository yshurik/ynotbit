// The wraps and the box of a group's state (docs/groups.md, "The wraps and the box"): the box holds
// what only some may read, and the wraps hand its content key to each of them.
#pragma once
#include <bmc/bytes.h>
#include <bmc/secret.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
// The random numbers that go into one state.
struct Seal {
    Secret contentKey{32};
    Bytes nonce = Bytes(24); // in front of the box
    Secret ephemeral{32};    // e of docs/groups.md
    static Seal draw();
};
// `readers`: public encryption keys.
Bytes wrapKey(const Secret &contentKey, const Secret &ephemeral, std::string_view associated,
              const std::vector<Bytes> &readers);
// Whether these can be wraps at all: E is a point, and one or more whole entries follow.
bool wrapsWhole(ByteView wraps);
// The content key, if one of the entries is for this private encryption key.
std::optional<Secret> unwrapKey(ByteView wraps, std::string_view associated, ByteView secret);
Bytes sealBox(std::string_view text, const Seal &seal, std::string_view associated);
// The text of a private group's box holds keys: whoever takes it wipes it.
std::optional<std::string> openBox(ByteView box, const Secret &contentKey,
                                   std::string_view associated);
} // namespace bmc::group
