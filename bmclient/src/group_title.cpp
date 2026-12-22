#include <bmc/bytes.h>
#include <bmc/error.h>
#include <bmc/group_title.h>
#include <cstdlib>
#include <memory>
#include <new>
#include <utf8proc.h>
#include <utility>

namespace bmc::group {
namespace {
// No title holds a character of these general categories. Cn is what Unicode 18.0 does not have.
bool isForbidden(utf8proc_int32_t c) {
    switch (utf8proc_category(c)) {
    case UTF8PROC_CATEGORY_CC:
    case UTF8PROC_CATEGORY_CS:
    case UTF8PROC_CATEGORY_ZL:
    case UTF8PROC_CATEGORY_ZP:
    case UTF8PROC_CATEGORY_CO:
    case UTF8PROC_CATEGORY_CN:
        return true;
    default:
        return false;
    }
}

// The faults that show in the title as it is written: Character and Long.
TitleFault writtenFault(std::string_view title) {
    const auto text = view(title);
    const auto *at = text.data();
    const auto *end = at + text.size();
    int length = 0;
    while (at < end) {
        utf8proc_int32_t c = 0;
        const auto bytes = utf8proc_iterate(at, end - at, &c);
        if (bytes < 0 || isForbidden(c)) // less than 0: not UTF-8
            return TitleFault::Character;
        at += bytes;
        ++length;
    }
    return length > kMaxTitle ? TitleFault::Long : TitleFault::None;
}

// NFKC_Casefold of Unicode 18.0, then one space for every run of U+0020 and none at the ends. For
// a title that is UTF-8 and no longer than kMaxTitle.
std::string formOf(std::string_view title) {
    utf8proc_uint8_t *mapped = nullptr;
    const auto text = view(title);
    const auto size = utf8proc_map(text.data(), utf8proc_ssize_t(text.size()), &mapped,
                                   UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_COMPAT |
                                       UTF8PROC_CASEFOLD | UTF8PROC_IGNORE);
    if (size < 0)
        throw std::bad_alloc(); // for such a title only memory can be missing
    const std::unique_ptr<utf8proc_uint8_t, void (*)(void *)> owner(mapped, std::free);
    std::string form;
    for (const char c : chars({mapped, size_t(size)})) {
        // Only U+0020 counts: the mapping has made it of no-break, em and ideographic spaces.
        if (c == ' ' && (form.empty() || form.back() == ' '))
            continue;
        form += c;
    }
    if (!form.empty() && form.back() == ' ')
        form.pop_back();
    return form;
}

struct Title {
    TitleFault fault;
    std::string form; // empty when there is a fault
};
Title readTitle(std::string_view title) {
    if (const auto fault = writtenFault(title); fault != TitleFault::None)
        return {fault, {}};
    auto form = formOf(title);
    const auto fault = form.empty() ? TitleFault::Empty : TitleFault::None;
    return {fault, std::move(form)};
}
} // namespace

TitleFault titleFault(std::string_view title) {
    return readTitle(title).fault;
}

std::string titleForm(std::string_view title) {
    auto read = readTitle(title);
    if (read.fault != TitleFault::None) // the text is for whoever writes the caller, not translated
        throw Error(Code::Argument,
                    "not a group's title: empty, too long or a forbidden character");
    return std::move(read.form);
}
} // namespace bmc::group
