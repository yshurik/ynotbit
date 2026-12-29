// What SQLCipher does to guard a mailbox took most of the time of the tests. They open thousands of
// mailboxes of their own, which need no guard, so mailbox_cost.cpp turns it down for the whole
// program, and the tests are done in less than half the time.
#pragma once
#include <sqlcipher/sqlite3.h>
#include <string>

namespace fake {
// The rounds of a hash that make the key of a mailbox, each time that one is made or opened.
constexpr int kFewRounds = 1000, kReleaseRounds = 256000;

// For every mailbox that is made or opened from now on.
inline void setKeyRounds(int rounds) {
    sqlite3 *db = nullptr;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        sqlite3_exec(db, ("PRAGMA cipher_default_kdf_iter=" + std::to_string(rounds)).c_str(),
                     nullptr, nullptr, nullptr);
    sqlite3_close(db);
}
// A test that opens a file of a release: mailboxes are made and opened as that did it, until this
// goes out of scope.
struct ReleaseRounds {
    ReleaseRounds() {
        setKeyRounds(kReleaseRounds);
    }
    ~ReleaseRounds() {
        setKeyRounds(kFewRounds);
    }
};
// The memory of SQLite is neither locked nor wiped, whatever a mailbox asks for
// (cipher_memory_security). Only before the first mailbox; later it changes nothing.
//
// When it starts, SQLCipher puts methods of its own in front of those that give SQLite its memory.
// It does so once, so the plain ones stay when they are put back.
inline void plainMemory() {
    sqlite3_mem_methods plain{};
    if (sqlite3_config(SQLITE_CONFIG_GETMALLOC, &plain) != SQLITE_OK || !plain.xMalloc)
        return;
    sqlite3_initialize();
    sqlite3_shutdown();
    sqlite3_config(SQLITE_CONFIG_MALLOC, &plain);
}
inline void cheapMailboxes() {
    plainMemory();
    setKeyRounds(kFewRounds);
}
} // namespace fake
