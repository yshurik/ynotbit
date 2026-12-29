// What people tell each other about a group (docs/groups.md, "Messages"): invite, accept and key go
// from person to person, and where the program shows groups they are no mail. Those that go out are
// rows of GroupStore::Letter (group_store_people.cpp); this is the way in.
#include <bmc/group_message.h>
#include <bmc/groups.h>
#include <bmc/mailbox.h>
#include <string>
#include <string_view>

namespace bmc {
namespace {
// Whether a body may be a message of a group: readMessage() takes only an object of JSON, before
// which its parser lets a byte order mark and white space stand.
bool mayBeMessage(std::string_view body) {
    if (body.starts_with("\xEF\xBB\xBF"))
        body.remove_prefix(3);
    const auto first = body.find_first_not_of(" \t\r\n");
    return first != std::string_view::npos && body[first] == '{';
}
// Whether it may end with an invite: readInvite() reads the last line that has anything on it,
// "group: {...}" (bot_trailer.h).
bool mayBeInvite(std::string_view body) {
    const auto end = body.find_last_not_of(" \t\r\n");
    if (end == std::string_view::npos)
        return false;
    const auto before = body.rfind('\n', end);
    return body.substr(before == std::string_view::npos ? 0 : before + 1).starts_with("group:");
}
} // namespace

void Groups::takeLetters(bool takes) {
    takesLetters_ = takes;
}

bool Groups::Reading::letter(const DecodedEnvelope &read, const CachedObject &object,
                             const ObjectHeader &) {
    if (!groups_.takesLetters_)
        return false;
    // A cheap look first, so that an ordinary letter costs no note.
    const Message &mail = read.message;
    const bool said = mail.subject.empty() && mayBeMessage(mail.body);
    const bool invited = mayBeInvite(mail.body);
    if (!said && !invited)
        return false;
    ReadingNote &note = groups_.note(mailbox_, now_);
    // One that ended the program once is not read again: it stays the letter that it is today. A
    // mailbox without groups has not loaded skipped_, so the setting is asked.
    if (!mailbox_.setting(std::string(kSkip) + object.hash).empty())
        return false;
    note.begin(object.hash);
    const bool about = (said && group::readMessage(mail.body).has_value()) ||
                       (invited && group::readInvite(mail.body).has_value());
    note.end();
    return about;
}
} // namespace bmc
