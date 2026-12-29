// What the mailbox keeps of the people of a group (bmc/group_store.h): the letters about a group
// from one person to another, whom this program has invited and the invites that have come to it.
// Rows only, of tables that GroupStore::migrate() (group_store.cpp) makes. The delivery of the
// letters is run by the Mailbox (mailbox.cpp).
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
    "SELECT id,me,group_address,inviter,token,title,name,kind,until,state,accept,subject,words "
    "FROM group_invitations ";
// A row of kInvitationColumns. nullopt for a state that no invitation has, as only a damaged
// mailbox has it.
std::optional<GroupStore::Invitation> invitationFrom(const Statement &row) {
    using State = GroupStore::Invitation::State;
    const int64_t state = row.number(9);
    if (state < 0 || state > int64_t(State::Joined))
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
    invitation.subject = row.text(11);
    invitation.words = row.text(12);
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
                     "('acknowledged','published','cancelled','expired') AND expires<=?");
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
    Statement s(db_, "SELECT person,token,made,letter FROM group_invited WHERE group_address=? "
                     "ORDER BY made DESC,id DESC");
    s.text(1, group);
    while (s.row())
        found.push_back({group, s.text(0), s.blob(1), s.number(2), s.text(3)});
    return found;
}

void GroupStore::removeInvited(const std::string &group, const std::string &person) {
    Statement s(db_, "DELETE FROM group_invited WHERE group_address=? AND person=?");
    s.text(1, group);
    s.text(2, person);
    s.row();
}

void GroupStore::forgetInvited(int64_t now) {
    Statement s(db_, "DELETE FROM group_invited WHERE made<=?");
    s.number(1, now - kInvitedKept);
    s.row();
}

bool GroupStore::hasInvitation(const std::string &me, const std::string &group,
                               const std::string &inviter, ByteView token) const {
    Statement s(db_, "SELECT 1 FROM group_invitations WHERE token=? AND group_address=? AND "
                     "inviter=? AND me=?");
    s.blob(1, token);
    s.text(2, group);
    s.text(3, inviter);
    s.text(4, me);
    return s.row();
}

void GroupStore::addInvitation(const Invitation &invitation) {
    Statement s(db_, "INSERT INTO group_invitations(me,group_address,inviter,token,title,name,"
                     "kind,until,state,accept,subject,words) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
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
    s.text(11, invitation.subject);
    s.text(12, invitation.words);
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
    Statement s(db_, (std::string(kInvitationColumns) + "WHERE state<>1 ORDER BY id DESC").c_str());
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

std::vector<std::pair<std::string, std::string>> GroupStore::strangers(int64_t now) const {
    std::vector<std::pair<std::string, std::string>> found;
    Statement s(db_, "SELECT me,group_address FROM group_invitations WHERE state=0 AND until>? AND "
                     "inviter NOT IN (SELECT address FROM contacts)");
    s.number(1, now);
    while (s.row())
        found.emplace_back(s.text(0), s.text(1));
    return found;
}

std::vector<std::pair<int64_t, std::string>> GroupStore::waitingEnded(const std::string &group,
                                                                      int64_t end) const {
    std::vector<std::pair<int64_t, std::string>> found;
    Statement s(db_, "SELECT id,me FROM group_invitations WHERE group_address=? AND state=0 AND "
                     "until<=?");
    s.text(1, group);
    s.number(2, end);
    while (s.row())
        found.emplace_back(s.number(0), s.text(1));
    return found;
}

void GroupStore::setInvitation(int64_t row, Invitation::State state, const std::string &accept) {
    Statement s(db_, "UPDATE group_invitations SET state=?,accept=? WHERE id=?");
    s.number(1, int64_t(state));
    s.text(2, accept);
    s.number(3, row);
    s.row();
}

void GroupStore::removeInvitation(int64_t row) {
    Statement s(db_, "DELETE FROM group_invitations WHERE id=?");
    s.number(1, row);
    s.row();
}

void GroupStore::forgetInvitations(int64_t now) {
    Statement s(db_, "DELETE FROM group_invitations WHERE state IN(1,2) AND until<=?");
    s.number(1, now - kAnsweredKept);
    s.row();
}
} // namespace bmc
