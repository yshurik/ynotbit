// A fake node and its relay: a directory with an objects.sqlite, written the way the node writes
// it, and the relay's work -- an object one client spooled is offered to the other side's store,
// and the receipt written, exactly as tests/delivery_tests.cpp's transfer() did with Qt.
#pragma once
#include <bmc/bytes.h>
#include <bmc/path.h>
#include <bmc/pow.h>
#include <bmc/protocol.h>
#include <bmc/test.h>
#include <bmc/wire.h>
#include <cstdint>
#include <filesystem>
#include <ntb-object-db.h>
#include <string>
#include <vector>

namespace fake {
// Writes an object the way the node does: through its own store. `received` is when the node got
// it, in seconds.
inline void cacheObject(const std::string &root, bmc::ByteView payload,
                        int64_t received = 1'700'000'000) {
    std::filesystem::create_directories(bmc::path(root));
    auto *db = ntb_object_db_open(root.c_str());
    CHECK(db);
    const auto hash = bmc::unhex(bmc::Protocol::inventoryHash(payload));
    const bool saved =
        ntb_object_db_save(db, hash.data(), payload.data(), payload.size(), received);
    ntb_object_db_close(db);
    CHECK(saved);
}

// What the relay does with the folder of one client: every object in its publish/ goes into the
// stores of all of `to`, which get it at `received`, and the receipt says that it was offered. Each
// object's work has to hold at `now`. How many travelled.
inline int relay(const std::string &from, const std::vector<std::string> &to, int64_t now,
                 int64_t received) {
    const auto spool = bmc::path(from + "/publish");
    if (!std::filesystem::is_directory(spool))
        return 0;
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(spool))
        if (entry.path().extension() == ".object")
            files.push_back(entry.path());
    std::error_code ignored;
    for (const auto &file : files) {
        const auto object = bmc::test::readFile(file.string());
        CHECK(bmc::ProofOfWork::valid(object, now));
        for (const auto &store : to)
            cacheObject(store, object, received);
        std::filesystem::create_directories(bmc::path(from + "/receipts"));
        const auto text = std::string("{\"state\":\"offered\",\"hash\":\"") +
                          bmc::Protocol::inventoryHash(object) + "\"}";
        // As the node does: the receipt is there before the file goes.
        bmc::test::writeFile(from + "/receipts/" + file.stem().string() + ".json", bmc::view(text));
        std::filesystem::remove(file, ignored);
    }
    return int(files.size());
}

// Offers every spooled object of `from` to `to`, and to `from` as the node keeps what it sends.
// Returns how many objects travelled.
inline int deliver(const std::string &from, const std::string &to, int64_t now) {
    return relay(from, {to, from}, now, 1'700'000'000);
}
} // namespace fake
