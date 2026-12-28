// Who is a member of a group, and what its next state lists (docs/groups.md, "The list" and "The
// next state"). All programs that can open the box and have the same state, the same P and the same
// statements have to come to the same list, so the order in which statements are given plays no
// part. Statements come from anybody who holds the key of an admin or of a member, so nothing here
// trusts what one says.
#pragma once
#include <bmc/bytes.h>
#include <bmc/group_message.h>
#include <bmc/group_state.h>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace bmc::group {
// A statement is forgotten when both its time and its arrival are longer than this before the P of
// the newest listed state. The list passes it over from 28 days after its time on (docs/groups.md,
// "The list"), but it keeps its place in the limits of the day on which it arrived, and the owner
// can still undo it. The 7 days over 28 are a margin. An undo counts on this as well: an add or an
// unban older than this has no say in it, and whoever went longer ago does not come back by a
// removal that is taken back, for the word because of which they went is forgotten.
constexpr int64_t kKept = 35 * 86400; // in seconds
// What an owner, an admin or somebody who leaves says about the list.
struct Statement {
    Cmd act = Cmd::Add; // Add, Remove, Ban, Unban or Leave
    std::string author;
    std::string address; // whom it is about: for a Leave the author
    Tag tag = 0;
    int64_t time = 0;    // milliseconds, as the author wrote it
    int64_t arrived = 0; // seconds
    Bytes key;           // Add: the person's public encryption key, for the wraps
};
// The tag of a statement or an order: the first 8 bytes of SHA-256(author || id).
Tag tagOf(std::string_view author, ByteView id);
// nullopt for a message that is no statement about the list.
std::optional<Statement> statementOf(const Message &message, std::string_view author,
                                     int64_t arrived);
// Whether `a` is the later of two statements (docs/groups.md, "The list"). Copies are neither.
bool later(const Statement &a, const Statement &b);
// Whether a list has what a statement asks for (docs/groups.md, "The list").
bool shows(const List &list, const Statement &statement);

// A `hide` or an `unhide` about one message.
struct Hiding {
    bool hides = false; // else an `unhide`
    std::string author;
    int64_t time = 0; // milliseconds
    Tag tag = 0;
};
// Who has folded a message of `author` for everybody, by all that was said about it; empty: it
// shows. `owner`: that of the list.
std::string hiddenBy(const std::vector<Hiding> &said, std::string_view author,
                     std::string_view owner);

enum class Fate { Ignored, Done, Refused, Waits, Counts };
// The owner's answers to what waits. Only the coordinator's program has them.
struct Answers {
    // Each tag with the second in which the owner allowed it: allowed is what had arrived by then.
    // An admin can use one id for many, and what comes later needs an answer of its own.
    std::map<Tag, int64_t> allow;
    std::set<Tag> refuse;
};
struct Outcome {
    List list;               // `applied` and `held` are those of the state
    std::vector<Fate> fates; // one for each statement, in the order they came in
};
// The list of a state with the statements that count. `statements`: every one that judge() of
// group_chan.h takes, at the coordinator also from what was sent to it, whatever an earlier state
// made of them. `published` is P of docs/groups.md, in seconds, and can be long ago. Those whose
// time is more than 28 days before it are ignored, but they keep their places in the limits of the
// day on which they arrived, so the ones that are still known belong here too. Every copy of a
// statement may be given: copies (the same author, tag, time, act and address) are one statement,
// which arrived when the first of them did, and they share its fate.
Outcome listAfter(const List &state, int64_t published, const std::vector<Statement> &statements,
                  const Answers &answers = {});

// An order of the owner that the coordinator has carried out or refused.
struct OrderMade {
    int64_t time = 0; // milliseconds
    Tag tag = 0;
};
struct Next {
    std::vector<Tag> applied, held;
    bool moves = false; // the chan takes a new number
    bool due = false;   // there is a reason for a new state
    bool full = false;  // more than 2000 for `applied`: the first gave way
    // Whom an `add` has let in who is out again before any state had them. They may have the key.
    std::set<std::string> outAgain;
};
// What the next state lists. `draft`: its list, which is that of listAfter() with what the owner
// has changed. `statements`: those of listAfter(), and for somebody whom `draft` makes an admin
// also what judge() has dropped of theirs. `fates`: one for each statement, in their order: what
// listAfter() gave, and Ignored for what was dropped. `now`: the P of the next state, in seconds.
// Throws Error(Argument) for another number of fates.
//
// Tags of the old state that belong to nothing given here stay. A tag does not say how old it is:
// what the caller knows to have stood there for 28 days it takes out of `state` first.
//
// `moves` and `due` follow from the lists, the tags, the kind, the draft's `history` and the `add`s
// alone. The owner's other reasons, such as a new title or a request for a new number, are the
// caller's.
Next nextState(const List &state, const List &draft, const std::vector<Statement> &statements,
               const std::vector<Fate> &fates, int64_t now,
               const std::vector<OrderMade> &orders = {});
} // namespace bmc::group
