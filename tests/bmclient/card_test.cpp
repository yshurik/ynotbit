#include <bmc/bot_trailer.h>
#include <bmc/bytes.h>
#include <bmc/card.h>
#include <bmc/json.h>
#include <bmc/test.h>
#include <string>

using namespace bmc;

namespace {
// Builds a minimal valid PNG header (with IHDR dimensions w x h) for unit tests.
std::string makePngDataUri(uint32_t w, uint32_t h, size_t extraBytes = 0) {
    Bytes png = {
        0x89, 'P',  'N',  'G',  0x0D, 0x0A, 0x1A, 0x0A, // signature
        0x00, 0x00, 0x00, 0x0D,                         // IHDR length
        'I',  'H',  'D',  'R',                          // IHDR type
    };
    putBE(png, w, 4);
    putBE(png, h, 4);
    // bit depth, color type, compression, filter, interlace + dummy CRC
    const uint8_t tail[9] = {8, 2, 0, 0, 0, 0, 0, 0, 0};
    png.insert(png.end(), std::begin(tail), std::end(tail));
    png.resize(png.size() + extraBytes, 0);
    return "data:image/png;base64," + base64(png);
}

// Builds a minimal valid JPEG header with a SOF0 frame declaring dimensions w x h.
std::string makeJpegDataUri(uint32_t w, uint32_t h) {
    Bytes jpg = {
        0xFF, 0xD8,             // SOI
        0xFF, 0xC0, 0x00, 0x0B, // SOF0, length 11
        0x08,                   // precision
    };
    putBE(jpg, h, 2);
    putBE(jpg, w, 2);
    jpg.push_back(1); // components
    jpg.push_back(1);
    jpg.push_back(0x11);
    jpg.push_back(0);
    jpg.push_back(0xFF);
    jpg.push_back(0xD9); // EOI
    return "data:image/jpeg;base64," + base64(jpg);
}
} // namespace

TEST(card_reserved_trailer_ids) {
    CHECK(isReservedBotTrailerId("card"));
    CHECK(isReservedBotTrailerId("miniapp"));
    CHECK(!isReservedBotTrailerId("nickbot"));
    CHECK(!isReservedBotTrailerId("btcbot"));
}

TEST(card_parse_all_blocks) {
    const auto png = makePngDataUri(16, 16);
    const auto jpg = makeJpegDataUri(32, 24);
    const std::string json =
        std::string(R"({"v":1,"id":"demo","blocks":[)") +
        R"({"type":"text","text":"Hello **world**"},)" + R"({"type":"image","src":")" + png +
        R"(","alt":"Logo","size":64},)" +
        R"({"type":"table","header":["A","B"],"rows":[["1","2"],["3","4"]]},)" +
        R"({"type":"bar","label":"Votes","value":3,"max":10},)" +
        R"({"type":"field","id":"note","label":"Note","lines":3,"max":200,"value":"hi","reset":true},)" +
        R"({"type":"choice","id":"pick","label":"Pick","options":[{"id":"a","text":"Alpha"},{"id":"b","text":"Beta"}],"value":"a"},)" +
        R"({"type":"choice","id":"tags","label":"Tags","multi":true,"options":[{"id":"x","text":"X"},{"id":"y","text":"Y"}],"value":["x","y"]},)" +
        R"({"type":"check","id":"ok","text":"I agree","value":true},)" +
        R"({"type":"picture","id":"photo","label":"Photo","size":200},)" +
        R"({"type":"row","blocks":[{"type":"button","id":"go","text":"Send","style":"primary"},{"type":"button","id":"del","text":"Delete","style":"danger","enabled":false}]},)" +
        R"({"type":"board","id":"b","cols":2,"rows":2,"cells":[)" +
        R"({"t":"♜","bg":"dark","fg":"text","mark":true,"tap":true},)" + R"({"img":")" + jpg +
        R"(","bg":"light"},)" + R"({"t":"A1","bg":"c1","fg":"c8","tap":false})" + R"(]}]})";

    const auto res = parseCard(json);
    CHECK(res.card.has_value());
    if (!res.card)
        return;
    const auto &c = *res.card;
    CHECK_EQ(c.version, 1);
    CHECK_EQ(c.id, std::string("demo"));
    CHECK(!c.hasUnknown);
    CHECK_EQ(c.blocks.size(), size_t(11));
    if (c.blocks.size() != 11)
        return;

    CHECK(c.blocks[0].type == CardBlockType::Text);
    CHECK_EQ(c.blocks[0].text, std::string("Hello **world**"));

    CHECK(c.blocks[1].type == CardBlockType::Image);
    CHECK_EQ(c.blocks[1].alt, std::string("Logo"));
    CHECK_EQ(c.blocks[1].size, 64);

    CHECK(c.blocks[2].type == CardBlockType::Table);
    CHECK_EQ(c.blocks[2].header.size(), size_t(2));
    CHECK_EQ(c.blocks[2].rows.size(), size_t(2));

    CHECK(c.blocks[3].type == CardBlockType::Bar);
    CHECK_EQ(c.blocks[3].value, 3.0);
    CHECK_EQ(c.blocks[3].max, 10.0);

    CHECK(c.blocks[4].type == CardBlockType::Field);
    CHECK_EQ(c.blocks[4].lines, 3);
    CHECK_EQ(c.blocks[4].maxChars, 200);
    CHECK(c.blocks[4].reset);

    CHECK(c.blocks[5].type == CardBlockType::Choice);
    CHECK(!c.blocks[5].multi);
    CHECK_EQ(c.blocks[5].stringValue, std::string("a"));

    CHECK(c.blocks[6].type == CardBlockType::Choice);
    CHECK(c.blocks[6].multi);
    CHECK_EQ(c.blocks[6].listValue.size(), size_t(2));

    CHECK(c.blocks[7].type == CardBlockType::Check);
    CHECK(c.blocks[7].boolValue);

    CHECK(c.blocks[8].type == CardBlockType::Picture);
    CHECK_EQ(c.blocks[8].size, 200);

    CHECK(c.blocks[9].type == CardBlockType::Row);
    CHECK_EQ(c.blocks[9].children.size(), size_t(2));
    if (c.blocks[9].children.size() == 2) {
        CHECK(c.blocks[9].children[0].style == CardButtonStyle::Primary);
        CHECK(c.blocks[9].children[1].style == CardButtonStyle::Danger);
        CHECK(!c.blocks[9].children[1].enabled);
    }

    CHECK(c.blocks[10].type == CardBlockType::Board);
    CHECK_EQ(c.blocks[10].cols, 2);
    CHECK_EQ(c.blocks[10].rowsCount, 2);
    CHECK_EQ(c.blocks[10].cells.size(), size_t(4));
    if (c.blocks[10].cells.size() == 4) {
        CHECK_EQ(c.blocks[10].cells[0].text, std::string("♜"));
        CHECK(c.blocks[10].cells[0].mark);
        CHECK(c.blocks[10].cells[0].tap);
        CHECK_EQ(c.blocks[10].cells[1].img, jpg);
        CHECK(!c.blocks[10].cells[2].tap);
        // Omitted 4th cell is padded as blank non-tappable.
        CHECK(c.blocks[10].cells[3].text.empty());
        CHECK(!c.blocks[10].cells[3].tap);
    }
}

TEST(card_unknown_blocks_skipped) {
    const auto res = parseCard(
        R"({"v":1,"id":"u","blocks":[{"type":"text","text":"Known"},{"type":"future_chart","x":1},{"type":"button","id":"ok","text":"OK"}]})");
    CHECK(res.card.has_value());
    if (!res.card)
        return;
    CHECK(res.card->hasUnknown);
    CHECK_EQ(res.card->blocks.size(), size_t(2));
    if (res.card->blocks.size() == 2) {
        CHECK(res.card->blocks[0].type == CardBlockType::Text);
        CHECK(res.card->blocks[1].type == CardBlockType::Button);
    }
}

TEST(card_limits_enforced) {
    // Broken JSON & bad version
    CHECK(!parseCard("not json").card.has_value());
    CHECK(!parseCard(R"({"v":2,"id":"x","blocks":[]})").card.has_value());

    // 4000-character text limit (UTF-8 code points)
    {
        std::string ok4000;
        for (int i = 0; i < 4000; ++i)
            ok4000 += "é";
        CHECK(parseCard(R"({"v":1,"blocks":[{"type":"text","text":")" + ok4000 + R"("}]})")
                  .card.has_value());
        CHECK(!parseCard(R"({"v":1,"blocks":[{"type":"text","text":")" + ok4000 + R"(a"}]})")
                   .card.has_value());
    }

    // 200-block limit (including children in rows and unknown blocks)
    {
        std::string blocks;
        for (int i = 0; i < 200; ++i) {
            if (i > 0)
                blocks += ',';
            blocks += R"({"type":"text","text":"x"})";
        }
        CHECK(parseCard(R"({"v":1,"blocks":[)" + blocks + "]}").card.has_value());
        CHECK(!parseCard(R"({"v":1,"blocks":[)" + blocks + R"(,{"type":"text","text":"y"}]})")
                   .card.has_value());
    }

    // Nested row rejected
    CHECK(!parseCard(R"({"v":1,"blocks":[{"type":"row","blocks":[{"type":"row","blocks":[]}]}]})")
               .card.has_value());

    // 64 KiB JSON limit excluding data: images
    {
        std::string big(65 * 1024, 'a');
        CHECK(!parseCard(R"({"v":1,"id":")" + big + R"(","blocks":[]})").card.has_value());

        // Large valid data: image near 60 KiB does NOT count toward the 64 KiB JSON budget.
        const auto bigPng = makePngDataUri(32, 32, 60 * 1024);
        CHECK(parseCard(R"({"v":1,"blocks":[{"type":"image","src":")" + bigPng + R"("}]})")
                  .card.has_value());

        // Image decoded > 64 KiB is rejected.
        const auto tooBigPng = makePngDataUri(32, 32, 65 * 1024);
        CHECK(!parseCard(R"({"v":1,"blocks":[{"type":"image","src":")" + tooBigPng + R"("}]})")
                   .card.has_value());
    }

    // Image count > 20 distinct images rejected (while reusing <= 20 assets across 32 board cells
    // is allowed)
    {
        std::string imgs;
        for (int i = 0; i < 20; ++i) {
            if (i > 0)
                imgs += ',';
            imgs += R"({"type":"image","src":")" + makePngDataUri(uint32_t(8 + i), 8) + R"("})";
        }
        CHECK(parseCard(R"({"v":1,"blocks":[)" + imgs + "]}").card.has_value());
        CHECK(!parseCard(R"({"v":1,"blocks":[)" + imgs + R"(,{"type":"image","src":")" +
                         makePngDataUri(40, 8) + R"("}]})")
                   .card.has_value());
    }

    // Dimension > 1024 rejected for PNG & JPEG; non-PNG/JPEG MIME rejected
    CHECK(!parseCardDataUri(makePngDataUri(1025, 16)).has_value());
    CHECK(!parseCardDataUri(makeJpegDataUri(16, 1025)).has_value());
    CHECK(!parseCardDataUri("data:image/svg+xml;base64,PHN2Zz48L3N2Zz4=").has_value());

    // Asset path validation
    CHECK(isCardAssetSrc("asset:pieces/wk.png"));
    CHECK(isCardAssetSrc("asset:icon.jpg"));
    CHECK(!isCardAssetSrc("asset:../secret.png"));
    CHECK(!isCardAssetSrc("asset:/etc/passwd.png"));
    CHECK(!isCardAssetSrc("asset:script.js"));

    // Board limits: dims, cell text length, palette names
    CHECK(
        !parseCard(R"({"v":1,"blocks":[{"type":"board","id":"b","cols":21,"rows":1,"cells":[]}]})")
             .card.has_value());
    CHECK(
        !parseCard(
             R"({"v":1,"blocks":[{"type":"board","id":"b","cols":1,"rows":1,"cells":[{"t":"12345"}]}]})")
             .card.has_value());
    CHECK(
        !parseCard(
             R"({"v":1,"blocks":[{"type":"board","id":"b","cols":1,"rows":1,"cells":[{"bg":"#ff0000"}]}]})")
             .card.has_value());
    CHECK(
        parseCard(
            R"({"v":1,"blocks":[{"type":"board","id":"b","cols":1,"rows":1,"cells":[{"t":"♚♛♜♝","bg":"accent","fg":"light"}]}]})")
            .card.has_value());

    // Picture size bounds
    CHECK(
        !parseCard(R"({"v":1,"blocks":[{"type":"picture","id":"p","size":32}]})").card.has_value());
    CHECK(!parseCard(R"({"v":1,"blocks":[{"type":"picture","id":"p","size":500}]})")
               .card.has_value());
    {
        const auto pic = parseCard(R"({"v":1,"blocks":[{"type":"picture","id":"p"}]})");
        CHECK(pic.card.has_value());
        if (pic.card && !pic.card->blocks.empty())
            CHECK_EQ(pic.card->blocks[0].size, 160);
    }
}

TEST(card_trailer_extraction_and_replies) {
    const std::string trailerJson =
        R"({"v":1,"cmd":"menu","ok":true,"card":{"v":1,"id":"menu-1","blocks":[{"type":"text","text":"Choose:"},{"type":"button","id":"buy","text":"Buy"}]}})";
    const auto card = parseCardFromTrailer(trailerJson);
    CHECK(card.has_value());
    if (card) {
        CHECK_EQ(card->id, std::string("menu-1"));
        CHECK_EQ(card->blocks.size(), size_t(2));
    }

    // Trailer without a card returns nullopt
    CHECK(!parseCardFromTrailer(R"({"v":1,"cmd":"uptime","ok":true})").has_value());

    // Button reply format & round-trip through splitBotTrailer
    std::map<std::string, json::Value> values;
    values.emplace("agree", json::Value::makeBool(true));
    values.emplace("note", json::Value::makeString("hello"));
    values.emplace("tags", json::Value::makeArray(
                               {json::Value::makeString("a"), json::Value::makeString("b")}));

    const auto reply = formatCardButtonReply("menu-1", "buy", "Buy\nnow", values);
    const auto split = splitBotTrailer(reply);
    CHECK(split.has_value());
    if (split) {
        CHECK_EQ(split->id, std::string("card"));
        CHECK_EQ(split->words, std::string("▶ Buy now"));
        const auto parsed = json::parse(split->json);
        CHECK(parsed.has_value());
        if (parsed) {
            CHECK_EQ(parsed->at("v").toInteger(), int64_t(1));
            CHECK_EQ(parsed->at("to").toString(), std::string("menu-1"));
            CHECK_EQ(parsed->at("button").toString(), std::string("buy"));
            CHECK(parsed->at("values").at("agree").toBool());
            CHECK_EQ(parsed->at("values").at("note").toString(), std::string("hello"));
            CHECK_EQ(parsed->at("values").at("tags").items().size(), size_t(2));
        }
    }

    // Board reply format & round-trip through splitBotTrailer
    const auto boardReply = formatCardBoardReply("chess-1", "b", 12, "e2", {});
    const auto bsplit = splitBotTrailer(boardReply);
    CHECK(bsplit.has_value());
    if (bsplit) {
        CHECK_EQ(bsplit->id, std::string("card"));
        CHECK_EQ(bsplit->words, std::string("▶ e2"));
        const auto bparsed = json::parse(bsplit->json);
        CHECK(bparsed.has_value());
        if (bparsed) {
            CHECK_EQ(bparsed->at("board").toString(), std::string("b"));
            CHECK_EQ(bparsed->at("cell").toInteger(), int64_t(12));
        }
    }
}
