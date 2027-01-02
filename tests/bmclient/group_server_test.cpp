// Coordinator on a server (docs/groups.md & design spec Section 8, 16):
// - coordinator file round-trip and validation (never holds owner keys)
// - server opens state with coordinator keys alone and waits until named
// - owner's app stops publishing once a server runs the group
// - with owner offline, admin removes a member and server rotates the private chan
// - private request to coordinator is forwarded as `asks` by the server
// - owner remote `order` updates limits; non-owner forged `order` changes nothing
// - Run it here / new server file stops the old server, including after offline restart
// - clear part of broadcast state does not leak `server`
// - coordinator on a server answers neither `getpubkey` nor acknowledgments
#include "group_world.h"
#include <bmc/group_server.h>
#include <bmc/json.h>
#include <bmc/protocol.h>
#include <string>

using bmc::Bytes;
using bmc::Groups;
using bmc::GroupStore;
using bmc::group::Cmd;
using bmc::group::Kind;
using bmc::group::Order;
using namespace fake;

namespace {
// A headless server Reader: empty vault (zero identities), mailbox only.
Reader makeServerReader() {
    return Reader(bmc::test::tempDir());
}

// Injects a raw broadcast object into the reader's cache.
void deliverBroadcast(Reader &r, const Bytes &obj, int64_t now) {
    r.get(obj, now);
}
} // namespace

TEST(group_server_file_roundtrip) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string addr = r.address();

    const std::string json =
        r.alice.client->groups().serve(*r.alice.mailbox, *r.alice.vault, addr, kNow * 1000);
    CHECK(!json.empty());

    // Owner's private keys must never appear in the coordinator file.
    const auto ownerId = person("alice");
    CHECK(json.find(bmc::hex(bmc::ByteView(ownerId.keys.data(), 32))) == std::string::npos);
    CHECK(json.find(bmc::hex(bmc::ByteView(ownerId.keys.data() + 32, 32))) == std::string::npos);
    CHECK(json.find(ownerId.address) == std::string::npos);

    auto parsed = bmc::group::readServerFile(json);
    CHECK(parsed.has_value());
    CHECK_EQ(parsed->group, addr);
    CHECK_EQ(parsed->title, std::string("Yosemite"));
    CHECK_EQ(parsed->server.size(), size_t(8));
    CHECK_EQ(parsed->coordinator.address, addr);
    CHECK(!parsed->state.empty());

    // Tampering with group address or server id is refused.
    auto bad = std::move(*parsed);
    bad.server.resize(4);
    bool threw = false;
    try {
        (void)bmc::group::writeServerFile(bad);
    } catch (const bmc::Error &) {
        threw = true;
    }
    CHECK(threw);
    CHECK(!bmc::group::readServerFile("{}").has_value());
}

TEST(group_server_lifecycle_and_orders) {
    const EasyWork easy;
    Run r;
    r.group.draft.requests = true;
    r.start();
    const std::string addr = r.address();

    // 1. Alice exports the coordinator file and attaches it to a headless server with NO owner
    // keys.
    const std::string fileJson =
        r.alice.client->groups().serve(*r.alice.mailbox, *r.alice.vault, addr, kNow * 1000);
    const auto file = bmc::group::readServerFile(fileJson);
    CHECK(file.has_value());

    Reader srv = makeServerReader();
    CHECK(srv.vault->identities().empty());
    srv.client->groups().attachServer(*srv.mailbox, *file, kNow);

    // Server opens the seeded state with coordinator keys alone and WAITS until named.
    const auto *srvGroup = srv.client->groups().find(*srv.mailbox, *srv.vault, addr);
    CHECK(srvGroup != nullptr && srvGroup->state != nullptr && srvGroup->state->opened);
    CHECK(srv.client->groups().serverState(*srv.mailbox, *srv.vault, addr) ==
          Groups::ServerState::Waiting);
    tick(srv, kNow);
    CHECK(groupJobs(srv).empty()); // does nothing while waiting

    // 2. Alice publishes the hand-off state naming `file->server`; clear JSON leaks no "server".
    goOn({&r.alice, &r.ben, &r.dave, &srv}, kNow + 10);
    const auto handOffBroadcasts = broadcasts(r.alice);
    CHECK(handOffBroadcasts.size() >= 2);
    const auto decoded = bmc::Wire::decodeBroadcast(handOffBroadcasts.back(), addr);
    CHECK(decoded.has_value());
    const auto clearDoc = bmc::json::parse(decoded->message.body);
    CHECK(clearDoc.has_value());
    CHECK(clearDoc->at("server").isUndefined()); // hidden inside encrypted box

    CHECK(srv.client->groups().serverState(*srv.mailbox, *srv.vault, addr) ==
          Groups::ServerState::Running);
    const auto aliceAfter = openGroup(r.alice, addr);
    CHECK(aliceAfter.state && aliceAfter.state->server == file->server);
    const size_t aliceBroadcastsAfterHandOff = broadcasts(r.alice).size();

    // 3. With Alice offline, Ben (admin) removes Dave -> server rotates the private chan!
    const int64_t chanBefore = openGroup(r.ben, addr).state->number;
    say(r.ben, r.group, said(Cmd::Remove, "dave"), (kNow + 20) * 1000);
    goOn({&r.ben, &r.dave, &srv}, kNow + 20);
    goOn({&r.ben, &r.dave, &srv}, kNow + 20 + 65); // past the 60-second removal batching window
    CHECK(openGroup(r.ben, addr).state->number > chanBefore);
    CHECK(!openGroup(r.ben, addr).settled.list.members.count(person("dave").address));
    CHECK(!openGroup(r.dave, addr).receives); // removed client cannot open next chan

    // 4. Private request from stranger Eve to coordinator -> server forwards as `asks` to Ben.
    Reader eve{bmc::test::tempDir(), "eve"};
    CHECK(opensAt(eve, r.group, kNow + 100));
    deliverBroadcast(eve, broadcasts(srv).back(), kNow + 100);
    eve.readAll(kNow + 100);
    eve.client->groups().ask(*eve.mailbox, *eve.vault, addr, person("eve").address,
                             "May I join please?", (kNow + 110) * 1000);
    goOn({&eve, &r.ben, &srv}, kNow + 110);
    const auto benWaiting =
        r.ben.client->groups().waiting(*r.ben.mailbox, *r.ben.vault, addr, kNow + 115);
    bool sawEve = false;
    for (const auto &req : benWaiting)
        if (req.person == person("eve").address)
            sawEve = true;
    CHECK(sawEve);

    // 5. Alice sends a remote `order` changing limits -> Alice spools ONLY a type-2 order message
    // (zero type-3 state broadcasts); then server applies it and publishes updated limits.
    r.alice.get(broadcasts(srv).back(), kNow + 120);
    r.alice.readAll(kNow + 120);
    Order limOrder;
    limOrder.limits = openGroup(r.alice, addr).settled.list.limits;
    limOrder.limits->chat.hour = 55;
    give(r.alice, r.group, limOrder, kNow + 130);
    handOut(r.alice, kNow + 130);
    const auto aliceOut = spooled(r.alice);
    CHECK(!aliceOut.empty());
    for (const auto &obj : aliceOut) {
        const auto h = bmc::Wire::header(obj);
        CHECK(h && h->type == 2); // message to coordinator, never a broadcast state
    }
    goOn({&r.alice, &r.ben, &srv}, kNow + 130);
    CHECK_EQ(openGroup(r.ben, addr).settled.list.limits.chat.hour, int64_t(55));
    CHECK_EQ(openGroup(r.alice, addr).settled.list.limits.chat.hour, int64_t(55));

    // 6. Forged `order` from Ben (admin, not owner) directly to coordinator changes NOTHING.
    bmc::group::Message forged;
    forged.cmd = Cmd::Order;
    forged.group = addr;
    forged.id = newId();
    forged.time = (kNow + 200) * 1000;
    forged.order.limits = openGroup(r.ben, addr).settled.list.limits;
    forged.order.limits->chat.hour = 999;
    const auto forgedObj =
        bmc::Wire::encodeMessage(person("ben"), bmc::Wire::publicIdentity(file->coordinator), "",
                                 bmc::group::writeMessage(forged), kNow + 200 + 28 * kDay);
    srv.get(forgedObj, kNow + 200);
    goOn({&r.ben, &srv}, kNow + 200);
    CHECK_EQ(openGroup(r.ben, addr).settled.list.limits.chat.hour, int64_t(55));

    // 7. Alice presses "Run it here" -> publishes state without `server` -> server stops!
    r.alice.client->groups().runHere(*r.alice.mailbox, *r.alice.vault, addr, (kNow + 300) * 1000);
    goOn({&r.alice, &r.ben, &srv}, kNow + 300);
    CHECK(openGroup(r.alice, addr).state->server.empty());
    CHECK(srv.client->groups().serverState(*srv.mailbox, *srv.vault, addr) ==
          Groups::ServerState::Stopped);
}

TEST(group_server_stops_after_offline_restart) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string addr = r.address();

    // Alice saves file #1 and publishes hand-off state.
    const std::string file1Json =
        r.alice.client->groups().serve(*r.alice.mailbox, *r.alice.vault, addr, kNow * 1000);
    const auto file1 = bmc::group::readServerFile(file1Json);
    CHECK(file1.has_value());
    goOn({&r.alice, &r.ben}, kNow + 10);

    // While server #1 was offline, Alice saves file #2 (new server id).
    const std::string file2Json =
        r.alice.client->groups().serve(*r.alice.mailbox, *r.alice.vault, addr, (kNow + 30) * 1000);
    const auto file2 = bmc::group::readServerFile(file2Json);
    CHECK(file2.has_value());
    CHECK(file1->server != file2->server);
    goOn({&r.alice, &r.ben}, kNow + 30);

    // Server #1 now starts for the first time and catches up -> sees file #2's state -> Stopped!
    Reader oldSrv = makeServerReader();
    oldSrv.client->groups().attachServer(*oldSrv.mailbox, *file1, kNow + 40);
    for (const auto &b : broadcasts(r.alice))
        oldSrv.get(b, kNow + 40);
    goOn({&oldSrv}, kNow + 40);
    CHECK(oldSrv.client->groups().serverState(*oldSrv.mailbox, *oldSrv.vault, addr) ==
          Groups::ServerState::Stopped);

    // Now Alice takes the coordinator back ("Run it here") while server #2 was offline.
    r.alice.client->groups().runHere(*r.alice.mailbox, *r.alice.vault, addr, (kNow + 60) * 1000);
    goOn({&r.alice, &r.ben}, kNow + 60);

    // Server #2 starts later and catches up -> sees newer state with empty `server` -> Stopped!
    Reader srv2 = makeServerReader();
    srv2.client->groups().attachServer(*srv2.mailbox, *file2, kNow + 70);
    for (const auto &b : broadcasts(r.alice))
        srv2.get(b, kNow + 70);
    goOn({&srv2}, kNow + 70);
    CHECK(srv2.client->groups().serverState(*srv2.mailbox, *srv2.vault, addr) ==
          Groups::ServerState::Stopped);
}

TEST(group_server_no_ack_and_no_getpubkey) {
    const EasyWork easy;
    Run r;
    r.start();
    const std::string addr = r.address();

    const std::string fileJson =
        r.alice.client->groups().serve(*r.alice.mailbox, *r.alice.vault, addr, kNow * 1000);
    const auto file = bmc::group::readServerFile(fileJson);
    CHECK(file.has_value());
    goOn({&r.alice}, kNow + 10);

    Reader srv = makeServerReader();
    srv.client->groups().attachServer(*srv.mailbox, *file, kNow + 15);
    for (const auto &b : broadcasts(r.alice))
        srv.get(b, kNow + 15);
    goOn({&srv}, kNow + 15);
    CHECK(srv.client->groups().serverState(*srv.mailbox, *srv.vault, addr) ==
          Groups::ServerState::Running);

    // Send both a getpubkey and an acknowledgment-requesting message to the coordinator.
    const auto gpk = bmc::Wire::getPubkey(addr, kNow + kDay);
    const auto ackMsg =
        mail(bmc::Wire::publicIdentity(file->coordinator), "Ping", "Do not ack", kNow + kDay);
    srv.get(gpk, kNow + 20);
    srv.get(ackMsg, kNow + 20);
    srv.readAll(kNow + 20);
    tick(srv, kNow + 20);

    for (const auto &job : srv.mailbox->jobs()) {
        CHECK(job.kind != "pubkey");
        CHECK(job.kind != "ack");
    }
}
