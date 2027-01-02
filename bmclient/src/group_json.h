// What the documents of a group are made of (docs/groups.md, "How things are written"): compact
// JSON with its members in order, readers that take a value only when it is exactly what it should
// be, and what a writer says when it is asked for something that a reader would refuse. For the
// state and the messages.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_state.h>
#include <bmc/json.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sodium.h>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
constexpr int64_t kMaxNumber = (int64_t(1) << 53) - 1; // of `created`, `rev`, `number` and times

// For whoever writes the caller, so it is not translated.
void refuseUnless(bool ok, const char *what);
size_t codePoints(std::string_view utf8);
std::string truncateCodePoints(std::string_view utf8, size_t maxPoints);
std::string compactJson(const json::Value &value);
std::string doorJson(std::string_view cardJson);
std::optional<std::string> readDoorObject(const json::Value &value);

// What may hold the chan's key: wiped when it goes, also when something returns early or throws.
template <class T> struct Wiped {
    T value;
    ~Wiped() {
        sodium_memzero(value.data(), value.size());
    }
};

// One object, its members in the order they are added. What it holds is wiped when it goes, and
// when it moves to a larger buffer: the box of a private group has the chan's key.
class ObjectWriter {
  public:
    ObjectWriter() = default;
    ~ObjectWriter();
    ObjectWriter(const ObjectWriter &) = delete;
    ObjectWriter &operator=(const ObjectWriter &) = delete;

    void text(std::string_view name, std::string_view value);
    void number(std::string_view name, int64_t value);
    void boolean(std::string_view name, bool value);
    void bytes(std::string_view name, ByteView value);      // in base64
    void raw(std::string_view name, std::string_view json); // a piece of JSON that is ready
    std::string take(); // the whole object, and the writer is done with

  private:
    void member(std::string_view name); // what stands before a value
    void add(std::string_view more);
    std::string out_ = "{";
};
std::string textList(const std::vector<std::string> &texts); // ["a","b"]
std::string limitsJson(const Limits &limits);
Bytes tagBytes(const std::vector<Tag> &tags); // 8 bytes each
const char *kindName(Kind kind);              // "private" or "public"
// The members that every document of a group begins with: "app", "type" and "version" 1.
void startDocument(ObjectWriter &document, std::string_view type);

// Each gives nullopt for anything but what it is asked for.
std::optional<int64_t> readNumber(const json::Value &value, int64_t min, int64_t max); // whole
std::optional<Bytes> readBytes(const json::Value &value);                // base64 of any length
std::optional<Bytes> readBytes(const json::Value &value, size_t length); // exactly so many
std::optional<Bytes> readRecords(const json::Value &value, size_t size); // whole records of `size`
std::optional<std::string> readAddress(const json::Value &value);
std::optional<Bytes> readPublicKey(const json::Value &value);
std::optional<std::string> readTitle(const json::Value &value);
std::optional<std::string> readGroupName(const json::Value &value); // "+friends"
std::optional<Limits> readLimits(const json::Value &value);         // capped at the highest
std::optional<std::vector<Tag>> readTags(const json::Value &value); // whole tags of 8 bytes
std::optional<Kind> readKind(const json::Value &value);
// Whether a document says so itself: "app", "type" and "version" 1.
bool isDocument(const json::Value &document, std::string_view type);
} // namespace bmc::group
