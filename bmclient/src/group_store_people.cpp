// What the mailbox keeps of the people of a group (bmc/group_store.h): the letters about a group
// from one person to another, whom this program has invited and the invites that have come to it,
// and the states that a member gave back, with those that the group went on from. Rows only, of
// tables that GroupStore::migrate() (group_store.cpp) makes. The delivery of the letters is run by
// the Mailbox (mailbox.cpp).
#include <bmc/group_store.h>
#include <bmc/random.h>
#include <bmc/sqlite.h>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
// The columns that letterFrom() reads: all but the body and what only the delivery needs.
constexpr const char *kLetterColumns =
    "SELECT id,group_address,what,sender,recipient,subject,opens,state FROM group_letters ";
// A row of kLetterColumns. nullopt for a kind that no letter has, as only a damaged mailbox has
// it.
std::optional<GroupStore::Letter> letterFrom(const Statement &row) {
    const int64_t what = row.number(2);
    if (what < 0 || what > int64_t(GroupStore::Letter::What::Key))
        return {};
    GroupStore::Letter letter;
    letter.id = row.text(0);
    letter.group = row.text(1);
    letter.what = GroupStore::Letter::What(what);
    letter.from = row.text(3);
    letter.to = row.text(4);
    letter.subject = row.text(5);
    letter.of = row.blob(6);
    letter.state = row.text(7);
    return letter;
}
// The columns that invitationFrom() reads.
constexpr const char *kInvitationColumns =
    "SELECT id,me,group_address,inviter,token,title,name,kind,until,state,accept,sha,subject,"
    "words FROM group_invitations ";
// A row of kInvitationColumns. nullopt for a state that no invitation has, as only a damaged
// mailbox has it.
std::optional<GroupStore::Invitation> invitationFrom(const Statement &row) {
    using State = GroupStore::Invitation::State;
    const int64_t state = row.number(9);
    if (state < 0 || state > int64_t(State::NoRight))
        return {};
    GroupStore::Invitation invitation;
    invitation.row = row.number(0);
    invitation.me = row.text(1);
    invitation.group = row.text(2);
    invitation.inviter = row.text(3);
    invitation.token = row.blob(4);
    invitation.title = row.text(5);
    invitation.name = row.text(6);
    invitation.kind =
        row.number(7) == int64_t(group::Kind::Public) ? group::Kind::Public : group::Kind::Private;
    invitation.until = row.number(8);
    invitation.state = State(state);
    invitation.accept = row.text(10);
    invitation.sha = row.blob(11);
    invitation.subject = row.text(12);
    invitation.words = row.text(13);
    return invitation;
}
} // namespace

std::string GroupStore::addLetter(const Letter &letter, int64_t now) {
    const std::string id = "group-" + uuid();
    Statement s(db_, "INSERT INTO group_letters(id,group_address,what,sender,recipient,subject,"
                     "opens,state,expires,body) VALUES(?,?,?,?,?,?,?,'queued',?,?)");
    s.text(1, id);
    s.text(2, letter.group);
    s.number(3, int64_t(letter.what));
    s.text(4, letter.from);
    s.text(5, letter.to);
    s.text(6, letter.subject);
    s.blob(7, letter.of);
    s.number(8, now + kLetterTry);
    s.text(9, letter.body);
    s.row();
    return id;
}

std::vector<GroupStore::Letter> GroupStore::letters(const std::string &group) const {
    std::vector<Letter> found;
    Statement s(db_,
                (std::string(kLetterColumns) + "WHERE group_address=? ORDER BY rowid").c_str());
    s.text(1, group);
    while (s.row())
        if (auto letter = letterFrom(s))
            found.push_back(std::move(*letter));
    return found;
}

std::optional<GroupStore::Letter> GroupStore::letter(const std::string &id) const {
    Statement s(db_, (std::string(kLetterColumns) + "WHERE id=?").c_str());
    s.text(1, id);
    if (!s.row())
        return {};
    return letterFrom(s);
}

void GroupStore::forgetLetters(int64_t now) {
    // A try ends with `expires`. One whose delivery is not over gets another try however long the
    // program has been off, so it stays.
    Statement s(db_, "DELETE FROM group_letters WHERE state IN "
                     "('acknowledged','published','cancelled','expired') AND expires<=? AND id "
                     "NOT IN (SELECT accept FROM group_invitations WHERE state IN(2,3))");
    s.number(1, now - 30 * 86400);
    s.row();
}
void GroupStore::addInvited(const Invited &invited) {
    Statement s(db_, "INSERT INTO group_invited(group_address,person,token,made,letter) "
                     "VALUES(?,?,?,?,?)");
    s.text(1, invited.group);
    s.text(2, invited.person);
    s.blob(3, invited.token);
    s.number(4, invited.made);
    s.text(5, invited.letter);
    s.row();
}

std::vector<GroupStore::Invited> GroupStore::invited(const std::string &group) const {
    std::vector<Invited> found;
    Statement s(db_, "SELECT person,token,made,letter,id,stage,signing,encryption,ends FROM "
                     "group_invited WHERE group_address=? ORDER BY made DESC,id DESC");
    s.text(1, group);
    while (s.row()) {
        const int64_t stage = s.number(5);
        // A stage that no row has, as only a damaged mailbox has it, is passed over.
        if (stage < 0 || stage > int64_t(Invited::Stage::Used))
            continue;
        found.push_back({group,
                         s.text(0),
                         s.blob(1),
                         s.number(2),
                         s.text(3),
                         s.number(4),
                         Invited::Stage(stage),
                         {s.blob(6), s.blob(7)},
                         s.number(8)});
    }
    return found;
}

void GroupStore::removeInvited(const std::string &group, const std::string &person) {
    Statement s(db_, "DELETE FROM group_invited WHERE group_address=? AND person=?");
    s.text(1, group);
    s.text(2, person);
    s.row();
}

bool GroupStore::acceptInvited(const std::string &group, const std::string &person, ByteView token,
                               const group::PublicKeys &keys, int64_t ends) {
    Statement s(db_, "UPDATE group_invited SET stage=1,signing=?,encryption=?,ends=? WHERE "
                     "group_address=? AND person=? AND token=? AND stage=0");
    s.blob(1, keys.signing);
    s.blob(2, keys.encryption);
    s.number(3, ends);
    s.text(4, group);
    s.text(5, person);
    s.blob(6, token);
    s.row();
    return sqlite3_changes(db_) > 0;
}

void GroupStore::useInvited(int64_t row) {
    Statement s(db_, "UPDATE group_invited SET stage=2 WHERE id=?");
    s.number(1, row);
    s.row();
}

void GroupStore::forgetInvited(int64_t now) {
    Statement s(db_, "DELETE FROM group_invited WHERE made<=? AND stage<>1");
    s.number(1, now - kInvitedKept);
    s.row();
}

std::optional<Bytes> GroupStore::invitationSha(const std::string &me, const std::string &group,
                                               const std::string &inviter, ByteView token) const {
    Statement s(db_, "SELECT sha FROM group_invitations WHERE token=? AND group_address=? AND "
                     "inviter=? AND me=?");
    s.blob(1, token);
    s.text(2, group);
    s.text(3, inviter);
    s.text(4, me);
    if (!s.row())
        return {};
    return s.blob(0);
}

void GroupStore::addInvitation(const Invitation &invitation) {
    Statement s(db_, "INSERT INTO group_invitations(me,group_address,inviter,token,title,name,"
                     "kind,until,state,accept,sha,subject,words) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,"
                     "?)");
    s.text(1, invitation.me);
    s.text(2, invitation.group);
    s.text(3, invitation.inviter);
    s.blob(4, invitation.token);
    s.text(5, invitation.title);
    s.text(6, invitation.name);
    s.number(7, int64_t(invitation.kind));
    s.number(8, invitation.until);
    s.number(9, int64_t(invitation.state));
    s.text(10, invitation.accept);
    s.blob(11, invitation.sha);
    s.text(12, invitation.subject);
    s.text(13, invitation.words);
    s.row();
}

std::optional<GroupStore::Invitation> GroupStore::invitation(int64_t row) const {
    Statement s(db_, (std::string(kInvitationColumns) + "WHERE id=?").c_str());
    s.number(1, row);
    if (!s.row())
        return {};
    return invitationFrom(s);
}

std::vector<GroupStore::Invitation> GroupStore::invitations() const {
    std::vector<Invitation> found;
    Statement s(
        db_, (std::string(kInvitationColumns) + "WHERE state IN(0,2,3) ORDER BY id DESC").c_str());
    while (s.row())
        if (auto invitation = invitationFrom(s))
            found.push_back(std::move(*invitation));
    return found;
}

bool GroupStore::inBook(const std::string &address) const {
    Statement s(db_, "SELECT 1 FROM contacts WHERE address=?");
    s.text(1, address);
    return s.row();
}

bool GroupStore::hasMail(const std::string &id, const std::string &signedId) const {
    // Two look-ups, so that each has its index.
    Statement s(db_, "SELECT 1 FROM messages WHERE hash=?1 UNION ALL SELECT 1 FROM messages "
                     "WHERE signed_id=?2 AND signed_id<>''");
    s.text(1, id);
    s.text(2, signedId);
    return s.row();
}

std::vector<std::pair<std::string, std::string>> GroupStore::strangers(int64_t now) const {
    std::vector<std::pair<std::string, std::string>> found;
    Statement s(db_, "SELECT me,group_address FROM group_invitations WHERE state=0 AND until>? AND "
                     "inviter NOT IN (SELECT address FROM contacts)");
    s.number(1, now);
    while (s.row())
        found.emplace_back(s.text(0), s.text(1));
    return found;
}

std::vector<std::pair<int64_t, std::string>> GroupStore::joined(const std::string &group) const {
    std::vector<std::pair<int64_t, std::string>> found;
    Statement s(db_, "SELECT id,me FROM group_invitations WHERE group_address=? AND state IN(2,3)");
    s.text(1, group);
    while (s.row())
        found.emplace_back(s.number(0), s.text(1));
    return found;
}

void GroupStore::denyInvitations(const std::string &me, const std::string &group,
                                 const std::string &inviter) {
    Statement s(db_, "UPDATE group_invitations SET state=3 WHERE state=2 AND group_address=? AND "
                     "inviter=? AND me=?");
    s.text(1, group);
    s.text(2, inviter);
    s.text(3, me);
    s.row();
}

void GroupStore::joinInvitation(int64_t row, const std::string &accept) {
    Statement s(db_, "UPDATE group_invitations SET state=2,accept=? WHERE id=?");
    s.text(1, accept);
    s.number(2, row);
    s.row();
}

void GroupStore::endInvitation(int64_t row, bool keepAnswer) {
    // Handed to the node: the object of this try is set, or there was an earlier one.
    Statement s(db_, "UPDATE group_invitations SET state=1,title='',name='',subject='',words='',"
                     "accept=CASE WHEN ?2 AND EXISTS(SELECT 1 FROM group_letters WHERE "
                     "group_letters.id=group_invitations.accept AND (object_hash<>'' OR "
                     "attempts>1)) THEN accept ELSE '' END WHERE id=?1");
    s.number(1, row);
    s.number(2, keepAnswer);
    s.row();
}

std::vector<std::string> GroupStore::answered(const std::string &group, int64_t now) const {
    std::vector<std::string> found;
    Statement s(db_, "SELECT me FROM group_invitations WHERE group_address=? AND state=1 AND "
                     "accept<>'' AND until>?");
    s.text(1, group);
    s.number(2, now - (kInvitedKept - kAnswerable));
    while (s.row())
        found.push_back(s.text(0));
    return found;
}

void GroupStore::putAside(const std::string &group, const Aside &row) {
    Statement s(db_, "INSERT OR REPLACE INTO group_aside(group_address,gap,sent,created,rev,"
                     "sha256,published,sender,answer,taken_rev,taken_sha256,object) "
                     "VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    s.text(1, group);
    s.number(2, row.gap);
    s.number(3, row.sent);
    s.number(4, row.version.created);
    s.number(5, row.version.rev);
    s.blob(6, row.version.sha256);
    s.number(7, row.published);
    s.text(8, row.sentBy);
    s.number(9, int64_t(row.answer));
    s.number(10, row.takenRev);
    s.blob(11, row.takenSha256);
    s.blob(12, row.object);
    s.row();
}

std::optional<GroupStore::Aside> GroupStore::aside(const std::string &group, int64_t gap,
                                                   bool sent) const {
    Statement s(db_, "SELECT created,rev,sha256,published,sender,answer,taken_rev,taken_sha256,"
                     "object FROM group_aside WHERE group_address=? AND gap=? AND sent=?");
    s.text(1, group);
    s.number(2, gap);
    s.number(3, sent);
    if (!s.row())
        return {};
    Aside row;
    row.gap = gap;
    row.sent = sent;
    row.version = {s.number(0), s.number(1), s.blob(2)};
    row.published = s.number(3);
    row.sentBy = s.text(4);
    const int64_t answer = s.number(5);
    if (answer >= 0 && answer <= int64_t(Aside::Answer::Taken)) // else a damaged mailbox
        row.answer = Aside::Answer(answer);
    row.takenRev = s.number(6);
    row.takenSha256 = s.blob(7);
    row.object = s.blob(8);
    return row;
}

void GroupStore::answerAside(const std::string &group, int64_t gap, Aside::Answer answer,
                             int64_t takenRev, ByteView takenSha256) {
    Statement s(db_, "UPDATE group_aside SET answer=?,taken_rev=?,taken_sha256=? "
                     "WHERE group_address=? AND gap=? AND sent=1");
    s.number(1, int64_t(answer));
    s.number(2, takenRev);
    s.blob(3, takenSha256);
    s.text(4, group);
    s.number(5, gap);
    s.row();
}

void GroupStore::keepSent(const std::string &group) {
    Statement s(db_, "UPDATE group_aside SET answer=? WHERE group_address=? AND sent=1 AND "
                     "answer=?");
    s.number(1, int64_t(Aside::Answer::Kept));
    s.text(2, group);
    s.number(3, int64_t(Aside::Answer::None));
    s.row();
}

void GroupStore::forgetAside(const std::string &group, std::optional<int64_t> keep) {
    Statement s(db_, "DELETE FROM group_aside WHERE group_address=? AND gap IS NOT ?");
    s.text(1, group);
    if (keep)
        s.number(2, *keep);
    s.row();
}
} // namespace bmc
