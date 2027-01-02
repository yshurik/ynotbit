// The group's door (docs/mini-apps.md): open door card in state, encrypted JS checker in box,
// request values, checker triage (Waiting vs Set aside by the check), asks forwarding, and
// limits.
#include "group_world.h"
#include "pow_guards.h"
#include <bmc/error.h>
#include <bmc/group_message.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
#include <bmc/group_state.h>
#include <bmc/json.h>
#include <cstring>

using bmc::Code;
using bmc::group::Cmd;
using bmc::group::Kind;
using fake::EasyWork;
using fake::goOn;
using fake::kCreated;
using fake::kDay;
using fake::kHour;
using fake::kNow;
using fake::openGroup;
using fake::said;
using fake::scanned;
using fake::tick;

namespace {
const std::string kSampleDoorCard =
    R"({"v":1,"id":"door","blocks":[{"type":"text","text":"Be kind."},{"type":"field","id":"q1","label":"Why join?"},{"type":"check","id":"q2","label":"Agree to rules"},{"type":"button","id":"ask","text":"Ask to join","style":"primary"}]})";

const std::string kSampleChecker =
    R"(function check(req) { return { show: req.values.q1 === "hello", note: "checked" }; })";

bmc::Identity stranger(int number) {
    const auto made =
        bmc::hash(bmc::Digest::Sha512, bmc::view("door-stranger " + std::to_string(number)));
    bmc::Identity identity;
    std::memcpy(identity.keys.data(), made.data(), identity.keys.size());
    identity.address = bmc::group::addressOf(bmc::group::publicKeys(identity));
    return identity;
}

bmc::group::Message doorRequest(const std::string &valuesJson, const std::string &words = {}) {
    auto message = said(Cmd::Request);
    message.values = valuesJson;
    message.words = words;
    return message;
}
} // namespace

TEST(group_door_card_validation) {
    CHECK(bmc::group::validDoorCard(kSampleDoorCard));
    CHECK(!bmc::group::validDoorCard(""));
    CHECK(!bmc::group::validDoorCard("{}"));

    // Exactly 5 questions is allowed; 6 questions is rejected (including inside a row).
    std::string five = R"({"v":1,"id":"d","blocks":[)";
    for (int i = 1; i <= 5; ++i) {
        if (i > 1)
            five += ',';
        five += R"({"type":"field","id":"q)" + std::to_string(i) + R"(","label":"Q"})";
    }
    five += R"(]})";
    CHECK(bmc::group::validDoorCard(five));

    std::string six = R"({"v":1,"id":"d","blocks":[)";
    for (int i = 1; i <= 5; ++i)
        six += R"({"type":"field","id":"q)" + std::to_string(i) + R"(","label":"Q"},)";
    six += R"({"type":"row","blocks":[{"type":"check","id":"q6","label":"Extra"}]}]})";
    CHECK(!bmc::group::validDoorCard(six));

    // Non-plain blocks (board, picture, image) are rejected in door cards.
    CHECK(!bmc::group::validDoorCard(
        R"({"v":1,"id":"d","blocks":[{"type":"board","id":"b","cols":2,"rows":2,"cells":[{},{},{},{}]}]})"));
    CHECK(!bmc::group::validDoorCard(
        R"({"v":1,"id":"d","blocks":[{"type":"picture","id":"p","label":"Photo"}]})"));
    CHECK(!bmc::group::validDoorCard(
        R"({"v":1,"id":"d","blocks":[{"type":"image","src":"asset:icon.png"}]})"));

    // Over 8 KiB card is rejected.
    std::string huge = R"({"v":1,"id":"d","blocks":[{"type":"text","text":")" +
                       std::string(3500, 'a') + R"("},{"type":"text","text":")" +
                       std::string(3500, 'b') + R"("},{"type":"text","text":")" +
                       std::string(1500, 'c') + R"("}]})";
    CHECK(huge.size() > bmc::group::kMaxDoorCardBytes);
    CHECK(!bmc::group::validDoorCard(huge));
}

TEST(group_door_state_open_and_box) {
    for (const Kind kind : {Kind::Private, Kind::Public}) {
        const auto owner = fake::person("alice");
        const auto coord = bmc::group::coordinatorOf(owner, "Door Club");
        auto state = bmc::group::newGroup(owner, coord, "Door Club", kind, kCreated);
        state.rev = 1;
        state.requests = true;
        state.doorCard = kSampleDoorCard;
        state.doorChecker = kSampleChecker;
        if (kind == Kind::Private) {
            const auto chan = bmc::group::privateChan(coord, kCreated, 1, {owner.address});
            bmc::group::ChanKeys ck;
            std::memcpy(ck.key.data(), chan.keys.data() + 32, 32);
            ck.signing = bmc::group::publicKeys(chan).signing;
            state.chan = std::move(ck);
        }
        const std::string body = bmc::group::writeState(state, coord, bmc::group::Seal::draw());

        // Outsider sees the open door card but never the encrypted checker.
        const auto outsider = bmc::group::readState(body, coord.address);
        CHECK(outsider.has_value());
        CHECK(!outsider->opened);
        CHECK(!outsider->doorCard.empty());
        CHECK(outsider->doorChecker.empty());

        // Owner opening the box sees both.
        const bmc::ByteView ownerEnc(owner.keys.data() + 32, 32);
        const auto opened = bmc::group::readState(body, coord.address, {ownerEnc, {}});
        CHECK(opened.has_value());
        CHECK(opened->opened);
        CHECK_EQ(opened->doorCard, outsider->doorCard);
        CHECK_EQ(opened->doorChecker, kSampleChecker);

        // Checker over 16 KiB is rejected.
        state.doorChecker = std::string(bmc::group::kMaxDoorCheckerBytes + 1, 'x');
        bool threw = false;
        try {
            (void)bmc::group::writeState(state, coord, bmc::group::Seal::draw());
        } catch (const bmc::Error &) {
            threw = true;
        }
        CHECK(threw);
    }

    // Without door or checker, neither field is emitted in the state JSON.
    const auto owner = fake::person("alice");
    const auto coord = bmc::group::coordinatorOf(owner, "Plain Club");
    auto plain = bmc::group::newGroup(owner, coord, "Plain Club", Kind::Public, kCreated);
    plain.rev = 1;
    const std::string plainBody = bmc::group::writeState(plain, coord, bmc::group::Seal::draw());
    CHECK(plainBody.find("\"door\"") == std::string::npos);
}

TEST(group_door_order_and_messages) {
    const auto owner = fake::person("alice");
    const auto coord = bmc::group::coordinatorOf(owner, "Door Order");

    // Order setting and clearing door & checker.
    bmc::group::Message orderMsg;
    orderMsg.cmd = Cmd::Order;
    orderMsg.group = coord.address;
    orderMsg.id.assign(8, 1);
    orderMsg.time = kNow * 1000;
    orderMsg.order.doorCard = kSampleDoorCard;
    orderMsg.order.doorChecker = kSampleChecker;
    const auto rawOrder = bmc::group::writeMessage(orderMsg);
    const auto parsedOrder = bmc::group::readMessage(rawOrder);
    CHECK(parsedOrder.has_value());
    CHECK(parsedOrder->order.doorCard.has_value());
    CHECK(parsedOrder->order.doorChecker.has_value());
    CHECK_EQ(*parsedOrder->order.doorChecker, kSampleChecker);

    // Order clearing door & checker.
    bmc::group::Message clearMsg;
    clearMsg.cmd = Cmd::Order;
    clearMsg.group = coord.address;
    clearMsg.id.assign(8, 2);
    clearMsg.time = kNow * 1000;
    clearMsg.order.doorCard = std::string();
    clearMsg.order.doorChecker = std::string();
    const auto parsedClear = bmc::group::readMessage(bmc::group::writeMessage(clearMsg));
    CHECK(parsedClear.has_value());
    CHECK(parsedClear->order.doorCard.has_value() && parsedClear->order.doorCard->empty());
    CHECK(parsedClear->order.doorChecker.has_value() && parsedClear->order.doorChecker->empty());

    // Carry through planNext & stateFrom.
    auto base = bmc::group::newGroup(owner, coord, "Door Order", Kind::Public, kCreated);
    base.rev = 1;
    const auto book = bmc::group::newBook(base, coord.address, kCreated);
    const std::vector<bmc::group::Given> given{
        {{kNow * 1000, bmc::group::tagOf(owner.address, orderMsg.id)},
         parsedOrder->order,
         false,
         kNow}};
    const auto planned = bmc::group::planNext(base, book, given, {}, kNow);
    CHECK(!planned.doorCard.empty());
    CHECK_EQ(planned.doorChecker, kSampleChecker);
    const auto next = bmc::group::stateFrom(base, planned, coord);
    CHECK_EQ(next.doorCard, planned.doorCard);
    CHECK_EQ(next.doorChecker, kSampleChecker);
    CHECK(!bmc::group::sayTheSame(base, next));

    // Request with door values (<= 2000 bytes) and Asks with values + note.
    bmc::group::Message req;
    req.cmd = Cmd::Request;
    req.group = coord.address;
    req.values = R"({"q1":"hello","q2":true})";
    const auto parsedReq = bmc::group::readMessage(bmc::group::writeMessage(req));
    CHECK(parsedReq.has_value());
    CHECK(parsedReq->words.empty());
    CHECK_EQ(parsedReq->values, R"({"q1":"hello","q2":true})");

    // Request with values > 2000 bytes rejected.
    bmc::group::Message bigReq;
    bigReq.cmd = Cmd::Request;
    bigReq.group = coord.address;
    bigReq.values = R"({"q1":")" + std::string(2000, 'a') + R"("})";
    bool threw = false;
    try {
        (void)bmc::group::writeMessage(bigReq);
    } catch (const bmc::Error &) {
        threw = true;
    }
    CHECK(threw);

    // Asks with values + note.
    bmc::group::Message asks;
    asks.cmd = Cmd::Asks;
    asks.group = coord.address;
    asks.address = fake::person("erin").address;
    asks.keys = bmc::group::publicKeys(fake::person("erin"));
    asks.values = req.values;
    asks.note = "Looks good";
    asks.until = kNow + 7 * kDay;
    const auto parsedAsks = bmc::group::readMessage(bmc::group::writeMessage(asks));
    CHECK(parsedAsks.has_value());
    CHECK_EQ(parsedAsks->values, req.values);
    CHECK_EQ(parsedAsks->note, std::string("Looks good"));
}

TEST(group_door_checker_triage_and_forwarding) {
    const EasyWork easy;
    fake::HandmadeGroup friends("alice", "Door Group", Kind::Private, kCreated);
    friends.letIn("ben", kCreated / kDay);
    friends.draft.list.admins = {fake::person("ben").address};
    friends.draft.requests = true;
    friends.draft.doorCard = kSampleDoorCard;
    friends.draft.doorChecker = kSampleChecker;
    const auto first = friends.state(kCreated + kHour);

    fake::Reader alice(bmc::test::tempDir(), "alice");
    fake::Reader ben(bmc::test::tempDir(), "ben");
    fake::Reader erin(bmc::test::tempDir(), "erin");
    alice.mailbox->saveContact(fake::person("erin").address, "Erin");

    // Outsider erin opens the private group (box stays closed), sees open doorCard, and submits
    // door answers via ask(..., valuesJson).
    erin.client->groups().open(*erin.mailbox, friends.address(), fake::person("erin").address,
                               kCreated);
    erin.get(first, kNow);
    erin.readAll(kNow);
    const auto &erinView = openGroup(erin, friends.address());
    CHECK(erinView.state == nullptr);
    CHECK(erinView.hasNewest);
    CHECK(erinView.newestRequests);
    CHECK(!erinView.doorCard.empty());
    CHECK(erin.client->groups().ask(*erin.mailbox, *erin.vault, friends.address(),
                                    fake::person("erin").address, "", kNow * 1000,
                                    R"({"q1":"hello","q2":true})") > 0);

    // Owner alice and admin ben take part.
    for (auto *r : {&alice, &ben}) {
        r->client->groups().open(*r->mailbox, friends.address(),
                                 r->vault->identities().at(0).address, kCreated);
        r->get(first, kNow);
        r->readAll(kNow);
    }

    // Install door checker on owner alice.
    bool sawContact = false;
    alice.client->groups().setDoorChecker(
        [&](const std::string &code, const bmc::DoorCheckInput &in) -> bmc::DoorCheckResult {
            CHECK_EQ(code, kSampleChecker);
            if (in.from == fake::person("erin").address)
                sawContact = in.contact;
            const auto parsed = bmc::json::parse(in.valuesJson);
            const std::string ans = parsed ? parsed->at("q1").toString() : std::string();
            if (ans == "fail")
                return {false, true, ""}; // simulate checker error/timeout
            if (ans == "hello")
                return {true, true, in.contact ? "Known contact" : "Welcome"};
            return {true, false, "Wrong answer"};
        });

    // Three requests arrive at alice: erin (show:true, contact:true), spam (show:false), and
    // broken (checker error -> shown with "The check failed").
    const auto spammer = stranger(1);
    const auto broken = stranger(2);
    const auto makeReqFrom = [&](const bmc::Identity &who, const std::string &vals) {
        auto m = doorRequest(vals);
        m.group = friends.address();
        return bmc::Wire::encodeMessage(who, bmc::Wire::publicIdentity(friends.coordinator), "",
                                        bmc::group::writeMessage(m), kNow + 7 * kDay);
    };
    alice.get(makeReqFrom(fake::person("erin"), R"({"q1":"hello","q2":true})"), kNow);
    alice.get(makeReqFrom(spammer, R"({"q1":"spam","q2":false})"), kNow);
    alice.get(makeReqFrom(broken, R"({"q1":"fail","q2":true})"), kNow);
    alice.readAll(kNow);
    CHECK(sawContact);

    // Check alice's waiting list: erin and broken are visible; spammer is set aside.
    const auto aliceReqs =
        alice.client->groups().waiting(*alice.mailbox, *alice.vault, friends.address(), kNow);
    CHECK_EQ(aliceReqs.size(), size_t(3));
    const auto findReq = [](const std::vector<bmc::GroupRequest> &list, const std::string &who) {
        for (const auto &r : list)
            if (r.person == who)
                return r;
        return bmc::GroupRequest{};
    };
    const auto erinReq = findReq(aliceReqs, fake::person("erin").address);
    const auto spamReq = findReq(aliceReqs, spammer.address);
    const auto brokenReq = findReq(aliceReqs, broken.address);
    CHECK(!erinReq.setAside);
    CHECK_EQ(erinReq.note, std::string("Known contact"));
    CHECK_EQ(alice.client->groups().requestValues(alice.client->cache(), *alice.mailbox,
                                                  *alice.vault, friends.address(), erinReq),
             R"({"q1":"hello","q2":true})");
    CHECK(spamReq.setAside);
    CHECK_EQ(spamReq.note, std::string("Wrong answer"));
    CHECK(!brokenReq.setAside);
    CHECK_EQ(brokenReq.note, std::string("The check failed"));

    // Owner forwards in `asks` ONLY the shown requests (erin & broken), NOT spammer, and ben gets
    // their values and notes!
    goOn({&alice, &ben}, kNow);
    const auto benReqs =
        ben.client->groups().waiting(*ben.mailbox, *ben.vault, friends.address(), kNow);
    CHECK_EQ(benReqs.size(), size_t(2));
    const auto benErin = findReq(benReqs, fake::person("erin").address);
    const auto benBroken = findReq(benReqs, broken.address);
    CHECK(!benErin.person.empty() && !benErin.setAside);
    CHECK_EQ(benErin.note, std::string("Known contact"));
    CHECK_EQ(ben.client->groups().requestValues(ben.client->cache(), *ben.mailbox, *ben.vault,
                                                friends.address(), benErin),
             R"({"q1":"hello","q2":true})");
    CHECK(!benBroken.person.empty() && !benBroken.setAside);
    CHECK_EQ(benBroken.note, std::string("The check failed"));
    CHECK(findReq(benReqs, spammer.address).person.empty());

    // Set-aside requests do NOT consume the 200 visible waiting cap, and Allow still works on them!
    alice.client->groups().allow(alice.client->cache(), *alice.mailbox, *alice.vault,
                                 friends.address(), spammer.address, kNow * 1000);
    const auto afterAllow =
        alice.client->groups().waiting(*alice.mailbox, *alice.vault, friends.address(), kNow);
    CHECK(findReq(afterAllow, spammer.address).person.empty());
}

TEST(group_door_set_aside_excludes_waiting_cap) {
    const EasyWork easy;
    fake::HandmadeGroup friends("alice", "Door Cap", Kind::Private, kCreated);
    friends.draft.requests = true;
    friends.draft.doorCard = kSampleDoorCard;
    friends.draft.doorChecker = kSampleChecker;
    const auto first = friends.state(kCreated + kHour);

    fake::Reader alice(bmc::test::tempDir(), "alice");
    alice.client->groups().open(*alice.mailbox, friends.address(), fake::person("alice").address,
                                kCreated);
    alice.get(first, kNow);
    alice.readAll(kNow);
    alice.client->groups().setDoorChecker(
        [](const std::string &, const bmc::DoorCheckInput &in) -> bmc::DoorCheckResult {
            const auto parsed = bmc::json::parse(in.valuesJson);
            const bool good = parsed && parsed->at("q1").toString() == "good";
            return {true, good, good ? "ok" : "spam"};
        });

    const auto makeReq = [&](const bmc::Identity &who, const std::string &ans) {
        auto m = doorRequest(R"({"q1":")" + ans + R"("})");
        m.group = friends.address();
        return bmc::Wire::encodeMessage(who, bmc::Wire::publicIdentity(friends.coordinator), "",
                                        bmc::group::writeMessage(m), kNow + 7 * kDay);
    };
    // 205 spammers set aside by the checker MUST NOT block a real applicant from entering the 200
    // visible waiting slots!
    for (int i = 0; i < 205; ++i)
        alice.get(makeReq(stranger(100 + i), "spam"), kNow);
    const auto realApplicant = stranger(999);
    alice.get(makeReq(realApplicant, "good"), kNow);
    alice.readAll(kNow);

    const auto all =
        alice.client->groups().waiting(*alice.mailbox, *alice.vault, friends.address(), kNow);
    bool foundReal = false;
    int asideCount = 0;
    for (const auto &r : all) {
        if (r.person == realApplicant.address) {
            foundReal = true;
            CHECK(!r.setAside);
        }
        if (r.setAside)
            ++asideCount;
    }
    CHECK(foundReal);
    CHECK_EQ(asideCount, 205);
}
