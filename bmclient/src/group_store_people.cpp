// What the mailbox keeps of the people of a group (bmc/group_store.h): the letters about a group
// from one person to another. Rows only, of tables that GroupStore::migrate() (group_store.cpp)
// makes. Their delivery is run by the Mailbox (mailbox.cpp).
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
} // namespace bmc
