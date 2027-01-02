#include "card_view.h"
#include "chats_pane.h"
#include "miniapp_dev_dialog.h"
#include "qt_bridge.h"
#include "session.h"
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QToolButton>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/miniapp.h>
#include <bmc/miniapp_store.h>
#include <cstdio>

namespace {
int failures = 0;
int64_t gTestNow = 1770000000;
int64_t testClock() {
    return gTestNow;
}

void check(bool ok, const char *what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, what);
        ++failures;
    }
}
#define CHECK(expr, msg) check((expr), (msg), __LINE__)

QByteArray samplePngBytes() {
    QImage img(24, 24, QImage::Format_RGB32);
    img.fill(Qt::darkCyan);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

QString createSampleAppFolder(const QString &dirPath) {
    QDir().mkpath(dirPath);
    QFile mf(dirPath + "/manifest.json");
    mf.open(QIODevice::WriteOnly);
    mf.write(
        R"({"v":1,"id":"counter","name":"Counter","version":"1.0","api":1,"icon":"icon.png"})");
    mf.close();

    QFile icon(dirPath + "/icon.png");
    icon.open(QIODevice::WriteOnly);
    icon.write(samplePngBytes());
    icon.close();

    QFile js(dirPath + "/app.js");
    js.open(QIODevice::WriteOnly);
    js.write(R"(
        let total = 0;
        const voters = {};
        function draw() {
            ynotbit.render({
                v: 1,
                id: 'counter',
                blocks: [
                    { type: 'image', src: 'asset:icon.png', alt: 'Icon', size: 24 },
                    { type: 'text', text: 'votes=' + total },
                    { type: 'button', id: 'vote', text: 'Vote', style: 'primary' }
                ]
            });
        }
        console.log('counter loaded');
        draw();
        ynotbit.onUpdate(u => {
            if (!voters[u.from]) {
                voters[u.from] = true;
                total += u.payload.delta || 1;
            }
            draw();
        });
        ynotbit.onEvent(ev => {
            if (ev.id === 'vote') {
                console.log('vote clicked');
                ynotbit.send({ delta: 1 }, 'Voted');
            }
        });
    )");
    js.close();
    return dirPath;
}

// Delivers every pending queued chat from sender's mailbox into receiver's mailbox directly.
int deliverChats(bm::Session &from, bm::Session &to, QSet<QString> &deliveredIds) {
    int count = 0;
    const auto &fromMb = from.coreMailbox();
    auto &toMb = to.coreMailbox();
    for (const auto &item : fromMb.outbox()) {
        const auto idQ = bm::bridge::fromStd(item.id);
        if (!item.chat || deliveredIds.contains(idQ))
            continue;
        deliveredIds.insert(idQ);
        bmc::ChatPayload payload;
        const auto parsed =
            bmc::parseChatMessage(item.message.subject, item.message.body, &payload);
        if (parsed != bmc::ChatParseResult::Chat)
            continue;
        toMb.storeChat(item.id + "-rx", item.message.from, item.message.to, payload.seqno,
                       payload.body, item.expires, false);
        ++count;
    }
    if (count > 0)
        gTestNow += 2; // simulate Bitmessage transit time so replies have strictly later expiry
    return count;
}

void setupSession(bm::Session &s, const QString &dir, const QString &name, const QString &appboxBin,
                  QString &addrOut) {
    QDir().mkpath(dir);
    s.setAppboxProgram(appboxBin, {"--appbox"});
    const auto vaultPath = dir + "/vault.bmvault";
    const auto mailPath = dir + "/mail.bmmail";
    s.coreVault().create(bm::bridge::toStd(vaultPath), "secret123");
    const auto keyId = s.coreVault().addMailboxKey();
    s.coreMailbox().create(bm::bridge::toStd(mailPath), keyId, s.coreVault().mailboxKey(keyId));
    s.coreClient().bindMailboxToCache();
    addrOut = s.createRandomIdentity(name);
    CHECK(!addrOut.isEmpty(), "create identity");
}
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    bmc::setClockForTesting(testClock);
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path-to-ynotbit>\n", argv[0]);
        return 2;
    }
    const QString ynotbitBin = QString::fromLocal8Bit(argv[1]);

    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "temp dir created");
    const QString appFolder = createSampleAppFolder(tmp.filePath("counter-app"));
    const auto packed = bmc::packAppFolder(appFolder.toStdString());
    CHECK(packed.package.has_value(), "pack sample app folder");
    if (!packed)
        return 1;
    const QString ynappPath = tmp.filePath("counter.ynapp");
    {
        QFile f(ynappPath);
        CHECK(f.open(QIODevice::WriteOnly), "write counter.ynapp");
        f.write(reinterpret_cast<const char *>(packed.package->zipBytes.data()),
                qsizetype(packed.package->zipBytes.size()));
    }

    bm::Session alice(tmp.filePath("alice-node"), true);
    bm::Session bob(tmp.filePath("bob-node"), true);
    QString aliceAddr, bobAddr;
    setupSession(alice, tmp.filePath("alice"), "Alice", ynotbitBin, aliceAddr);
    setupSession(bob, tmp.filePath("bob"), "Bob", ynotbitBin, bobAddr);

    // 1. Alice inspects and sends counter.ynapp to Bob.
    const auto info = alice.inspectMiniAppFile(ynappPath);
    CHECK(info.value("ok").toBool() && info.value("name").toString() == "Counter" &&
              info.value("estimatedSeconds").toInt() >= 1,
          "inspectMiniAppFile validates package and compiles app.js in --appbox");

    QString instId;
    CHECK(alice.sendMiniAppFile(aliceAddr, bobAddr, ynappPath, &instId) && !instId.isEmpty(),
          "Alice sends mini app package");

    // Alice's sent app opens at once with initial card and no { } button.
    const auto aliceMsgs0 = alice.chatMessages(aliceAddr, bobAddr);
    CHECK(aliceMsgs0.size() == 1, "Alice has one bubble for the mini app");
    const auto aliceMini0 = aliceMsgs0.first().toMap().value("miniapp").toMap();
    CHECK(aliceMini0.value("opened").toBool() && !aliceMsgs0.first().toMap().contains("json") &&
              aliceMini0.value("lastCard").toString().contains("votes=0"),
          "Alice's sent mini app opened immediately with initial card and no JSON button");

    // 2. Deliver package to Bob -> Bob sees closed placeholder + stranger warning + Open button.
    QSet<QString> delivered;
    CHECK(deliverChats(alice, bob, delivered) == 1, "delivered package to Bob");
    const auto bobMsgs0 = bob.chatMessages(bobAddr, aliceAddr);
    CHECK(bobMsgs0.size() == 1, "Bob has one bubble for the received mini app");

    bm::ChatsPane bobPane;
    bobPane.resize(640, 480);
    bobPane.show();
    bobPane.setMiniAppAssetLoader(
        [&](const QString &id, const QString &path) { return bob.miniAppAsset(id, path); });
    bobPane.setConversation(bobAddr, "Bob", aliceAddr, "Alice", false);
    bobPane.setMessages(bobMsgs0, false);

    CHECK(bobPane.findChildren<QToolButton *>("chatJsonButton").isEmpty(),
          "no { } button on mini-app bubble");
    CHECK(bobPane.findChild<QLabel *>("miniAppStrangerWarning") != nullptr,
          "placeholder warns when sender is not in contacts");
    auto *openBtn = bobPane.findChild<QPushButton *>("miniAppOpenButton");
    CHECK(openBtn != nullptr, "closed mini app shows Open button");

    QSignalSpy openSpy(&bobPane, &bm::ChatsPane::openMiniAppRequested);
    if (openBtn)
        openBtn->click();
    CHECK(openSpy.count() == 1 && openSpy.at(0).at(0).toString() == instId,
          "clicking Open emits openMiniAppRequested with matching instanceId");

    // 3. Bob opens the app -> CardView renders with asset:icon.png and Vote button.
    CHECK(bob.openMiniApp(instId), "Bob opens mini app");
    bobPane.setMessages(bob.chatMessages(bobAddr, aliceAddr), false);
    auto *bobCard = bobPane.findChild<bm::CardView *>("cardView");
    CHECK(bobCard != nullptr, "opened mini app renders CardView");
    auto *bobImg = bobCard ? bobCard->findChild<QLabel *>("cardImage") : nullptr;
    CHECK(bobImg && !bobImg->pixmap().isNull(), "CardView loads asset:icon.png from ZIP package");

    // 4. Bob clicks Vote -> queues update (no new chat bubble!) and sees votes=1 locally.
    QSignalSpy eventSpy(&bobPane, &bm::ChatsPane::miniAppEventRequested);
    auto *voteBtn = bobCard ? bobCard->findChild<QPushButton *>("cardButton") : nullptr;
    CHECK(voteBtn != nullptr, "Vote button present inside mini-app CardView");
    if (voteBtn)
        voteBtn->click();
    CHECK(eventSpy.count() == 1, "button click emits miniAppEventRequested");
    CHECK(bob.triggerMiniAppEvent(instId, eventSpy.at(0).at(1).toMap()), "Bob triggers Vote event");
    CHECK(bob.chatMessages(bobAddr, aliceAddr).size() == 1,
          "sending an update adds no second chat bubble");
    CHECK(bob.chatMessages(bobAddr, aliceAddr)
              .first()
              .toMap()
              .value("miniapp")
              .toMap()
              .value("lastCard")
              .toString()
              .contains("votes=1"),
          "Bob's own vote applied immediately");

    // 5. Deliver Bob's update to Alice -> no new bubble, Alice's card updates to votes=1 with dot!
    CHECK(deliverChats(bob, alice, delivered) == 1, "delivered Bob's update to Alice");
    alice.processPendingMiniAppUpdates(true);
    const auto aliceMsgs1 = alice.chatMessages(aliceAddr, bobAddr);
    CHECK(aliceMsgs1.size() == 1, "receiving an update adds no second chat bubble on Alice");
    const auto aliceMini1 = aliceMsgs1.first().toMap().value("miniapp").toMap();
    CHECK(aliceMini1.value("lastCard").toString().contains("votes=1") &&
              aliceMini1.value("unread").toBool(),
          "Alice's card updated to votes=1 and shows unread dot");
    CHECK(alice.unreadCounts().chats >= 1, "unread mini app counts toward chat unread badge");

    // 6. Alice votes too -> both converge on votes=2.
    CHECK(alice.triggerMiniAppEvent(
              instId, {{"type", "button"}, {"id", "vote"}, {"values", QVariantMap{}}}),
          "Alice triggers Vote event");
    CHECK(deliverChats(alice, bob, delivered) == 1, "delivered Alice's update to Bob");
    bob.processPendingMiniAppUpdates(true);
    const QString aliceCard2 = alice.chatMessages(aliceAddr, bobAddr)
                                   .first()
                                   .toMap()
                                   .value("miniapp")
                                   .toMap()
                                   .value("lastCard")
                                   .toString();
    const QString bobCard2 = bob.chatMessages(bobAddr, aliceAddr)
                                 .first()
                                 .toMap()
                                 .value("miniapp")
                                 .toMap()
                                 .value("lastCard")
                                 .toString();
    CHECK(aliceCard2 == bobCard2 && aliceCard2.contains("votes=2"),
          "Alice and Bob converge on the exact same card (votes=2)");

    // 7. Composer menu & developer mode toggle.
    auto *menuBtn = bobPane.findChild<QToolButton *>("chatMiniAppButton");
    CHECK(menuBtn && menuBtn->menu() && menuBtn->menu()->actions().size() == 5,
          "composer has Mini app menu with Poll, Chess, separator, file, and folder actions");
    if (menuBtn && menuBtn->menu() && menuBtn->menu()->actions().size() == 5) {
        CHECK(!menuBtn->menu()->actions().at(4)->isVisible(),
              "folder action hidden when developer mode is off");
        bobPane.setDeveloperMode(true);
        CHECK(menuBtn->menu()->actions().at(4)->isVisible(),
              "folder action visible when developer mode is on");
    }

    // 8. Developer mode dialog loads folder, logs console.log, and sends nothing to mailbox.
    const size_t bobOutboxBefore = bob.coreMailbox().outbox().size();
    {
        bm::MiniAppDevDialog dev(bob, appFolder, false);
        dev.show();
        CHECK(dev.logsText().contains("counter loaded"), "dev dialog shows console.log on load");
        auto *devVote = dev.cardView()->findChild<QPushButton *>("cardButton");
        CHECK(devVote != nullptr, "dev dialog renders Vote button");
        if (devVote)
            devVote->click();
        CHECK(dev.logsText().contains("vote clicked") && dev.logsText().contains("not transmitted"),
              "dev dialog logs events and local sends without transmitting");
    }
    CHECK(bob.coreMailbox().outbox().size() == bobOutboxBefore,
          "dev dialog sent nothing over the network");

    // 9. Deleting the app message deletes its instance, updates, and storage.
    const QString bobMsgId =
        bob.chatMessages(bobAddr, aliceAddr).first().toMap().value("id").toString();
    CHECK(bob.deleteMiniAppMessage(bobMsgId), "deleteMiniAppMessage succeeds");
    CHECK(bob.chatMessages(bobAddr, aliceAddr).isEmpty(), "deleted mini app disappears from chat");

    // 10. Built-in Poll: two sessions exchange setup and votes and end with the exact same card.
    const auto pollInfo = alice.inspectBuiltinMiniApp("poll");
    CHECK(pollInfo.value("ok").toBool() && pollInfo.value("name").toString() == "Poll",
          "inspectBuiltinMiniApp('poll') compiles and validates");
    QString pollId;
    CHECK(alice.sendBuiltinMiniApp(aliceAddr, bobAddr, "poll", &pollId) && !pollId.isEmpty(),
          "Alice sends built-in Poll");
    CHECK(alice.triggerMiniAppEvent(pollId, {{"type", "button"},
                                             {"id", "create"},
                                             {"values", QVariantMap{{"question", "Lunch?"},
                                                                    {"options", "Pizza\nSushi"}}}}),
          "Alice creates Poll options");
    CHECK(deliverChats(alice, bob, delivered) >= 2, "delivered Poll package and setup to Bob");
    CHECK(bob.openMiniApp(pollId), "Bob opens Poll");
    CHECK(
        bob.triggerMiniAppEvent(
            pollId, {{"type", "button"}, {"id", "vote"}, {"values", QVariantMap{{"pick", "o2"}}}}),
        "Bob votes Sushi");
    CHECK(
        alice.triggerMiniAppEvent(
            pollId, {{"type", "button"}, {"id", "vote"}, {"values", QVariantMap{{"pick", "o1"}}}}),
        "Alice votes Pizza");
    deliverChats(bob, alice, delivered);
    deliverChats(alice, bob, delivered);
    alice.processPendingMiniAppUpdates(true);
    bob.processPendingMiniAppUpdates(true);

    auto findCardByInstance = [](const QVariantList &msgs, const QString &id) -> QString {
        for (const auto &v : msgs) {
            const auto ma = v.toMap().value("miniapp").toMap();
            if (ma.value("instanceId").toString() == id)
                return ma.value("lastCard").toString();
        }
        return {};
    };
    const QString alicePollCard =
        findCardByInstance(alice.chatMessages(aliceAddr, bobAddr), pollId);
    const QString bobPollCard = findCardByInstance(bob.chatMessages(bobAddr, aliceAddr), pollId);
    CHECK(!alicePollCard.isEmpty() && alicePollCard == bobPollCard &&
              alicePollCard.contains("Lunch?") && alicePollCard.contains("Pizza — 1 (50%)") &&
              alicePollCard.contains("Sushi — 1 (50%)") && alicePollCard.contains("Total votes: 2"),
          "Alice and Bob converge on the exact same Poll card (1-1 split)");

    // Bob switches vote to Pizza -> still 2 total votes (one vote per address).
    CHECK(
        bob.triggerMiniAppEvent(
            pollId, {{"type", "button"}, {"id", "vote"}, {"values", QVariantMap{{"pick", "o1"}}}}),
        "Bob changes vote to Pizza");
    deliverChats(bob, alice, delivered);
    alice.processPendingMiniAppUpdates(true);
    const QString alicePollCard2 =
        findCardByInstance(alice.chatMessages(aliceAddr, bobAddr), pollId);
    const QString bobPollCard2 = findCardByInstance(bob.chatMessages(bobAddr, aliceAddr), pollId);
    CHECK(alicePollCard2 == bobPollCard2 && alicePollCard2.contains("Pizza — 2 (100%)") &&
              alicePollCard2.contains("Total votes: 2"),
          "changing a vote replaces previous vote (one vote per address)");

    // 11. Built-in Chess: two sessions validate moves via chess.js, load PNG pieces, and converge.
    const auto chessInfo = alice.inspectBuiltinMiniApp("chess");
    CHECK(chessInfo.value("ok").toBool() && chessInfo.value("name").toString() == "Chess",
          "inspectBuiltinMiniApp('chess') compiles and validates");
    QString chessId;
    CHECK(alice.sendBuiltinMiniApp(aliceAddr, bobAddr, "chess", &chessId) && !chessId.isEmpty(),
          "Alice sends built-in Chess");
    CHECK(deliverChats(alice, bob, delivered) == 1, "delivered Chess package to Bob");
    CHECK(bob.openMiniApp(chessId), "Bob opens Chess");

    // Verify all 12 piece PNGs are bundled in the Chess package and board renders in ChatsPane.
    CHECK(!bob.miniAppAsset(chessId, "pieces/wp.png").isEmpty() &&
              !bob.miniAppAsset(chessId, "pieces/bk.png").isEmpty(),
          "Chess piece PNG images are bundled as package assets");
    bobPane.setMessages(bob.chatMessages(bobAddr, aliceAddr), false);
    auto *chessBoard = bobPane.findChild<bm::CardBoardWidget *>("cardBoard");
    CHECK(chessBoard && chessBoard->cols() == 8 && chessBoard->rows() == 8,
          "Chess renders an 8x8 CardBoardWidget");

    // Alice (White) plays e2 (cell 52) -> e4 (cell 36).
    CHECK(
        alice.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 52}, {"values", QVariantMap{}}}),
        "Alice selects White pawn at e2");
    CHECK(
        alice.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 36}, {"values", QVariantMap{}}}),
        "Alice moves e2 to e4");
    CHECK(deliverChats(alice, bob, delivered) == 1, "delivered White move e2->e4 to Bob");
    bob.processPendingMiniAppUpdates(true);

    // Bob (Black) attempts illegal e7 (12) -> e4 (36): chess.js rejects it, no update queued.
    const size_t bobOutBeforeIllegal = bob.coreMailbox().outbox().size();
    CHECK(
        bob.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 12}, {"values", QVariantMap{}}}),
        "Bob selects Black pawn at e7");
    CHECK(
        bob.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 36}, {"values", QVariantMap{}}}),
        "Bob attempts illegal e7->e4");
    CHECK(bob.coreMailbox().outbox().size() == bobOutBeforeIllegal,
          "illegal chess move sends no update");

    // Bob (Black) plays legal e7 (12) -> e5 (28).
    CHECK(
        bob.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 12}, {"values", QVariantMap{}}}),
        "Bob re-selects Black pawn at e7");
    CHECK(
        bob.triggerMiniAppEvent(
            chessId, {{"type", "board"}, {"id", "board"}, {"cell", 28}, {"values", QVariantMap{}}}),
        "Bob moves e7 to e5");
    CHECK(deliverChats(bob, alice, delivered) == 1, "delivered Black move e7->e5 to Alice");
    alice.processPendingMiniAppUpdates(true);

    const QString aliceChessCard =
        findCardByInstance(alice.chatMessages(aliceAddr, bobAddr), chessId);
    const QString bobChessCard = findCardByInstance(bob.chatMessages(bobAddr, aliceAddr), chessId);
    CHECK(!aliceChessCard.isEmpty() && aliceChessCard == bobChessCard &&
              aliceChessCard.contains("White to move") && aliceChessCard.contains("Last move: e5"),
          "Alice and Bob converge on the exact same Chess board card after 1. e4 e5");

    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("PASS miniapp_ui_tests\n");
    return 0;
}
