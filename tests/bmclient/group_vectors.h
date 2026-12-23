// The test vectors of docs/groups.md, for the tests of groups. tests/group_vectors.py makes them.
#pragma once
#include <bmc/group_state.h>
#include <bmc/identity.h>
#include <bmc/json.h>
#include <bmc/test.h>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace bmc::test {
inline json::Value goldenJson(const char *file) {
    const auto text = readFile(std::string(BMC_GOLDEN_DIR) + "/" + file);
    auto document = json::parse(chars(text));
    if (!document)
        fail(__FILE__, __LINE__, std::string("cannot read ") + file);
    return std::move(*document);
}
// Each file is read and parsed once.
inline const json::Value &groupVectors() {
    static const json::Value vectors = goldenJson("groups.json");
    return vectors;
}
inline const json::Value &groupRuleVectors() {
    static const json::Value vectors = goldenJson("group-rules.json");
    return vectors;
}
// Somebody of `people`, with their address and private keys.
inline Identity groupPerson(const std::string &name) {
    const auto &person = groupVectors().at("people").at(name);
    Identity identity;
    identity.address = person.at("address").toString();
    const auto signing = unhex(person.at("signing").toString());
    const auto encryption = unhex(person.at("encryption").toString());
    if (signing.size() != 32 || encryption.size() != 32)
        fail(__FILE__, __LINE__, "no such person in the vectors: " + name);
    std::memcpy(identity.keys.data(), signing.data(), 32);
    std::memcpy(identity.keys.data() + 32, encryption.data(), 32);
    return identity;
}
// The vectors of the rules call people by their names.
inline std::string addressNamed(const std::string &name) {
    const auto &address = groupRuleVectors().at("people").at(name);
    CHECK(address.isString());
    return address.toString();
}
inline group::Kind kindNamed(const json::Value &name) {
    return name.equalsString("public") ? group::Kind::Public : group::Kind::Private;
}
// `text` with the first `what` in it replaced.
inline std::string replaced(std::string text, std::string_view what, std::string_view with) {
    const auto at = text.find(what);
    CHECK(at != std::string::npos);
    return text.replace(at, what.size(), with);
}
} // namespace bmc::test
