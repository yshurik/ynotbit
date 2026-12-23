// The title of a group and the form of it that goes into the keys (docs/groups.md, "The title").
#include "group_vectors.h"
#include <bmc/error.h>
#include <bmc/group_title.h>
#include <bmc/hash.h>
#include <bmc/test.h>

using namespace bmc::group;

namespace {
TitleFault faultNamed(const std::string &name) {
    if (name == "empty")
        return TitleFault::Empty;
    if (name == "long")
        return TitleFault::Long;
    CHECK_EQ(name, std::string("character"));
    return TitleFault::Character;
}
// titleForm is a writer: it refuses a title with a fault with Error(Argument).
void checkRefused(std::string_view title) {
    try {
        (void)titleForm(title);
    } catch (const bmc::Error &e) {
        CHECK(e.code() == bmc::Code::Argument);
        return;
    }
    bmc::test::fail(__FILE__, __LINE__, "titleForm took a title with a fault");
}
std::string utf8(char32_t c) {
    if (c < 0x80)
        return {char(c)};
    if (c < 0x800)
        return {char(0xC0 | (c >> 6)), char(0x80 | (c & 0x3F))};
    if (c < 0x10000)
        return {char(0xE0 | (c >> 12)), char(0x80 | ((c >> 6) & 0x3F)), char(0x80 | (c & 0x3F))};
    return {char(0xF0 | (c >> 18)), char(0x80 | ((c >> 12) & 0x3F)), char(0x80 | ((c >> 6) & 0x3F)),
            char(0x80 | (c & 0x3F))};
}
} // namespace

TEST(group_title_forms) {
    const auto &rows = bmc::test::groupVectors().at("titles").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        CHECK(!row.at("titles").items().empty());
        for (const auto &spelling : row.at("titles").items()) {
            const auto title = spelling.toString();
            CHECK_EQ(titleFault(title), TitleFault::None);
            CHECK_EQ(titleForm(title), row.at("form").toString());
        }
    }
}

TEST(group_title_faults) {
    const auto &rows = bmc::test::groupVectors().at("badTitles").items();
    CHECK(!rows.empty());
    for (const auto &row : rows) {
        const auto title = row.at("title").toString();
        CHECK_EQ(titleFault(title), faultNamed(row.at("fault").toString()));
        checkRefused(title);
    }
    // A forbidden character is looked for before the length.
    CHECK_EQ(titleFault(std::string(65, 'a') + "\n"), TitleFault::Character);
}

TEST(group_title_counts_characters) {
    std::string wide, plain; // U+FDFA is one character here, and eighteen in T
    for (int i = 0; i < 64; ++i)
        wide += "\xEF\xB7\xBA", plain += "\xF0\x9D\x94\x98"; // U+FDFA, U+1D518
    CHECK(titleFault(wide) == TitleFault::None);
    CHECK(titleFault(plain) == TitleFault::None);
    CHECK(titleFault(wide + "a") == TitleFault::Long);
    CHECK_EQ(titleForm(plain), std::string(64, 'u'));
}

TEST(group_title_broken_text) {
    for (const std::string title : {"\xff", "a\xc0\x80", "a\xed\xa0\x80", "a\xe2\x82"}) {
        CHECK_EQ(titleFault(title), TitleFault::Character);
        checkRefused(title);
    }
}

// Holds the tables to Unicode 18.0: the form of every character that a title may hold.
TEST(group_title_tables) {
    bmc::Hasher forms(bmc::Digest::Sha256);
    int characters = 0;
    for (char32_t c = 0; c <= 0x10FFFF; ++c) {
        if (c >= 0xD800 && c <= 0xDFFF)
            continue;
        const auto title = "x" + utf8(c) + "x";
        if (titleFault(title) != TitleFault::None)
            continue;
        forms.add(bmc::view(titleForm(title) + "\n"));
        ++characters;
    }
    CHECK_EQ(characters, 172806);
    CHECK_EQ(bmc::hex(forms.result()),
             bmc::test::groupVectors().at("unicode").at("sha256").toString());
}
