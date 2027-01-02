#include "card_view.h"
#include "chats_pane.h"
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <bmc/bot_trailer.h>
#include <bmc/card.h>
#include <bmc/json.h>
#include <cstdio>
#include <cstdlib>

namespace {
int failures = 0;

void expect(bool ok, const char *what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, what);
        ++failures;
    }
}
#define CHECK(expr, msg) expect((expr), (msg), __LINE__)

QString makeRealPngDataUri(int w, int h, QColor color = Qt::darkCyan) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(out.toBase64());
}

void testPalette() {
    for (const auto name : bmc::kCardPaletteNames) {
        const QString qname = QString::fromUtf8(name.data(), qsizetype(name.size()));
        const QColor light = bm::cardPaletteColor(qname, false);
        const QColor dark = bm::cardPaletteColor(qname, true);
        CHECK(light.isValid() && dark.isValid(), "palette name must map to valid colours");
        CHECK(light != dark, "light and dark palette colours differ");
    }
    CHECK(!bm::cardPaletteColor("notacolor", false).isValid(), "unknown palette name is invalid");
}

void testAllBlocksAndAccessibility() {
    const QString png = makeRealPngDataUri(32, 24);
    const std::string json =
        std::string(R"({"v":1,"id":"all","blocks":[)") +
        R"json({"type":"text","text":"See [ynotbit](https://example.invalid)"},)json" +
        R"({"type":"image","src":")" + png.toStdString() + R"(","alt":"Badge","size":48},)" +
        R"({"type":"table","header":["K","V"],"rows":[["a","1"],["b","2"]]},)" +
        R"({"type":"bar","label":"Progress","value":7,"max":10},)" +
        R"({"type":"field","id":"title","label":"Title","max":10,"value":"abc"},)" +
        R"({"type":"field","id":"bio","label":"Bio","lines":3,"max":20,"value":"line1"},)" +
        R"({"type":"choice","id":"plan","label":"Plan","options":[{"id":"s","text":"Small"},{"id":"l","text":"Large"}],"value":"s"},)" +
        R"({"type":"choice","id":"tags","label":"Tags","multi":true,"options":[{"id":"x","text":"X"},{"id":"y","text":"Y"}],"value":["x"]},)" +
        R"({"type":"check","id":"ok","text":"Accept","value":false},)" +
        R"({"type":"picture","id":"pic","label":"Photo","size":120},)" +
        R"({"type":"row","blocks":[{"type":"button","id":"go","text":"Submit","style":"primary"},{"type":"button","id":"no","text":"Off","style":"danger","enabled":false}]},)" +
        R"({"type":"board","id":"b","cols":3,"rows":2,"cells":[{"t":"A","bg":"light","fg":"text","mark":true},{"t":"B","bg":"dark","fg":"light"},{"t":"X","tap":false}]},)" +
        R"({"type":"future_widget","x":1}]})";

    const auto parsed = bmc::parseCard(json);
    CHECK(parsed.card.has_value(), "all-blocks card parses");
    if (!parsed.card)
        return;

    bm::CardView view;
    view.setCard(*parsed.card);
    view.show();

    auto *textLbl = view.findChild<QLabel *>("cardText");
    CHECK(textLbl && !textLbl->accessibleName().isEmpty(),
          "text block renders with accessible name");
    QSignalSpy linkSpy(&view, &bm::CardView::linkClicked);
    if (textLbl)
        emit textLbl->linkActivated("https://example.invalid");
    CHECK(linkSpy.count() == 1 && linkSpy.at(0).at(0).toUrl() == QUrl("https://example.invalid"),
          "text link emits linkClicked");

    auto *imgLbl = view.findChild<QLabel *>("cardImage");
    CHECK(imgLbl && imgLbl->accessibleName() == "Badge" && !imgLbl->pixmap().isNull() &&
              qMax(imgLbl->pixmap().width(), imgLbl->pixmap().height()) == 48,
          "image block decodes data: PNG and scales to size");

    auto *table = view.findChild<QFrame *>("cardTable");
    CHECK(table && table->findChildren<QLabel *>("cardTableHeader").size() == 2 &&
              table->findChildren<QLabel *>("cardTableCell").size() == 4,
          "table block renders header and cells");

    auto *bar = view.findChild<QProgressBar *>("cardProgressBar");
    CHECK(bar && bar->value() == 700 && bar->accessibleName() == "Progress",
          "bar block renders value/max with accessible name");

    auto *notice = view.findChild<QLabel *>("cardUnknownNotice");
    CHECK(notice && notice->text().contains("newer version of ynotbit"),
          "unknown block shows newer-version notice");

    const auto buttons = view.findChildren<QPushButton *>("cardButton");
    CHECK(buttons.size() == 2 && buttons[0]->isEnabled() &&
              buttons[0]->property("cardButtonStyle").toString() == "primary" &&
              !buttons[1]->isEnabled() &&
              buttons[1]->property("cardButtonStyle").toString() == "danger",
          "buttons honour style and enabled flags");

    const QString lightSheet = view.styleSheet();
    view.setDark(true);
    CHECK(view.styleSheet() != lightSheet, "setDark updates CardView theme");
}

void testPreservesValuesUnlessReset() {
    const auto parsed1 = bmc::parseCard(
        R"({"v":1,"id":"f","blocks":[{"type":"field","id":"name","value":"init"},{"type":"check","id":"agree","text":"OK","value":false},{"type":"choice","id":"opt","options":[{"id":"a","text":"A"},{"id":"b","text":"B"}],"value":"a"}]})");
    CHECK(parsed1.card.has_value(), "initial form card parses");
    if (!parsed1.card)
        return;

    bm::CardView view;
    view.setCard(*parsed1.card);

    auto *edit = view.findChild<QLineEdit *>("cardFieldLine");
    auto *chk = view.findChild<QCheckBox *>("cardCheck");
    const auto radios = view.findChildren<QRadioButton *>("cardChoiceRadio");
    CHECK(edit && chk && radios.size() == 2, "form controls exist");
    if (!edit || !chk || radios.size() != 2)
        return;

    edit->setText("Alice");
    chk->setChecked(true);
    radios[1]->setChecked(true);

    // Redraw with different defaults (reset=false): user edits stay.
    const auto parsed2 = bmc::parseCard(
        R"({"v":1,"id":"f","blocks":[{"type":"field","id":"name","value":"other"},{"type":"check","id":"agree","text":"OK","value":false},{"type":"choice","id":"opt","options":[{"id":"a","text":"A"},{"id":"b","text":"B"}],"value":"a"}]})");
    CHECK(parsed2.card.has_value(), "redraw card parses");
    if (parsed2.card)
        view.setCard(*parsed2.card);

    CHECK(view.values().value("name").toString() == "Alice", "field text kept on redraw");
    CHECK(view.values().value("agree").toBool() == true, "check state kept on redraw");
    CHECK(view.values().value("opt").toString() == "b", "choice selection kept on redraw");

    // Redraw with reset=true: card values take over.
    const auto parsed3 = bmc::parseCard(
        R"({"v":1,"id":"f","blocks":[{"type":"field","id":"name","value":"fresh","reset":true},{"type":"check","id":"agree","text":"OK","value":false,"reset":true},{"type":"choice","id":"opt","options":[{"id":"a","text":"A"},{"id":"b","text":"B"}],"value":"a","reset":true}]})");
    CHECK(parsed3.card.has_value(), "reset card parses");
    if (parsed3.card)
        view.setCard(*parsed3.card);

    CHECK(view.values().value("name").toString() == "fresh", "field reset clears typed text");
    CHECK(view.values().value("agree").toBool() == false, "check reset restores card default");
    CHECK(view.values().value("opt").toString() == "a", "choice reset restores card default");
}

void testBoardClicksAndKeyboard() {
    const auto parsed = bmc::parseCard(
        R"({"v":1,"id":"g1","blocks":[{"type":"board","id":"b","cols":3,"rows":2,"cells":[{"t":"A","tap":true},{"t":"B","tap":false},{"t":"C","tap":true},{"t":"","tap":true},{"t":"E","tap":true},{"t":"F","tap":true}]}]})");
    CHECK(parsed.card.has_value(), "board card parses");
    if (!parsed.card)
        return;

    bm::CardView view;
    view.setCard(*parsed.card);
    view.show();

    auto *board = view.findChild<bm::CardBoardWidget *>("cardBoard");
    CHECK(board && board->cellSize() <= 48 && board->focusedCell() == 0,
          "board initializes with square <= 48px cells and initial focus");
    if (!board)
        return;

    QSignalSpy spy(&view, &bm::CardView::boardClicked);

    // Move right -> cell 1 (tap=false), Enter must not emit.
    QTest::keyClick(board, Qt::Key_Right);
    CHECK(board->focusedCell() == 1, "arrow right moves focus to cell 1");
    QTest::keyClick(board, Qt::Key_Return);
    CHECK(spy.count() == 0, "non-tappable cell does not emit on Enter");

    // Move right -> cell 2 ("C", tap=true), Space emits cell 2 with label "C".
    QTest::keyClick(board, Qt::Key_Right);
    CHECK(board->focusedCell() == 2, "arrow right moves focus to cell 2");
    QTest::keyClick(board, Qt::Key_Space);
    CHECK(spy.count() == 1 && spy.at(0).at(1).toString() == "b" && spy.at(0).at(2).toInt() == 2 &&
              spy.at(0).at(3).toString() == "C",
          "Space activates focused tappable cell");

    // Mouse click on cell 3 (col 0, row 1, blank text -> label "1,2").
    const int s = board->cellSize();
    QTest::mouseClick(board, Qt::LeftButton, Qt::NoModifier, QPoint(1 + s / 2, 1 + s + s / 2));
    CHECK(spy.count() == 2 && spy.at(1).at(2).toInt() == 3 && spy.at(1).at(3).toString() == "1,2",
          "mouse click activates blank cell with col,row label");
}

void testPictureBlockScalesAndStripsMetadata() {
    QTemporaryDir dir;
    CHECK(dir.isValid(), "temp dir created");
    const QString path = dir.filePath("photo.png");

    QImage src(400, 200, QImage::Format_ARGB32);
    src.fill(QColor(40, 120, 200));
    src.setText("GPSLocation", "SECRET_COORDINATES_51.5N");
    src.setText("Comment", "PRIVATE_CAMERA_SERIAL");
    CHECK(src.save(path, "PNG"), "saved source PNG with metadata");

    QFile rawSrc(path);
    CHECK(rawSrc.open(QIODevice::ReadOnly), "read raw source PNG");
    CHECK(rawSrc.readAll().contains("SECRET_COORDINATES"), "source PNG carries text metadata");

    const auto parsed = bmc::parseCard(
        R"({"v":1,"id":"shop","blocks":[{"type":"picture","id":"item_pic","label":"Item photo","size":160}]})");
    CHECK(parsed.card.has_value(), "picture card parses");
    if (!parsed.card)
        return;

    bm::CardView view;
    view.setPicturePicker([path](QWidget *) { return path; });
    view.setCard(*parsed.card);
    view.show();

    auto *btn = view.findChild<QPushButton *>("cardPictureButton");
    CHECK(btn != nullptr, "Choose a picture button exists");
    if (btn)
        btn->click();

    const QString uri = view.values().value("item_pic").toString();
    CHECK(uri.startsWith("data:image/jpeg;base64,"), "picture value is a JPEG data URI");

    const auto decoded = bmc::parseCardDataUri(uri.toStdString());
    CHECK(decoded.has_value() && decoded->mime == "image/jpeg", "data URI decodes as JPEG");
    if (!decoded)
        return;

    const QByteArray jpgBytes(reinterpret_cast<const char *>(decoded->bytes.data()),
                              qsizetype(decoded->bytes.size()));
    CHECK(!jpgBytes.contains("SECRET_COORDINATES") && !jpgBytes.contains("PRIVATE_CAMERA_SERIAL"),
          "re-encoded JPEG strips all source metadata");

    const QImage outImg = bm::decodeCardImage(jpgBytes);
    CHECK(!outImg.isNull() && outImg.width() == 160 && outImg.height() == 80,
          "re-encoded JPEG scaled to size on longer side");

    auto *preview = view.findChild<QLabel *>("cardPicturePreview");
    CHECK(preview && !preview->isHidden() && !preview->pixmap().isNull(),
          "preview thumbnail shown after picking a picture");
}

void testChatsPaneBotCardAndReply() {
    const QString png = makeRealPngDataUri(24, 24);
    const QString trailerJson =
        QStringLiteral(R"({"v":1,"cmd":"order","ok":true,"card":{"v":1,"id":"ord-7","blocks":[)") +
        R"({"type":"image","src":")" + png + R"(","alt":"Item"},)" +
        R"({"type":"field","id":"qty","label":"Quantity","value":"2"},)" +
        R"({"type":"check","id":"express","text":"Express","value":true},)" +
        R"({"type":"button","id":"buy","text":"Order now","style":"primary"}]}})";

    bm::ChatsPane pane;
    pane.resize(640, 480);
    pane.show();
    pane.setConversation("BM-me", "Me", "BM-bot", "Shop bot", false);

    QVariantMap msg{
        {"id", "m1"}, {"body", "Ready to order:"}, {"json", trailerJson},   {"outgoing", false},
        {"seqno", 1}, {"received", 1700000001},    {"expires", 1700086401}, {"state", "received"},
    };
    pane.setMessages({msg}, false);

    auto *card = pane.findChild<bm::CardView *>("cardView");
    auto *jsonBtn = pane.findChild<QToolButton *>("chatJsonButton");
    CHECK(card != nullptr, "ChatsPane renders CardView inside bot bubble");
    CHECK(jsonBtn && jsonBtn->text() == "{ }", "ChatsPane keeps { } JSON button on bot cards");
    if (!card)
        return;

    auto *field = card->findChild<QLineEdit *>("cardFieldLine");
    CHECK(field != nullptr, "bot card field exists");
    if (field)
        field->setText("5");

    QSignalSpy replySpy(&pane, &bm::ChatsPane::cardReplyRequested);
    auto *btn = card->findChild<QPushButton *>("cardButton");
    CHECK(btn != nullptr, "bot card button exists");
    if (btn)
        btn->click();

    CHECK(replySpy.count() == 1 && replySpy.at(0).at(0).toString() == "BM-me",
          "button click emits cardReplyRequested from active identity");
    if (replySpy.count() != 1)
        return;

    const QString replyBody = replySpy.at(0).at(1).toString();
    const auto split = bmc::splitBotTrailer(replyBody.toStdString());
    CHECK(split.has_value() && split->id == "card" && split->words == "▶ Order now",
          "reply formats words and card: trailer");
    if (!split)
        return;

    const auto parsedReply = bmc::json::parse(split->json);
    CHECK(parsedReply && parsedReply->at("v").toInteger() == 1 &&
              parsedReply->at("to").toString() == "ord-7" &&
              parsedReply->at("button").toString() == "buy" &&
              parsedReply->at("values").at("qty").toString() == "5" &&
              parsedReply->at("values").at("express").toBool() == true,
          "reply JSON carries to, button, and current control values");

    // Board click on a bot card emits cardReplyRequested with board + cell.
    const QString boardTrailer =
        R"({"v":1,"cmd":"game","card":{"v":1,"id":"chess-1","blocks":[{"type":"board","id":"b","cols":2,"rows":2,"cells":[{"t":"e2"},{"t":"e4"}]}]}})";
    pane.setMessages({QVariantMap{{"id", "m2"},
                                  {"body", "Your turn"},
                                  {"json", boardTrailer},
                                  {"outgoing", false},
                                  {"seqno", 2},
                                  {"received", 1700000002},
                                  {"expires", 1700086402},
                                  {"state", "received"}}},
                     false);
    auto *board = pane.findChild<bm::CardBoardWidget *>("cardBoard");
    CHECK(board != nullptr, "bot card board exists");
    if (board) {
        QTest::keyClick(board, Qt::Key_Right);
        QTest::keyClick(board, Qt::Key_Return);
        CHECK(replySpy.count() == 2, "board activation emits cardReplyRequested");
        if (replySpy.count() == 2) {
            const auto bsplit = bmc::splitBotTrailer(replySpy.at(1).at(1).toString().toStdString());
            CHECK(bsplit && bsplit->id == "card" && bsplit->words == "▶ e4",
                  "board reply formats cell text and card: trailer");
            if (bsplit) {
                const auto bp = bmc::json::parse(bsplit->json);
                CHECK(bp && bp->at("to").toString() == "chess-1" &&
                          bp->at("board").toString() == "b" && bp->at("cell").toInteger() == 1,
                      "board reply JSON carries to, board, and cell");
            }
        }
    }
}
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    testPalette();
    testAllBlocksAndAccessibility();
    testPreservesValuesUnlessReset();
    testBoardClicksAndKeyboard();
    testPictureBlockScalesAndStripsMetadata();
    testChatsPaneBotCardAndReply();
    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("PASS card_view_tests\n");
    return 0;
}
