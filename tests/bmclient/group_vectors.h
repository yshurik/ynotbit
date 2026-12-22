// The test vectors of docs/groups.md, for the tests of groups. tests/group_vectors.py makes them.
#pragma once
#include <bmc/json.h>
#include <bmc/test.h>
#include <string>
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
} // namespace bmc::test
