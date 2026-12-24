#include <algorithm>
#include <bmc/path.h>
#include <bmc/reading_note.h>
#include <cstring>
#include <utility>

namespace bmc {
namespace {
constexpr size_t kLineLength = 64; // a hash of 32 bytes as text
} // namespace

ReadingNote::ReadingNote(std::filesystem::path file) : path_(std::move(file)) {}

ReadingNote::~ReadingNote() {
    if (file_)
        std::fclose(file_);
}

// Nothing that is there is truncated: "r+b" reads and writes a file as it is, and the x of "w+bx"
// makes only one that is not there yet.
bool ReadingNote::open() {
    if (!file_)
        file_ = openFile(path_, "r+b");
    if (!file_)
        file_ = openFile(path_, "w+bx");
    return file_ != nullptr;
}

std::string ReadingNote::left() {
    char line[kLineLength];
    if (!open() || std::fseek(file_, 0, SEEK_SET) != 0 ||
        std::fread(line, 1, kLineLength, file_) != kLineLength)
        return {};
    // Blanks say that reading had finished. Anything else that is no hash was never written here.
    const auto digit = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (!std::all_of(line, line + kLineLength, digit))
        return {};
    return std::string(line, kLineLength);
}

// Writes the hash, or blanks, at the start of the file. The flush hands it to the system, which
// keeps it when the program crashes. Nothing is synced to the disk: a crash of the whole computer
// is not what the note is for. A failure here is passed over: reading goes on without the note.
void ReadingNote::write(std::string_view hash) {
    if (!open() || std::fseek(file_, 0, SEEK_SET) != 0)
        return;
    char line[kLineLength];
    std::memset(line, ' ', kLineLength);
    hash.copy(line, kLineLength);
    std::fwrite(line, 1, kLineLength, file_);
    std::fflush(file_);
}

void ReadingNote::begin(const std::string &hash) {
    write(hash);
}

void ReadingNote::end() {
    write("");
}
} // namespace bmc
