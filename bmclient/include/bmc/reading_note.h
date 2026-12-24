// Which object is being read, noted in a small file beside the node's store, so that the next start
// knows it if this one ends in the middle. The file holds the hash of a network object or blanks,
// nothing else. Whatever goes wrong with it, reading goes on without.
#pragma once
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace bmc {
class ReadingNote {
    std::filesystem::path path_;
    std::FILE *file_ = nullptr; // kept open from the first time it is needed
    bool open();
    void write(std::string_view hash);

  public:
    explicit ReadingNote(std::filesystem::path file);
    ~ReadingNote();
    ReadingNote(const ReadingNote &) = delete;
    ReadingNote &operator=(const ReadingNote &) = delete;
    // What the last run was reading when it ended; empty when it had finished. Asked for once,
    // before the first begin().
    std::string left();
    void begin(const std::string &hash); // 64 characters
    void end();
};
} // namespace bmc
