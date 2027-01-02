#include <bmc/bot_trailer.h>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/mailbox.h>
#include <bmc/miniapp.h>
#include <bmc/miniapp_store.h>
#include <bmc/random.h>
#include <bmc/secret.h>
#include <bmc/test.h>
#include <filesystem>
#include <fstream>
#include <miniz.h>

using namespace bmc;

namespace {
Bytes makeZip(const std::vector<std::pair<std::string, Bytes>> &entries) {
    mz_zip_archive zip{};
    mz_zip_writer_init_heap(&zip, 0, 0);
    for (const auto &[name, data] : entries)
        mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(), MZ_DEFAULT_COMPRESSION);
    void *buf = nullptr;
    size_t len = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &buf, &len);
    Bytes out(static_cast<const uint8_t *>(buf), static_cast<const uint8_t *>(buf) + len);
    mz_free(buf);
    mz_zip_writer_end(&zip);
    return out;
}

std::string validManifest(int api = 1, const std::string &icon = "icon.png") {
    std::string out = R"({"v":1,"id":"poll","name":"Poll","version":"1.0","api":)";
    out += std::to_string(api);
    if (!icon.empty())
        out += R"(,"icon":")" + icon + R"(")";
    out += '}';
    return out;
}

Bytes samplePng() {
    return {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0x0D,
            'I',  'H', 'D', 'R', 0,    0,    0,    8,    0, 0, 0, 8};
}

Bytes sampleValidZip(int api = 1) {
    return makeZip({{"manifest.json", bytesOf(validManifest(api))},
                    {"app.js", bytesOf("ynotbit.render({v:1,blocks:[{type:'text',text:'Hi'}]});")},
                    {"icon.png", samplePng()}});
}
} // namespace

TEST(miniapp_package_valid_and_api_version) {
    const auto zip = sampleValidZip(1);
    const auto res = parseAppPackage(zip);
    CHECK(res.package.has_value());
    if (!res.package)
        return;
    CHECK_EQ(res.package->manifest.id, "poll");
    CHECK_EQ(res.package->manifest.name, "Poll");
    CHECK_EQ(res.package->manifest.versionStr, "1.0");
    CHECK_EQ(res.package->manifest.api, 1);
    CHECK_EQ(res.package->manifest.icon, "icon.png");
    CHECK(!res.package->needsNewerApp());
    CHECK(res.package->file("icon.png").has_value());

    // Newer api version parses manifest so the UI can show "Needs a newer ynotbit".
    const auto newer = parseAppPackage(sampleValidZip(2));
    CHECK(newer.package.has_value());
    if (newer.package)
        CHECK(newer.package->needsNewerApp());
}

TEST(miniapp_package_rejects_zip_bomb_bad_files_and_limits) {
    // ZIP bomb: 1.5 MB of zeros compresses to a few kilobytes, but unpacked exceeds 1 MB.
    {
        Bytes bomb(1500 * 1024, 0);
        const auto zip = makeZip({{"manifest.json", bytesOf(validManifest(1, ""))},
                                  {"app.js", bytesOf("1;")},
                                  {"data.json", bomb}});
        CHECK(zip.size() < kMiniAppMaxZipBytes);
        CHECK(!parseAppPackage(zip).package.has_value());
    }

    // Disallowed file extension (.html / .sh)
    {
        const auto zip = makeZip({{"manifest.json", bytesOf(validManifest(1, ""))},
                                  {"app.js", bytesOf("1;")},
                                  {"evil.html", bytesOf("<script></script>")}});
        CHECK(!parseAppPackage(zip).package.has_value());
    }

    // Path traversal rejected
    {
        const auto zip = makeZip({{"manifest.json", bytesOf(validManifest(1, ""))},
                                  {"app.js", bytesOf("1;")},
                                  {"../escape.js", bytesOf("1;")}});
        CHECK(!parseAppPackage(zip).package.has_value());
    }

    // Missing app.js or missing declared icon rejected
    CHECK(!parseAppPackage(makeZip({{"manifest.json", bytesOf(validManifest(1, ""))}}))
               .package.has_value());
    CHECK(!parseAppPackage(makeZip({{"manifest.json", bytesOf(validManifest(1, "missing.png"))},
                                    {"app.js", bytesOf("1;")}}))
               .package.has_value());

    // > 200 files rejected
    {
        std::vector<std::pair<std::string, Bytes>> entries;
        entries.push_back({"manifest.json", bytesOf(validManifest(1, ""))});
        entries.push_back({"app.js", bytesOf("1;")});
        for (int i = 0; i < 200; ++i)
            entries.push_back({"f" + std::to_string(i) + ".json", bytesOf("{}")});
        CHECK(!parseAppPackage(makeZip(entries)).package.has_value());
    }

    // > 190 000 bytes ZIP rejected
    {
        Bytes oversize(kMiniAppMaxZipBytes + 10, 0x55);
        CHECK(!parseAppPackage(oversize).package.has_value());
    }
}

TEST(miniapp_pack_folder_and_wire_trailers) {
    const auto tmpDir = std::filesystem::temp_directory_path() / ("ynotbit-miniapp-test-" + uuid());
    std::filesystem::create_directories(tmpDir);
    {
        std::ofstream(tmpDir / "manifest.json") << validManifest(1, "");
        std::ofstream(tmpDir / "app.js") << "ynotbit.render({v:1,blocks:[]});";
    }
    const auto packed = packAppFolder(tmpDir.string());
    std::filesystem::remove_all(tmpDir);
    CHECK(packed.package.has_value());
    if (!packed.package)
        return;

    const auto pkgMsg = formatMiniAppPackageMessage("Poll", packed.package->zipBytes);
    const auto splitPkg = splitBotTrailer(pkgMsg);
    CHECK(splitPkg.has_value());
    if (splitPkg) {
        CHECK_EQ(splitPkg->id, "miniapp");
        const auto tr = parseMiniAppTrailer(splitPkg->json);
        CHECK(tr.has_value());
        if (tr) {
            CHECK(tr->kind == MiniAppTrailerKind::Package);
            CHECK_EQ(tr->name, "Poll");
            CHECK(tr->pkgZip == packed.package->zipBytes);
        }
    }

    const auto updMsg = formatMiniAppUpdateMessage("inst-abc", R"({"vote":"yes"})", "Poll");
    const auto splitUpd = splitBotTrailer(updMsg);
    CHECK(splitUpd.has_value());
    if (splitUpd) {
        CHECK_EQ(splitUpd->id, "miniapp");
        CHECK(splitUpd->words.find("Poll") != std::string::npos);
        const auto tr = parseMiniAppTrailer(splitUpd->json);
        CHECK(tr.has_value());
        if (tr) {
            CHECK(tr->kind == MiniAppTrailerKind::Update);
            CHECK_EQ(tr->instanceId, "inst-abc");
            CHECK_EQ(tr->payloadJson, R"({"vote":"yes"})");
        }
    }
}

TEST(miniapp_store_ordering_dedup_orphans_cap_and_delete) {
    const auto path =
        (std::filesystem::temp_directory_path() / ("ynotbit-ma-mb-" + uuid() + ".db")).string();
    Secret key(32);
    for (size_t i = 0; i < key.size(); ++i)
        key.data()[i] = 0x42;
    Mailbox mb;
    mb.create(path, "key-1", key);
    MiniAppStore store(mb);

    const auto zip = sampleValidZip(1);
    const auto pkgMsg = formatMiniAppPackageMessage("Poll", zip);
    const int64_t tNow = now();
    const int64_t pkgExp = tNow + kChatTtlSeconds;
    const std::string expectedInstId = miniAppContentHash("BM-peer", "BM-me", pkgMsg, pkgExp);

    // 1. Orphan update arrives BEFORE package; must NOT create a chat bubble!
    const auto u1Body = formatMiniAppUpdateMessage(expectedInstId, R"({"n":1})", "Poll");
    mb.storeChat("u1-obj", "BM-peer", "BM-me", 10, u1Body, tNow + 1000);
    CHECK_EQ(mb.chatMessages("BM-me", "BM-peer").size(), size_t(0));

    // 2. Duplicate of u1 under a different network object id (re-mined PoW) is counted once.
    mb.storeChat("u1-remined", "BM-peer", "BM-me", 11, u1Body, tNow + 1000);

    // 3. Package arrives: creates one chat bubble, registers closed instance, attaches orphan u1.
    mb.storeChat("pkg-msg", "BM-peer", "BM-me", 12, pkgMsg, pkgExp);
    CHECK_EQ(mb.chatMessages("BM-me", "BM-peer").size(), size_t(1));
    const auto inst = store.instanceById(expectedInstId);
    CHECK(inst.has_value());
    if (!inst) {
        mb.close();
        std::filesystem::remove(path);
        return;
    }
    CHECK(!inst->opened);
    CHECK_EQ(inst->updateCount, 1);

    // 4. Open and save run result at expiry tNow + 1000.
    store.markOpened(expectedInstId);
    const auto u1List = store.updatesForInstance(expectedInstId);
    CHECK_EQ(u1List.size(), size_t(1));
    store.saveRunResult(expectedInstId, R"({"v":1,"blocks":[]})", u1List[0].expiry,
                        u1List[0].contentHash, {{"draft", std::string("\"hello\"")}}, true);
    CHECK_EQ(store.storageForInstance(expectedInstId).at("draft"), "\"hello\"");

    // 5. Earlier update arrives OUT OF ORDER (expiry tNow + 500 < tNow + 1000): sets needsReplay!
    const auto u0Body = formatMiniAppUpdateMessage(expectedInstId, R"({"n":0})", "Poll");
    mb.storeChat("u0-obj", "BM-peer", "BM-me", 13, u0Body, tNow + 500);
    const auto instAfter = store.instanceById(expectedInstId);
    CHECK(instAfter && instAfter->needsReplay);
    const auto ordered = store.updatesForInstance(expectedInstId);
    CHECK_EQ(ordered.size(), size_t(2));
    CHECK(ordered[0].expiry < ordered[1].expiry);

    // 6. Unauthorized sender rejected.
    const auto badRes = store.ingestUpdate("BM-me", "BM-peer", expectedInstId, "deadbeef",
                                           "BM-stranger", false, tNow, tNow + 2000, R"({"x":1})");
    CHECK(!badRes.accepted);

    // 7. Orphan cap: 500 orphans for another conversation's unknown instance accepted, 501st
    // capped.
    for (int i = 0; i < 500; ++i) {
        const auto r =
            store.ingestUpdate("BM-me", "BM-other", "unknown-inst", "h-" + std::to_string(i),
                               "BM-other", false, tNow, tNow + 100 + i, R"({"i":1})");
        CHECK(r.accepted);
    }
    const auto r501 = store.ingestUpdate("BM-me", "BM-other", "unknown-inst", "h-501", "BM-other",
                                         false, tNow, tNow + 700, R"({"i":1})");
    CHECK(!r501.accepted && r501.orphanCapped);

    // 8. Deleting the app's message deletes the instance, updates, and storage.
    CHECK(mb.deleteChatMessage("pkg-msg"));
    CHECK(!store.instanceById(expectedInstId).has_value());
    CHECK(store.updatesForInstance(expectedInstId).empty());
    CHECK(store.storageForInstance(expectedInstId).empty());

    mb.close();
    std::filesystem::remove(path);
}

TEST(feed_miniapp_store_snapshots_and_removal) {
    const int64_t t0 = now();
    const std::string path =
        (std::filesystem::temp_directory_path() / ("ynotbit-ma-feed-" + uuid() + ".db")).string();
    Secret key(32);
    for (size_t i = 0; i < key.size(); ++i)
        key.data()[i] = 0x55;

    Mailbox mb;
    mb.create(path, "k1", key);
    MiniAppStore store(mb);

    const std::string author = "BM-author";
    const std::string appId = "catalog";
    const std::string instId = feedInstanceId(author, appId);

    // 1. First Feed package via Mailbox::storeRouted creates 1 Broadcast row + 1 Feed instance.
    const auto pkg1 = packAppFiles({
        {"manifest.json",
         bytesOf(R"({"v":1,"id":"catalog","name":"Catalog","version":"1.0","api":1})")},
        {"app.js", bytesOf("ynotbit.render({v:1,id:'c',blocks:[{type:'text',text:'v1'}]});")},
    });
    CHECK(pkg1.package.has_value());
    const auto pkg1Body = formatMiniAppPackageMessage("Catalog", pkg1.package->zipBytes, "v1 post");
    mb.storeRouted("bc-pkg-1", author, author, "Catalog", pkg1Body, -1, "Broadcasts",
                   t0 + kMiniAppFeedTtlSeconds);
    CHECK_EQ(mb.messageCount("Broadcasts", ""), 1);
    const auto inst1 = store.instanceById(instId);
    CHECK(inst1.has_value() && inst1->feed && inst1->version == "1.0" && !inst1->opened);

    // Open and write local storage.
    store.markOpened(instId);
    store.saveRunResult(instId, R"({"v":1,"blocks":[]})", 0, "", {{"fav", std::string("\"mug\"")}},
                        false);

    // 2. Newer package from same author replaces code, keeps opened + storage + single card.
    const auto pkg2 = packAppFiles({
        {"manifest.json",
         bytesOf(R"({"v":1,"id":"catalog","name":"Catalog","version":"1.1","api":1})")},
        {"app.js", bytesOf("ynotbit.render({v:1,id:'c',blocks:[{type:'text',text:'v2'}]});")},
    });
    CHECK(pkg2.package.has_value());
    const auto pkg2Body = formatMiniAppPackageMessage("Catalog", pkg2.package->zipBytes, "v2 post");
    mb.storeRouted("bc-pkg-2", author, author, "Catalog", pkg2Body, -1, "Broadcasts",
                   t0 + 60 + kMiniAppFeedTtlSeconds);
    CHECK_EQ(mb.messageCount("Broadcasts", ""), 1);
    const auto inst2 = store.instanceById(instId);
    CHECK(inst2 && inst2->version == "1.1" && inst2->opened && inst2->needsReplay);
    CHECK_EQ(store.storageForInstance(instId).at("fav"), "\"mug\"");

    // 3. Regular updates do not add extra Broadcast rows and replay in expiry order.
    const auto u1Body = formatMiniAppUpdateMessage(appId, R"({"op":"a","v":1})", "Catalog");
    const auto u2Body = formatMiniAppUpdateMessage(appId, R"({"op":"a","v":2})", "Catalog");
    mb.storeRouted("bc-u1", author, author, "Catalog", u1Body, -1, "Broadcasts",
                   t0 + 100 + kMiniAppFeedTtlSeconds);
    mb.storeRouted("bc-u2", author, author, "Catalog", u2Body, -1, "Broadcasts",
                   t0 + 200 + kMiniAppFeedTtlSeconds);
    CHECK_EQ(mb.messageCount("Broadcasts", ""), 1);
    CHECK_EQ(store.activeReplayUpdates(instId).size(), size_t(2));
    CHECK_EQ(store.reclaimableBytes(instId), int64_t(0));

    // 4. Multi-page snapshot: page 1/2 alone is incomplete; page 2/2 completes snapshot 1 and
    // skips u1 & u2; later u3 replays after [page1, page2].
    const int64_t snapExp = t0 + 300 + kMiniAppFeedTtlSeconds;
    const auto s1p2Body = formatMiniAppUpdateMessage(appId, R"({"op":"snapshot","p":2})", "Catalog",
                                                     "Snap 1/2", MiniAppSnapshotMeta{1, 2, 2});
    const auto s1p1Body = formatMiniAppUpdateMessage(appId, R"({"op":"snapshot","p":1})", "Catalog",
                                                     "Snap 1/1", MiniAppSnapshotMeta{1, 1, 2});
    mb.storeRouted("bc-s1p2", author, author, "Catalog", s1p2Body, -1, "Broadcasts", snapExp);
    CHECK_EQ(store.activeSnapshotNumber(instId), int64_t(0));
    CHECK_EQ(store.activeReplayUpdates(instId).size(), size_t(2));

    mb.storeRouted("bc-s1p1", author, author, "Catalog", s1p1Body, -1, "Broadcasts", snapExp);
    CHECK_EQ(store.activeSnapshotNumber(instId), int64_t(1));

    const auto u3Body = formatMiniAppUpdateMessage(appId, R"({"op":"a","v":3})", "Catalog");
    mb.storeRouted("bc-u3", author, author, "Catalog", u3Body, -1, "Broadcasts",
                   t0 + 400 + kMiniAppFeedTtlSeconds);

    const auto replay = store.activeReplayUpdates(instId);
    CHECK_EQ(replay.size(), size_t(3));
    CHECK_EQ(replay[0].snapshotPage, 1);
    CHECK_EQ(replay[1].snapshotPage, 2);
    CHECK_EQ(replay[2].snapshotNumber, int64_t(0));
    CHECK(replay[2].payloadJson.find("\"v\":3") != std::string::npos);

    // 5. Reclaimable bytes & Free the space deletes u1 and u2 only.
    const int64_t reclaim = store.reclaimableBytes(instId);
    CHECK(reclaim > 0);
    const int64_t freed = store.freeOldSnapshots(instId);
    CHECK_EQ(freed, reclaim);
    CHECK_EQ(store.reclaimableBytes(instId), int64_t(0));
    CHECK_EQ(store.activeReplayUpdates(instId).size(), size_t(3));

    // 6. 21-day republish schedule check.
    store.registerFeedPackage("BM-self", "self-msg", t0, true, *pkg2.package, true);
    const std::string selfInst = feedInstanceId("BM-self", appId);
    CHECK(store.dueRepublishInstances(t0 + 20LL * 86400LL).empty());
    const auto due = store.dueRepublishInstances(t0 + 21LL * 86400LL);
    CHECK_EQ(due.size(), size_t(1));
    CHECK_EQ(due[0].instanceId, selfInst);
    store.setRepublishEnabled(selfInst, false);
    CHECK(store.dueRepublishInstances(t0 + 30LL * 86400LL).empty());

    // 7. Remove the app: deletes instance/updates/storage/anchor; later posts show only words.
    store.removeFeedApp(instId);
    CHECK(store.isFeedAppRemoved(author, appId));
    CHECK(!store.instanceById(instId).has_value());
    CHECK_EQ(mb.messageCount("Broadcasts", ""), 0);

    const auto laterBody =
        formatMiniAppUpdateMessage(appId, R"({"op":"a","v":9})", "Catalog", "Just fallback words");
    mb.storeRouted("bc-later", author, author, "Catalog", laterBody, -1, "Broadcasts",
                   t0 + 500 + kMiniAppFeedTtlSeconds);
    CHECK(!store.instanceById(instId).has_value());
    CHECK_EQ(mb.messageCount("Broadcasts", ""), 1);

    mb.close();
    std::filesystem::remove(path);
}
