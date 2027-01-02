// Interactive cards for bots and mini apps (docs/mini-apps.md). Plain C++, no Qt: parsed and
// checked here, drawn by CardView in the app.
#pragma once
#include <array>
#include <bmc/bytes.h>
#include <bmc/json.h>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bmc {
inline constexpr int kCardVersion = 1;
inline constexpr size_t kCardMaxBlocks = 200;
inline constexpr size_t kCardMaxJsonBytes = 64 * 1024;
inline constexpr size_t kCardMaxTextChars = 4000;
inline constexpr size_t kCardMaxImages = 20;
inline constexpr size_t kCardMaxImageBytes = 64 * 1024;
inline constexpr int kCardMaxImageDim = 1024;
inline constexpr int kCardMaxBoardDim = 20;
inline constexpr int kCardMaxBoardCells = 400;
inline constexpr size_t kCardMaxCellTextChars = 4;
inline constexpr int kCardMinPictureSize = 64;
inline constexpr int kCardMaxPictureSize = 400;
inline constexpr int kCardDefaultPictureSize = 160;
inline constexpr int kCardMaxFieldLines = 20;

inline constexpr std::array<std::string_view, 16> kCardPaletteNames = {
    "text", "muted", "accent", "good", "bad", "warn", "light", "dark",
    "c1",   "c2",    "c3",     "c4",   "c5",  "c6",   "c7",    "c8",
};

bool isCardPaletteName(std::string_view name);
bool isCardAssetSrc(std::string_view src);

struct CardDataImage {
    std::string mime; // "image/png" or "image/jpeg"
    Bytes bytes;
};

// Decodes a data:image/png;base64,… or data:image/jpeg;base64,… URI, enforcing the 64 KiB byte
// limit, magic bytes, and (where present in headers) the 1024x1024 dimension limit.
std::optional<CardDataImage> parseCardDataUri(std::string_view src);

enum class CardBlockType {
    Text,
    Image,
    Table,
    Bar,
    Field,
    Choice,
    Check,
    Picture,
    Button,
    Row,
    Board,
};

enum class CardButtonStyle { Normal, Primary, Danger };

struct CardOption {
    std::string id;
    std::string text;
};

struct CardBoardCell {
    std::string text; // up to 4 Unicode code points
    std::string img;  // optional asset: or data: URI
    std::string bg;   // optional palette name
    std::string fg;   // optional palette name
    bool mark = false;
    bool tap = true;
};

struct CardBlock {
    CardBlockType type = CardBlockType::Text;
    std::string id;
    std::string text;
    std::string label;
    std::string src;
    std::string alt;
    int size = 0; // image: 0 = natural; picture: 64..400 (default 160)
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
    double value = 0;
    double max = 0;
    int lines = 1;
    int maxChars = 0;
    std::string stringValue;
    std::vector<std::string> listValue;
    bool boolValue = false;
    bool multi = false;
    bool reset = false;
    std::vector<CardOption> options;
    CardButtonStyle style = CardButtonStyle::Normal;
    bool enabled = true;
    std::vector<CardBlock> children; // row only, one level deep
    int cols = 0;
    int rowsCount = 0;
    std::vector<CardBoardCell> cells;
};

struct Card {
    int version = kCardVersion;
    std::string id;
    std::vector<CardBlock> blocks;
    // Set when at least one block had an unrecognised "type" and was skipped.
    bool hasUnknown = false;
};

struct CardParseResult {
    std::optional<Card> card;
    std::string error;
    explicit operator bool() const {
        return card.has_value();
    }
};

// Parses and validates a standalone card JSON document.
CardParseResult parseCard(std::string_view jsonText);

// Extracts and validates the optional "card" member from a bot trailer's JSON object. Returns
// nullopt if the trailer has no "card" member or if the card is invalid.
std::optional<Card> parseCardFromTrailer(std::string_view trailerJson);

// Formats the chat reply sent back to a bot when the user presses a button or a board cell on a
// bot card:
//   ▶ <label>
//   card: {"v":1,"to":"<card id>","button":"<id>","values":{...}}
//   card: {"v":1,"to":"<card id>","board":"<id>","cell":<index>,"values":{...}}
std::string formatCardButtonReply(std::string_view cardId, std::string_view buttonId,
                                  std::string_view buttonText,
                                  const std::map<std::string, json::Value> &values);
std::string formatCardBoardReply(std::string_view cardId, std::string_view boardId, int cell,
                                 std::string_view label,
                                 const std::map<std::string, json::Value> &values);
} // namespace bmc
