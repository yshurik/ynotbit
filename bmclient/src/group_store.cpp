// The tables of the mailbox for groups, but for the rows of their chat, posts, lines and requests,
// which group_store_chat.cpp keeps, and for the outbox and the tags, which group_store_out.cpp
// keeps. No rule of a group is here. Which of two states is newer is asked of group::newer(), so
// that it is not written a second time in SQL.
#include <bmc/error.h>
#include <bmc/group_store.h>
#include <bmc/mailbox.h>
#include <bmc/sqlite.h>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <sqlcipher/sqlite3.h>
#include <tuple>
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

// Everybody whom the state `id` has as a member stands for it from now on, with the day and `by`
// that it tells, unless a newer state had them already. That is also so for a state whose box opens
// now, as it tells more than before. A key that a state tells is kept, one of an older state only
// where none is known, and a state without a key takes none away.
void rememberPeople(sqlite3 *db, const std::string &group, int64_t id,
                    const group::Version &version,
                    const std::map<std::string, group::Member> &members) {
    std::map<std::string, group::Version> had;
    {
        Statement s(db, "SELECT p.person,s.created,s.rev,s.sha256 FROM group_people p JOIN "
                        "group_states s ON s.id=p.state WHERE p.group_address=?");
        s.text(1, group);
        while (s.row())
            had[s.text(0)] = {s.number(1), s.number(2), s.blob(3)};
    }
    Statement write(db, "INSERT INTO group_people(group_address,person,state,day,by,encryption) "
                        "VALUES(?,?,?,?,?,?) ON CONFLICT(group_address,person) DO UPDATE SET "
                        "state=excluded.state,day=excluded.day,by=excluded.by,encryption=CASE WHEN "
                        "excluded.encryption=X'' THEN encryption ELSE excluded.encryption END");
    Statement fill(db, "UPDATE group_people SET encryption=? WHERE group_address=? AND person=? "
                       "AND encryption=X''");
    for (const auto &[person, member] : members) {
        const auto before = had.find(person);
        if (before != had.end() && group::newer(before->second, version)) {
            if (member.key.empty())
                continue;
            fill.reset();
            fill.blob(1, member.key);
            fill.text(2, group);
            fill.text(3, person);
            fill.row();
            continue;
        }
        write.reset();
        write.text(1, group);
        write.text(2, person);
        write.number(3, id);
        write.number(4, member.day);
        write.text(5, member.by);
        write.blob(6, member.key);
        write.row();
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
// A row of SELECT object,sender,cmd,chan,arrived FROM group_dropped.
GroupStore::Dropped droppedFrom(const Statement &row) {
    return {row.text(0), row.text(1), group::Cmd(row.number(2)), row.text(3), row.number(4)};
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
         // `store` is the id of the node's store, and `read_to` how far that store has been read
         // with the group in it. `owner_heard` is the P of the newest `owner` message of the group,
         // and `gave` when a state was last written back for its coordinator.
         {"CREATE TABLE IF NOT EXISTS group_list(address TEXT PRIMARY KEY,me TEXT NOT NULL,"
          "title TEXT NOT NULL,added INTEGER NOT NULL,pass_from INTEGER NOT NULL,pass_to INTEGER "
          "NOT NULL,letters_from INTEGER NOT NULL,letters_to INTEGER NOT NULL,store TEXT NOT NULL,"
          "read_to INTEGER NOT NULL,owner_heard INTEGER NOT NULL DEFAULT 0,"
          "gave INTEGER NOT NULL DEFAULT 0)",
          "CREATE TABLE IF NOT EXISTS group_states(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,created INTEGER NOT NULL,rev "
          "INTEGER NOT NULL,sha256 BLOB NOT NULL,number INTEGER NOT NULL,chan TEXT NOT NULL,"
          "listed INTEGER NOT NULL,closed INTEGER NOT NULL,first INTEGER NOT NULL,last INTEGER "
          "NOT NULL,requests INTEGER NOT NULL,content BLOB NOT NULL,object BLOB NOT NULL,"
          "sent_by TEXT NOT NULL DEFAULT '',UNIQUE(group_address,created,rev,sha256))",
          // `state` is the newest one that had the person as a member, and `day` and `by` are what
          // it tells of them (group::Member). `encryption` is the key that is known of them.
          "CREATE TABLE IF NOT EXISTS group_people(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,state INTEGER NOT NULL,day "
          "INTEGER NOT NULL DEFAULT 0,by TEXT NOT NULL DEFAULT '',encryption BLOB NOT NULL "
          "DEFAULT X'',PRIMARY KEY(group_address,person))",
          // `open`: 1 for the chan of a public group.
          "CREATE TABLE IF NOT EXISTS group_chans(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,address TEXT NOT NULL,created "
          "INTEGER NOT NULL,number INTEGER NOT NULL,key BLOB NOT NULL,signing BLOB NOT NULL,"
          "open INTEGER NOT NULL,pass_from INTEGER NOT NULL,pass_to INTEGER NOT NULL,"
          "UNIQUE(group_address,address))",
          // `message` is the id of the message (wire.h), `tag` the 64 bits of a group::Tag.
          "CREATE TABLE IF NOT EXISTS group_statements(id INTEGER PRIMARY KEY,group_address TEXT "
          "NOT NULL REFERENCES group_list(address) ON DELETE CASCADE,message BLOB NOT NULL,act "
          "INTEGER NOT NULL,author TEXT NOT NULL,address TEXT NOT NULL,tag INTEGER NOT NULL,time "
          "INTEGER NOT NULL,arrived INTEGER NOT NULL,expires INTEGER NOT NULL,chan TEXT NOT NULL,"
          "key BLOB NOT NULL,UNIQUE(group_address,message))",
          "CREATE INDEX IF NOT EXISTS group_statements_message ON group_statements(message)",
          // The chat and the posts. `kind`: 0 for a message that was taken, else why it was folded
          // (group_store_chat.cpp), and then no text of it is kept. `time` is in milliseconds and
          // `day` that of it (UTC, since 1970-01-01). The index is for counting the limits.
          "CREATE TABLE IF NOT EXISTS group_messages(id INTEGER PRIMARY KEY,group_address TEXT "
          "NOT NULL REFERENCES group_list(address) ON DELETE CASCADE,message BLOB NOT NULL,kind "
          "INTEGER NOT NULL,post INTEGER NOT NULL,author TEXT NOT NULL,day INTEGER NOT NULL,time "
          "INTEGER NOT NULL,arrived INTEGER NOT NULL,unread INTEGER NOT NULL,hidden_by TEXT NOT "
          "NULL,subject TEXT NOT NULL,body TEXT NOT NULL,object TEXT NOT NULL,chan TEXT NOT NULL,"
          "UNIQUE(message,group_address))",
          "CREATE INDEX IF NOT EXISTS group_messages_taken ON "
          "group_messages(group_address,author,post,time) WHERE kind=0",
          // The app asks for the lines of what was folded and for the unread numbers of each group
          // at each refresh.
          "CREATE INDEX IF NOT EXISTS group_messages_folded ON "
          "group_messages(group_address,day,author,post,kind,time) WHERE kind<>0",
          "CREATE INDEX IF NOT EXISTS group_messages_unread ON group_messages(group_address,post) "
          "WHERE unread<>0",
          // One row for each message that a `hide` or an `unhide` (`message`) names. That message
          // can come long after, as the node keeps objects for months, so no row goes for its age.
          // Of the rows for messages that are not here a group keeps the newest (trimHides()).
          "CREATE TABLE IF NOT EXISTS group_hides(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,message BLOB NOT NULL,named BLOB "
          "NOT NULL,hides INTEGER NOT NULL,author TEXT NOT NULL,time INTEGER NOT NULL,tag INTEGER "
          "NOT NULL,UNIQUE(message,named,group_address))",
          "CREATE INDEX IF NOT EXISTS group_hides_named ON group_hides(group_address,named)",
          // The lines about who came and who went (group_lines.h). `change` is a group::Change,
          // `author` who did it (empty: nobody, or not known), and `time` is in milliseconds.
          "CREATE TABLE IF NOT EXISTS group_lines(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,change INTEGER NOT NULL,person "
          "TEXT NOT NULL,author TEXT NOT NULL,time INTEGER NOT NULL)",
          "CREATE INDEX IF NOT EXISTS group_lines_time ON group_lines(group_address,time)",
          "CREATE INDEX IF NOT EXISTS group_lines_person ON group_lines(group_address,person,time)",
          // Who has asked to get in: one row for each person.
          "CREATE TABLE IF NOT EXISTS group_requests(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,object TEXT NOT NULL,until "
          "INTEGER NOT NULL,refused INTEGER NOT NULL,set_aside INTEGER NOT NULL DEFAULT 0,"
          "check_note TEXT NOT NULL DEFAULT '',PRIMARY KEY(group_address,person))",
          // One row for each object. The first index finds those of one sender and command, the
          // second the oldest.
          "CREATE TABLE IF NOT EXISTS group_dropped(id INTEGER PRIMARY KEY,group_address TEXT "
          "NOT NULL REFERENCES group_list(address) ON DELETE CASCADE,object TEXT NOT NULL,sender "
          "TEXT NOT NULL,cmd INTEGER NOT NULL,chan TEXT NOT NULL,arrived INTEGER NOT NULL,"
          "UNIQUE(group_address,object))",
          "CREATE INDEX IF NOT EXISTS group_dropped_sender ON "
          "group_dropped(group_address,sender,cmd,arrived)",
          "CREATE INDEX IF NOT EXISTS group_dropped_arrived ON "
          "group_dropped(group_address,arrived)",
          // What this program has to send (GroupOut). `cmd` and `kind` are the numbers of
          // group::Cmd and group::Kind, -1 for none, `state` and `why` those of GroupOut's enums. A
          // row's job knows it by its `id`, so AUTOINCREMENT: that of a removed row is not given to
          // another one. `body` is last, as it can be long: what stands before it is read without
          // its pages.
          "CREATE TABLE IF NOT EXISTS group_outbox(id INTEGER PRIMARY KEY AUTOINCREMENT,"
          "group_address TEXT NOT NULL REFERENCES group_list(address) ON DELETE CASCADE,cmd "
          "INTEGER NOT NULL,kind INTEGER NOT NULL,person TEXT NOT NULL,time INTEGER NOT NULL,"
          "state INTEGER NOT NULL,why INTEGER NOT NULL,next INTEGER NOT NULL,chan TEXT NOT NULL,"
          "message BLOB NOT NULL,base BLOB NOT NULL,expires INTEGER NOT NULL,job TEXT NOT NULL,"
          "out INTEGER NOT NULL,out_to TEXT NOT NULL,earlier INTEGER NOT NULL,body BLOB NOT NULL)",
          "CREATE INDEX IF NOT EXISTS group_outbox_group ON group_outbox(group_address)",
          // Whose public keys a group asks for, and when the next request for each goes out.
          "CREATE TABLE IF NOT EXISTS group_awaited(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,next INTEGER NOT NULL,"
          "PRIMARY KEY(group_address,person))",
          // Until when the last `asks` about each person that has come from the chan runs, in the
          // owner's program (GroupStore::hearAsks()).
          "CREATE TABLE IF NOT EXISTS group_asked(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,until INTEGER NOT NULL,"
          "PRIMARY KEY(group_address,person))",
          // How many `asks` were made on which day (UTC, counted from 1970): the last such day.
          "CREATE TABLE IF NOT EXISTS group_asks_made(group_address TEXT PRIMARY KEY REFERENCES "
          "group_list(address) ON DELETE CASCADE,day INTEGER NOT NULL,made INTEGER NOT NULL)",
          // The second since when each tag has stood in the states (noteTags()).
          "CREATE TABLE IF NOT EXISTS group_tags(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,tag INTEGER NOT NULL,since INTEGER NOT NULL,"
          "PRIMARY KEY(group_address,tag))",
          // The letters about a group from one person to another (GroupStore::Letter). `what` is
          // the number of Letter::What, and `opens` the SHA-256 of the state that a key opens. The
          // columns from `state` to `attempts` are those of the delivery of a chat.
          "CREATE TABLE IF NOT EXISTS group_letters(id TEXT PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,what INTEGER NOT NULL,sender "
          "TEXT NOT NULL,recipient TEXT NOT NULL,subject TEXT NOT NULL,opens BLOB NOT NULL,state "
          "TEXT NOT NULL,error TEXT NOT NULL DEFAULT '',object_hash TEXT NOT NULL DEFAULT '',"
          "ack_token BLOB NOT NULL DEFAULT X'',ack_object BLOB NOT NULL DEFAULT X'',expires "
          "INTEGER NOT NULL,next_attempt INTEGER NOT NULL DEFAULT 0,attempts INTEGER NOT NULL "
          "DEFAULT 1,body TEXT NOT NULL)",
          "CREATE INDEX IF NOT EXISTS group_letters_group ON group_letters(group_address)",
          // Those whose delivery is not over are read at every step of the program, however many
          // old ones are there (Mailbox::groupLetters()).
          "CREATE INDEX IF NOT EXISTS group_letters_going ON group_letters(id) WHERE state NOT IN "
          "('acknowledged','published','cancelled','expired')",
          // Whom this program has invited (GroupStore::Invited): one row for each invite. `made`
          // and `ends` are in seconds, `letter` is the id of its letter, `stage` the number of
          // Invited::Stage, and `signing` and `encryption` are the keys of who accepted.
          "CREATE TABLE IF NOT EXISTS group_invited(id INTEGER PRIMARY KEY,group_address TEXT NOT "
          "NULL REFERENCES group_list(address) ON DELETE CASCADE,person TEXT NOT NULL,token BLOB "
          "NOT NULL,made INTEGER NOT NULL,letter TEXT NOT NULL,stage INTEGER NOT NULL DEFAULT 0,"
          "signing BLOB NOT NULL DEFAULT X'',encryption BLOB NOT NULL DEFAULT X'',ends INTEGER "
          "NOT NULL DEFAULT 0)",
          "CREATE INDEX IF NOT EXISTS group_invited_group ON group_invited(group_address)",
          // The keys that have come ahead of their states (GroupStore::WaitingKey): `state` is the
          // SHA-256 of the state and `key` its content key.
          "CREATE TABLE IF NOT EXISTS group_waiting_keys(id INTEGER PRIMARY KEY,group_address "
          "TEXT NOT NULL REFERENCES group_list(address) ON DELETE CASCADE,sender TEXT NOT NULL,"
          "recipient TEXT NOT NULL,state BLOB NOT NULL,key BLOB NOT NULL,"
          "UNIQUE(group_address,state,sender,recipient,key))",
          // The invites that have come here (GroupStore::Invitation), one for each letter. Their
          // groups are mostly not open here, so no reference to group_list. `state` is the number
          // of Invitation::State, `accept` the id of the letter that says that it is joined and
          // `sha` says which letter it was. `words` is last, as it can be long.
          // No row is removed. The node keeps objects for as long as the user has set, 90 days by
          // default, and a new identity has them all read again: without its row an invite that
          // was answered would come back as a new one. What is over keeps no word of the letter:
          // a small row for each click of the user.
          "CREATE TABLE IF NOT EXISTS group_invitations(id INTEGER PRIMARY KEY,me TEXT NOT NULL,"
          "group_address TEXT NOT NULL,inviter TEXT NOT NULL,token BLOB NOT NULL,title TEXT NOT "
          "NULL,name TEXT NOT NULL,kind INTEGER NOT NULL,until INTEGER NOT NULL,state INTEGER NOT "
          "NULL,accept TEXT NOT NULL,sha BLOB NOT NULL,subject TEXT NOT NULL,words TEXT NOT NULL,"
          "UNIQUE(token,group_address,inviter,me))",
          "CREATE INDEX IF NOT EXISTS group_invitations_group ON "
          "group_invitations(group_address,state)",
          "CREATE INDEX IF NOT EXISTS group_invitations_state ON group_invitations(state,until)",
          // What the program that runs a group keeps beside its states (GroupStore::Aside). `sent`:
          // 1 for the one that a member has given back, 0 for the one that the group went on
          // from. `answer`: the number of Aside::Answer. `object` is last, as it can be long.
          "CREATE TABLE IF NOT EXISTS group_aside(group_address TEXT NOT NULL REFERENCES "
          "group_list(address) ON DELETE CASCADE,gap INTEGER NOT NULL,sent INTEGER NOT NULL,"
          "created INTEGER NOT NULL,rev INTEGER NOT NULL,sha256 BLOB NOT NULL,published INTEGER "
          "NOT NULL,sender TEXT NOT NULL,answer INTEGER NOT NULL,taken_rev INTEGER NOT NULL "
          "DEFAULT 0,taken_sha256 BLOB NOT NULL DEFAULT X'',object BLOB NOT NULL,"
          "PRIMARY KEY(group_address,gap,sent))",
          // The groups that the user has removed: an `owner` message does not open one again. A
          // row goes when its group is added again, and only a removal by the user makes one.
          "CREATE TABLE IF NOT EXISTS group_removed(address TEXT PRIMARY KEY)"}) {
        Statement s(db, table);
        s.row();
    }
    // A build of main has made these tables without these columns.
    for (const auto &[table, column, add] :
         {std::tuple{"group_people", "day",
                     "ALTER TABLE group_people ADD COLUMN day INTEGER NOT NULL DEFAULT 0"},
          std::tuple{"group_people", "by",
                     "ALTER TABLE group_people ADD COLUMN by TEXT NOT NULL DEFAULT ''"},
          std::tuple{"group_list", "owner_heard",
                     "ALTER TABLE group_list ADD COLUMN owner_heard INTEGER NOT NULL DEFAULT 0"},
          std::tuple{"group_list", "gave",
                     "ALTER TABLE group_list ADD COLUMN gave INTEGER NOT NULL DEFAULT 0"},
          std::tuple{"group_states", "sent_by",
                     "ALTER TABLE group_states ADD COLUMN sent_by TEXT NOT NULL DEFAULT ''"},
          std::tuple{"group_requests", "set_aside",
                     "ALTER TABLE group_requests ADD COLUMN set_aside INTEGER NOT NULL DEFAULT 0"},
          std::tuple{
              "group_requests", "check_note",
              "ALTER TABLE group_requests ADD COLUMN check_note TEXT NOT NULL DEFAULT ''"}}) {
        Statement has(db, "SELECT 1 FROM pragma_table_info(?) WHERE name=?");
        has.text(1, table);
        has.text(2, column);
        if (!has.row()) {
            Statement s(db, add);
            s.row();
        }
    }
}

void GroupStore::openMissedPasses(sqlite3 *db) {
    // How far the store of the mailbox has been read with each group: not at all when the group was
    // last read with another one. Only the groups that are behind come.
    std::vector<std::pair<std::string, int64_t>> behind;
    int64_t checkpoint = 0;
    {
        Statement s(db, "SELECT address,CASE WHEN store=cache_id THEN read_to ELSE 0 END,"
                        "checkpoint FROM group_list,meta WHERE store<>cache_id OR "
                        "read_to<checkpoint");
        while (s.row()) {
            behind.emplace_back(s.text(0), s.number(1));
            checkpoint = s.number(2);
        }
    }
    // Everything after that has been missed, with what was left of a pass.
    for (const auto &[group, read] : behind)
        for (const char *sql :
             {"UPDATE group_list SET pass_from=CASE WHEN pass_from<pass_to THEN "
              "min(pass_from,?1) ELSE ?1 END,pass_to=?2,letters_from=CASE WHEN "
              "letters_from<letters_to THEN min(letters_from,?1) ELSE ?1 END,"
              "letters_to=?2 WHERE address=?3",
              "UPDATE group_chans SET pass_from=CASE WHEN pass_from<pass_to THEN "
              "min(pass_from,?1) ELSE ?1 END,pass_to=?2 WHERE group_address=?3"}) {
            Statement s(db, sql);
            s.number(1, read);
            s.number(2, checkpoint);
            s.text(3, group);
            s.row();
        }
    Statement s(db, "UPDATE group_list SET store=(SELECT cache_id FROM meta),read_to=(SELECT "
                    "checkpoint FROM meta) WHERE store<>(SELECT cache_id FROM meta) OR read_to<>("
                    "SELECT checkpoint FROM meta)");
    s.row();
}

bool GroupStore::add(const Row &row) {
    Transaction t(db_);
    // With WHERE, SQLite does not read ON CONFLICT as a part of the SELECT.
    Statement s(db_, "INSERT INTO group_list(address,me,title,added,pass_from,pass_to,"
                     "letters_from,letters_to,store,read_to) SELECT ?,?,?,?,?,?,?,?,cache_id,"
                     "checkpoint FROM meta WHERE 1 ON CONFLICT(address) DO NOTHING");
    s.text(1, row.address);
    s.text(2, row.me);
    s.text(3, row.title);
    s.number(4, row.added);
    s.number(5, row.pass.from);
    s.number(6, row.pass.to);
    s.number(7, row.letters.from);
    s.number(8, row.letters.to);
    s.row();
    if (sqlite3_changes(db_) == 0)
        return false;
    Statement note(db_, "DELETE FROM group_removed WHERE address=?");
    note.text(1, row.address);
    note.row();
    t.commit();
    return true;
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

void GroupStore::setMe(const std::string &group, const std::string &me) {
    Statement s(db_, "UPDATE group_list SET me=? WHERE address=?");
    s.text(1, me);
    s.text(2, group);
    s.row();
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

void GroupStore::setReadTo(int64_t checkpoint) {
    Statement s(db_, "UPDATE group_list SET read_to=?1 WHERE read_to<>?1");
    s.number(1, checkpoint);
    s.row();
}

int64_t GroupStore::ownerHeard(const std::string &group) const {
    Statement s(db_, "SELECT owner_heard FROM group_list WHERE address=?");
    s.text(1, group);
    return s.row() ? s.number(0) : 0;
}

void GroupStore::setOwnerHeard(const std::string &group, int64_t published) {
    Statement s(db_, "UPDATE group_list SET owner_heard=? WHERE address=?");
    s.number(1, published);
    s.text(2, group);
    s.row();
}

int64_t GroupStore::gaveState(const std::string &group) const {
    Statement s(db_, "SELECT gave FROM group_list WHERE address=?");
    s.text(1, group);
    return s.row() ? s.number(0) : 0;
}

void GroupStore::setGaveState(const std::string &group, int64_t when) {
    Statement s(db_, "UPDATE group_list SET gave=? WHERE address=?");
    s.number(1, when);
    s.text(2, group);
    s.row();
}

void GroupStore::removeGroup(const std::string &group) {
    Statement s(db_, "DELETE FROM group_list WHERE address=?");
    s.text(1, group);
    s.row();
}

void GroupStore::noteRemoved(const std::string &group) {
    Statement s(db_, "INSERT OR IGNORE INTO group_removed(address) VALUES(?)");
    s.text(1, group);
    s.row();
}

bool GroupStore::removed(const std::string &group) const {
    Statement s(db_, "SELECT 1 FROM group_removed WHERE address=?");
    s.text(1, group);
    return s.row();
}

bool GroupStore::addState(const std::string &group, const StateRow &row,
                          const std::map<std::string, group::Member> &members, ByteView object) {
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
                             "chan,listed,closed,first,last,requests,content,object,sent_by) "
                             "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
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
            s.text(14, row.sentBy);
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
                     "content,sent_by FROM group_states WHERE group_address=? ORDER BY id");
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
        row.sentBy = s.text(12);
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
    // A row with state 0 is that of somebody who wrote, or was let in, and was in no state yet.
    Statement s(db_, "SELECT person,state FROM group_people WHERE group_address=? AND state<>0");
    s.text(1, group);
    while (s.row())
        people[s.text(0)] = s.number(1);
    return people;
}

std::map<std::string, group::Member> GroupStore::people(const std::string &group) const {
    std::map<std::string, group::Member> people;
    Statement s(db_, "SELECT person,day,by,encryption FROM group_people WHERE group_address=?");
    s.text(1, group);
    while (s.row())
        people[s.text(0)] = {int(s.number(1)), s.text(2), s.blob(3)};
    return people;
}

bool GroupStore::known(ByteView message) const {
    // The id is of all that was signed, which names the group.
    Statement s(db_, "SELECT 1 FROM group_statements WHERE message=?1 UNION ALL SELECT 1 FROM "
                     "group_messages WHERE message=?1 UNION ALL SELECT 1 FROM group_hides WHERE "
                     "message=?1");
    s.blob(1, message);
    return s.row();
}

bool GroupStore::addStatement(const std::string &group, ByteView message,
                              const group::SeenStatement &said) {
    const group::Statement &statement = said.statement;
    // The earlier arrival stays: the limits of an admin count by it.
    Statement s(db_, "INSERT INTO group_statements(group_address,message,act,author,address,tag,"
                     "time,arrived,expires,chan,key) VALUES(?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT("
                     "group_address,message) DO UPDATE SET arrived=excluded.arrived WHERE "
                     "excluded.arrived<arrived");
    s.text(1, group);
    s.blob(2, message);
    s.number(3, int(statement.act));
    s.text(4, statement.author);
    s.text(5, statement.address);
    s.number(6, int64_t(statement.tag));
    s.number(7, statement.time);
    s.number(8, statement.arrived);
    s.number(9, said.expires);
    s.text(10, said.chan);
    s.blob(11, statement.key);
    s.row();
    return sqlite3_changes(db_) > 0;
}

std::vector<group::SeenStatement> GroupStore::statements(const std::string &group) const {
    std::vector<group::SeenStatement> rows;
    Statement s(db_, "SELECT act,author,address,tag,time,arrived,expires,chan,key FROM "
                     "group_statements WHERE group_address=? ORDER BY id");
    s.text(1, group);
    while (s.row()) {
        group::SeenStatement seen;
        seen.statement.act = group::Cmd(s.number(0));
        seen.statement.author = s.text(1);
        seen.statement.address = s.text(2);
        seen.statement.tag = group::Tag(s.number(3));
        seen.statement.time = s.number(4);
        seen.statement.arrived = s.number(5);
        seen.expires = s.number(6);
        seen.chan = s.text(7);
        seen.statement.key = s.blob(8);
        rows.push_back(std::move(seen));
    }
    return rows;
}

void GroupStore::trimLeaves(const std::string &group, const std::string &person, int most) {
    // The tag is 64 unsigned bits in a signed column, so those with the top bit come first. Two
    // rows with one time and tag are copies of one statement.
    Statement s(db_, "DELETE FROM group_statements WHERE id IN (SELECT id FROM "
                     "group_statements WHERE group_address=? AND act=? AND author=? ORDER BY "
                     "time DESC,tag<0 DESC,tag DESC,message DESC LIMIT -1 OFFSET ?)");
    s.text(1, group);
    s.number(2, int(group::Cmd::Leave));
    s.text(3, person);
    s.number(4, most);
    s.row();
}

void GroupStore::removeStatement(const std::string &group, const std::string &author,
                                 group::Tag tag) {
    Statement s(db_, "DELETE FROM group_statements WHERE group_address=? AND author=? AND tag=?");
    s.text(1, group);
    s.text(2, author);
    s.number(3, int64_t(tag));
    s.row();
}

void GroupStore::forgetStatements(const std::string &group, int64_t before) {
    // The time of a statement is in milliseconds, its arrival in seconds.
    Statement s(db_, "DELETE FROM group_statements WHERE group_address=?1 AND time<?2 "
                     "AND arrived<?2/1000");
    s.text(1, group);
    s.number(2, before);
    s.row();
}

void GroupStore::setKey(const std::string &group, const std::string &person, ByteView encryption) {
    // Somebody whom no state had yet gets a row with state 0, which once() passes over.
    Statement s(db_, "INSERT INTO group_people(group_address,person,state,encryption) VALUES(?,?,"
                     "0,?) ON CONFLICT(group_address,person) DO UPDATE SET encryption=excluded."
                     "encryption WHERE encryption<>excluded.encryption");
    s.text(1, group);
    s.text(2, person);
    s.blob(3, encryption);
    s.row();
}

void GroupStore::drop(const std::string &group, const Dropped &dropped) {
    Statement s(db_, "INSERT INTO group_dropped(group_address,object,sender,cmd,chan,arrived) "
                     "VALUES(?,?,?,?,?,?) ON CONFLICT(group_address,object) DO NOTHING");
    s.text(1, group);
    s.text(2, dropped.object);
    s.text(3, dropped.sender);
    s.number(4, int(dropped.cmd));
    s.text(5, dropped.chan);
    s.number(6, dropped.arrived);
    s.row();
}

std::vector<GroupStore::Dropped> GroupStore::dropped(const std::string &group) const {
    std::vector<Dropped> rows;
    Statement s(db_, "SELECT object,sender,cmd,chan,arrived FROM group_dropped WHERE "
                     "group_address=? ORDER BY id");
    s.text(1, group);
    while (s.row())
        rows.push_back(droppedFrom(s));
    return rows;
}

std::set<std::pair<std::string, group::Cmd>> GroupStore::droppedOf(const std::string &group) const {
    std::set<std::pair<std::string, group::Cmd>> who;
    Statement s(db_, "SELECT DISTINCT sender,cmd FROM group_dropped WHERE group_address=?");
    s.text(1, group);
    while (s.row())
        who.emplace(s.text(0), group::Cmd(s.number(1)));
    return who;
}

std::vector<GroupStore::Dropped> GroupStore::takeDropped(const std::string &group,
                                                         const std::string &sender, group::Cmd cmd,
                                                         int most) {
    Transaction t(db_);
    std::vector<Dropped> rows;
    std::vector<int64_t> ids;
    {
        Statement s(db_, "SELECT object,sender,cmd,chan,arrived,id FROM group_dropped WHERE "
                         "group_address=? AND sender=? AND cmd=? ORDER BY arrived,id LIMIT ?");
        s.text(1, group);
        s.text(2, sender);
        s.number(3, int(cmd));
        s.number(4, most);
        while (s.row()) {
            rows.push_back(droppedFrom(s));
            ids.push_back(s.number(5));
        }
    }
    Statement s(db_, "DELETE FROM group_dropped WHERE id=?");
    for (const int64_t id : ids) {
        s.reset();
        s.number(1, id);
        s.row();
    }
    t.commit();
    return rows;
}

void GroupStore::trimDropped(const std::string &group, int most) {
    // All after the `most` newest; a LIMIT of -1 is none.
    Statement s(db_, "DELETE FROM group_dropped WHERE id IN (SELECT id FROM group_dropped WHERE "
                     "group_address=? ORDER BY arrived DESC,id DESC LIMIT -1 OFFSET ?)");
    s.text(1, group);
    s.number(2, most);
    s.row();
}

std::set<std::string> GroupStore::droppedSenders(const std::string &group, const std::string &chan,
                                                 int64_t latest) const {
    std::set<std::string> senders;
    Statement s(db_, "SELECT DISTINCT sender FROM group_dropped WHERE group_address=? AND chan=? "
                     "AND arrived<=?");
    s.text(1, group);
    s.text(2, chan);
    s.number(3, latest);
    while (s.row())
        senders.insert(s.text(0));
    return senders;
}

void GroupStore::addChan(const std::string &group, const Chan &chan) {
    Statement s(db_, "INSERT INTO group_chans(group_address,address,created,number,key,signing,"
                     "pass_from,pass_to,open) VALUES(?,?,?,?,?,?,?,?,?) ON CONFLICT(group_address,"
                     "address) DO NOTHING");
    s.text(1, group);
    s.text(2, chan.address);
    s.number(3, chan.created);
    s.number(4, chan.number);
    s.blob(5, ByteView(chan.key.data(), chan.key.size()));
    s.blob(6, chan.signing);
    s.number(7, chan.pass.from);
    s.number(8, chan.pass.to);
    s.number(9, chan.open);
    s.row();
}

std::vector<GroupStore::Chan> GroupStore::chans(const std::string &group) const {
    std::vector<Chan> rows;
    // Of two with one `created` and number the one added later is in front.
    Statement s(db_, "SELECT address,created,number,key,signing,pass_from,pass_to,open FROM "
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
        chan.open = s.number(7) != 0;
        rows.push_back(std::move(chan));
    }
    return rows;
}

void GroupStore::addKey(const std::string &group, const WaitingKey &key, int most) {
    Transaction t(db_);
    {
        Statement s(db_, "INSERT INTO group_waiting_keys(group_address,sender,recipient,state,key) "
                         "VALUES(?,?,?,?,?) ON CONFLICT DO NOTHING");
        s.text(1, group);
        s.text(2, key.sender);
        s.text(3, key.recipient);
        s.blob(4, key.state);
        s.blob(5, ByteView(key.key.data(), key.key.size()));
        s.row();
    }
    // What stands `most` places before the newest or earlier goes.
    Statement s(db_,
                "DELETE FROM group_waiting_keys WHERE group_address=?1 AND id<=(SELECT id FROM "
                "group_waiting_keys WHERE group_address=?1 ORDER BY id DESC LIMIT 1 OFFSET ?2)");
    s.text(1, group);
    s.number(2, most);
    s.row();
    t.commit();
}

std::vector<GroupStore::WaitingKey> GroupStore::takeKeys(const std::string &group, ByteView state) {
    Transaction t(db_);
    std::vector<WaitingKey> keys;
    {
        Statement s(db_, "SELECT sender,recipient,key FROM group_waiting_keys WHERE "
                         "group_address=? AND state=? ORDER BY id");
        s.text(1, group);
        s.blob(2, state);
        while (s.row())
            keys.push_back(
                {s.text(0), s.text(1), Bytes(state.begin(), state.end()), secretColumn(s, 2)});
    }
    Statement s(db_, "DELETE FROM group_waiting_keys WHERE group_address=? AND state=?");
    s.text(1, group);
    s.blob(2, state);
    s.row();
    t.commit();
    return keys;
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
