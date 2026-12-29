// What a program needs for sending to a group (bmc/group_store.h): the outbox, whose keys are
// asked for, and since when the tags have stood in the states. Rows only, of tables that
// GroupStore::migrate() (group_store.cpp) makes.
#include <bmc/group_store.h>
#include <bmc/sqlite.h>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
// What a row holds in place of a command, for a state or the question about a newer one, and in
// place of a kind, for a group that had no state yet: a number that neither enum has.
constexpr int64_t kNone = -1;

// A SELECT of rows of the outbox: the columns that outFrom() reads, the body last as in the table,
// which `body` says how to read.
std::string selectOuts(const char *body, const char *where) {
    return std::string("SELECT id,group_address,cmd,kind,person,time,state,why,next,chan,message,"
                       "base,expires,job,out,out_to,earlier,") +
           body + " FROM group_outbox " + where;
}
// The row of a selectOuts(). nullopt for one with a number that no enum has, as only a damaged
// mailbox has it: such a row is left out, as there is no telling what it was.
std::optional<GroupOut> outFrom(const Statement &row) {
    const auto within = [](int64_t number, int64_t first, auto last) {
        return number >= first && number <= int64_t(last);
    };
    const int64_t cmd = row.number(2), kind = row.number(3), state = row.number(6),
                  why = row.number(7);
    if (!within(cmd, kNone, group::Cmd::Order) || !within(kind, kNone, group::Kind::Public) ||
        !within(state, 0, GroupOut::State::Failed) || !within(why, 0, GroupOut::Why::Members))
        return {};
    GroupOut out;
    out.row = row.number(0);
    out.group = row.text(1);
    if (cmd != kNone)
        out.cmd = group::Cmd(cmd);
    if (kind != kNone)
        out.kind = group::Kind(kind);
    out.person = row.text(4);
    out.time = row.number(5);
    out.state = GroupOut::State(state);
    out.why = GroupOut::Why(why);
    out.next = row.number(8);
    out.chan = row.text(9);
    out.message = row.blob(10);
    out.base = row.blob(11);
    out.expires = row.number(12);
    out.job = row.text(13);
    out.out = row.number(14);
    out.outTo = row.text(15);
    out.earlier = row.number(16) != 0;
    // A blob, and not text: what is signed has to come back byte for byte.
    out.body = stringOf(row.blob(17));
    return out;
}
// Binds what setOut() writes to the parameters 1 to 15.
void bindWritten(Statement &s, const GroupOut &out) {
    s.number(1, out.kind ? int64_t(*out.kind) : kNone);
    s.text(2, out.person);
    s.number(3, out.time);
    s.number(4, int64_t(out.state));
    s.number(5, int64_t(out.why));
    s.number(6, out.next);
    s.text(7, out.chan);
    s.blob(8, out.message);
    s.blob(9, out.base);
    s.number(10, out.expires);
    s.text(11, out.job);
    s.number(12, out.out);
    s.text(13, out.outTo);
    s.number(14, out.earlier);
    s.blob(15, view(out.body));
}
} // namespace

int64_t GroupStore::addOut(const GroupOut &out) {
    Statement s(db_, "INSERT INTO group_outbox(kind,person,time,state,why,next,chan,message,base,"
                     "expires,job,out,out_to,earlier,body,group_address,cmd) "
                     "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    bindWritten(s, out);
    s.text(16, out.group);
    s.number(17, out.cmd ? int64_t(*out.cmd) : kNone);
    s.row();
    return sqlite3_last_insert_rowid(db_);
}

std::vector<GroupOut> GroupStore::outs(const std::string &group) const {
    std::vector<GroupOut> rows;
    // The body of a chat, a post and a state that is given back is not read: SQLite reads a column
    // only where a CASE takes it, and the body stands last, so its pages are not touched. A state
    // has none.
    Statement s(db_, selectOuts("CASE WHEN cmd IN(?2,?3,?4) THEN X'' ELSE body END",
                                "WHERE group_address=?1 ORDER BY id")
                         .c_str());
    s.text(1, group);
    s.number(2, int64_t(group::Cmd::Chat));
    s.number(3, int64_t(group::Cmd::Post));
    s.number(4, int64_t(group::Cmd::State));
    while (s.row())
        if (auto out = outFrom(s))
            rows.push_back(std::move(*out));
    return rows;
}

std::optional<GroupOut> GroupStore::outAt(int64_t row) const {
    Statement s(db_, selectOuts("body", "WHERE id=?").c_str());
    s.number(1, row);
    if (!s.row())
        return {};
    return outFrom(s);
}

void GroupStore::setOut(const GroupOut &out) {
    // In a SET every right side still sees the row as it was.
    Statement s(db_, "UPDATE group_outbox SET kind=?1,person=?2,time=?3,state=?4,why=?5,next=?6,"
                     "chan=?7,message=?8,base=?9,expires=?10,job=?11,out=?12,out_to=?13,"
                     "earlier=?14,body=CASE WHEN ?15=X'' THEN body ELSE ?15 END WHERE id=?16");
    bindWritten(s, out);
    s.number(16, out.row);
    s.row();
}

std::vector<std::pair<std::string, std::string>> GroupStore::awaited() const {
    std::vector<std::pair<std::string, std::string>> found;
    Statement s(db_, "SELECT person,group_address FROM group_awaited");
    while (s.row())
        found.emplace_back(s.text(0), s.text(1));
    return found;
}

std::map<std::string, int64_t> GroupStore::awaited(const std::string &group) const {
    std::map<std::string, int64_t> found;
    Statement s(db_, "SELECT person,next FROM group_awaited WHERE group_address=?");
    s.text(1, group);
    while (s.row())
        found.emplace(s.text(0), s.number(1));
    return found;
}

void GroupStore::await(const std::string &group, const std::string &person, int64_t next) {
    Statement s(db_, next ? "INSERT INTO group_awaited(group_address,person,next) VALUES(?1,?2,?3) "
                            "ON CONFLICT(group_address,person) DO UPDATE SET next=excluded.next"
                          : "DELETE FROM group_awaited WHERE group_address=?1 AND person=?2");
    s.text(1, group);
    s.text(2, person);
    if (next)
        s.number(3, next);
    s.row();
}

void GroupStore::hearAsks(const std::string &group, const std::string &person, int64_t until) {
    Statement s(db_,
                "INSERT INTO group_asked(group_address,person,until) VALUES(?,?,?) ON CONFLICT("
                "group_address,person) DO UPDATE SET until=max(until,excluded.until)");
    s.text(1, group);
    s.text(2, person);
    s.number(3, until);
    s.row();
}

std::map<std::string, int64_t> GroupStore::asked(const std::string &group) const {
    std::map<std::string, int64_t> found;
    Statement s(db_, "SELECT person,until FROM group_asked WHERE group_address=?");
    s.text(1, group);
    while (s.row())
        found.emplace(s.text(0), s.number(1));
    return found;
}

void GroupStore::forgetAsked(const std::string &group, int64_t now) {
    Statement s(db_, "DELETE FROM group_asked WHERE group_address=? AND until<=?");
    s.text(1, group);
    s.number(2, now);
    s.row();
}

int GroupStore::asksMade(const std::string &group, int64_t day) const {
    Statement s(db_, "SELECT made FROM group_asks_made WHERE group_address=? AND day=?");
    s.text(1, group);
    s.number(2, day);
    return s.row() ? int(s.number(0)) : 0;
}

void GroupStore::countAsks(const std::string &group, int64_t day) {
    // The row of the group is that of the last day on which something was made.
    Statement s(db_,
                "INSERT INTO group_asks_made(group_address,day,made) VALUES(?,?,1) ON CONFLICT("
                "group_address) DO UPDATE SET made=CASE WHEN day=excluded.day THEN made+1 ELSE "
                "1 END,day=excluded.day");
    s.text(1, group);
    s.number(2, day);
    s.row();
}

void GroupStore::removeOut(int64_t row) {
    Statement s(db_, "DELETE FROM group_outbox WHERE id=?");
    s.number(1, row);
    s.row();
}

bool GroupStore::hasJob(const std::string &id) const {
    Statement s(db_, "SELECT 1 FROM network_jobs WHERE id=?");
    s.text(1, id);
    return s.row();
}

std::string GroupStore::jobState(const std::string &id) const {
    Statement s(db_, "SELECT state FROM network_jobs WHERE id=?");
    s.text(1, id);
    return s.row() ? s.text(0) : std::string();
}

void GroupStore::noteTags(const std::string &group, const std::vector<group::Tag> &tags,
                          int64_t when) {
    // Joins the batch, if there is one: the tags go in as a whole or not at all.
    Transaction t(db_);
    std::set<group::Tag> added(tags.begin(), tags.end()); // all, but those that have a row
    std::vector<group::Tag> gone;
    {
        Statement s(db_, "SELECT tag FROM group_tags WHERE group_address=?");
        s.text(1, group);
        while (s.row())
            if (const auto tag = group::Tag(s.number(0)); !added.erase(tag))
                gone.push_back(tag);
    }
    // Only what differs is written: a state has most of the tags of the one before.
    Statement forget(db_, "DELETE FROM group_tags WHERE group_address=? AND tag=?");
    for (const auto tag : gone) {
        forget.reset();
        forget.text(1, group);
        forget.number(2, int64_t(tag));
        forget.row();
    }
    Statement note(db_, "INSERT INTO group_tags(group_address,tag,since) VALUES(?,?,?)");
    for (const auto tag : added) {
        note.reset();
        note.text(1, group);
        note.number(2, int64_t(tag));
        note.number(3, when);
        note.row();
    }
    t.commit();
}

std::set<group::Tag> GroupStore::tagsSince(const std::string &group, int64_t before) const {
    std::set<group::Tag> tags;
    Statement s(db_, "SELECT tag FROM group_tags WHERE group_address=? AND since<=?");
    s.text(1, group);
    s.number(2, before);
    while (s.row())
        tags.insert(group::Tag(s.number(0)));
    return tags;
}
} // namespace bmc
