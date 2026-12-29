// How many rounds of a hash SQLCipher goes to make the key of a mailbox, each time that one is made
// or opened. It is 256,000 by default, and that took a large part of the time of all tests: they
// open thousands of mailboxes of their own, which need no protection. So key_rounds.cpp turns it
// down for the whole program, and a test that opens a file of a release turns it up again.
#pragma once
#include <sqlcipher/sqlite3.h>
#include <string>

namespace fake {
constexpr int kFewRounds = 1000, kReleaseRounds = 256000;

// For every mailbox that is made or opened from now on.
inline void setKeyRounds(int rounds) {
    sqlite3 *db = nullptr;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        sqlite3_exec(db, ("PRAGMA cipher_default_kdf_iter=" + std::to_string(rounds)).c_str(),
                     nullptr, nullptr, nullptr);
    sqlite3_close(db);
}
// Mailboxes are made and opened as a release does it, until this goes out of scope.
struct ReleaseRounds {
    ReleaseRounds() {
        setKeyRounds(kReleaseRounds);
    }
    ~ReleaseRounds() {
        setKeyRounds(kFewRounds);
    }
};
} // namespace fake
