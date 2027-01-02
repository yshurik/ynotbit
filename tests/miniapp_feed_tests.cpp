#include "card_view.h"
#include "feed_card.h"
#include "feed_view.h"
#include "post_box.h"
#include "qt_bridge.h"
#include "session.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QToolButton>
#include <bmc/clock.h>
#include <bmc/miniapp.h>
#include <bmc/miniapp_store.h>
#include <cstdio>
#include <set>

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

QString createTestPngWithMetadata(const QString &path, int w, int h) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::darkYellow);
    img.setText("Location", "SECRET_SHOP_GPS");
    img.save(path, "PNG");
    return path;
}

void setupSession(bm::Session &s, const QString &dir, const QString &label, const QString &ynotbit,
                  QString &addrOut) {
    QDir().mkpath(dir);
    s.setAppboxProgram(ynotbit, {"--appbox"});
    const auto vaultPath = dir + "/vault.bmvault";
    const auto mailPath = dir + "/mail.bmmail";
    s.coreVault().create(bm::bridge::toStd(vaultPath), "testpass123");
    const auto keyId = s.coreVault().addMailboxKey();
    s.coreMailbox().create(bm::bridge::toStd(mailPath), keyId, s.coreVault().mailboxKey(keyId));
    s.coreClient().bindMailboxToCache();
    addrOut = s.createRandomIdentity(label);
    CHECK(!addrOut.isEmpty(), "createRandomIdentity succeeds");
    CHECK(s.mailboxOpen(), "mailbox opens");
}

// Delivers newly queued broadcasts from `from`'s outbox into `to`'s Broadcasts folder.
int deliverBroadcasts(bm::Session &from, bm::Session &to, std::set<std::string> &deliveredIds) {
    int delivered = 0;
    const auto items = from.coreMailbox().outbox();
    for (const auto &item : items) {
        if (item.kind != "broadcast")
            continue;
        if (deliveredIds.count(item.id))
            continue;
        deliveredIds.insert(item.id);
        gTestNow += 2;
        to.coreMailbox().storeRouted("bc-" + item.id, item.message.from, item.message.from,
                                     item.message.subject, item.message.body, -1, "Broadcasts",
                                     item.expires);
        ++delivered;
    }
    if (delivered > 0)
        to.processPendingMiniAppUpdates(true);
    return delivered;
}

QString createProbeFeedApp(const QString &path) {
    const auto pkg = bmc::packAppFiles({
        {"manifest.json",
         bmc::bytesOf(R"({"v":1,"id":"probe","name":"Probe","version":"1.0","api":1})")},
        {"app.js", bmc::bytesOf(R"(
            let logText = 'me=' + (ynotbit.me === null ? 'null' : ynotbit.me.address);
            let sentCount = 0;
            function draw() {
                ynotbit.render({
                    v: 1,
                    id: 'probe',
                    blocks: [
                        { type: 'text', text: logText + ';updates=' + sentCount },
                        { type: 'button', id: 'try_send', text: 'Try send' },
                        { type: 'button', id: 'oversize', text: 'Oversize' },
                        { type: 'button', id: 'burst11', text: 'Burst 11' },
                        { type: 'button', id: 'burst10', text: 'Burst 10' },
                        { type: 'button', id: 'bigpow', text: 'Big PoW' }
                    ]
                });
            }
            draw();
            ynotbit.onUpdate(u => {
                sentCount += 1;
                draw();
            });
            ynotbit.onEvent(e => {
                if (e.id === 'try_send') {
                    try {
                        ynotbit.send({ x: 1 }, 'hello');
                        logText = 'send_ok';
                    } catch (err) {
                        logText = 'send_err:' + String(err);
                    }
                    draw();
                } else if (e.id === 'oversize') {
                    try {
                        ynotbit.send({ blob: 'a'.repeat(251000) }, 'too big');
                        logText = 'oversize_ok';
                    } catch (err) {
                        logText = 'oversize_err:' + String(err);
                    }
                    draw();
                } else if (e.id === 'burst11') {
                    let ok = 0;
                    let failed = false;
                    for (let i = 0; i < 11; i++) {
                        try { ynotbit.send({ i }, 'b' + i); ok++; }
                        catch (err) { failed = true; }
                    }
                    logText = 'burst11:' + ok + ':' + failed;
                    draw();
                } else if (e.id === 'burst10') {
                    let ok = 0;
                    let failed = false;
                    for (let i = 0; i < 10; i++) {
                        try { ynotbit.send({ k: i }, 'm' + i); ok++; }
                        catch (err) { failed = true; }
                    }
                    logText = 'burst10:' + ok + ':' + failed;
                    draw();
                } else if (e.id === 'bigpow') {
                    // ~100 KB payload -> 28-day PoW estimate > 60 seconds.
                    ynotbit.send({ blob: 'x'.repeat(100000) }, 'big update');
                    logText = 'bigpow_sent';
                    draw();
                }
            });
        )")},
    });
    CHECK(pkg.package.has_value(), "probe Feed app packages cleanly");
    if (!pkg.package)
        return {};
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly), "write probe .ynapp");
    f.write(reinterpret_cast<const char *>(pkg.package->zipBytes.data()),
            qsizetype(pkg.package->zipBytes.size()));
    f.close();
    return path;
}

void testShopWindowEndToEnd(const QString &ynotbitBin) {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "temp dir valid");
    gTestNow = 1770000000;
    bmc::setClockForTesting(testClock);

    bm::Session seller(tmp.path() + "/seller-data", true);
    bm::Session buyer(tmp.path() + "/buyer-data", true);
    QString sellerAddr, buyerAddr;
    setupSession(seller, tmp.path() + "/seller-data", "Anna's shop", ynotbitBin, sellerAddr);
    setupSession(buyer, tmp.path() + "/buyer-data", "Bob", ynotbitBin, buyerAddr);
    buyer.subscribe(sellerAddr, "Anna's shop");

    std::set<std::string> delivered;

    // 1. Author publishes built-in Catalog with 21-day republish enabled.
    const auto info = seller.inspectFeedBuiltinMiniApp("catalog");
    CHECK(info.value("ok").toBool() && info.value("id").toString() == "catalog",
          "inspectFeedBuiltinMiniApp(catalog) succeeds");

    QString sellerInstId;
    CHECK(seller.publishFeedBuiltinMiniApp(sellerAddr, "catalog", true, &sellerInstId),
          "seller publishes built-in Catalog");
    CHECK(!sellerInstId.isEmpty(), "Catalog instance id returned");

    // Verify 28-day TTL on the queued broadcast.
    {
        const auto outbox = seller.coreMailbox().outbox();
        CHECK(outbox.size() == 1 && outbox[0].kind == "broadcast",
              "Catalog publish queues one broadcast");
        if (!outbox.empty()) {
            CHECK(outbox[0].expires == gTestNow + bmc::kMiniAppFeedTtlSeconds,
                  "Feed app package broadcast lives 28 days");
        }
    }

    // 2. Author adds a product with a picture (encoded & stripped) and presses Publish.
    const QString picPath = createTestPngWithMetadata(tmp.path() + "/teapot.png", 320, 160);
    const QString picDataUri = bm::encodePictureDataUri(picPath, 160);
    CHECK(picDataUri.startsWith("data:image/jpeg;base64,"), "product picture encoded as JPEG URI");

    gTestNow += 5;
    CHECK(seller.triggerMiniAppEvent(sellerInstId,
                                     {{"type", "button"},
                                      {"id", "publish"},
                                      {"values",
                                       QVariantMap{
                                           {"p_name", "Clay teapot"},
                                           {"p_price", "1200"},
                                           {"p_currency", "USD"},
                                           {"p_category", "Pottery"},
                                           {"p_description", "Handmade clay teapot"},
                                           {"p_props", "Material: Clay\nVolume: 600 ml"},
                                           {"p_picture", picDataUri},
                                       }}}),
          "seller publishes first product in Catalog");

    // Deliver package + product update to buyer.
    CHECK(deliverBroadcasts(seller, buyer, delivered) == 2,
          "package and product update delivered to buyer");

    // Buyer has ONE Broadcast card for Catalog, initially closed.
    CHECK(buyer.coreMailbox().messageCount("Broadcasts", "") == 1,
          "buyer sees one card in Feed for Catalog");
    const auto buyerInstOpt =
        bmc::MiniAppStore(buyer.coreMailbox()).instanceById(bm::bridge::toStd(sellerInstId));
    CHECK(buyerInstOpt.has_value() && !buyerInstOpt->opened && buyerInstOpt->feed,
          "Catalog arrives unopened at subscriber");
    const QString buyerMsgId = bm::bridge::fromStd(buyerInstOpt->messageId);
    const auto closedData = buyer.miniAppBubbleData(buyerMsgId);
    CHECK(!closedData.value("opened").toBool() && closedData.value("name").toString() == "Catalog",
          "Feed mini-app bubble data shows closed placeholder before Open");

    // 3. Buyer opens Catalog and browses it via FeedView & CardView.
    CHECK(buyer.openMiniApp(sellerInstId), "buyer opens Catalog");
    const auto openData = buyer.miniAppBubbleData(buyerMsgId);
    CHECK(openData.value("lastCard").toString().contains("Clay teapot") &&
              openData.value("lastCard").toString().contains("1200 USD"),
          "subscriber sees Clay teapot and price after opening Catalog");

    // Open product detail page and press "Write to the seller" (openChat).
    CHECK(buyer.triggerMiniAppEvent(sellerInstId, {{"type", "button"}, {"id", "more:clay-teapot"}}),
          "buyer opens Clay teapot detail page");
    const QString detailCard = buyer.miniAppBubbleData(buyerMsgId).value("lastCard").toString();
    CHECK(detailCard.contains("Handmade clay teapot") && detailCard.contains("Material") &&
              detailCard.contains("600 ml"),
          "detail page shows description and properties table");

    QSignalSpy openChatSpy(&buyer, &bm::Session::miniAppOpenChatRequested);
    CHECK(buyer.triggerMiniAppEvent(sellerInstId, {{"type", "button"}, {"id", "contact"}}),
          "buyer presses Write to the seller");
    CHECK(openChatSpy.count() == 1 && openChatSpy[0][0].toString() == buyerAddr &&
              openChatSpy[0][1].toString() == sellerAddr,
          "Write to the seller triggers miniAppOpenChatRequested(buyer, seller)");

    // Return to list.
    CHECK(buyer.triggerMiniAppEvent(sellerInstId, {{"type", "button"}, {"id", "back"}}),
          "buyer returns to Catalog list");

    // 4. Author updates price + adds second product; subscriber's card updates & marks unread!
    gTestNow += 10;
    CHECK(seller.triggerMiniAppEvent(sellerInstId, {{"type", "button"}, {"id", "nav_manage"}}),
          "seller switches to Manage");
    CHECK(
        seller.triggerMiniAppEvent(sellerInstId, {{"type", "button"}, {"id", "edit:clay-teapot"}}),
        "seller opens Clay teapot for editing");
    CHECK(seller.triggerMiniAppEvent(sellerInstId,
                                     {{"type", "button"},
                                      {"id", "stage_product"},
                                      {"values",
                                       QVariantMap{
                                           {"p_name", "Clay teapot"},
                                           {"p_price", "1500"},
                                           {"p_currency", "USD"},
                                           {"p_category", "Pottery"},
                                           {"p_description", "Handmade clay teapot"},
                                           {"p_props", "Material: Clay\nVolume: 600 ml"},
                                       }}}),
          "seller stages updated price");
    CHECK(
        seller.triggerMiniAppEvent(sellerInstId, {{"type", "button"},
                                                  {"id", "publish"},
                                                  {"values",
                                                   QVariantMap{
                                                       {"p_name", "Cat mug"},
                                                       {"p_price", "450"},
                                                       {"p_currency", "USD"},
                                                       {"p_category", "Mugs"},
                                                       {"p_description", "Ceramic mug with a cat"},
                                                   }}}),
        "seller publishes price update and second product");

    CHECK(deliverBroadcasts(seller, buyer, delivered) == 1, "update delivered to buyer");
    const auto updatedData = buyer.miniAppBubbleData(buyerMsgId);
    CHECK(updatedData.value("lastCard").toString().contains("1500 USD") &&
              updatedData.value("lastCard").toString().contains("Cat mug"),
          "subscriber card updated with new price and second product");
    CHECK(updatedData.value("unread").toBool() &&
              buyer.coreMailbox().unread(bm::bridge::toStd(buyerMsgId)),
          "Feed app card counts as unread when updated");

    // Category filter & search at subscriber.
    CHECK(buyer.triggerMiniAppEvent(sellerInstId, {{"type", "button"},
                                                   {"id", "show_cat"},
                                                   {"values", QVariantMap{{"category", "Mugs"}}}}),
          "buyer filters by category Mugs");
    const QString filteredCard = buyer.miniAppBubbleData(buyerMsgId).value("lastCard").toString();
    CHECK(filteredCard.contains("Cat mug") && !filteredCard.contains("Clay teapot"),
          "category filter shows only matching category");
    CHECK(
        buyer.triggerMiniAppEvent(sellerInstId, {{"type", "button"},
                                                 {"id", "show_cat"},
                                                 {"values", QVariantMap{{"category", "__all__"}}}}),
        "buyer clears category filter");

    // 5. 21-day republish schedule with test clock + snapshot + Free the space!
    const int64_t publishTime = 1770000000;
    gTestNow = publishTime + 20LL * 86400LL;
    CHECK(seller.processDueFeedRepublishes() == 0,
          "20 days after publish: republish does not run yet");

    gTestNow = publishTime + 21LL * 86400LL;
    CHECK(seller.processDueFeedRepublishes() == 1,
          "21 days after publish: republish publishes package and snapshot");
    CHECK(deliverBroadcasts(seller, buyer, delivered) == 2,
          "republished package and snapshot page delivered to buyer");

    bmc::MiniAppStore buyerStore(buyer.coreMailbox());
    CHECK(buyerStore.activeSnapshotNumber(bm::bridge::toStd(sellerInstId)) == 1,
          "subscriber activates complete snapshot 1");
    const int64_t reclaimable = buyerStore.reclaimableBytes(bm::bridge::toStd(sellerInstId));
    CHECK(reclaimable > 0, "older pre-snapshot updates report reclaimable space");

    const qint64 freed = buyer.freeFeedMiniAppSpace(sellerInstId);
    CHECK(freed == reclaimable, "Free the space deletes old pre-snapshot updates");
    CHECK(buyerStore.reclaimableBytes(bm::bridge::toStd(sellerInstId)) == 0,
          "reclaimable space is 0 after Free the space");

    // Force a fresh reload from snapshot only and verify both products survive intact!
    CHECK(buyer.openMiniApp(sellerInstId), "reloading Catalog from snapshot succeeds");
    const QString afterSnapCard = buyer.miniAppBubbleData(buyerMsgId).value("lastCard").toString();
    CHECK(afterSnapCard.contains("Clay teapot") && afterSnapCard.contains("1500 USD") &&
              afterSnapCard.contains("Cat mug"),
          "snapshot preserves full Catalog state after freeing older updates");

    // 6. FeedView pooling preserves typed text + PostBox has Mini app menu!
    bm::FeedView feedView(buyer);
    feedView.resize(700, 600);
    feedView.show();
    feedView.setSource(bm::FeedView::kAll, {});
    QApplication::processEvents();

    auto *postMiniAppBtn = feedView.findChild<QToolButton *>("postMiniApp");
    auto *postMiniAppMenu = feedView.findChild<QMenu *>("postMiniAppMenu");
    CHECK(postMiniAppBtn != nullptr && postMiniAppMenu != nullptr, "PostBox exposes Mini app menu");

    auto *feedCard = feedView.card(buyerMsgId);
    CHECK(feedCard != nullptr && feedCard->hasMiniApp(), "FeedView binds FeedCard to Catalog app");
    if (feedCard) {
        QLineEdit *searchField = nullptr;
        for (auto *le : feedCard->findChildren<QLineEdit *>("cardFieldLine")) {
            if (le->property("cardFieldId").toString() == "search")
                searchField = le;
        }
        CHECK(searchField != nullptr, "Catalog search field exists in FeedCard");
        if (searchField)
            searchField->setText("teapot");
    }

    // Release card back to pool and re-bind: typed text must be preserved!
    feedView.setSource({}, {});
    QApplication::processEvents();
    feedView.setSource(bm::FeedView::kAll, {});
    QApplication::processEvents();
    feedCard = feedView.card(buyerMsgId);
    if (feedCard) {
        QLineEdit *searchField = nullptr;
        for (auto *le : feedCard->findChildren<QLineEdit *>("cardFieldLine")) {
            if (le->property("cardFieldId").toString() == "search")
                searchField = le;
        }
        CHECK(searchField && searchField->text() == "teapot",
              "typed text in Feed mini app survives FeedCard pooling");
    }

    // 7. Remove the app: deletes instance/card; later posts from author show only words.
    CHECK(buyer.removeFeedMiniApp(sellerInstId), "buyer removes Feed app");
    CHECK(buyer.coreMailbox().messageCount("Broadcasts", "") == 0,
          "removing Feed app deletes its card from Feed");
    CHECK(!buyerStore.instanceById(bm::bridge::toStd(sellerInstId)).has_value(),
          "removing Feed app deletes its instance");

    gTestNow += 10;
    const std::string laterPost =
        bmc::formatMiniAppUpdateMessage("catalog", R"({"op":"batch","upsert":[],"remove":[]})",
                                        "Catalog", "Plain fallback words only");
    buyer.coreMailbox().storeRouted("bc-after-remove", bm::bridge::toStd(sellerAddr),
                                    bm::bridge::toStd(sellerAddr), "Catalog", laterPost, -1,
                                    "Broadcasts", gTestNow + bmc::kMiniAppFeedTtlSeconds);
    CHECK(!buyerStore.instanceById(bm::bridge::toStd(sellerInstId)).has_value(),
          "later post of removed app does not recreate instance");
    CHECK(buyer.coreMailbox().messageCount("Broadcasts", "") == 1,
          "later post of removed app appears as plain Broadcast");
    feedView.setSource(bm::FeedView::kAll, {});
    QApplication::processEvents();
    auto *plainCard = feedView.card("bc-after-remove");
    CHECK(plainCard && !plainCard->hasMiniApp(), "later post renders as plain card");
    if (plainCard) {
        auto *body = plainCard->findChild<bm::FeedBody *>("feedBody");
        CHECK(body && body->toPlainText().contains("Plain fallback words only") &&
                  !body->toPlainText().contains("miniapp:"),
              "later post of removed app shows only its words without trailer");
    }
}

void testFeedSecurityAndLimits(const QString &ynotbitBin) {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "temp dir valid for limits test");
    gTestNow = 1771000000;
    bmc::setClockForTesting(testClock);

    bm::Session author(tmp.path() + "/author", true);
    bm::Session reader(tmp.path() + "/reader", true);
    QString authorAddr, readerAddr;
    setupSession(author, tmp.path() + "/author", "Author", ynotbitBin, authorAddr);
    setupSession(reader, tmp.path() + "/reader", "Reader", ynotbitBin, readerAddr);
    reader.subscribe(authorAddr, "Author");

    const QString pkgPath = createProbeFeedApp(tmp.path() + "/probe.ynapp");
    QString instId;
    CHECK(author.publishFeedMiniAppFile(authorAddr, pkgPath, false, &instId),
          "author publishes probe Feed app");

    std::set<std::string> delivered;
    CHECK(deliverBroadcasts(author, reader, delivered) == 1, "probe package delivered to reader");
    CHECK(reader.openMiniApp(instId), "reader opens probe Feed app");

    bmc::MiniAppStore readerStore(reader.coreMailbox());
    const auto rInst = readerStore.instanceById(bm::bridge::toStd(instId));
    CHECK(rInst.has_value(), "reader probe instance present");
    const QString rMsgId = bm::bridge::fromStd(rInst->messageId);

    // 1. At reader: ynotbit.me is null and ynotbit.send fails!
    CHECK(reader.miniAppBubbleData(rMsgId).value("lastCard").toString().contains("me=null"),
          "ynotbit.me is null at Feed app reader");
    CHECK(reader.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "try_send"}}),
          "reader triggers try_send");
    CHECK(reader.miniAppBubbleData(rMsgId).value("lastCard").toString().contains("send_err:"),
          "ynotbit.send fails at Feed app reader");
    CHECK(reader.coreMailbox().outbox().empty(), "reader queues zero broadcasts");

    // 2. At author: > 250 000 bytes rejected.
    bmc::MiniAppStore authorStore(author.coreMailbox());
    const QString aMsgId =
        bm::bridge::fromStd(authorStore.instanceById(bm::bridge::toStd(instId))->messageId);
    CHECK(author.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "oversize"}}),
          "author runs oversize test");
    CHECK(author.miniAppBubbleData(aMsgId).value("lastCard").toString().contains("oversize_err:"),
          "author send > 250 000 bytes rejected");

    // 3. At author: > 1 min PoW confirmation asks first; declining aborts sending!
    int confirmCalls = 0;
    int lastEstSec = 0;
    bool allowPow = false;
    author.setFeedPowConfirmer([&](int estSec, int) {
        ++confirmCalls;
        lastEstSec = estSec;
        return allowPow;
    });

    const size_t outboxBefore = author.coreMailbox().outbox().size();
    CHECK(!author.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "bigpow"}}),
          "bigpow event aborts when declined");
    CHECK(confirmCalls == 1 && lastEstSec > 60, "PoW > 1 minute invokes confirmation callback");
    CHECK(author.coreMailbox().outbox().size() == outboxBefore,
          "declining PoW confirmation sends zero broadcasts");

    allowPow = true;
    CHECK(author.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "bigpow"}}),
          "bigpow event sends when confirmed");
    CHECK(confirmCalls == 2 && author.coreMailbox().outbox().size() == outboxBefore + 1,
          "accepting PoW confirmation queues broadcast");

    // 4. At author: max 10 sends per event and 20 sends per hour.
    // Note: 1 send already used in this hour (bigpow), so burst11 should hit 10/event limit first
    // (11th fails), and then burst10 should hit 20/hour limit (after 9 more = 20 total)!
    author.setFeedPowConfirmer([](int, int) { return true; });
    gTestNow += 5;
    CHECK(author.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "burst11"}}),
          "author runs burst11");
    CHECK(author.miniAppBubbleData(aMsgId).value("lastCard").toString().contains("burst11:10:true"),
          "author limited to 10 sends in one event");

    gTestNow += 5;
    CHECK(author.triggerMiniAppEvent(instId, {{"type", "button"}, {"id", "burst10"}}),
          "author runs burst10 to hit 20/hour cap");
    CHECK(author.miniAppBubbleData(aMsgId).value("lastCard").toString().contains("burst10:9:true"),
          "author limited to 20 sends per hour (1 + 10 + 9 = 20, 21st rejected)");
}
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path-to-ynotbit>\n", argv[0]);
        return 2;
    }
    const QString ynotbitBin = QString::fromLocal8Bit(argv[1]);

    testShopWindowEndToEnd(ynotbitBin);
    testFeedSecurityAndLimits(ynotbitBin);
    bmc::setClockForTesting({});

    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s) in miniapp_feed_tests\n", failures);
        return 1;
    }
    std::printf("miniapp_feed_tests: all checks passed\n");
    return 0;
}
