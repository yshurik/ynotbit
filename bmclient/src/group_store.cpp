// The tables of the mailbox for groups. No rule of a group is here. Which of two states is newer
// is asked of group::newer(), so that it is not written a second time in SQL.
#include <bmc/error.h>
#include <bmc/group_store.h>
#include <bmc/mailbox.h>
#include <bmc/sqlite.h>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <sqlcipher/sqlite3.h>
#include <utility>

namespace bmc {
namespace {
// A key goes straight from the column into guarded memory: Statement::blob() would leave a copy of
// it behind that is freed without being wiped.
Secret secretColumn(const Statement &row, int column) {
    const void *bytes = sqlite3_column_blob(row.get(), column);
    Secret secret(size_t(sqlite3_column_bytes(row.get(), column)));
    if (secret.size())
        std::memcpy(secret.data(), bytes, secret.size());
    return secret;
}

// Everybody whom the new state `id` has as a member stands for it from now on, unless a newer state
// had them already.
void rememberPeople(sqlite3 *db, const std::string &group, int64_t id,
                    const group::Version &version, const std::vector<std::string> &members) {
    std::map<std::string, group::Version> had;
    {
        Statement s(db, "SELECT p.person,s.created,s.rev,s.sha256 FROM group_people p JOIN "
                        "group_states s ON s.id=p.state WHERE p.group_address=?");
        s.text(1, group);
        while (s.row())
            had[s.text(0)] = {s.number(1), s.number(2), s.blob(3)};
    }
    // Only the state changes in a row that is there, so a key learnt of somebody stays.
    Statement s(db, "INSERT INTO group_people(group_address,person,state) VALUES(?,?,?) "
                    "ON CONFLICT(group_address,person) DO UPDATE SET state=excluded.state");
    for (const auto &person : members) {
        const auto before = had.find(person);
        if (before != had.end() && !group::newer(version, before->second))
            continue;
        s.reset();
        s.text(1, group);
        s.text(2, person);
        s.number(3, id);
        s.row();
    }
}

// Only the newest state and the newest listed one are read again: the box of the newest may still
// be closed, and the list comes from the listed one. The others give up their objects, and with
// them the keys of their boxes.
void dropOlderObjects(sqlite3 *db, const std::string &group) {
    std::optional<std::pair<group::Version, int64_t>> newest, listed;
    {
        Statement s(db, "SELECT id,created,rev,sha256,listed FROM group_states WHERE "
                        "group_address=?");
        s.text(1, group);
        while (s.row()) {
            const std::pair<group::Version, int64_t> state{{s.number(1), s.number(2), s.blob(3)},
                                                           s.number(0)};
            if (!newest || group::newer(state.first, newest->first))
                newest = state;
            if (s.number(4) && (!listed || group::newer(state.first, listed->first)))
                listed = state;
        }
    }
    Statement s(db, "UPDATE group_states SET object=X'',content=X'' WHERE group_address=? AND id "
                    "NOT IN(?,?) AND (object<>X'' OR content<>X'')");
    s.text(1, group);
    s.number(2, newest ? newest->second : 0);
    s.number(3, listed ? listed->second : 0);
    s.row();
}
} // namespace

GroupStore::GroupStore(Mailbox &mailbox) : db_(mailbox.db_) {
    if (!db_)
        throw Error(Code::State, "Mailbox is closed");
}

void GroupStore::migrate(sqlite3 *db) {
    // An older version of the app leaves tables alone that it does not know, so the format of the
    // mailbox stays what it was.
    for (const char *table :
         {"CREATE TABLE IF NOT EXISTS group_list(address TEXT PRIMARY KEY,me TEXT NOT NULL,"
          "title TEXT NOT NULL,added INTEGER NOT NULL,pass_from INTEGER NOT NULL,pass_to INTEGER "
          "NOT NULL,letters_from INTEGER NOT NULL,letters_to INTEGER NOT NULL)",
          "CREATE TABLE IF NOT EXISTS group_states(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,created INTEGER NOT NULL,rev "
          "INTEGER NOT NULL,sha256 BLOB NOT NULL,number INTEGER NOT NULL,chan TEXT NOT NULL,"
          "listed INTEGER NOT NULL,closed INTEGER NOT NULL,first INTEGER NOT NULL,last INTEGER "
          "NOT NULL,requests INTEGER NOT NULL,content BLOB NOT NULL,object BLOB NOT NULL,"
          "UNIQUE(group_address,created,rev,sha256))",
          // `state` is the newest one that had the person as a member.
          "CREATE TABLE IF NOT EXISTS group_people(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,state INTEGER NOT NULL,"
          "encryption BLOB NOT NULL DEFAULT X'',PRIMARY KEY(group_address,person))",
          "CREATE TABLE IF NOT EXISTS group_chans(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,address TEXT NOT NULL,created "
          "INTEGER NOT NULL,number INTEGER NOT NULL,key BLOB NOT NULL,signing BLOB NOT NULL,"
          "pass_from INTEGER NOT NULL,pass_to INTEGER NOT NULL,UNIQUE(group_address,address))"}) {
        Statement s(db, table);
        s.row();
    }
}

void GroupStore::endPasses(sqlite3 *db) {
    for (const char *sql : {"UPDATE group_list SET pass_from=0,pass_to=0,letters_from=0,"
                            "letters_to=0",
                            "UPDATE group_chans SET pass_from=0,pass_to=0"}) {
        Statement s(db, sql);
        s.row();
    }
}

bool GroupStore::add(const Row &row) {
    Statement s(db_, "INSERT INTO group_list(address,me,title,added,pass_from,pass_to,"
                     "letters_from,letters_to) VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(address) DO "
                     "NOTHING");
    s.text(1, row.address);
    s.text(2, row.me);
    s.text(3, row.title);
    s.number(4, row.added);
    s.number(5, row.pass.from);
    s.number(6, row.pass.to);
    s.number(7, row.letters.from);
    s.number(8, row.letters.to);
    s.row();
    return sqlite3_changes(db_) > 0;
}

std::vector<GroupStore::Row> GroupStore::groups() const {
    std::vector<Row> rows;
    Statement s(db_, "SELECT address,me,title,added,pass_from,pass_to,letters_from,letters_to "
                     "FROM group_list ORDER BY address");
    while (s.row())
        rows.push_back({s.text(0),
                        s.text(1),
                        s.text(2),
                        s.number(3),
                        {s.number(4), s.number(5)},
                        {s.number(6), s.number(7)}});
    return rows;
}

void GroupStore::setTitle(const std::string &group, const std::string &title) {
    Statement s(db_, "UPDATE group_list SET title=? WHERE address=?");
    s.text(1, title);
    s.text(2, group);
    s.row();
}

void GroupStore::setPass(const std::string &group, GroupPass pass) {
    Statement s(db_, "UPDATE group_list SET pass_from=?,pass_to=? WHERE address=?");
    s.number(1, pass.from);
    s.number(2, pass.to);
    s.text(3, group);
    s.row();
}

void GroupStore::setLetters(const std::string &group, GroupPass pass) {
    Statement s(db_, "UPDATE group_list SET letters_from=?,letters_to=? WHERE address=?");
    s.number(1, pass.from);
    s.number(2, pass.to);
    s.text(3, group);
    s.row();
}

bool GroupStore::addState(const std::string &group, const StateRow &row,
                          const std::vector<std::string> &members, ByteView object) {
    const auto &seen = row.seen;
    // Joins the scan's batch, if there is one: the state and what follows from it go together.
    Transaction t(db_);
    int64_t id = 0, first = 0, last = 0;
    bool listed = false, hasObject = false, hasKey = false;
    {
        Statement s(db_, "SELECT id,first,last,listed,object<>X'',content<>X'' FROM group_states "
                         "WHERE group_address=? AND created=? AND rev=? AND sha256=?");
        s.text(1, group);
        s.number(2, seen.version.created);
        s.number(3, seen.version.rev);
        s.blob(4, seen.version.sha256);
        if (s.row()) {
            id = s.number(0);
            first = s.number(1);
            last = s.number(2);
            listed = s.number(3) != 0;
            hasObject = s.number(4) != 0;
            hasKey = s.number(5) != 0;
        }
    }
    const bool isNew = !id;
    // The box is open now and was not before: a `key` has come, or the identity of `me`. That
    // brings the list of a private group. A public group shows its list in the clear, so there it
    // brings the key alone, and a row that gave up its object takes no key back. A reading that
    // could not open a box never takes anything away.
    const bool opened =
        !isNew && ((seen.listed && !listed) || (row.content.size() && hasObject && !hasKey));
    // Otherwise all that a copy of a state can tell is another time.
    const bool changed = isNew || opened || seen.first < first || seen.last > last;
    if (isNew) {
        {
            Statement s(db_, "INSERT INTO group_states(group_address,created,rev,sha256,number,"
                             "chan,listed,closed,first,last,requests,content,object) "
                             "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
            s.text(1, group);
            s.number(2, seen.version.created);
            s.number(3, seen.version.rev);
            s.blob(4, seen.version.sha256);
            s.number(5, seen.number);
            s.text(6, seen.chan);
            s.number(7, seen.listed);
            s.number(8, seen.closed);
            s.number(9, seen.first);
            s.number(10, seen.last);
            s.number(11, row.requests);
            s.blob(12, ByteView(row.content.data(), row.content.size()));
            s.blob(13, object);
            s.row();
        }
        id = sqlite3_last_insert_rowid(db_);
    } else if (changed) {
        // In a SET every right side still sees the row as it was.
        Statement s(db_, "UPDATE group_states SET object=CASE WHEN object<>X'' AND ?>last THEN ? "
                         "ELSE object END,first=min(first,?),last=max(last,?) WHERE id=?");
        s.number(1, seen.last);
        s.blob(2, object);
        s.number(3, seen.first);
        s.number(4, seen.last);
        s.number(5, id);
        s.row();
    }
    if (opened) {
        // The row may have given up its object to a newer state that stayed closed too. Every copy
        // has the same body, so this one can be read as well as any.
        Statement s(db_, "UPDATE group_states SET listed=1,chan=?,requests=?,content=?,object=CASE "
                         "WHEN object=X'' THEN ? ELSE object END WHERE id=?");
        s.text(1, seen.chan);
        s.number(2, row.requests);
        s.blob(3, ByteView(row.content.data(), row.content.size()));
        s.blob(4, object);
        s.number(5, id);
        s.row();
    }
    // A new row or an opened box may change who was where and which rows are the newest.
    if (isNew || opened) {
        rememberPeople(db_, group, id, seen.version, members);
        dropOlderObjects(db_, group);
    }
    t.commit();
    return changed;
}

std::vector<GroupStore::StateRow> GroupStore::states(const std::string &group) const {
    std::vector<StateRow> rows;
    Statement s(db_, "SELECT id,created,rev,sha256,number,chan,listed,closed,first,last,requests,"
                     "content FROM group_states WHERE group_address=? ORDER BY id");
    s.text(1, group);
    while (s.row()) {
        StateRow row;
        row.id = s.number(0);
        row.seen.version = {s.number(1), s.number(2), s.blob(3)};
        row.seen.number = s.number(4);
        row.seen.chan = s.text(5);
        row.seen.listed = s.number(6) != 0;
        row.seen.closed = s.number(7) != 0;
        row.seen.first = s.number(8);
        row.seen.last = s.number(9);
        row.requests = s.number(10) != 0;
        row.content = secretColumn(s, 11);
        rows.push_back(std::move(row));
    }
    return rows;
}

Bytes GroupStore::stateObject(int64_t id) const {
    Statement s(db_, "SELECT object FROM group_states WHERE id=?");
    s.number(1, id);
    return s.row() ? s.blob(0) : Bytes();
}

std::map<std::string, int64_t> GroupStore::once(const std::string &group) const {
    std::map<std::string, int64_t> people;
    Statement s(db_, "SELECT person,state FROM group_people WHERE group_address=?");
    s.text(1, group);
    while (s.row())
        people[s.text(0)] = s.number(1);
    return people;
}

void GroupStore::addChan(const std::string &group, const Chan &chan) {
    Statement s(db_, "INSERT INTO group_chans(group_address,address,created,number,key,signing,"
                     "pass_from,pass_to) VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(group_address,"
                     "address) DO NOTHING");
    s.text(1, group);
    s.text(2, chan.address);
    s.number(3, chan.created);
    s.number(4, chan.number);
    s.blob(5, ByteView(chan.key.data(), chan.key.size()));
    s.blob(6, chan.signing);
    s.number(7, chan.pass.from);
    s.number(8, chan.pass.to);
    s.row();
}

std::vector<GroupStore::Chan> GroupStore::chans(const std::string &group) const {
    std::vector<Chan> rows;
    // Of two with one `created` and number the one added later is in front.
    Statement s(db_, "SELECT address,created,number,key,signing,pass_from,pass_to FROM "
                     "group_chans WHERE group_address=? ORDER BY created DESC,number DESC,id "
                     "DESC");
    s.text(1, group);
    while (s.row()) {
        Chan chan;
        chan.address = s.text(0);
        chan.created = s.number(1);
        chan.number = s.number(2);
        chan.key = secretColumn(s, 3);
        chan.signing = s.blob(4);
        chan.pass = {s.number(5), s.number(6)};
        rows.push_back(std::move(chan));
    }
    return rows;
}

void GroupStore::setPass(const std::string &group, const std::string &chan, GroupPass pass) {
    Statement s(db_, "UPDATE group_chans SET pass_from=?,pass_to=? WHERE group_address=? AND "
                     "address=?");
    s.number(1, pass.from);
    s.number(2, pass.to);
    s.text(3, group);
    s.text(4, chan);
    s.row();
}
} // namespace bmc
