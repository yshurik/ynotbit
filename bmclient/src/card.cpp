#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/card.h>
#include <bmc/text.h>
#include <cmath>
#include <cstdio>
#include <set>

namespace bmc {
namespace {
constexpr size_t kMaxRawCardBytes = 2 * 1024 * 1024;
constexpr std::string_view kPngPrefix = "data:image/png;base64,";
constexpr std::string_view kJpegPrefix = "data:image/jpeg;base64,";
constexpr std::string_view kDataImagePrefix = "data:image/";
// 64 KiB of binary data encodes to ceil(65536 / 3) * 4 = 87384 base64 characters.
constexpr size_t kMaxImageBase64Chars = ((kCardMaxImageBytes + 2) / 3) * 4;

size_t countCodePoints(std::string_view utf8) {
    size_t count = 0;
    size_t pos = 0;
    while (pos < utf8.size()) {
        const size_t len = text::sequenceLength(utf8.substr(pos));
        pos += len ? len : 1;
        ++count;
    }
    return count;
}

bool endsWithAsciiLower(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size())
        return false;
    const size_t start = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        char c = s[start + i];
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
        if (c != suffix[i])
            return false;
    }
    return true;
}

bool checkPngDimensions(ByteView bytes) {
    static constexpr uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (bytes.size() < 24)
        return false;
    for (size_t i = 0; i < 8; ++i)
        if (bytes[i] != kSig[i])
            return false;
    // The first chunk must be IHDR (length 13, type "IHDR", followed by 4-byte width and height).
    if (bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R')
        return false;
    const uint64_t width = getBE(bytes.subspan(16, 4));
    const uint64_t height = getBE(bytes.subspan(20, 4));
    return width >= 1 && width <= uint64_t(kCardMaxImageDim) && height >= 1 &&
           height <= uint64_t(kCardMaxImageDim);
}

bool checkJpegDimensions(ByteView bytes) {
    if (bytes.size() < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8 || bytes[2] != 0xFF)
        return false;
    size_t i = 2;
    while (i + 1 < bytes.size()) {
        if (bytes[i] != 0xFF)
            return true; // entropy-coded data or non-marker; leave full decode to QImageReader
        while (i < bytes.size() && bytes[i] == 0xFF)
            ++i;
        if (i >= bytes.size())
            break;
        const uint8_t marker = bytes[i++];
        if (marker == 0xD9 || marker == 0xDA) // EOI or SOS
            break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) // standalone markers
            continue;
        if (i + 1 >= bytes.size())
            return false;
        const size_t segLen = size_t(getBE(bytes.subspan(i, 2)));
        if (segLen < 2 || i + segLen > bytes.size())
            return false;
        // Start of Frame markers (baseline, extended, progressive, etc., excluding DHT/DAC/JPG).
        const bool isSof = (marker >= 0xC0 && marker <= 0xC3) ||
                           (marker >= 0xC5 && marker <= 0xC7) ||
                           (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF);
        if (isSof) {
            if (segLen < 7)
                return false;
            const uint64_t height = getBE(bytes.subspan(i + 3, 2));
            const uint64_t width = getBE(bytes.subspan(i + 5, 2));
            return width >= 1 && width <= uint64_t(kCardMaxImageDim) && height >= 1 &&
                   height <= uint64_t(kCardMaxImageDim);
        }
        i += segLen;
    }
    return true;
}

// Counts the bytes of rawJson while treating any JSON string literal starting with "data:image/" as
// empty ("") so base64 pictures do not eat the 64 KiB JSON budget.
size_t rawJsonBytesWithoutData(std::string_view rawJson) {
    size_t total = 0;
    size_t i = 0;
    while (i < rawJson.size()) {
        if (rawJson[i] != '"') {
            ++total;
            ++i;
            continue;
        }
        const size_t start = i++;
        bool escaped = false;
        while (i < rawJson.size()) {
            const char c = rawJson[i++];
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                break;
            }
        }
        const auto inner = rawJson.substr(start + 1, i > start + 1 ? i - start - 2 : 0);
        if (inner.starts_with(kDataImagePrefix) || inner.starts_with("data:image\\/"))
            total += 2; // count only the enclosing quotes
        else
            total += (i - start);
    }
    return total;
}

// Estimates the compact JSON byte size of a parsed Value while excluding "data:image/..." payloads.
size_t valueJsonBytesWithoutData(const json::Value &v) {
    switch (v.type()) {
    case json::Value::Type::Undefined:
    case json::Value::Type::Null:
        return 4;
    case json::Value::Type::Bool:
        return v.toBool() ? 4 : 5;
    case json::Value::Type::Number:
        return 8;
    case json::Value::Type::String: {
        const auto s = v.toString();
        if (std::string_view(s).starts_with(kDataImagePrefix))
            return 2;
        return json::quote(s).size();
    }
    case json::Value::Type::Array: {
        size_t sum = 2;
        for (size_t i = 0; i < v.items().size(); ++i) {
            if (i > 0)
                ++sum;
            sum += valueJsonBytesWithoutData(v.items()[i]);
        }
        return sum;
    }
    case json::Value::Type::Object: {
        size_t sum = 2;
        for (size_t i = 0; i < v.keys().size(); ++i) {
            if (i > 0)
                ++sum;
            sum += json::quote(v.keys()[i]).size() + 1 + valueJsonBytesWithoutData(v.values()[i]);
        }
        return sum;
    }
    }
    return 0;
}

bool isWholeNumber(const json::Value &v, int64_t &out) {
    if (!v.isNumber())
        return false;
    const double d = v.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d)
        return false;
    const int64_t i = v.toInteger(INT64_MIN);
    if (i == INT64_MIN && d != double(INT64_MIN))
        return false;
    out = i;
    return true;
}

struct ParseState {
    size_t blockCount = 0;
    std::set<std::string> seenImages;
    bool hasUnknown = false;
    std::string error;
};

bool validateImageSrc(std::string_view src, ParseState &state) {
    const std::string key(src);
    if (state.seenImages.find(key) != state.seenImages.end())
        return true;
    if (state.seenImages.size() >= kCardMaxImages) {
        state.error = "Card has too many images";
        return false;
    }
    if (isCardAssetSrc(src)) {
        state.seenImages.insert(key);
        return true;
    }
    if (parseCardDataUri(src).has_value()) {
        state.seenImages.insert(key);
        return true;
    }
    state.error = "Invalid card image source";
    return false;
}

bool parseBlock(const json::Value &obj, int depth, ParseState &state, std::vector<CardBlock> &out) {
    if (!obj.isObject()) {
        state.error = "Card block must be an object";
        return false;
    }
    if (state.blockCount >= kCardMaxBlocks) {
        state.error = "Card exceeds maximum block count";
        return false;
    }
    ++state.blockCount;

    const auto &typeVal = obj.at("type");
    if (!typeVal.isString() || typeVal.toString().empty()) {
        state.error = "Card block is missing a string type";
        return false;
    }
    const std::string type = typeVal.toString();

    CardBlock block;
    if (type == "text") {
        block.type = CardBlockType::Text;
        const auto &t = obj.at("text");
        if (!t.isString()) {
            state.error = "Text block requires a string text";
            return false;
        }
        block.text = t.toString();
        if (countCodePoints(block.text) > kCardMaxTextChars) {
            state.error = "Text block exceeds 4000 characters";
            return false;
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "image") {
        block.type = CardBlockType::Image;
        const auto &src = obj.at("src");
        if (!src.isString() || !validateImageSrc(src.toString(), state))
            return false;
        block.src = src.toString();
        if (const auto &alt = obj.at("alt"); !alt.isUndefined()) {
            if (!alt.isString()) {
                state.error = "Image alt must be a string";
                return false;
            }
            block.alt = alt.toString();
        }
        if (const auto &sz = obj.at("size"); !sz.isUndefined()) {
            int64_t n = 0;
            if (!isWholeNumber(sz, n) || n < 1 || n > kCardMaxImageDim) {
                state.error = "Image size must be between 1 and 1024";
                return false;
            }
            block.size = int(n);
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "table") {
        block.type = CardBlockType::Table;
        if (const auto &header = obj.at("header"); !header.isUndefined()) {
            if (!header.isArray()) {
                state.error = "Table header must be an array";
                return false;
            }
            for (const auto &cell : header.items()) {
                if (!cell.isString()) {
                    state.error = "Table header cells must be strings";
                    return false;
                }
                block.header.push_back(cell.toString());
            }
        }
        const auto &rows = obj.at("rows");
        if (!rows.isArray()) {
            state.error = "Table rows must be an array";
            return false;
        }
        for (const auto &rowVal : rows.items()) {
            if (!rowVal.isArray()) {
                state.error = "Table row must be an array";
                return false;
            }
            std::vector<std::string> row;
            row.reserve(rowVal.items().size());
            for (const auto &cell : rowVal.items()) {
                if (!cell.isString()) {
                    state.error = "Table cells must be strings";
                    return false;
                }
                row.push_back(cell.toString());
            }
            block.rows.push_back(std::move(row));
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "bar") {
        block.type = CardBlockType::Bar;
        if (const auto &lbl = obj.at("label"); !lbl.isUndefined()) {
            if (!lbl.isString()) {
                state.error = "Bar label must be a string";
                return false;
            }
            block.label = lbl.toString();
        }
        const auto &val = obj.at("value");
        const auto &mx = obj.at("max");
        if (!val.isNumber() || !mx.isNumber()) {
            state.error = "Bar value and max must be numbers";
            return false;
        }
        block.value = val.toDouble();
        block.max = mx.toDouble();
        if (!std::isfinite(block.value) || !std::isfinite(block.max) || block.max <= 0) {
            state.error = "Bar max must be positive";
            return false;
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "field") {
        block.type = CardBlockType::Field;
        const auto &id = obj.at("id");
        if (!id.isString() || id.toString().empty()) {
            state.error = "Field requires a non-empty id";
            return false;
        }
        block.id = id.toString();
        if (const auto &lbl = obj.at("label"); !lbl.isUndefined()) {
            if (!lbl.isString()) {
                state.error = "Field label must be a string";
                return false;
            }
            block.label = lbl.toString();
        }
        if (const auto &lines = obj.at("lines"); !lines.isUndefined()) {
            int64_t n = 0;
            if (!isWholeNumber(lines, n) || n < 1 || n > kCardMaxFieldLines) {
                state.error = "Field lines must be between 1 and 20";
                return false;
            }
            block.lines = int(n);
        }
        if (const auto &mx = obj.at("max"); !mx.isUndefined()) {
            int64_t n = 0;
            if (!isWholeNumber(mx, n) || n < 1 || n > int64_t(kCardMaxTextChars)) {
                state.error = "Field max must be between 1 and 4000";
                return false;
            }
            block.maxChars = int(n);
        }
        if (const auto &val = obj.at("value"); !val.isUndefined()) {
            if (!val.isString()) {
                state.error = "Field value must be a string";
                return false;
            }
            block.stringValue = val.toString();
        }
        if (const auto &reset = obj.at("reset"); !reset.isUndefined()) {
            if (!reset.isBool()) {
                state.error = "Field reset must be a boolean";
                return false;
            }
            block.reset = reset.toBool();
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "choice") {
        block.type = CardBlockType::Choice;
        const auto &id = obj.at("id");
        if (!id.isString() || id.toString().empty()) {
            state.error = "Choice requires a non-empty id";
            return false;
        }
        block.id = id.toString();
        if (const auto &lbl = obj.at("label"); !lbl.isUndefined()) {
            if (!lbl.isString()) {
                state.error = "Choice label must be a string";
                return false;
            }
            block.label = lbl.toString();
        }
        if (const auto &multi = obj.at("multi"); !multi.isUndefined()) {
            if (!multi.isBool()) {
                state.error = "Choice multi must be a boolean";
                return false;
            }
            block.multi = multi.toBool();
        }
        const auto &opts = obj.at("options");
        if (!opts.isArray() || opts.items().empty()) {
            state.error = "Choice requires a non-empty options array";
            return false;
        }
        for (const auto &opt : opts.items()) {
            if (!opt.isObject()) {
                state.error = "Choice option must be an object";
                return false;
            }
            const auto &oid = opt.at("id");
            const auto &otext = opt.at("text");
            if (!oid.isString() || oid.toString().empty() || !otext.isString()) {
                state.error = "Choice option requires string id and text";
                return false;
            }
            block.options.push_back({oid.toString(), otext.toString()});
        }
        if (const auto &val = obj.at("value"); !val.isUndefined()) {
            if (block.multi) {
                if (!val.isArray()) {
                    state.error = "Multi choice value must be an array of strings";
                    return false;
                }
                for (const auto &item : val.items()) {
                    if (!item.isString()) {
                        state.error = "Multi choice value items must be strings";
                        return false;
                    }
                    block.listValue.push_back(item.toString());
                }
            } else {
                if (!val.isString()) {
                    state.error = "Choice value must be a string";
                    return false;
                }
                block.stringValue = val.toString();
            }
        }
        if (const auto &reset = obj.at("reset"); !reset.isUndefined()) {
            if (!reset.isBool()) {
                state.error = "Choice reset must be a boolean";
                return false;
            }
            block.reset = reset.toBool();
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "check") {
        block.type = CardBlockType::Check;
        const auto &id = obj.at("id");
        if (!id.isString() || id.toString().empty()) {
            state.error = "Check requires a non-empty id";
            return false;
        }
        block.id = id.toString();
        if (const auto &t = obj.at("text"); !t.isUndefined()) {
            if (!t.isString()) {
                state.error = "Check text must be a string";
                return false;
            }
            block.text = t.toString();
        }
        if (const auto &val = obj.at("value"); !val.isUndefined()) {
            if (!val.isBool()) {
                state.error = "Check value must be a boolean";
                return false;
            }
            block.boolValue = val.toBool();
        }
        if (const auto &reset = obj.at("reset"); !reset.isUndefined()) {
            if (!reset.isBool()) {
                state.error = "Check reset must be a boolean";
                return false;
            }
            block.reset = reset.toBool();
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "picture") {
        block.type = CardBlockType::Picture;
        const auto &id = obj.at("id");
        if (!id.isString() || id.toString().empty()) {
            state.error = "Picture requires a non-empty id";
            return false;
        }
        block.id = id.toString();
        block.size = kCardDefaultPictureSize;
        if (const auto &lbl = obj.at("label"); !lbl.isUndefined()) {
            if (!lbl.isString()) {
                state.error = "Picture label must be a string";
                return false;
            }
            block.label = lbl.toString();
        }
        if (const auto &sz = obj.at("size"); !sz.isUndefined()) {
            int64_t n = 0;
            if (!isWholeNumber(sz, n) || n < kCardMinPictureSize || n > kCardMaxPictureSize) {
                state.error = "Picture size must be between 64 and 400";
                return false;
            }
            block.size = int(n);
        }
        if (const auto &reset = obj.at("reset"); !reset.isUndefined()) {
            if (!reset.isBool()) {
                state.error = "Picture reset must be a boolean";
                return false;
            }
            block.reset = reset.toBool();
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "button") {
        block.type = CardBlockType::Button;
        const auto &id = obj.at("id");
        const auto &t = obj.at("text");
        if (!id.isString() || id.toString().empty() || !t.isString() || t.toString().empty()) {
            state.error = "Button requires non-empty id and text";
            return false;
        }
        block.id = id.toString();
        block.text = t.toString();
        if (const auto &st = obj.at("style"); !st.isUndefined()) {
            if (!st.isString()) {
                state.error = "Button style must be a string";
                return false;
            }
            const auto s = st.toString();
            if (s == "primary")
                block.style = CardButtonStyle::Primary;
            else if (s == "normal")
                block.style = CardButtonStyle::Normal;
            else if (s == "danger")
                block.style = CardButtonStyle::Danger;
            else {
                state.error = "Unknown button style";
                return false;
            }
        }
        if (const auto &en = obj.at("enabled"); !en.isUndefined()) {
            if (!en.isBool()) {
                state.error = "Button enabled must be a boolean";
                return false;
            }
            block.enabled = en.toBool();
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "row") {
        if (depth >= 1) {
            state.error = "Rows cannot be nested";
            return false;
        }
        block.type = CardBlockType::Row;
        const auto &children = obj.at("blocks");
        if (!children.isArray()) {
            state.error = "Row requires a blocks array";
            return false;
        }
        for (const auto &child : children.items()) {
            if (!parseBlock(child, depth + 1, state, block.children))
                return false;
        }
        out.push_back(std::move(block));
        return true;
    }

    if (type == "board") {
        block.type = CardBlockType::Board;
        const auto &id = obj.at("id");
        if (!id.isString() || id.toString().empty()) {
            state.error = "Board requires a non-empty id";
            return false;
        }
        block.id = id.toString();
        int64_t cols = 0, rows = 0;
        if (!isWholeNumber(obj.at("cols"), cols) || !isWholeNumber(obj.at("rows"), rows) ||
            cols < 1 || cols > kCardMaxBoardDim || rows < 1 || rows > kCardMaxBoardDim ||
            cols * rows > kCardMaxBoardCells) {
            state.error = "Board dimensions must be 1..20 with at most 400 cells";
            return false;
        }
        block.cols = int(cols);
        block.rowsCount = int(rows);
        const auto &cells = obj.at("cells");
        if (!cells.isArray() || cells.items().size() > size_t(cols * rows)) {
            state.error = "Board cells must be an array of at most cols * rows entries";
            return false;
        }
        block.cells.reserve(size_t(cols * rows));
        for (const auto &cellVal : cells.items()) {
            if (!cellVal.isObject()) {
                state.error = "Board cell must be an object";
                return false;
            }
            CardBoardCell cell;
            if (const auto &t = cellVal.at("t"); !t.isUndefined()) {
                if (!t.isString() || countCodePoints(t.toString()) > kCardMaxCellTextChars) {
                    state.error = "Board cell text must be a string of at most 4 characters";
                    return false;
                }
                cell.text = t.toString();
            }
            if (const auto &img = cellVal.at("img"); !img.isUndefined()) {
                if (!img.isString()) {
                    state.error = "Board cell img must be a string";
                    return false;
                }
                const auto s = img.toString();
                if (!s.empty()) {
                    if (!validateImageSrc(s, state))
                        return false;
                    cell.img = s;
                }
            }
            if (const auto &bg = cellVal.at("bg"); !bg.isUndefined()) {
                if (!bg.isString() ||
                    (!bg.toString().empty() && !isCardPaletteName(bg.toString()))) {
                    state.error = "Unknown board cell bg palette name";
                    return false;
                }
                cell.bg = bg.toString();
            }
            if (const auto &fg = cellVal.at("fg"); !fg.isUndefined()) {
                if (!fg.isString() ||
                    (!fg.toString().empty() && !isCardPaletteName(fg.toString()))) {
                    state.error = "Unknown board cell fg palette name";
                    return false;
                }
                cell.fg = fg.toString();
            }
            if (const auto &mark = cellVal.at("mark"); !mark.isUndefined()) {
                if (!mark.isBool()) {
                    state.error = "Board cell mark must be a boolean";
                    return false;
                }
                cell.mark = mark.toBool();
            }
            if (const auto &tap = cellVal.at("tap"); !tap.isUndefined()) {
                if (!tap.isBool()) {
                    state.error = "Board cell tap must be a boolean";
                    return false;
                }
                cell.tap = tap.toBool();
            }
            block.cells.push_back(std::move(cell));
        }
        // Pad any omitted trailing cells as blank non-tappable squares.
        while (block.cells.size() < size_t(cols * rows)) {
            CardBoardCell empty;
            empty.tap = false;
            block.cells.push_back(std::move(empty));
        }
        out.push_back(std::move(block));
        return true;
    }

    // Unknown block types are skipped so newer cards still render what this version knows.
    state.hasUnknown = true;
    return true;
}

CardParseResult parseCardObject(const json::Value &obj) {
    if (!obj.isObject())
        return {std::nullopt, "Card must be a JSON object"};
    int64_t version = 0;
    if (!isWholeNumber(obj.at("v"), version) || version != kCardVersion)
        return {std::nullopt, "Unsupported card version"};
    Card card;
    card.version = int(version);
    if (const auto &id = obj.at("id"); !id.isUndefined()) {
        if (!id.isString())
            return {std::nullopt, "Card id must be a string"};
        card.id = id.toString();
    }
    const auto &blocks = obj.at("blocks");
    if (!blocks.isArray())
        return {std::nullopt, "Card requires a blocks array"};

    ParseState state;
    for (const auto &blockVal : blocks.items()) {
        if (!parseBlock(blockVal, 0, state, card.blocks))
            return {std::nullopt, state.error};
    }
    card.hasUnknown = state.hasUnknown;
    return {std::move(card), {}};
}

void writeJsonValue(const json::Value &v, std::string &out) {
    switch (v.type()) {
    case json::Value::Type::Undefined:
    case json::Value::Type::Null:
        out += "null";
        return;
    case json::Value::Type::Bool:
        out += v.toBool() ? "true" : "false";
        return;
    case json::Value::Type::Number: {
        const double d = v.toDouble();
        if (!std::isfinite(d)) {
            out += "null";
            return;
        }
        int64_t whole = 0;
        if (isWholeNumber(v, whole)) {
            out += std::to_string(whole);
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", d);
        out += buf;
        return;
    }
    case json::Value::Type::String:
        out += json::quote(v.toString());
        return;
    case json::Value::Type::Array:
        out += '[';
        for (size_t i = 0; i < v.items().size(); ++i) {
            if (i > 0)
                out += ',';
            writeJsonValue(v.items()[i], out);
        }
        out += ']';
        return;
    case json::Value::Type::Object:
        out += '{';
        for (size_t i = 0; i < v.keys().size(); ++i) {
            if (i > 0)
                out += ',';
            out += json::quote(v.keys()[i]);
            out += ':';
            writeJsonValue(v.values()[i], out);
        }
        out += '}';
        return;
    }
}

std::string sanitizeReplyLabel(std::string_view label) {
    std::string out;
    out.reserve(label.size());
    bool lastSpace = false;
    for (char c : label) {
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
        if (c == ' ') {
            if (!out.empty() && !lastSpace)
                out.push_back(' ');
            lastSpace = true;
        } else {
            out.push_back(c);
            lastSpace = false;
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string serializeValues(const std::map<std::string, json::Value> &values) {
    std::string out = "{";
    bool first = true;
    for (const auto &[k, v] : values) {
        if (!first)
            out += ',';
        first = false;
        out += json::quote(k);
        out += ':';
        writeJsonValue(v, out);
    }
    out += '}';
    return out;
}
} // namespace

bool isCardPaletteName(std::string_view name) {
    return std::find(kCardPaletteNames.begin(), kCardPaletteNames.end(), name) !=
           kCardPaletteNames.end();
}

bool isCardAssetSrc(std::string_view src) {
    if (!src.starts_with("asset:"))
        return false;
    const auto path = src.substr(6);
    if (path.empty() || path.size() > 256 || path.front() == '/' || path.back() == '/')
        return false;
    if (!endsWithAsciiLower(path, ".png") && !endsWithAsciiLower(path, ".jpg") &&
        !endsWithAsciiLower(path, ".jpeg"))
        return false;
    size_t segStart = 0;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i < path.size()) {
            const unsigned char c = static_cast<unsigned char>(path[i]);
            if (c < 0x20 || c == '\\')
                return false;
        }
        if (i == path.size() || path[i] == '/') {
            const auto seg = path.substr(segStart, i - segStart);
            if (seg.empty() || seg == "." || seg == "..")
                return false;
            segStart = i + 1;
        }
    }
    return true;
}

std::optional<CardDataImage> parseCardDataUri(std::string_view src) {
    std::string mime;
    std::string_view payload;
    if (src.starts_with(kPngPrefix)) {
        mime = "image/png";
        payload = src.substr(kPngPrefix.size());
    } else if (src.starts_with(kJpegPrefix)) {
        mime = "image/jpeg";
        payload = src.substr(kJpegPrefix.size());
    } else {
        return std::nullopt;
    }
    if (payload.empty() || payload.size() > kMaxImageBase64Chars)
        return std::nullopt;
    auto decoded = unbase64(payload);
    if (!decoded || decoded->empty() || decoded->size() > kCardMaxImageBytes)
        return std::nullopt;
    if (mime == "image/png") {
        if (!checkPngDimensions(*decoded))
            return std::nullopt;
    } else {
        if (!checkJpegDimensions(*decoded))
            return std::nullopt;
    }
    return CardDataImage{std::move(mime), std::move(*decoded)};
}

CardParseResult parseCard(std::string_view jsonText) {
    if (jsonText.size() > kMaxRawCardBytes)
        return {std::nullopt, "Card payload is too large"};
    if (rawJsonBytesWithoutData(jsonText) > kCardMaxJsonBytes)
        return {std::nullopt, "Card JSON exceeds 64 KiB"};
    const auto parsed = json::parse(jsonText);
    if (!parsed)
        return {std::nullopt, "Card is not valid JSON"};
    return parseCardObject(*parsed);
}

std::optional<Card> parseCardFromTrailer(std::string_view trailerJson) {
    if (trailerJson.size() > kMaxRawCardBytes)
        return std::nullopt;
    const auto doc = json::parse(trailerJson);
    if (!doc || !doc->isObject())
        return std::nullopt;
    const auto &cardVal = doc->at("card");
    if (cardVal.isUndefined() || !cardVal.isObject())
        return std::nullopt;
    if (valueJsonBytesWithoutData(cardVal) > kCardMaxJsonBytes)
        return std::nullopt;
    auto result = parseCardObject(cardVal);
    return std::move(result.card);
}

std::string formatCardButtonReply(std::string_view cardId, std::string_view buttonId,
                                  std::string_view buttonText,
                                  const std::map<std::string, json::Value> &values) {
    const auto label = sanitizeReplyLabel(buttonText);
    std::string out = "▶ ";
    out += label.empty() ? std::string(buttonId) : label;
    out += '\n';
    out += std::string(kCardTrailerId);
    out += ": {\"v\":1,\"to\":";
    out += json::quote(cardId);
    out += ",\"button\":";
    out += json::quote(buttonId);
    out += ",\"values\":";
    out += serializeValues(values);
    out += '}';
    return out;
}

std::string formatCardBoardReply(std::string_view cardId, std::string_view boardId, int cell,
                                 std::string_view label,
                                 const std::map<std::string, json::Value> &values) {
    const auto clean = sanitizeReplyLabel(label);
    std::string out = "▶ ";
    out += clean.empty() ? std::to_string(cell) : clean;
    out += '\n';
    out += std::string(kCardTrailerId);
    out += ": {\"v\":1,\"to\":";
    out += json::quote(cardId);
    out += ",\"board\":";
    out += json::quote(boardId);
    out += ",\"cell\":";
    out += std::to_string(cell);
    out += ",\"values\":";
    out += serializeValues(values);
    out += '}';
    return out;
}
} // namespace bmc
