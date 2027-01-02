// bmbot coordinator server mode and broadcast API tests (Step 7).
#include "bot.h"
#include <bmbot.h>
#include <bmc/clock.h>
#include <bmc/group_keys.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
#include <bmc/group_server.h>
#include <bmc/group_state.h>
#include <bmc/hash.h>
#include <bmc/json.h>
#include <bmc/protocol.h>
#include <bmc/test.h>
#include <bmc/wire.h>
#include <chrono>
#include <cstring>
#include <fstream>
#include <ntb-object-db.h>
#include <string>
#include <thread>

namespace {
std::string take(char *&p) {
    std::string s = p ? p : "";
    bmbot_free(p);
    p = nullptr;
    return s;
}

bmc::Bytes makeStateBroadcast(const bmc::Identity &owner, const bmc::Identity &coord,
                              const std::string &title, int rev, const bmc::Bytes &serverId,
                              int64_t created, int64_t now) {
    bmc::group::State st =
        bmc::group::newGroup(owner, coord, title, bmc::group::Kind::Private, created);
    st.rev = rev;
    st.server = serverId;
    const auto chan = bmc::group::privateChan(coord, st.created, st.number, {owner.address});
    bmc::group::ChanKeys ck;
    std::memcpy(ck.key.data(), chan.keys.data() + 32, 32);
    ck.signing = bmc::group::publicKey(bmc::ByteView(chan.keys.data(), 32));
    st.chan = std::move(ck);
    const std::string body = bmc::group::writeState(st, coord, bmc::group::Seal::draw());
    return bmc::Wire::encodeBroadcast(coord, {}, body, now + bmc::group::kStateLife);
}

void putObject(const std::string &dir, bmc::ByteView payload, int64_t received) {
    auto *db = ntb_object_db_open(dir.c_str());
    CHECK(db != nullptr);
    const auto hash = bmc::unhex(bmc::Protocol::inventoryHash(payload));
    CHECK(ntb_object_db_save(db, hash.data(), payload.data(), payload.size(), received));
    ntb_object_db_close(db);
}
} // namespace

TEST(bmbot_send_broadcast_queues_broadcast_draft) {
    const std::string dir = bmc::test::tempDir() + "/bmbot-bcast";
    const std::string cfg = R"({"data_dir":)" + bmc::json::quote(dir) +
                            R"(,"phrase":"bmbot broadcast test","node":{"bin":""},"step_ms":20})";
    bmbot *bot = nullptr;
    char *err = nullptr;
    CHECK_EQ(bmbot_open(cfg.c_str(), &bot, &err), BMBOT_OK);
    CHECK(bot != nullptr && err == nullptr);

    char *id = nullptr;
    CHECK_EQ(bmbot_send_broadcast(bot, nullptr, "Announcement", "Hello network", &id, &err),
             BMBOT_OK);
    const std::string bid = take(id);
    CHECK(!bid.empty());

    char *st = nullptr;
    CHECK_EQ(bmbot_state(bot, bid.c_str(), &st, &err), BMBOT_OK);
    CHECK(!take(st).empty());

    // Non-coordinator bot reports group status "none".
    char *gs = nullptr;
    CHECK_EQ(bmbot_group_status(bot, &gs, &err), BMBOT_OK);
    const auto doc = bmc::json::parse(take(gs));
    CHECK(doc && doc->at("state").toString() == "none");

    bmbot_close(bot);
}

TEST(bmbot_coordinator_file_transitions_waiting_running_stopped) {
    const std::string base = bmc::test::tempDir();
    const std::string dataDir = base + "/coord-data";
    const std::string filePath = base + "/coord.json";
    const int64_t now = bmc::now();
    const int64_t created = now - 3600;

    auto owner = bmc::group::publicChan("bmbot-coord-owner", 1, 1);
    owner.chan = false;
    const std::string title = "Bot Coord Group";
    const auto coord = bmc::group::coordinatorOf(owner, title);
    const bmc::Bytes srvId = {1, 2, 3, 4, 5, 6, 7, 8};

    bmc::group::ServerFile sf;
    sf.group = coord.address;
    sf.title = title;
    sf.server = srvId;
    sf.coordinator.address = coord.address;
    std::memcpy(sf.coordinator.keys.data(), coord.keys.data(), coord.keys.size());
    sf.state = makeStateBroadcast(owner, coord, title, 1, {}, created, now);
    const std::string json = bmc::group::writeServerFile(sf);
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out << json;
    }

    const std::string cfg = R"({"data_dir":)" + bmc::json::quote(dataDir) +
                            R"(,"coordinator_file":)" + bmc::json::quote(filePath) +
                            R"(,"node":{"bin":""},"step_ms":20})";
    bmbot *bot = nullptr;
    char *err = nullptr;
    CHECK_EQ(bmbot_open(cfg.c_str(), &bot, &err), BMBOT_OK);
    CHECK(bot != nullptr && err == nullptr);

    const auto readState = [&]() -> std::string {
        char *gs = nullptr;
        char *e = nullptr;
        CHECK_EQ(bmbot_group_status(bot, &gs, &e), BMBOT_OK);
        take(e);
        const auto doc = bmc::json::parse(take(gs));
        return doc ? doc->at("state").toString() : "";
    };

    // Initially waiting because rev 1 does not name srvId yet.
    CHECK_EQ(readState(), std::string("waiting"));

    // Deliver rev 2 naming srvId -> transitions to running.
    putObject(dataDir, makeStateBroadcast(owner, coord, title, 2, srvId, created, now + 1),
              now + 1);
    for (int i = 0; i < 40 && readState() != "running"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(readState(), std::string("running"));

    // Deliver rev 3 with empty server (Run it here) -> transitions to stopped.
    putObject(dataDir, makeStateBroadcast(owner, coord, title, 3, {}, created, now + 2), now + 2);
    for (int i = 0; i < 40 && readState() != "stopped"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(readState(), std::string("stopped"));

    bmbot_close(bot);
}
