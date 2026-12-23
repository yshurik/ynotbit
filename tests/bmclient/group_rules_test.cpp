// Who is a member of a group, and what its next state lists (docs/groups.md, "The list" and "The
// next state"), against the test vectors and against rules of the document that they leave alone.
#include "group_vectors.h"
#include <algorithm>
#include <bmc/bytes.h>
#include <bmc/group_message.h>
#include <bmc/group_rules.h>
#include <bmc/hash.h>
#include <bmc/json.h>
#include <bmc/test.h>
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace bmc::group;
using bmc::Bytes;
using bmc::bytesOf;
using bmc::unhex;
using bmc::test::groupRuleVectors;
namespace json = bmc::json;

namespace {
// --- the vectors --------------------------------------------------------------------------------

// The vectors call people by their names.
std::string addressNamed(const std::string &name) {
    const auto &address = groupRuleVectors().at("people").at(name);
    CHECK(address.isString());
    return address.toString();
}
// The name again, or the address of somebody the vectors do not know.
std::string nameOf(const std::string &address) {
    static const std::map<std::string, std::string> names = [] {
        std::map<std::string, std::string> byAddress;
        const auto &people = groupRuleVectors().at("people");
        for (size_t i = 0; i < people.keys().size(); ++i)
            byAddress[people.values()[i].toString()] = people.keys()[i];
        return byAddress;
    }();
    const auto found = names.find(address);
    return found == names.end() ? address : found->second;
}
Kind kindNamed(const json::Value &name) {
    return name.equalsString("public") ? Kind::Public : Kind::Private;
}
Cmd actNamed(const std::string &name) {
    static const std::map<std::string, Cmd> acts{{"add", Cmd::Add},
                                                 {"remove", Cmd::Remove},
                                                 {"ban", Cmd::Ban},
                                                 {"unban", Cmd::Unban},
                                                 {"leave", Cmd::Leave}};
    return acts.at(name);
}
const char *fateName(Fate fate) {
    constexpr const char *names[] = {"ignored", "done", "refused", "waits", "counts"};
    return names[static_cast<int>(fate)];
}
Tag tagIn(const json::Value &text) {
    const auto bytes = unhex(text.toString());
    CHECK_EQ(bytes.size(), size_t(8));
    return bmc::getBE(bytes);
}
std::vector<Tag> tagsIn(const json::Value &list) {
    std::vector<Tag> tags;
    for (const auto &item : list.items())
        tags.push_back(tagIn(item));
    return tags;
}

// The admins, members and bans of a case, of its `after` or of its `draft`. A member's key stands
// for the one the state had.
void readPeople(const json::Value &from, List &list) {
    list.admins.clear();
    for (const auto &name : from.at("admins").items())
        list.admins.push_back(addressNamed(name.toString()));
    list.members.clear();
    const auto &members = from.at("members");
    for (size_t i = 0; i < members.keys().size(); ++i) {
        const auto &row = members.values()[i].items();
        list.members[addressNamed(members.keys()[i])] = {int(row.at(0).toInteger()),
                                                         addressNamed(row.at(1).toString()),
                                                         bytesOf("key of " + members.keys()[i])};
    }
    list.banned.reset(); // null: the program cannot open the box
    const auto &banned = from.at("banned");
    if (banned.isNull())
        return;
    list.banned.emplace();
    for (size_t i = 0; i < banned.keys().size(); ++i)
        (*list.banned)[addressNamed(banned.keys()[i])] =
            addressNamed(banned.values()[i].toString());
}

// A statement of a case: [what it asks for, author, id, its time in ms, arrival in s, whom].
Statement statementIn(const json::Value &row) {
    const auto &items = row.items();
    CHECK_EQ(items.size(), size_t(6));
    Statement statement;
    statement.act = actNamed(items[0].toString());
    statement.author = addressNamed(items[1].toString());
    statement.tag = tagOf(statement.author, unhex(items[2].toString()));
    statement.time = items[3].toInteger();
    statement.arrived = items[4].toInteger();
    statement.address = addressNamed(items[5].toString());
    if (statement.act == Cmd::Add) // the rows have no keys: one that says which add it is
        statement.key = bytesOf(items[1].toString() + " at " + std::to_string(statement.time));
    return statement;
}

struct Case {
    const json::Value *row = nullptr; // in the file
    std::string about;
    List state;
    int64_t published = 0;
    std::vector<Statement> statements;
    Answers answers;
};
std::vector<Case> listCases() {
    std::vector<Case> cases;
    for (const auto &row : groupRuleVectors().at("cases").items()) {
        Case c;
        c.row = &row;
        c.about = row.at("about").toString();
        c.state.kind = kindNamed(row.at("kind"));
        c.state.history = row.at("history").toBool();
        c.state.owner = addressNamed(row.at("owner").toString());
        readPeople(row, c.state);
        const auto &limits = row.at("limits");
        c.state.limits.add = limits.at("add").toInteger(-1);
        c.state.limits.removePercent = limits.at("removePercent").toInteger(-1);
        c.state.limits.removeMin = limits.at("removeMin").toInteger(-1);
        c.state.applied = tagsIn(row.at("applied"));
        c.state.held = tagsIn(row.at("held"));
        c.published = row.at("published").toInteger();
        for (const auto &statement : row.at("statements").items())
            c.statements.push_back(statementIn(statement));
        for (const Tag tag : tagsIn(row.at("allow")))
            c.answers.allow.insert(tag);
        for (const Tag tag : tagsIn(row.at("refuse")))
            c.answers.refuse.insert(tag);
        cases.push_back(std::move(c));
    }
    CHECK(!cases.empty());
    return cases;
}

// --- what a case gives, in words ----------------------------------------------------------------

// The admins, members and bans. The order of the admins says nothing.
std::string peopleText(const List &list) {
    std::vector<std::string> admins;
    for (const auto &admin : list.admins)
        admins.push_back(nameOf(admin));
    std::sort(admins.begin(), admins.end());
    std::string out = "admins";
    for (const auto &admin : admins)
        out += ' ' + admin;
    out += "; members";
    for (const auto &[address, member] : list.members)
        out += ' ' + nameOf(address) + ':' + std::to_string(member.day) + ':' + nameOf(member.by);
    out += "; banned";
    if (!list.banned)
        return out + " unknown";
    for (const auto &[address, by] : *list.banned)
        out += ' ' + nameOf(address) + ':' + nameOf(by);
    return out;
}
std::string tagsText(const std::vector<Tag> &tags) {
    std::string out;
    for (const Tag tag : tags) {
        Bytes bytes;
        bmc::putBE(bytes, tag, 8);
        out += ' ' + bmc::hex(bytes);
    }
    return out;
}
std::string fatesText(const std::vector<Fate> &fates) {
    std::string out;
    for (const Fate fate : fates)
        out += std::string(" ") + fateName(fate);
    return out;
}
std::string nextText(const Next &next) {
    const auto yes = [](bool value) { return value ? "yes" : "no"; };
    return "applied" + tagsText(next.applied) + "; held" + tagsText(next.held) + "; moves " +
           yes(next.moves) + "; due " + yes(next.due) + "; full " + yes(next.full);
}
// A check that says which case of the vectors it was.
void same(const Case &c, const std::string &got, const std::string &wanted) {
    if (got != wanted)
        bmc::test::fail(__FILE__, __LINE__, c.about + ": " + got + " != " + wanted);
}

// What the next state of a case lists. Its list is the case's draft, or that of listAfter().
Next nextOf(const Case &c, const Outcome &outcome, const std::vector<Statement> &statements) {
    List draft = outcome.list;
    if (const auto &changed = c.row->at("draft"); !changed.isUndefined()) {
        draft.kind = kindNamed(changed.at("kind"));
        readPeople(changed, draft);
    }
    std::vector<OrderMade> orders;
    for (const auto &order : c.row->at("orders").items())
        orders.push_back({order.items().at(0).toInteger(), tagIn(order.items().at(1))});
    return nextState(c.state, draft, statements, outcome.fates,
                     c.row->at("next").at("now").toInteger(), orders);
}

// --- groups of the tests' own -------------------------------------------------------------------

// The rules ask nothing of an address, so these call people whatever they like.
constexpr int64_t kP = 1800000000; // the time of their state, at 08:00 of a day
constexpr int64_t kDay = 86400;

// A group of `size` members: alice who owns it, ben and carol who are admins, and m1, m2, ...
List groupOf(size_t size, Kind kind = Kind::Private) {
    List list;
    list.kind = kind;
    list.owner = "alice";
    list.admins = {"ben", "carol"};
    list.banned.emplace();
    for (const char *name : {"alice", "ben", "carol"})
        list.members[name] = {100, "alice", {}};
    for (size_t i = 1; list.members.size() < size; ++i)
        list.members["m" + std::to_string(i)] = {100, "alice", {}};
    return list;
}
// What `author` says about `address`, `after` seconds after the state, heard at once.
Statement said(Cmd act, const std::string &author, const std::string &address, int64_t after,
               Tag tag) {
    Statement statement;
    statement.act = act;
    statement.author = author;
    statement.address = address;
    statement.tag = tag;
    statement.time = (kP + after) * 1000;
    statement.arrived = kP + after;
    return statement;
}
size_t count(const std::vector<Fate> &fates, Fate fate) {
    return size_t(std::count(fates.begin(), fates.end(), fate));
}
// The statements and what a group gives for them, in the order given and the other way round.
Outcome eitherWay(const List &state, std::vector<Statement> statements) {
    const auto outcome = listAfter(state, kP, statements);
    std::reverse(statements.begin(), statements.end());
    auto other = listAfter(state, kP, statements);
    std::reverse(other.fates.begin(), other.fates.end());
    CHECK(other.list == outcome.list);
    CHECK(other.fates == outcome.fates);
    return outcome;
}
} // namespace

TEST(group_rules_lists) {
    for (const auto &c : listCases()) {
        const auto outcome = listAfter(c.state, c.published, c.statements, c.answers);
        List after = c.state;
        readPeople(c.row->at("after"), after);
        same(c, peopleText(outcome.list), peopleText(after));
        std::string fates;
        for (const auto &fate : c.row->at("fates").items())
            fates += ' ' + fate.toString();
        same(c, fatesText(outcome.fates), fates);
        // The rest is that of the state, and whoever was a member keeps the entry as it is.
        List rest = outcome.list;
        rest.admins = c.state.admins;
        rest.members = c.state.members;
        rest.banned = c.state.banned;
        CHECK(rest == c.state);
        for (const auto &[address, member] : outcome.list.members)
            if (const auto was = c.state.members.find(address); was != c.state.members.end())
                CHECK(member == was->second);
    }
}

TEST(group_rules_any_order) {
    for (const auto &c : listCases()) {
        const auto outcome = listAfter(c.state, c.published, c.statements, c.answers);
        auto reversed = c.statements;
        std::reverse(reversed.begin(), reversed.end());
        const auto other = listAfter(c.state, c.published, reversed, c.answers);
        same(c, peopleText(other.list), peopleText(outcome.list));
        CHECK(other.list == outcome.list); // the order of the admins and the keys too
        auto fates = other.fates;
        std::reverse(fates.begin(), fates.end());
        same(c, fatesText(fates), fatesText(outcome.fates));
    }
}

TEST(group_rules_next) {
    size_t cases = 0;
    for (const auto &c : listCases()) {
        const auto &next = c.row->at("next");
        if (next.isUndefined())
            continue;
        ++cases;
        const auto outcome = listAfter(c.state, c.published, c.statements, c.answers);
        Next wanted;
        wanted.applied = tagsIn(next.at("applied"));
        wanted.held = tagsIn(next.at("held"));
        wanted.moves = next.at("moves").toBool();
        wanted.due = next.at("due").toBool();
        same(c, nextText(nextOf(c, outcome, c.statements)), nextText(wanted));
    }
    CHECK(cases > 0);
}

TEST(group_rules_tag) {
    const auto ben = addressNamed("ben");
    const Bytes id{0, 1, 2, 3, 4, 5, 6, 7};
    const auto digest = bmc::hash(bmc::Digest::Sha256, bmc::concat({bmc::view(ben), id}));
    CHECK_EQ(tagOf(ben, id), bmc::getBE(bmc::ByteView(digest).first(8)));
}

TEST(group_rules_statement) {
    const auto ben = addressNamed("ben"), dave = addressNamed("dave");
    constexpr int64_t kArrived = 1806240310;
    Message message;
    message.cmd = Cmd::Add;
    message.id = {1, 2, 3, 4, 5, 6, 7, 8};
    message.time = 1806240300005;
    message.address = dave;
    message.keys = {Bytes(33, 2), Bytes(33, 3)};
    const auto add = statementOf(message, ben, kArrived);
    CHECK(add.has_value());
    CHECK(add->act == Cmd::Add);
    CHECK_EQ(add->author, ben);
    CHECK_EQ(add->address, dave);
    CHECK_EQ(add->tag, tagOf(ben, message.id));
    CHECK_EQ(add->time, message.time);
    CHECK_EQ(add->arrived, kArrived);
    CHECK_EQ(add->key, Bytes(33, 3)); // the encryption key, for the wraps

    for (const Cmd cmd : {Cmd::Remove, Cmd::Ban, Cmd::Unban}) {
        message.cmd = cmd;
        const auto other = statementOf(message, ben, kArrived);
        CHECK(other && other->act == cmd && other->address == dave && other->key.empty());
    }
    // A leave is about its author, whom it does not name.
    message.cmd = Cmd::Leave;
    message.address.clear();
    const auto leave = statementOf(message, dave, kArrived);
    CHECK(leave && leave->act == Cmd::Leave && leave->key.empty());
    CHECK_EQ(leave->address, dave);
    CHECK_EQ(leave->author, dave);

    for (const Cmd cmd : {Cmd::Chat, Cmd::Post, Cmd::Hide, Cmd::Unhide, Cmd::Asks, Cmd::Request,
                          Cmd::Accept, Cmd::Key, Cmd::Owner, Cmd::State, Cmd::Order}) {
        message.cmd = cmd;
        CHECK(!statementOf(message, ben, kArrived));
    }
}

TEST(group_rules_key) {
    // Two admins let dave in, the later one first here: the earlier add gives the day, who let them
    // in and the key. Whoever was a member keeps the entry, whatever key an add brings.
    auto state = groupOf(3);
    state.members["carol"].key = Bytes{9};
    std::vector<Statement> statements{said(Cmd::Add, "carol", "dave", 2 * kDay, 1),
                                      said(Cmd::Add, "ben", "dave", 10, 2),
                                      said(Cmd::Add, "ben", "carol", 20, 3)};
    for (size_t i = 0; i < statements.size(); ++i)
        statements[i].key = Bytes{uint8_t(i + 1)};
    const auto list = listAfter(state, kP, statements).list;
    CHECK_EQ(list.members.at("dave").by, std::string("ben"));
    CHECK_EQ(list.members.at("dave").day, int((kP + 10) / kDay));
    CHECK_EQ(list.members.at("dave").key, Bytes{2});
    CHECK(list.members.at("carol") == state.members.at("carol"));

    // Each member whom a case of the vectors lets in has the key of the add that did it.
    size_t lets = 0;
    for (const auto &c : listCases()) {
        const auto outcome = listAfter(c.state, c.published, c.statements, c.answers);
        for (const auto &[address, member] : outcome.list.members) {
            if (c.state.members.count(address))
                continue;
            ++lets;
            const auto did = [&, &who = address, &entry = member](const Statement &s) {
                return s.act == Cmd::Add && s.address == who && s.author == entry.by &&
                       s.time / 1000 / kDay == entry.day && s.key == entry.key;
            };
            if (std::none_of(c.statements.begin(), c.statements.end(), did))
                bmc::test::fail(__FILE__, __LINE__, c.about + ": " + nameOf(address));
        }
    }
    CHECK(lets > 0);
}

TEST(group_rules_said_twice) {
    for (const auto &c : listCases()) {
        std::vector<Statement> twice;
        for (const auto &statement : c.statements) {
            auto again = statement;
            again.arrived += kDay; // heard again a day later, and here before the first copy
            twice.push_back(again);
            twice.push_back(statement);
        }
        const auto outcome = listAfter(c.state, c.published, c.statements, c.answers);
        const auto both = listAfter(c.state, c.published, twice, c.answers);
        CHECK(both.list == outcome.list);
        std::vector<Fate> paired;
        for (const Fate fate : outcome.fates) {
            paired.push_back(fate);
            paired.push_back(fate);
        }
        same(c, fatesText(both.fates), fatesText(paired));
        if (!c.row->at("next").isUndefined())
            same(c, nextText(nextOf(c, both, twice)), nextText(nextOf(c, outcome, c.statements)));
    }
}

TEST(group_rules_daily_limits) {
    // The limits of a new group: each admin may let 50 people in a day.
    std::vector<Statement> adds;
    Tag tag = 0;
    for (int i = 1; i <= 51; ++i)
        adds.push_back(said(Cmd::Add, "ben", "p" + std::to_string(i), i, ++tag));
    adds.push_back(said(Cmd::Add, "carol", "hers", 60, ++tag));     // each admin has their own
    adds.push_back(said(Cmd::Add, "ben", "tomorrow", kDay, ++tag)); // and each day
    const auto fates = listAfter(groupOf(3), kP, adds).fates;
    for (size_t i = 0; i < fates.size(); ++i)
        CHECK(fates[i] == (i == 50 ? Fate::Waits : Fate::Counts));

    // Of 209 members of a public group an admin can put out 20 a day, of 300 it is 30: a tenth,
    // rounded down, and 20 at least. Removals and bans count together.
    const std::pair<size_t, size_t> shares[] = {{100, 20}, {209, 20}, {300, 30}};
    for (const auto &[size, most] : shares) {
        std::vector<Statement> out;
        for (size_t i = 1; i <= most + 1; ++i)
            out.push_back(said(i % 2 ? Cmd::Remove : Cmd::Ban, "ben", "m" + std::to_string(i),
                               int64_t(i), Tag(i)));
        const auto outcome = listAfter(groupOf(size, Kind::Public), kP, out);
        for (size_t i = 0; i < out.size(); ++i)
            CHECK(outcome.fates[i] == (i < most ? Fate::Counts : Fate::Waits));
        CHECK_EQ(outcome.list.members.size(), size - most);
    }
}

TEST(group_rules_room) {
    // A private group with 199 members and two new ones: the earlier gets in. Its name is the later
    // one in order, and it is said later in the list.
    const std::vector<Statement> two{said(Cmd::Add, "alice", "amy", 20, 1),
                                     said(Cmd::Add, "alice", "zoe", 10, 2)};
    const auto one = listAfter(groupOf(199), kP, two);
    CHECK_EQ(count(one.fates, Fate::Counts), size_t(2));
    CHECK_EQ(one.list.members.size(), size_t(200));
    CHECK(one.list.members.count("zoe") && !one.list.members.count("amy"));
    // Whoever is put out makes room first.
    auto three = two;
    three.push_back(said(Cmd::Remove, "alice", "m1", 30, 3));
    const auto both = listAfter(groupOf(199), kP, three).list;
    CHECK(both.members.count("zoe") && both.members.count("amy"));

    // A public group has 1000: with 999 one gets in, with 1000 nobody.
    const auto last = listAfter(groupOf(999, Kind::Public), kP, two).list;
    CHECK_EQ(last.members.size(), size_t(1000));
    CHECK(last.members.count("zoe"));
    CHECK_EQ(listAfter(groupOf(1000, Kind::Public), kP, two).list.members.size(), size_t(1000));

    // 499 banned and two more bans: the earlier is listed, the later only puts out.
    auto crowded = groupOf(10);
    for (int i = 0; i < 499; ++i)
        (*crowded.banned)["b" + std::to_string(i)] = "alice";
    const std::vector<Statement> bans{said(Cmd::Ban, "alice", "m1", 20, 1),
                                      said(Cmd::Ban, "alice", "m2", 10, 2)};
    const auto one499 = listAfter(crowded, kP, bans).list;
    CHECK_EQ(one499.banned->size(), size_t(500));
    CHECK(one499.banned->count("m2") && !one499.banned->count("m1"));
    CHECK(!one499.members.count("m1") && !one499.members.count("m2"));

    // 500 banned and one more ban: out, but not listed. A lifted ban makes room for it.
    crowded.banned->emplace("x", "ben");
    std::vector<Statement> ban{said(Cmd::Ban, "alice", "m1", 10, 1)};
    const auto out = listAfter(crowded, kP, ban);
    CHECK(out.fates.at(0) == Fate::Counts);
    CHECK(!out.list.members.count("m1"));
    CHECK_EQ(out.list.banned->size(), size_t(500));
    CHECK(!out.list.banned->count("m1"));
    ban.push_back(said(Cmd::Unban, "alice", "b0", 20, 2));
    const auto lifted = listAfter(crowded, kP, ban).list;
    CHECK_EQ(lifted.banned->size(), size_t(500));
    CHECK(lifted.banned->count("m1") && !lifted.banned->count("b0"));

    // A ban that is listed keeps its place: the owner can take it over while the list is full.
    const auto taken = listAfter(crowded, kP, {said(Cmd::Ban, "alice", "x", 10, 1)}).list;
    CHECK_EQ(taken.banned->at("x"), std::string("alice"));
    // It is not lifted while another counts against the person, so nothing earlier takes its place.
    const std::vector<Statement> lift{said(Cmd::Unban, "ben", "x", 10, 1),
                                      said(Cmd::Ban, "carol", "x", 30, 2),
                                      said(Cmd::Ban, "alice", "m1", 20, 3)};
    const auto kept = listAfter(crowded, kP, lift).list;
    CHECK_EQ(kept.banned->at("x"), std::string("ben"));
    CHECK(!kept.banned->count("m1"));
}

TEST(group_rules_lists_are_bounded) {
    // 101 of one admin wait: 100 in `held`, the last to arrive in `applied`. It is the one with the
    // earliest time, so that the order in `held` is not the order of arrival.
    auto state = groupOf(3);
    state.limits.add = 0;
    std::vector<Statement> adds;
    for (int i = 0; i <= 100; ++i) {
        adds.push_back(said(Cmd::Add, "ben", "p" + std::to_string(i), 1000 - i, Tag(i + 1)));
        adds.back().arrived = kP + 2000 + i;
    }
    const auto outcome = listAfter(state, kP, adds);
    CHECK_EQ(count(outcome.fates, Fate::Waits), size_t(101));
    const auto next = nextState(state, outcome.list, adds, outcome.fates, kP + 3000);
    std::vector<Tag> held;
    for (Tag tag = 100; tag > 0; --tag)
        held.push_back(tag);
    CHECK(next.held == held);
    CHECK(next.applied == std::vector<Tag>{101});
    CHECK(!next.full);

    // 2001 orders: 2000 in `applied`, without the first of them.
    std::vector<OrderMade> orders;
    for (int i = 0; i <= 2000; ++i)
        orders.push_back({(kP + i) * 1000, Tag(1000 + i)});
    const auto ordered = nextState(state, state, {}, {}, kP + 3000, orders);
    CHECK_EQ(ordered.applied.size(), size_t(2000));
    CHECK_EQ(ordered.applied.front(), Tag(1001));
    CHECK_EQ(ordered.applied.back(), Tag(3000));
    CHECK(ordered.full);
}

TEST(group_rules_many) {
    // 100,000 people let in by one admin on one day: 50 count and the rest wait. It takes a
    // fraction of a second; a step that is quadratic takes minutes.
    const auto state = groupOf(3);
    std::vector<Statement> adds;
    adds.reserve(100000);
    for (int i = 0; i < 100000; ++i)
        adds.push_back(said(Cmd::Add, "ben", "p" + std::to_string(i), 100 + i / 100, Tag(i + 1)));
    const auto started = std::chrono::steady_clock::now();
    const auto outcome = listAfter(state, kP, adds);
    const auto next = nextState(state, outcome.list, adds, outcome.fates, kP + 2000);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
    CHECK_EQ(count(outcome.fates, Fate::Counts), size_t(50));
    CHECK_EQ(count(outcome.fates, Fate::Waits), size_t(99950));
    CHECK_EQ(outcome.list.members.size(), size_t(53));
    CHECK_EQ(next.held.size(), size_t(100));
    CHECK_EQ(next.applied.size(), size_t(2000));
    CHECK(next.full);
}

// --- rules that the vectors say nothing of ------------------------------------------------------

TEST(group_rules_one_id) {
    // One author and one id, so one tag. Two that say different things are two statements all the
    // same: about two people, or at two times. The tag is listed once.
    const std::vector<Statement> two{
        said(Cmd::Add, "ben", "x", 10, 1), said(Cmd::Add, "ben", "y", 10, 1),
        said(Cmd::Add, "ben", "z", -29 * kDay, 1), said(Cmd::Add, "ben", "z", 10, 1)};
    const auto outcome = eitherWay(groupOf(3), two);
    CHECK(outcome.fates ==
          (std::vector<Fate>{Fate::Counts, Fate::Counts, Fate::Ignored, Fate::Counts}));
    CHECK(outcome.list.members.count("x") && outcome.list.members.count("y") &&
          outcome.list.members.count("z"));
    const auto next = nextState(groupOf(3), outcome.list, two, outcome.fates, kP + 5);
    CHECK(next.applied == std::vector<Tag>{1});

    // Where the document gives two of them no order, what comes out still does not depend on the
    // order they came in: an add and a remove, of which the remove counts as the later one, a ban
    // and an unban, or two adds when there is room for one.
    const std::vector<Statement> against{
        said(Cmd::Add, "ben", "x", 10, 1), said(Cmd::Remove, "ben", "x", 10, 1),
        said(Cmd::Ban, "carol", "m1", 10, 2), said(Cmd::Unban, "carol", "m1", 10, 2)};
    CHECK(!eitherWay(groupOf(5), against).list.members.count("x"));
    eitherWay(groupOf(199), {two[0], two[1]});
}

TEST(group_rules_limit_places) {
    // One a day. A statement that the state holds would not count, so it takes no place. Of two
    // that arrived together the earlier one comes first.
    auto state = groupOf(3);
    state.limits.add = 1;
    state.held = {1};
    std::vector<Statement> adds{said(Cmd::Add, "ben", "held", 10, 1),
                                said(Cmd::Add, "ben", "later", 30, 2),
                                said(Cmd::Add, "ben", "earlier", 20, 3)};
    adds[1].arrived = adds[2].arrived = kP + 40;
    CHECK(listAfter(state, kP, adds).fates ==
          (std::vector<Fate>{Fate::Waits, Fate::Waits, Fate::Counts}));
    // What the owner allows counts, over the limit and held. Allowed, it takes a place.
    Answers answers;
    answers.allow = {2};
    CHECK(listAfter(state, kP, adds, answers).fates ==
          (std::vector<Fate>{Fate::Waits, Fate::Counts, Fate::Counts}));
    answers.allow = {1};
    CHECK(listAfter(state, kP, adds, answers).fates ==
          (std::vector<Fate>{Fate::Counts, Fate::Waits, Fate::Waits}));
}

TEST(group_rules_outgoing_admin) {
    // alice puts ben out, so what waited of ben's is ignored. Neither another admin's add of ben
    // nor an add of alice's that is refused is the owner's last word.
    auto state = groupOf(3);
    state.held = {1};
    const std::vector<Statement> statements{
        said(Cmd::Add, "ben", "d", 10, 1), said(Cmd::Remove, "alice", "ben", 20, 2),
        said(Cmd::Add, "carol", "ben", 30, 3), said(Cmd::Add, "alice", "ben", 40, 4)};
    Answers answers;
    answers.refuse = {4};
    const auto outcome = listAfter(state, kP, statements, answers);
    CHECK(outcome.fates ==
          (std::vector<Fate>{Fate::Ignored, Fate::Counts, Fate::Counts, Fate::Refused}));
    CHECK(!outcome.list.members.count("ben"));
    CHECK(outcome.list.admins == std::vector<std::string>{"carol"});
}

TEST(group_rules_in_or_out) {
    // A leave between two admissions is not later than every one.
    const auto back =
        eitherWay(groupOf(3), {said(Cmd::Add, "ben", "x", 10, 1), said(Cmd::Leave, "x", "x", 20, 2),
                               said(Cmd::Add, "carol", "x", 30, 3)});
    CHECK(back.list.members.count("x"));

    // A ban that is done keeps an older add without effect, also when the ban is no longer listed.
    auto state = groupOf(3);
    state.applied = {5};
    CHECK(
        !eitherWay(state, {said(Cmd::Ban, "carol", "x", 20, 5), said(Cmd::Add, "ben", "x", 10, 6)})
             .list.members.count("x"));
    // Every removal that is done counts for this, the latest one too.
    state.applied = {7, 8};
    CHECK(!eitherWay(state,
                     {said(Cmd::Remove, "carol", "x", 10, 7), said(Cmd::Add, "ben", "x", 20, 9),
                      said(Cmd::Remove, "carol", "x", 30, 8)})
               .list.members.count("x"));
    // A removal that only counts does not: ben's add still says who let x in.
    const auto in = eitherWay(groupOf(3), {said(Cmd::Add, "ben", "x", 10, 1),
                                           said(Cmd::Remove, "carol", "x", 20, 2),
                                           said(Cmd::Add, "carol", "x", 30, 3)});
    CHECK_EQ(in.list.members.at("x").by, std::string("ben"));

    // An add that a done removal keeps without effect gives neither the day nor who let in.
    state.applied = {10};
    const auto again = eitherWay(state, {said(Cmd::Add, "ben", "x", 10, 1),
                                         said(Cmd::Remove, "alice", "x", 20, 10),
                                         said(Cmd::Add, "carol", "x", 2 * kDay, 3)});
    CHECK_EQ(again.list.members.at("x").by, std::string("carol"));
    CHECK_EQ(again.list.members.at("x").day, int((kP + 2 * kDay) / kDay));
}

TEST(group_rules_bans) {
    // An unban that is done lifts nothing: the ban that the state lists is a later one.
    auto state = groupOf(3);
    state.banned->emplace("x", "alice");
    state.applied = {1};
    const auto kept = eitherWay(
        state, {said(Cmd::Unban, "alice", "x", 10, 1), said(Cmd::Add, "ben", "x", 20, 2)});
    CHECK(kept.list.banned->count("x") && !kept.list.members.count("x"));

    // The owner's ban is one that counts: one that is done, and lifted since, makes no ban of an
    // admin the owner's.
    state.banned->clear();
    const auto admins =
        eitherWay(state, {said(Cmd::Ban, "alice", "x", 10, 1), said(Cmd::Ban, "ben", "x", 20, 2)});
    CHECK_EQ(admins.list.banned->at("x"), std::string("ben"));
}

TEST(group_rules_closed_box) {
    // A follower does not know the bans. A ban shows when the person is no member, so one of a
    // member counts, also when its time is not after P. The list then has the bans that are known.
    auto state = groupOf(5, Kind::Public);
    state.banned.reset();
    const auto outcome = listAfter(
        state, kP, {said(Cmd::Ban, "ben", "m1", -10, 1), said(Cmd::Ban, "ben", "x", -10, 2)});
    CHECK(outcome.fates == (std::vector<Fate>{Fate::Counts, Fate::Done}));
    CHECK(!outcome.list.members.count("m1"));
    CHECK(outcome.list.banned &&
          *outcome.list.banned == (std::map<std::string, std::string>{{"m1", "ben"}}));
    // A ban counts, so there is a list of the known bans, empty when its author has lifted it.
    const auto none = listAfter(
        state, kP, {said(Cmd::Ban, "ben", "x", 10, 1), said(Cmd::Unban, "ben", "x", 20, 2)});
    CHECK(none.list.banned && none.list.banned->empty());
}

TEST(group_rules_leave_heard) {
    // A leave of somebody whom only a stranger added means nothing. An add of an admin or of the
    // owner is enough for it to count.
    const auto fates =
        listAfter(groupOf(3), kP,
                  {said(Cmd::Add, "x", "y", 10, 1), said(Cmd::Leave, "y", "y", 20, 2),
                   said(Cmd::Add, "ben", "z", 10, 3), said(Cmd::Leave, "z", "z", 20, 4),
                   said(Cmd::Add, "alice", "w", 10, 5), said(Cmd::Leave, "w", "w", 20, 6)})
            .fates;
    CHECK(fates == (std::vector<Fate>{Fate::Ignored, Fate::Ignored, Fate::Counts, Fate::Counts,
                                      Fate::Counts, Fate::Counts}));
}

TEST(group_rules_next_ages) {
    // 28 days, and "not after now": with the milliseconds cut off. draft = state, so an add of
    // somebody new is not shown.
    const auto state = groupOf(3);
    std::vector<Statement> adds{said(Cmd::Add, "ben", "x", 0, 1), said(Cmd::Add, "ben", "y", -1, 2),
                                said(Cmd::Add, "ben", "z", 0, 3)};
    adds[1].time += 999; // still the second before the first
    adds[2].time += 999; // the same second as the first
    const std::vector<Fate> counts(3, Fate::Counts);
    CHECK(nextState(state, state, adds, counts, kP + 28 * kDay).applied ==
          (std::vector<Tag>{1, 3}));
    // What the new list shows is not listed up to now, and listed when its time is after now.
    std::vector<Statement> shown{said(Cmd::Add, "ben", "carol", 0, 1),
                                 said(Cmd::Add, "ben", "carol", 0, 2),
                                 said(Cmd::Add, "ben", "carol", 1, 3)};
    shown[1].time += 999;
    CHECK(nextState(state, state, shown, counts, kP).applied == std::vector<Tag>{3});

    // An order of 28 days ago is listed, an older one is not. That one is still known, so its tag
    // does not stay from the old state. A tag that nobody knows stays once.
    auto old = state;
    old.applied = {7, 7, 8};
    const std::vector<OrderMade> orders{{kP * 1000 + 999, 1}, {kP * 1000 - 1, 8}};
    CHECK(nextState(old, old, {}, {}, kP + 28 * kDay, orders).applied == (std::vector<Tag>{7, 1}));
}

TEST(group_rules_next_held_per_author) {
    // `held` has 100 for each author.
    auto state = groupOf(3);
    state.limits.add = 0;
    std::vector<Statement> adds;
    for (int i = 0; i < 120; ++i)
        adds.push_back(
            said(Cmd::Add, i % 2 ? "ben" : "carol", "p" + std::to_string(i), i, Tag(i + 1)));
    const auto outcome = listAfter(state, kP, adds);
    const auto next = nextState(state, outcome.list, adds, outcome.fates, kP + 200);
    CHECK_EQ(next.held.size(), size_t(120));
    CHECK(next.applied.empty() && next.due);
}

TEST(group_rules_next_due) {
    // The order of the admins and the keys say nothing. A day or who let in does.
    const auto state = groupOf(5);
    auto draft = state;
    std::swap(draft.admins.at(0), draft.admins.at(1));
    draft.members.at("m1").key = Bytes{1};
    CHECK(!nextState(state, draft, {}, {}, kP).due);
    draft = state;
    draft.members.at("m1").day = 101;
    CHECK(nextState(state, draft, {}, {}, kP).due);
    draft = state;
    draft.members.at("m1").by = "ben";
    CHECK(nextState(state, draft, {}, {}, kP).due);

    // Whether a new member takes a new number is for the history of the new list to say.
    auto from = state;
    draft = state;
    draft.members["x"] = {101, "alice", {}};
    from.history = true;
    draft.history = false;
    CHECK(nextState(from, draft, {}, {}, kP).moves);
    from.history = false;
    draft.history = true;
    CHECK(!nextState(from, draft, {}, {}, kP).moves);

    // What `held` has already is no reason for a new state.
    auto holding = state;
    holding.held = {1};
    const std::vector<Statement> adds{said(Cmd::Add, "ben", "x", 10, 1)};
    const auto outcome = listAfter(holding, kP, adds);
    const auto next = nextState(holding, outcome.list, adds, outcome.fates, kP + 20);
    CHECK(next.held == std::vector<Tag>{1} && !next.due);
}
