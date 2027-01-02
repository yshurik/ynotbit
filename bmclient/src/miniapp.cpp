#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/hash.h>
#include <bmc/json.h>
#include <bmc/miniapp.h>
#include <bmc/path.h>
#include <bmc/text.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <miniz.h>

namespace bmc {
namespace {
constexpr size_t kMaxManifestNameChars = 64;
constexpr size_t kMaxManifestVersionChars = 32;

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

bool isImagePath(std::string_view path) {
    return endsWithAsciiLower(path, ".png") || endsWithAsciiLower(path, ".jpg");
}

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
        const int64_t whole = v.toInteger(INT64_MIN);
        if (std::floor(d) == d && !(whole == INT64_MIN && d != double(INT64_MIN))) {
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

std::string sanitizeWords(std::string_view words) {
    std::string out(text::trim(words));
    for (char &c : out)
        if (c == '\r')
            c = ' ';
    return out;
}
} // namespace

bool isValidMiniAppId(std::string_view id) {
    if (id.size() < 2 || id.size() > 32)
        return false;
    if (id[0] < 'a' || id[0] > 'z')
        return false;
    for (size_t i = 1; i < id.size(); ++i) {
        const char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

bool isAllowedMiniAppFilePath(std::string_view path) {
    if (path.empty() || path.size() > 256 || path.front() == '/' || path.back() == '/')
        return false;
    if (!endsWithAsciiLower(path, ".js") && !endsWithAsciiLower(path, ".json") &&
        !endsWithAsciiLower(path, ".png") && !endsWithAsciiLower(path, ".jpg"))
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

AppPackageResult parseAppPackage(ByteView zipBytes) {
    if (zipBytes.empty())
        return {std::nullopt, "Mini-app package is empty"};
    if (zipBytes.size() > kMiniAppMaxZipBytes)
        return {std::nullopt, "Mini-app package exceeds 190 000 bytes"};

    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, zipBytes.data(), zipBytes.size(), 0))
        return {std::nullopt, "Mini-app package is not a valid ZIP archive"};

    struct Guard {
        mz_zip_archive *z;
        ~Guard() {
            mz_zip_reader_end(z);
        }
    } guard{&zip};

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    if (count == 0)
        return {std::nullopt, "Mini-app package has no files"};

    AppPackage pkg;
    pkg.zipBytes.assign(zipBytes.begin(), zipBytes.end());

    size_t fileCount = 0;
    uint64_t totalUnpacked = 0;
    for (mz_uint i = 0; i < count; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i))
            continue;
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st))
            return {std::nullopt, "Could not inspect entry in mini-app package"};
        const std::string name(st.m_filename);
        if (!isAllowedMiniAppFilePath(name))
            return {std::nullopt, "Disallowed file in mini-app package: " + name};
        ++fileCount;
        if (fileCount > kMiniAppMaxFiles)
            return {std::nullopt, "Mini-app package exceeds 200 files"};
        if (st.m_uncomp_size > kMiniAppMaxUnpackedBytes ||
            totalUnpacked + st.m_uncomp_size > kMiniAppMaxUnpackedBytes)
            return {std::nullopt, "Unpacked mini-app package exceeds 1 MB"};
        if (pkg.files.find(name) != pkg.files.end())
            return {std::nullopt, "Duplicate file in mini-app package: " + name};

        Bytes content(size_t(st.m_uncomp_size));
        if (!content.empty() &&
            !mz_zip_reader_extract_to_mem(&zip, i, content.data(), content.size(), 0))
            return {std::nullopt, "Could not extract entry from mini-app package: " + name};
        totalUnpacked += content.size();
        pkg.files.emplace(name, std::move(content));
    }

    const auto manifestIt = pkg.files.find("manifest.json");
    if (manifestIt == pkg.files.end())
        return {std::nullopt, "Mini-app package is missing manifest.json"};
    const auto appJsIt = pkg.files.find("app.js");
    if (appJsIt == pkg.files.end())
        return {std::nullopt, "Mini-app package is missing app.js"};

    const std::string manifestStr = stringOf(manifestIt->second);
    const auto doc = json::parse(manifestStr);
    if (!doc || !doc->isObject())
        return {std::nullopt, "manifest.json is not a JSON object"};
    if (!doc->at("v").isNumber() || doc->at("v").toInteger(0) != 1)
        return {std::nullopt, "Unsupported manifest version"};

    const std::string id = doc->at("id").toString();
    if (!isValidMiniAppId(id))
        return {std::nullopt, "Invalid mini-app id in manifest.json"};
    const std::string name = std::string(text::trim(doc->at("name").toString()));
    if (name.empty() || countCodePoints(name) > kMaxManifestNameChars)
        return {std::nullopt, "Invalid mini-app name in manifest.json"};
    const std::string ver = std::string(text::trim(doc->at("version").toString()));
    if (ver.empty() || countCodePoints(ver) > kMaxManifestVersionChars)
        return {std::nullopt, "Invalid mini-app version in manifest.json"};
    const int64_t api = doc->at("api").isNumber() ? doc->at("api").toInteger(0) : 0;
    if (api < 1)
        return {std::nullopt, "Invalid mini-app api version in manifest.json"};

    std::string icon;
    if (const auto &iconVal = doc->at("icon"); !iconVal.isUndefined() && !iconVal.isNull()) {
        if (!iconVal.isString())
            return {std::nullopt, "manifest.json icon must be a string"};
        icon = iconVal.toString();
        if (!icon.empty()) {
            if (!isImagePath(icon) || pkg.files.find(icon) == pkg.files.end())
                return {std::nullopt, "manifest.json icon file not found in package"};
        }
    }

    pkg.manifest.version = 1;
    pkg.manifest.id = id;
    pkg.manifest.name = name;
    pkg.manifest.versionStr = ver;
    pkg.manifest.api = int(api);
    pkg.manifest.icon = icon;
    pkg.appJs = stringOf(appJsIt->second);
    return {std::move(pkg), {}};
}

AppPackageResult packAppFiles(const std::map<std::string, Bytes> &files) {
    if (files.empty())
        return {std::nullopt, "Mini-app folder is empty"};
    if (files.size() > kMiniAppMaxFiles)
        return {std::nullopt, "Mini-app exceeds 200 files"};

    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return {std::nullopt, "Failed to initialize ZIP writer"};
    struct Guard {
        mz_zip_archive *z;
        ~Guard() {
            mz_zip_writer_end(z);
        }
    } guard{&zip};

    size_t totalUnpacked = 0;
    for (const auto &[relPath, data] : files) {
        if (!isAllowedMiniAppFilePath(relPath))
            return {std::nullopt, "Disallowed file in mini-app: " + relPath};
        totalUnpacked += data.size();
        if (totalUnpacked > kMiniAppMaxUnpackedBytes)
            return {std::nullopt, "Unpacked mini-app exceeds 1 MB"};
        if (!mz_zip_writer_add_mem(&zip, relPath.c_str(), data.data(), data.size(),
                                   MZ_DEFAULT_COMPRESSION))
            return {std::nullopt, "Failed to compress file: " + relPath};
    }

    void *buf = nullptr;
    size_t len = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &buf, &len))
        return {std::nullopt, "Failed to finalize mini-app ZIP archive"};
    Bytes zipBytes(static_cast<const uint8_t *>(buf), static_cast<const uint8_t *>(buf) + len);
    mz_free(buf);
    return parseAppPackage(zipBytes);
}

AppPackageResult packAppFolder(const std::string &dirPath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = path(dirPath);
    if (!fs::is_directory(root, ec))
        return {std::nullopt, "Folder does not exist"};

    std::map<std::string, Bytes> files;
    size_t totalBytes = 0;
    for (auto it = fs::recursive_directory_iterator(root, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        const fs::path rel = fs::relative(it->path(), root, ec);
        if (ec)
            return {std::nullopt, "Could not read folder entry"};
        const std::string relStr = rel.generic_string();
        // Skip hidden dotfiles (like .DS_Store) in developer folders.
        if (!relStr.empty() && relStr[0] == '.')
            continue;
        if (!isAllowedMiniAppFilePath(relStr))
            return {std::nullopt, "Disallowed file in folder: " + relStr};
        if (files.size() >= kMiniAppMaxFiles)
            return {std::nullopt, "Mini-app folder exceeds 200 files"};
        const auto sz = it->file_size(ec);
        if (ec || sz > kMiniAppMaxUnpackedBytes || totalBytes + sz > kMiniAppMaxUnpackedBytes)
            return {std::nullopt, "Unpacked mini-app folder exceeds 1 MB"};
        std::ifstream f(it->path(), std::ios::binary);
        if (!f)
            return {std::nullopt, "Could not open file: " + relStr};
        Bytes data(static_cast<size_t>(sz));
        if (!data.empty() && !f.read(reinterpret_cast<char *>(data.data()), std::streamsize(sz)))
            return {std::nullopt, "Could not read file: " + relStr};
        totalBytes += data.size();
        files.emplace(relStr, std::move(data));
    }
    if (ec)
        return {std::nullopt, "Error scanning mini-app folder"};
    return packAppFiles(files);
}

std::optional<MiniAppTrailer> parseMiniAppTrailer(std::string_view trailerJson) {
    const auto doc = json::parse(trailerJson);
    if (!doc || !doc->isObject())
        return std::nullopt;
    if (!doc->at("v").isNumber() || doc->at("v").toInteger(0) != 1)
        return std::nullopt;

    if (const auto &pkgVal = doc->at("pkg"); pkgVal.isString()) {
        auto zip = unbase64(pkgVal.toString());
        if (!zip || zip->empty() || zip->size() > kMiniAppMaxZipBytes)
            return std::nullopt;
        MiniAppTrailer out;
        out.kind = MiniAppTrailerKind::Package;
        out.name = doc->at("name").toString();
        out.pkgZip = std::move(*zip);
        return out;
    }

    const auto &idVal = doc->at("i");
    const auto &uVal = doc->at("u");
    if (idVal.isString() && !idVal.toString().empty() && !uVal.isUndefined()) {
        MiniAppTrailer out;
        out.kind = MiniAppTrailerKind::Update;
        out.instanceId = idVal.toString();
        writeJsonValue(uVal, out.payloadJson);
        if (out.payloadJson.size() > kMiniAppMaxFeedUpdateBytes)
            return std::nullopt;
        if (const auto &sVal = doc->at("s"); sVal.isObject()) {
            const int64_t n = sVal.at("n").toInteger(0);
            const int64_t page = sVal.at("page").toInteger(0);
            const int64_t of = sVal.at("of").toInteger(0);
            if (n >= 1 && page >= 1 && of >= 1 && page <= of && of <= 10)
                out.snapshot = MiniAppSnapshotMeta{n, int(page), int(of)};
        }
        return out;
    }
    return std::nullopt;
}

std::string formatMiniAppPackageMessage(std::string_view name, ByteView zipBytes,
                                        std::string_view words) {
    std::string header = sanitizeWords(words);
    if (header.empty()) {
        header = "Mini app «";
        header += name;
        header += "» for ynotbit. Open it in ynotbit 0.10 or later";
    }
    std::string out = header;
    out += '\n';
    out += std::string(kMiniAppTrailerId);
    out += ": {\"v\":1,\"name\":";
    out += json::quote(name);
    out += ",\"pkg\":";
    out += json::quote(base64(zipBytes));
    out += '}';
    return out;
}

std::string formatMiniAppUpdateMessage(std::string_view instanceId, std::string_view payloadJson,
                                       std::string_view appName, std::string_view words,
                                       const std::optional<MiniAppSnapshotMeta> &snapshot) {
    std::string header = sanitizeWords(words);
    if (header.empty()) {
        header = "An update of the mini app «";
        header += appName;
        header += "»";
    }
    std::string out = header;
    out += '\n';
    out += std::string(kMiniAppTrailerId);
    out += ": {\"v\":1,\"i\":";
    out += json::quote(instanceId);
    out += ",\"u\":";
    out += payloadJson;
    if (snapshot && snapshot->number >= 1 && snapshot->page >= 1 && snapshot->of >= 1 &&
        snapshot->page <= snapshot->of && snapshot->of <= kMiniAppMaxSnapshotPages) {
        out += ",\"s\":{\"n\":";
        out += std::to_string(snapshot->number);
        out += ",\"page\":";
        out += std::to_string(snapshot->page);
        out += ",\"of\":";
        out += std::to_string(snapshot->of);
        out += '}';
    }
    out += '}';
    return out;
}

std::string feedInstanceId(std::string_view author, std::string_view appId) {
    std::string out = "feed:";
    out += author;
    out += ':';
    out += appId;
    return out;
}

std::string miniAppContentHash(std::string_view sender, std::string_view recipient,
                               std::string_view body, int64_t expires) {
    Bytes buf;
    auto pushField = [&](std::string_view s) {
        putBE(buf, uint64_t(s.size()), 4);
        append(buf, view(s));
    };
    pushField("ynotbit-miniapp-v1");
    pushField(sender);
    pushField(recipient);
    pushField(body);
    putBE(buf, uint64_t(expires), 8);
    const Bytes digest = hash(Digest::Sha256, buf);
    return hex(ByteView(digest.data(), 16));
}
} // namespace bmc
