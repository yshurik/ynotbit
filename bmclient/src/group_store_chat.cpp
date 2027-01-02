// The chat and the posts of a group in its mailbox: the messages that were taken, one row for each
// that was folded, what was said about hiding, the lines about who came and who went, and who asks
// to get in. GroupStore::migrate() (group_store.cpp) makes the tables.
#include <bmc/group_store.h>
#include <bmc/sqlite.h>
#include <sqlcipher/sqlite3.h>

namespace bmc {
namespace {
constexpr int64_t kHour = 3600, kDay = 86400; // in seconds
// The column `kind` of group_messages: 0 for what was taken, and why the rest was folded. The
// queries write 0 themselves, as the index on the taken rows asks for it.
constexpr int kOver = 1, kFormer = 2;

// A row of SELECT person,object,until,refused,set_aside,check_note FROM group_requests.
GroupStore::RequestRow requestFrom(const Statement &row) {
    return {row.text(0),        row.text(1),        row.number(2),
            row.number(3) != 0, row.number(4) != 0, row.text(5)};
}
} // namespace

void GroupStore::addMessage(const std::string &group, const GroupMessage &message) {
    Statement s(db_, "INSERT INTO group_messages(group_address,message,kind,post,author,day,time,"
                     "arrived,unread,hidden_by,subject,body,object,chan) VALUES(?,?,0,?,?,?,?,?,?,"
                     "?,?,?,?,'') ON CONFLICT(message,group_address) DO NOTHING");
    s.text(1, group);
    s.blob(2, message.id);
    s.number(3, message.post);
    s.text(4, message.author);
    s.number(5, message.time / 1000 / kDay);
    s.number(6, message.time);
    s.number(7, message.arrived);
    s.number(8, message.unread);
    s.text(9, message.hiddenBy);
    s.text(10, message.subject);
    s.text(11, message.body);
    s.text(12, message.object);
    s.row();
}

void GroupStore::addFold(const std::string &group, ByteView message, const std::string &object,
                         const std::string &chan, const std::string &author, int64_t day, bool post,
                         bool former, int64_t time) {
    Statement s(db_, "INSERT INTO group_messages(group_address,message,kind,post,author,day,time,"
                     "arrived,unread,hidden_by,subject,body,object,chan) VALUES(?,?,?,?,?,?,?,0,0,"
                     "'','','',?,?) ON CONFLICT(message,group_address) DO NOTHING");
    s.text(1, group);
    s.blob(2, message);
    s.number(3, former ? kFormer : kOver);
    s.number(4, post);
    s.text(5, author);
    s.number(6, day);
    s.number(7, time);
    s.text(8, object);
    s.text(9, chan);
    s.row();
}

group::Taken GroupStore::taken(const std::string &group, const std::string &author, bool post,
                               int64_t moment) const {
    // The column `time` is in milliseconds, and its second is that of the moment.
    const int64_t hour = moment / kHour * kHour * 1000, day = moment / kDay * kDay * 1000;
    Statement s(db_, "SELECT sum(time>=? AND time<?),count(*) FROM group_messages WHERE "
                     "group_address=? AND author=? AND post=? AND kind=0 AND time>=? AND time<?");
    s.number(1, hour);
    s.number(2, hour + kHour * 1000);
    s.text(3, group);
    s.text(4, author);
    s.number(5, post);
    s.number(6, day);
    s.number(7, day + kDay * 1000);
    s.row();
    return {s.number(0), s.number(1)};
}

std::vector<GroupMessage> GroupStore::messages(const std::string &group, bool post) const {
    std::vector<GroupMessage> rows;
    Statement s(db_, "SELECT id,author,subject,body,time,arrived,unread,hidden_by,message,object "
                     "FROM group_messages WHERE group_address=? AND post=? AND kind=0 ORDER BY "
                     "time,id");
    s.text(1, group);
    s.number(2, post);
    while (s.row()) {
        GroupMessage message;
        message.seq = s.number(0);
        message.post = post;
        message.author = s.text(1);
        message.subject = s.text(2);
        message.body = s.text(3);
        message.time = s.number(4);
        message.arrived = s.number(5);
        message.unread = s.number(6) != 0;
        message.hiddenBy = s.text(7);
        message.id = s.blob(8);
        message.object = s.text(9);
        rows.push_back(std::move(message));
    }
    return rows;
}

std::vector<GroupFold> GroupStore::folds(const std::string &group) const {
    std::vector<GroupFold> rows;
    Statement s(db_, "SELECT author,day,post,kind,count(*) FROM group_messages WHERE "
                     "group_address=? AND kind<>0 GROUP BY day,author,post,kind ORDER BY day,"
                     "author,post,kind");
    s.text(1, group);
    while (s.row())
        rows.push_back(
            {s.text(0), s.number(1), s.number(2) != 0, s.number(3) == kFormer, int(s.number(4))});
    return rows;
}

std::vector<GroupStore::Folded> GroupStore::foldedObjects(const std::string &group,
                                                          const GroupFold &fold) const {
    std::vector<Folded> rows;
    // `kind<>0` follows from `kind=?`, and stands here for the index on the folded rows.
    Statement s(db_, "SELECT object,chan,time FROM group_messages WHERE group_address=? AND "
                     "author=? AND day=? AND post=? AND kind<>0 AND kind=? ORDER BY time,id");
    s.text(1, group);
    s.text(2, fold.author);
    s.number(3, fold.day);
    s.number(4, fold.post);
    s.number(5, fold.former ? kFormer : kOver);
    while (s.row())
        rows.push_back({s.text(0), s.text(1), s.number(2)});
    return rows;
}

int GroupStore::unread(const std::string &group, bool post) const {
    Statement s(db_, "SELECT count(*) FROM group_messages WHERE group_address=? AND post=? AND "
                     "kind=0 AND unread<>0 AND hidden_by=''");
    s.text(1, group);
    s.number(2, post);
    s.row();
    return int(s.number(0));
}

void GroupStore::markRead(const std::string &group, bool post) {
    Statement s(db_, "UPDATE group_messages SET unread=0 WHERE group_address=? AND post=? AND "
                     "unread<>0");
    s.text(1, group);
    s.number(2, post);
    s.row();
}

std::string GroupStore::authorOf(const std::string &group, ByteView id) const {
    Statement s(db_, "SELECT author FROM group_messages WHERE message=? AND group_address=? AND "
                     "kind=0");
    s.blob(1, id);
    s.text(2, group);
    return s.row() ? s.text(0) : std::string();
}

void GroupStore::addHide(const std::string &group, ByteView message, const group::Hiding &said,
                         const std::vector<Bytes> &named) {
    // Joins the scan's batch, if there is one: the message is known with all that it names, or not
    // at all.
    Transaction t(db_);
    Statement s(db_, "INSERT INTO group_hides(group_address,message,named,hides,author,time,tag) "
                     "VALUES(?,?,?,?,?,?,?) ON CONFLICT(message,named,group_address) DO NOTHING");
    for (const Bytes &id : named) {
        s.reset();
        s.text(1, group);
        s.blob(2, message);
        s.blob(3, id);
        s.number(4, said.hides);
        s.text(5, said.author);
        s.number(6, said.time);
        s.number(7, int64_t(said.tag));
        s.row();
    }
    t.commit();
}

void GroupStore::trimHides(const std::string &group, int most) {
    // The statement below looks up the message of every row in group_messages and sorts those of
    // the messages that are not here. With no more than `most` rows in all it removes none, and the
    // rows are counted from an index alone.
    {
        Statement s(db_, "SELECT count(*) FROM group_hides WHERE group_address=?");
        s.text(1, group);
        s.row();
        if (s.number(0) <= most)
            return;
    }
    // All after the `most` newest; a LIMIT of -1 is none.
    Statement s(db_, "DELETE FROM group_hides WHERE id IN (SELECT h.id FROM group_hides h WHERE "
                     "h.group_address=?1 AND NOT EXISTS (SELECT 1 FROM group_messages m WHERE "
                     "m.message=h.named AND m.group_address=?1) ORDER BY h.time DESC,h.id DESC "
                     "LIMIT -1 OFFSET ?2)");
    s.text(1, group);
    s.number(2, most);
    s.row();
}

std::vector<group::Hiding> GroupStore::hidings(const std::string &group, ByteView id) const {
    std::vector<group::Hiding> rows;
    Statement s(db_, "SELECT hides,author,time,tag FROM group_hides WHERE group_address=? AND "
                     "named=?");
    s.text(1, group);
    s.blob(2, id);
    while (s.row())
        rows.push_back({s.number(0) != 0, s.text(1), s.number(2), group::Tag(s.number(3))});
    return rows;
}

void GroupStore::setHiddenBy(const std::string &group, ByteView id, const std::string &who) {
    Statement s(db_, "UPDATE group_messages SET hidden_by=? WHERE message=? AND group_address=? "
                     "AND kind=0");
    s.text(1, who);
    s.blob(2, id);
    s.text(3, group);
    s.row();
}

void GroupStore::addLine(const std::string &group, const group::Line &line) {
    Statement s(db_, "INSERT INTO group_lines(group_address,change,person,author,time) "
                     "VALUES(?,?,?,?,?)");
    s.text(1, group);
    s.number(2, int(line.change));
    s.text(3, line.person);
    s.text(4, line.by);
    s.number(5, line.time);
    s.row();
}

std::optional<int64_t> GroupStore::lastLineTime(const std::string &group,
                                                const std::string &person) const {
    Statement s(db_, "SELECT time FROM group_lines WHERE group_address=? AND person=? "
                     "ORDER BY time DESC LIMIT 1");
    s.text(1, group);
    s.text(2, person);
    if (!s.row())
        return {};
    return s.number(0);
}

void GroupStore::moveLines(const std::string &group, const std::string &person, int64_t from,
                           int64_t to) {
    // ?4 is `from`: those before it stay, and the moved ones are not to come before them.
    Statement s(db_, "UPDATE group_lines SET time=MAX(?1,IFNULL((SELECT MAX(time) FROM group_lines "
                     "WHERE group_address=?2 AND person=?3 AND time<?4),0)) "
                     "WHERE group_address=?2 AND person=?3 AND time>=?4");
    s.number(1, to);
    s.text(2, group);
    s.text(3, person);
    s.number(4, from);
    s.row();
}

std::vector<group::Line> GroupStore::lines(const std::string &group) const {
    std::vector<group::Line> rows;
    Statement s(db_, "SELECT change,person,author,time FROM group_lines WHERE group_address=? "
                     "ORDER BY time,id");
    s.text(1, group);
    while (s.row())
        rows.push_back({group::Change(s.number(0)), s.text(1), s.text(2), s.number(3)});
    return rows;
}

bool GroupStore::addRequest(const std::string &group, const RequestRow &row) {
    Statement s(db_, "INSERT INTO group_requests(group_address,person,object,until,refused,"
                     "set_aside,check_note) VALUES(?,?,?,?,0,?,?) ON CONFLICT(group_address,person)"
                     " DO UPDATE SET object=excluded.object,until=excluded.until,refused=0,"
                     "set_aside=excluded.set_aside,check_note=excluded.check_note WHERE "
                     "excluded.until>until");
    s.text(1, group);
    s.text(2, row.person);
    s.text(3, row.object);
    s.number(4, row.until);
    s.number(5, row.setAside ? 1 : 0);
    s.text(6, row.note);
    s.row();
    return sqlite3_changes(db_) > 0;
}

std::optional<GroupStore::RequestRow> GroupStore::request(const std::string &group,
                                                          const std::string &person) const {
    Statement s(db_, "SELECT person,object,until,refused,set_aside,check_note FROM group_requests "
                     "WHERE group_address=? AND person=?");
    s.text(1, group);
    s.text(2, person);
    if (!s.row())
        return {};
    return requestFrom(s);
}

std::vector<GroupStore::RequestRow> GroupStore::requests(const std::string &group) const {
    std::vector<RequestRow> rows;
    Statement s(db_, "SELECT person,object,until,refused,set_aside,check_note FROM group_requests "
                     "WHERE group_address=? ORDER BY until,person");
    s.text(1, group);
    while (s.row())
        rows.push_back(requestFrom(s));
    return rows;
}

void GroupStore::refuseRequest(const std::string &group, const std::string &person) {
    Statement s(db_, "UPDATE group_requests SET refused=1 WHERE group_address=? AND person=?");
    s.text(1, group);
    s.text(2, person);
    s.row();
}

void GroupStore::refuseRequests(const std::string &group) {
    Statement s(db_, "UPDATE group_requests SET refused=1 WHERE group_address=?");
    s.text(1, group);
    s.row();
}

void GroupStore::forgetRequests(const std::string &group, int64_t now) {
    Statement s(db_, "DELETE FROM group_requests WHERE group_address=? AND until<=?");
    s.text(1, group);
    s.number(2, now);
    s.row();
}
} // namespace bmc
