# Groups: what goes out, and the coordinator (implementation plan)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A program sends what its user says to a group, and the owner's program runs the group: it makes the first state, takes in what the admins say, changes the chan when somebody goes, carries out the owner's orders and says the state again every 14 days. Nobody can be invited yet, and no window shows any of it.

**Architecture:** Everything that is to go out is a row of an outbox in the mailbox, so a program can be stopped at any moment. `Groups::tick` stands between the scan and `Delivery::tick`: it looks at the rows of a group when something has changed or a noted time has come, makes the objects and gives them to `Delivery` as jobs of the kind `group`. `Delivery` asks once more before it hands one to the node. What the next state says, and when it is due, is worked out by a pure function (`group_next`) from the book of the group and the orders of the owner.

**Tech Stack:** C++20 without Qt (`bmclient/`), SQLCipher, the groups code of step 3 and of the first part of step 4 (`bmc::group`, `bmc::Groups`), the harness `bmc/test.h`, CTest.

**Spec:** `docs/groups.md` is the exact format and the rules. `docs/superpowers/specs/2026-12-18-group-chats-design.md` says why (sections 6 to 10, 12, 14 and 16). This is the second of three plans for step 4 of its section 17. The first was about what comes in ([2026-12-24-groups-reading.md](2026-12-24-groups-reading.md)), the third is about getting in, restoring and the messages between people.

## Global Constraints

- **`docs/groups.md` decides**, and after it the design. If a task and one of them disagree, or both leave something open that changes what is sent, stored or shown, stop and report it. No task changes these documents, `tests/group_vectors.py` or the vectors.
- No Qt, nothing in `src/` or `bmbot/`, no new thread.
- **Nothing goes out unless `Client::step` is told that the program has caught up with the network.** The one exception is a `leave` to the coordinator. The new parameter is `false` by default, so the app and the bots send nothing of a group before step 5.
- **Nothing of the private time goes into a public chan.**
- Nothing is published for a message to a group or to its coordinator, an acknowledgment least of all, and no message of a group asks for one.
- **Nothing that comes from the network makes this code throw.** Errors of the mailbox or the node's store throw as they do today and roll the batch back. An object or a state that cannot be made is tried again an hour later and stops nothing else.
- A mailbox without a group behaves as before: the same rows, the same jobs, no measurable work per step. An idle step with groups reads no row of them.
- The core throws `Error(Code::..., "...")` for its caller's mistakes. No `require(..., "...")` and no `runtime_error("...")` in new code: that text would go into the translation catalogue (`python3 scripts/update-error-catalog.py --check` stays silent). Why something waits or was not sent is an enum, never a text.
- Private keys and content keys live in `Secret`, or are wiped before the memory goes back.
- Times: `sent` and `time` of a message are milliseconds, every other time is in seconds. The day is a UTC day.
- Text in the tests that is not ASCII is written as bytes. No committed test asks for the time of day. Lines changed or added are formatted with the repository's `.clang-format`. Comments say why, in short plain English sentences. No em dashes.
- Work on `feature/groups-sending`. Stage named paths only. Nothing is pushed or merged.

A Qt-free build is enough for all tasks: `build-core` in the worktree is one. "Run the tests of X" means `cmake --build build-core --target bmclient_tests && build-core/tests/bmclient/bmclient_tests --filter X`. The last step of every task runs all tests of the core.

## Review Focus

1. The program is stopped at any moment, between any two writes. What the user has said arrives once: nothing is lost, and nothing comes twice. (Tasks 2, 4 and 6)
2. The chan, the kind, the list or a limit changes while something waits or is worked on. Nothing goes into a chan that the group has left, and nothing of the private time into a public one. (Tasks 2, 3, 4 and 7)
3. Two computers of the owner at once: all orders and statements come in, and the making of states ends when nothing is new. (Tasks 5, 6 and 8)
4. The computer was off for days or weeks with things in the outbox. (Tasks 2, 4 and 6)
5. The clock of this computer or of another one is wrong by minutes, was wrong by a year, or steps back. (Tasks 3, 4, 6 and 9)

## What is there already

- `Groups` (`bmc/groups.h`) keeps for each group its book, its list (`Settled`) and the keys of its chans, all made from rows of the mailbox. `Groups::Reading` works in what the scan brings, inside the scan's one commit. An own message comes back through the node's store like anybody's.
- `settle(book, answers)`, `placeOf`, `judge`, `nextState`, `writeState`, `writeMessage`, `privateChan`, `publicChan`, `lifeOf`, `currentOf`, `newestOf`, `leftAt`, `wentOutAt`.
- `Delivery::processJobs` mines the job with the least work first and writes a finished object into `publish/<id>.object`. The node writes `receipts/<id>.json` before it removes that file. `offered` and `rejected` end the job, and so does its expiry. The work for a job whose row is gone stops by itself.
- `DecodedEnvelope::id` is the SHA-256 of the signed bytes. The nonce is not in it, nor anything random: the same text, sender, chan and expiry always give the same id, and another expiry another one.
- `tests/bmclient/group_world.h`: people by name, `HandmadeGroup` (a group whose coordinator is the test), `Reader` (a program with its vault, mailbox and node's store).

## The outbox

This holds for all tasks. `GroupOut` (Task 1) is a row: a chat, a post, a `hide` or an `unhide`, a statement, an order of the owner, or a state.

**A look.** `Groups::tick` looks at a group when something about it has changed (its book or list, a row, an own message that has come back, whether it is caught up, whether the vault has its identity), when the earliest time that the last look has noted has come, or when the clock is behind the last look. Otherwise it reads nothing of the group. *Caught up* means for a group: `tick` was told so, and no pass is open (`Group::catchingUp`). A look goes through the rows by their numbers, so what was said first goes first. A tick makes ten objects at most; the rest comes in the next one.

**Where it goes.** To the group's chan, but a `leave` in a public group to the coordinator. If it was written while the group was private (`GroupOut::kind`) and the group is public now, a statement that is no `leave` goes into the chan that the group had while it was private last, until 7 days after it left that chan. Everything else of the private time goes nowhere then.

**A chat, a post, a `hide` or an `unhide`:** the first line that fits.

1. It has failed: nothing, but one that is `Lost` goes when the mailbox knows its message after all.
2. It is out. When the mailbox knows its message (`GroupStore::known`), the row goes. An hour after it went out, and caught up, it has failed: `Lost`, and its job goes with its files. Until then nothing.
3. Not caught up: it waits for `Network`, but one whose `next` is ahead goes on waiting for that. An object that is worked on goes on being worked on.
4. The group is closed: failed, `Closed`. The newest state is not listed, the writer is not on the list (for a `hide` or an `unhide`: neither the owner nor an admin on it), or their identity is not in the vault: `Gone`. It goes nowhere: `Public`.
5. It works, its job is there, its object goes where it would go now and was made less than a day ago: nothing. Otherwise the job goes, and the next lines count. A chat or a post keeps its object only while its `sent` is not before that of one of the same command ahead of it, while none of the same command ahead of it waits for `Room` or for the next tick, and while it has room (line 7, with the `sent` that it has).
6. It waits for `Later` and its `next` is ahead: nothing.
7. A chat or a post: `judge()` says what the others would do with it now, and a second time what one would do whose clock is ten minutes slow, for whom it arrives ten minutes ago: in the first ten minutes of an hour or a day (UTC) such a reader takes it for the one before, together with all that the writer has said since. More bytes than the limit: failed, `Long`. A full hour or day, for either of the two: it waits for `Room` until ten minutes after its end, and every look asks again. What the writer has out and has not come back yet, and what is in work ahead of it, counts with what `GroupStore::taken` says.
8. Its object is made. A chat or a post gets this moment as its `sent`, and not the one when it was written: so the others see it where they look, and it has its whole life ahead. The expiry is `sent` in seconds and the life of the command; that of a `hide` or an `unhide` is now and 28 days.

**A statement:** the first line that fits. *Handed over* means: `out` or `earlier` is set, or the statement has come back from the chan. `earlier` says that an object before the last one was handed over too, and a refusal of the last one does not change that.

1. It has failed: nothing.
2. Not caught up: it waits for `Network` as above, but a `leave` to the coordinator goes on.
3. Its time is more than 28 days before the P of the newest state (`newestOf(book).last`): if it was never handed over, it has failed: `Old`. Else the row goes.
4. A state has it: its fate is `Done` or `Refused`, it waits and its tag is in `held` of the state, or it is a `leave`, its fate is `Ignored` and its author is no member.
   - It was handed over: the row is `Done`, and its job goes, but an object that the node has not taken yet still goes out. This can change again: when another state comes without it, the next lines count. They count too for one that is `Done` while an earlier statement about the same person counts or waits: without the later one the earlier would have its way, here and with everybody else.
   - It was never handed over: one that is refused has failed, `Gone`. Any other goes out once all the same, so the next lines count, because nobody else has heard it. The state that has it can lose against one that the owner's other computer made at the same moment. Where line 5 would let it fail, the row just goes: what it asks for is there.
5. The group is closed (`Closed`), the newest state is not listed (a `leave` that goes to the coordinator needs none), its fate is `Ignored` (but for a `leave`) or its author's identity is not in the vault (`Gone`), or it goes nowhere (`Public`): if it was never handed over, it has failed. Else its job goes and it stays out: others have it.
6. Caught up, its time lies 3 hours ahead or more, and the clock is not itself 3 hours behind the P of the newest state: it was written with a wrong clock, and nobody has taken it. It is said anew, with a new id and the time of now, but earlier than what the rows behind it say about the same person: what was said last stays the last word. What has come back of it goes, and the lines about that person that lie so far ahead move to now.
7. An object of it was handed over less than 14 days ago and went where it would go now: it is out. Nothing is done.
8. Lines 5, 6 and 8 from above. Its id and its time stay whatever happens, and the expiry is now and 28 days. So it is one statement, however often it goes out.

**An order** goes nowhere: Task 6 says how the owner's program carries it out, and also what becomes of a **state**.

**The job** has the kind `group`, no owner, and the number of the row as its `address`. While the row works, the job is the row's: one goes with the other. `Delivery` asks `mayGo()` each time before it writes the file for the node, calls `handedOver()`, which commits that the row is out, and only then writes it. From then on the job is `Delivery`'s and ends with its receipt, whether the row is there or not. If the program stops between the two writes, the file is not there and the job is still `ready`, so `mayGo()` is asked again. A look that finds a row out whose job is still `ready`, with neither its file nor a receipt, takes it for one that works: the node never had this object, and `out` is 0 again. `mayGo()` is true while the group is caught up and the object goes where the row would go now; for a `leave` to the coordinator always.

**Times.** The `sent` of a chat and the `time` of a statement are this moment, but later than every one that this run of the program has given, and for a statement (a `hide`, an `unhide`) later than the times of all known ones about the same person (the same message), those in the outbox too. Otherwise the clock of another computer that is some minutes ahead would make an `add` after a `remove` do nothing. A chat or a post whose id would be that of a known message or of another row gets the next millisecond: the same words twice are two messages. What lies 3 hours ahead of the clock or more does not count for this, as after a wrong clock: nobody would take such a statement. In the same way a `next` more than a day ahead has come, and an `out` more than 3 hours ahead is long ago. A `hide` or an `unhide` whose time lies 3 hours ahead or more is said anew in the same way before its object is made, with the rows behind it that name the same message.

---

### Task 1: What the rest stands on

Rows and small helpers. Nothing uses them yet.

**Files:**
- Modify: `bmclient/include/bmc/pow.h`, `bmclient/src/pow.cpp`, `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store.cpp`, `bmclient/src/group_store_chat.cpp`, `bmclient/include/bmc/group_keys.h`, `bmclient/src/group_keys.cpp`, `bmclient/include/bmc/group_rules.h`, `bmclient/src/group_rules.cpp`, `bmclient/include/bmc/group_state.h`, `bmclient/src/group_state.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/CMakeLists.txt`
- Create: `bmclient/src/group_store_out.cpp`
- Test: `tests/bmclient/pow_test.cpp`, `tests/bmclient/group_store_test.cpp`, `tests/bmclient/group_keys_test.cpp`

**Interfaces, all of it produced here:**

```cpp
// pow.h, in ProofOfWork
// While on, start() has its answer at once and without a thread, and valid() takes any nonce. The
// expiry is checked as always. For tests with many programs or many days.
static void easyForTesting(bool on);

// group_keys.h
// The 65 bytes that Wire wants of a public key of 33. Throws Error(Argument) for what is none.
Bytes uncompressed(ByteView key);

// group_state.h: they move here from group_state.cpp
constexpr size_t kMaxAdmins = 10;
constexpr size_t kMaxAbout = 500; // code points

// group_rules.h: it is there already, inside group_rules.cpp
// Whether a list has what a statement asks for (docs/groups.md, "The list").
bool shows(const List &list, const Statement &statement);
```

```cpp
// group_store.h
// Something that this program has to send to a group: what its user says, or a state that it has
// made as the coordinator.
struct GroupOut {
    enum class State {
        Waits, // for what `why` says, or for its turn
        Works, // its object is made and has a job
        Out,   // its object was handed to the node
        Done,  // a state has it, so nothing is to be sent
        Failed // it is not sent, for what `why` says, unless the user sends it again
    };
    enum class Why {
        None,
        // It waits:
        Network, // the program has not caught up with the network
        Room,    // the writer has reached a limit: until `next`
        Later,   // the node did not take it, or it could not be made: until `next`
        // It has failed:
        Public, // it was written while the group was private
        Gone,   // its writer may not say it any more
        Closed, // the group is closed
        Long,   // longer than the group allows now
        Old,    // a statement that found no way out for 28 days
        Lost,   // the node had it, and it never came back
        Crowd,  // an order: the group has more members than a private one holds
        Exists  // a new group: there is one with this title
    };
    int64_t row = 0;
    std::string group;
    std::optional<group::Cmd> cmd;   // nullopt: a state
    std::optional<group::Kind> kind; // of the group when it was written; nullopt: it had no state yet
    std::string person;              // whom an add, a remove, a ban or an unban is about
    std::string body;                // what writeMessage() gives, or the body of the state
    int64_t time = 0; // milliseconds: when it was written; of an order the P of the state with it
    State state = State::Waits;
    Why why = Why::None;
    int64_t next = 0; // seconds: nothing is made of it before
    // The object that is worked on or has gone out:
    std::string chan;    // where it goes; empty: to the coordinator, and a state to everybody
    Bytes message;       // DecodedEnvelope::id; of a state the SHA-256 of its body
    Bytes base;          // of a state: the SHA-256 of the body of the newest state when it was made
    int64_t expires = 0; // seconds
    std::string job;     // the id of its job; empty: none
    // When an object of it was last handed to the node (0: never), and where that went:
    int64_t out = 0;
    std::string outTo;
};
// in GroupStore:
int64_t addOut(const GroupOut &out); // gives its row
// By row. `body` is empty in those of a chat, a post and a state: these can be long.
std::vector<GroupOut> outs(const std::string &group) const;
std::optional<GroupOut> outAt(int64_t row) const; // with its body
// Everything but its row, its group and its command. The body stays when `body` is empty.
void setOut(const GroupOut &out);
void removeOut(int64_t row);
bool hasJob(const std::string &id) const; // whether network_jobs has it
// Since when each tag has stood in `applied` or `held` of the group's states. noteTags() adds the
// ones that are new with `when`, and forgets those that are not among `tags`.
void noteTags(const std::string &group, const std::vector<group::Tag> &tags, int64_t when);
std::set<group::Tag> tagsSince(const std::string &group, int64_t before) const; // noted then or earlier
// Everybody with a row, as they stood in the newest state that had them, and with the key that is
// known of them. Who was in no state yet has only the key.
std::map<std::string, group::Member> people(const std::string &group) const;
```

`addState()` takes the members as `const std::map<std::string, group::Member> &` in place of their addresses. `group_people` gets the columns `day` and `by`. They follow the newest state that has the person, and a key that the state brings is kept too. A state without a key takes none away. No released program has these tables, so they are changed where they are made, without a migration.

`trimHides()` counts the rows first and does nothing while there are not more than `most`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(pow_easy)                 // an object of 28 days and 200,000 bytes: start() is done at once and take()
                               // gives the object as it was; valid() takes it, but not when it has run
                               // out or lives longer than 28 days and 3 hours; off again: refused
TEST(group_keys_uncompressed)  // compressed(uncompressed(k)) == k for 100 keys; 33 bytes that are no
                               // point, and 32 bytes: Error(Argument)
TEST(group_store_outbox)       // two groups with rows of every state, reason and command: all columns come
                               // back, by row; outs() without the long bodies, outAt() with them; setOut()
                               // changes one and keeps its body; removeOut(); a body of 261,000 bytes; hasJob()
TEST(group_store_tags)         // noted at 100: {1, 2}; at 200: {2, 3}; tagsSince(150) is {2}, (200) {2, 3}
TEST(group_store_people)       // a private state brings day, by and key; a later public one another day
                               // and no key, and the key stays; an older state that comes late changes
                               // nothing; setKey() of a stranger: day 0, nobody, the key
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run all tests of the core.** Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): an outbox for groups, and what its rows stand on`

### Task 2: A chat and a post go out

**Files:**
- Create: `bmclient/src/groups_sending.h` (inside the core only), `bmclient/src/groups_sending.cpp`, `tests/bmclient/groups_sending_test.cpp`
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/src/groups.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/include/bmc/delivery.h`, `bmclient/src/delivery.cpp`, `bmclient/include/bmc/client.h`, `bmclient/src/client.cpp`, `tests/bmclient/group_world.h`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1, and "The outbox" above.
- Produces, in `Groups`:

```cpp
// Takes what the user says to a group and gives its row. It goes out when it can. The message has
// its command and what belongs to it; the group, the id and the time are filled in here. Throws
// Error(State) for what cannot be said in the group as it is now, and Error(Argument) for what no
// program would take.
int64_t send(Mailbox &mailbox, const Vault &vault, const std::string &group, group::Message message,
             int64_t nowMs);
// What is to go out, by row, with the bodies. What has come back is in the chat and not here.
std::vector<GroupOut> outgoing(Mailbox &mailbox, const std::string &group) const;
// One turn of what goes out. `caughtUp`: with the network, and the node's store is read to the end.
void tick(Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now, bool caughtUp);

// For Delivery, about a job of the kind "group":
bool mayGo(Mailbox &mailbox, const NetworkJob &job); // the last look before the node gets it
void handedOver(Mailbox &mailbox, const NetworkJob &job, int64_t now);
```

- Produces: `Delivery::tick(Mailbox &, const Vault &, bool online, int64_t now, Groups *groups = nullptr)` and `Client::step(int64_t now, bool online, bool caughtUp = false)`, which calls the scan, `groups.tick` and `delivery.tick` in this order. Without `groups` no job of the kind `group` is handed over.
- Produces, in `group_world.h`: `EasyWork` (a guard for `easyForTesting`); `int pass(std::initializer_list<Reader *> all, int64_t now)`, which puts every object that lies in the folder `publish` of one into the stores of all with `now` as its arrival and writes the receipt `offered` (it has to pass `ProofOfWork::valid`), and gives their number; `void goOn(std::initializer_list<Reader *> all, int64_t now)`: `step(now, true, true)` of each and `pass`, until nothing moves any more; `std::string outbox(Reader &reader, const std::string &group)`: the rows as `chat waits network; post works; remove failed gone; state out`.

`send()` takes a chat or a post in this task and throws `Error(Argument)` for any other command (the test asks with a `request`, which no task of this plan sends). It throws `Error(State)` when the group is not open here, has no state, is closed, when its newest state is not listed, and when `me` is empty or not on the list. It throws `Error(Argument)` for what `writeMessage` refuses, for more bytes than the limit of the group, and for a text that does not fit into an object (`letterTextBytes("", body) > kMaxLetterText`, as for a letter).

All lines of "The outbox" for a chat and a post are written in this task but line 7, which is the next one's, as are the tests for what fails.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_send_chat)       // ben is a member: his chat waits for the network and there is no job; told
                             // that he has caught up it works, then it is out; dave reads it, and so does
                             // ben, not as unread, and ben's row is gone. The object has no acknowledgment
TEST(groups_send_post)       // subject and body; it lives 28 days, the chat 7
TEST(groups_send_sent)       // written at 10:00:00.250, sent at 11:00:00: `sent` is 11:00:00.000; three
                             // written before the network came keep their order at everybody
TEST(groups_send_public)     // a public group: a member's post is read by somebody who only follows
TEST(groups_send_not_yet)    // the object is ready and is not handed over: not caught up; a pass is open;
                             // the store has an object that was not read; the scan was never told (step()
                             // with its default); the delivery has no Groups. Then it goes out
TEST(groups_send_other_chan) // the post is ready when the next number comes: one object goes out, dave
                             // opens it with the new key, and nothing goes into the former chan
TEST(groups_send_stopped)    // the program is stopped and started again after every single step from the
                             // writing to the receipt, and after handedOver() with no file written: dave gets
                             // the message once. The same with another chan after the start: once, in that one,
                             // or it is `Lost` and nobody has it
TEST(groups_send_old_work)   // the computer sleeps two days with the object ready: it is made anew with the
                             // `sent` of now; a chat that was written three weeks ago goes out too
TEST(groups_send_refused)    // every case of the text above; a post of 200,000 quotation marks: Argument
TEST(groups_send_idle)       // a chat that the test writes into the outbox past `Groups` is not noticed by ten
                             // steps in which nothing changes, and goes out with the next send(): so an idle
                             // step reads no row
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.** `groups_sending.h` declares the class that does one tick; Tasks 3, 4, 6 and 7 add to it. Whatever a tick writes for the groups is one commit, opened only when there is something to look at. An exception while an object is made concerns its row alone (`Later`, an hour); one of the mailbox rolls back and drops memory (`forget()`), as `Reading` does.
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): chats and posts go out to a group`

### Task 3: What keeps a message back

**Files:**
- Modify: `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `bmclient/include/bmc/groups.h`, `bmclient/src/groups.cpp`, `bmclient/src/delivery.cpp`
- Test: `tests/bmclient/groups_sending_test.cpp`

**Interfaces:**
- Consumes: Task 2; `judge`, `placeOf`, `arrivalOf`, `GroupStore::taken`.
- Produces, in `Groups`:

```cpp
// Takes back what was not handed to the node yet, or removes what has failed. false: too late.
bool cancel(Mailbox &mailbox, const Vault &vault, int64_t row);
// Sends a chat or a post that has failed as if it were written now: in a new row, behind all
// others. Gives that row; 0: this one is no such message.
int64_t again(Mailbox &mailbox, const Vault &vault, int64_t row, int64_t nowMs);
// For Delivery: the node has refused the object. It is made anew after an hour.
void rejected(Mailbox &mailbox, const NetworkJob &job, int64_t now);
```

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_send_fails)      // ben is put out, the group is closed, the limit goes down to 100 bytes, his
                             // identity leaves the vault, while his chat waits and while it is ready: Gone,
                             // Closed, Long, Gone, and nothing goes out; again() when he is back sends it.
                             // The identity goes while nothing else happens in the group
TEST(groups_send_limits)     // 3 an hour: of 5 chats 3 go at 10:20 and 2 wait until 11:00 and go then; 4 a
                             // day: the fifth goes at 00:00 UTC; the first week; what ben wrote on his other
                             // computer counts; posts are counted apart; dave has all of them, folds nothing.
                             // With a limit of 0 send() throws State
TEST(groups_send_new_limit)  // the owner raises the limit while two wait: they go at once; the owner lowers it to
                             // 2 while three are ready: two go, and the third waits
TEST(groups_send_order)      // the first chat was made 25 hours ago, the second 15 hours ago, and only now the
                             // program is caught up: dave has them in their order, also when there is no room
                             // for the first one today, or when the tick has made its ten before it
TEST(groups_send_same_words) // the same words twice, with a restart and a clock that is behind in between: dave
                             // has both
TEST(groups_send_clock)      // the clock is a year ahead for one chat and then right again: the next chat has
                             // the time of now; the clock steps back by ten seconds between two chats: they
                             // keep their order. What waits for `Later` or `Room` since the year ahead, and what
                             // is out since then, does not wait until the clock is there again
TEST(groups_send_rejected)   // the receipt says `rejected`: nothing for an hour, then it goes out. While it waits
                             // it says `later`, also when the network goes
TEST(groups_send_lost)       // out, and it never comes: Lost after an hour, not while catching up; it comes after
                             // all: the row goes
TEST(groups_send_stopped)    // it is there: now the one with another chan after the start arrives once whatever
                             // the moment, also when the program was off for two hours in between
TEST(groups_send_cancel)     // while it waits and while it works: the row and the job go, the work stops and
                             // nothing goes out; out: false; a failed one goes
TEST(groups_send_was_private) // written while the group was private, and it is public now: Public, waiting or
                             // ready; again(): it goes into the public chan. The other way round it goes out
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): a message to a group waits for its turn, or says why it cannot go`

### Task 4: Statements, hides and leaving

**Files:**
- Modify: `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `bmclient/src/groups.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/include/bmc/groups.h`, `tests/bmclient/group_world.h`, `tests/bmclient/CMakeLists.txt`
- Test: `tests/bmclient/groups_saying_test.cpp` (new)

**Interfaces:**
- Consumes: Tasks 2 and 3, `shows`.
- Produces: `send()` takes `Add`, `Remove`, `Ban`, `Unban`, `Leave`, `Hide` and `Unhide`. `mayGo(mailbox, job, now)`: the 7 days for the former private chan need the time.

**At home it counts at once.** `Groups::resettle` adds the statements of the outbox to the book, but for those that have failed and those that the book has already (the same author and tag): it has arrived when it was written, its chan is where it goes, and its object ends 28 days after it was written. So the list and the lines about who came and went follow the user's word without waiting for the network. The lines are told wherever the list changes: in `send()`, in `cancel()` and in a look in which a row fails or goes, with the code that `Reading::tellChanges` has. `cancel()` gives false for a statement that was handed over once, also while it is worked on again. A `hide` and an `unhide` count when they have come back.

**What may be said.** `Error(State)` for a statement that would not do what it asks for: the list shows it already, or with the statement in the book (`settle`) the list does not show it, unless it waits for the owner. That covers who has no right, the owner's own `leave`, an `add` of somebody who is banned, into a full group, or against a `remove` that no state has yet. `Error(State)` also for what Task 2 names, for a `hide` or an `unhide` of who is neither the owner nor an admin on the list, and for a `hide` by an admin of what the owner wrote. `Error(Argument)`: what `writeMessage` refuses. The id is 8 random bytes.

The public keys of the coordinator, for a `leave` to it, are those of the sender in its newest broadcast (`GroupStore::stateObject`).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_say_at_once)     // ben, an admin, removes dave before the network is there: at ben's dave is off
                             // the list and one line says so. When it has gone round carol's list is the
                             // same, and ben has still one line
TEST(groups_say_refused)     // every case of the text above
TEST(groups_say_new_chan)    // ben's add of erin comes after the next number: it goes out again at once in
                             // the new chan, with its id and its time and a later end; a state that has
                             // erin comes: nothing more
TEST(groups_say_14_days)     // the state does not have it: again after 14 days, not after 13; the owner is
                             // silent for two months: still every 14 days; when a state comes whose P is 28
                             // days after it: never again, and the row is gone
TEST(groups_say_held)        // over ben's limit: again after 14 days, until its tag is in `held`
TEST(groups_say_dismissed)   // ben is dismissed while it waits: Gone, and at ben's dave is a member again;
                             // ben is an admin again: it still does not go out
TEST(groups_say_too_late)    // ben's computer was off for five weeks, the owner's was not: Old
TEST(groups_say_no_need)     // alice puts dave out in a state before ben's remove of him has gone out: it goes out
                             // once, is done, and does not go out again; alice, who has heard it, lets dave in
                             // again: he is in at ben's too. A remove of dave, whom alice has made an admin:
                             // Gone, and nothing is sent
TEST(groups_say_state_loses) // the node refuses the object of alice's add of erin, her own state with erin comes
                             // back, and then a newer one of her other computer without erin: the add goes out
                             // an hour later, and erin is in the next state
TEST(groups_say_cancel)      // ben takes his remove back while it waits and while it works: dave is in, and a
                             // second line says so; after it went out: false, also when it is worked on again,
                             // and when the node has refused the second object or never had it
TEST(groups_say_contrary)    // ben adds erin and then removes her, neither has gone out, and the state is said
                             // again: both go out and erin is in nowhere. The same for a remove and an add of
                             // dave, for ben's remove after an add of another admin that no state has, and for
                             // erin who leaves after such an add. While nobody makes a state both go out again
                             // after 14 days
TEST(groups_say_far_ahead)   // ben's clock is 11 hours ahead when he removes dave and hides a message, and it is
                             // right when the network is there: both count everywhere at once, and the line stands
                             // at now. What he said about the same with the right clock before that stays the last
                             // word, for a hide and an unhide too. A clock in 1970 changes nothing
TEST(groups_say_two_at_once) // add and remove of erin in one millisecond: everybody has the remove as the
                             // later one, whatever the tags are
TEST(groups_say_fast_clock)  // carol's clock is 5 minutes ahead; she removes dave and a state takes it in; ben
                             // adds dave a minute later: dave is in everywhere. The same for a hide and an
                             // unhide. A time that is a year ahead is no reason for another one
TEST(groups_say_another)     // another state wins that has not taken it in: a Done row goes out again
TEST(groups_say_hide)        // a hide and an unhide go out once; not again in a new chan nor after 14 days
TEST(groups_say_leave)       // private: into the chan, caught up only; public: to the coordinator, not caught
                             // up; again after 14 days while the state has him; done when a state has him not.
                             // His waiting chat: Gone. Erin, whom an add has let in and no state has yet,
                             // leaves: it goes out
TEST(groups_say_was_private) // ben's remove, written while the group was private, and it is public now: for 7
                             // days into the former private chan, then Public; what went out there before the
                             // switch does not go again
TEST(groups_say_stopped)     // as groups_send_stopped, for a remove: one statement, one line
TEST(groups_say_many)        // 60 statements: a tick makes ten objects and the next ones the rest, and in the end
                             // each has gone out once
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): what an admin says to a group, and what its author sends again`

### Task 5: The next state, and when it is due

A pure unit. Nothing is stored, nothing is sent and nothing asks for the clock.

**Files:**
- Create: `bmclient/include/bmc/group_next.h`, `bmclient/src/group_next.cpp`, `bmclient/src/group_undo.{h,cpp}`, `tests/bmclient/group_next_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Consumes: `Book`, `settle`, `nextState`, `Order`, `State`, `privateChan`, `signOwner`.
- Produces:

```cpp
// What the coordinator's program makes of all that it knows (docs/groups.md, "The next state"): what
// the next state says, and when it is to go out.
namespace bmc::group {
constexpr int64_t kStateAgain = 14 * 86400; // a state is said again this long after its last P

// An order of the owner, as their program keeps it.
struct Given {
    OrderMade made;    // once it is done, its time is the P of the state that carried it out
    Order order;
    bool done = false; // the newest state has carried it out
    int64_t given = 0; // when the owner gave it, in seconds
};
// The owner's answers in these orders, done or not. Of two about one statement the later order counts.
// An `allow` is for what had arrived when it was given.
Answers answersOf(const std::vector<Given> &orders);

// What the program knows beside the book.
struct Known {
    std::map<std::string, Member> people; // GroupStore::people()
    // What judge() has dropped of those whom an order makes admins: their statements but a leave.
    std::vector<Statement> dropped;
    std::set<Tag> old; // tags that have stood in the states for 28 days
};

struct Planned {
    List list; // with `applied` and `held`
    std::string name, about;
    bool requests = false, closed = false;
    bool moves = false;               // the chan takes a new number
    bool full = false;                // `applied` has no room for all that was said (Next::full)
    std::optional<int64_t> at;        // when it is to go out; nullopt: none is due
    std::vector<size_t> crowded;      // orders, by their place, that a private group has no room for
};
// `orders`: in the order in which they were given. `now`: the P of the next state.
Planned planNext(const State &current, const Book &book, const std::vector<Given> &orders,
                 const Known &known, int64_t now);
// The state itself, for writeState(): the next `rev`, the number, and the keys of the chan.
State stateFrom(const State &current, const Planned &planned, IdentityRef coordinator);
// What stands before the first state of a new group: `rev` 0, the number 1, the owner alone. And the
// book of a group that has nothing but this one, seen at `now`.
State newGroup(IdentityRef owner, IdentityRef coordinator, const std::string &title, Kind kind,
               int64_t created);
Book newBook(const State &first, const std::string &coordinator, int64_t now);
}
```

**The list.** First come the undos of all these orders, all at once, so that their order does not matter. Then `settle()` with `answersOf(orders)` gives the list. Then the other members of the orders that are not `done` change it, one order after the other: `admins` (all of them; who is no member is passed over), `name`, `about`, `requests`, `history`, `limits`, `close` and `changeKey` (the chan moves in a private group, nothing in a public one). `kind` comes behind all of them, and of several the last one counts. `takeOver` is for the next plan and changes nothing. After a closed state none is due.

- **`undo`** makes the list what it would be if the admin A had said nothing since the second *s*.
  - *Taken back* is every statement of A with a `time` not before *s*, but for a `leave` and for what is about somebody in `except`. A writes these times, so *s* is not simply the day that the owner has picked: the app works it out from what has arrived since (see the end of this plan). *Let in by an undone admin* is an entry of a list with such an A in `by` and a day not before that of *s*, but for `except`. An undo that is done goes only until its own time, or the day of that. What it has taken back stays without a say, also a statement that arrives only now.
  - What is taken back is left out of the `settle()`. Before it the undos that are not done change the state's list. They alone say who is looked at below; what is taken back and who was let in by an undone admin goes by all undos. An undo takes back and does nothing a second time: where another computer of the owner has undone more already, an older word of A bans nobody again and lets nobody in again. *What is left* about somebody are the statements about them in the book that are not taken back and that a `settle()` of the whole book finds `Done`, or `Ignored` if it is a `leave`, if its author is no admin any more (they were one when they said it) or if it is more than 28 days older than the last P by now (a state had it before that). What the owner has refused is not left, whatever its fate is now. Nor is a word, other than a `leave`, that was more than 28 days old already when it arrived. An honest one is that old only if it has waited for a connection first and has then come to a computer that had been off for weeks. Mostly such a word has never counted, and nobody has seen it. Without that, an admin with a changed program could plant such words long before an attack, and the undo of the attack would ban by them and let strangers in. Nor is an `add` or an `unban` whose time is more than 35 days before the last P: the later word that has taken its force may be forgotten by then.
    1. Members let in by an undone admin go. So does everybody who is on the list only because of an `add` that is taken back: the last `add`, `remove`, `ban` or `leave` of what is left about them is earlier than that `add`, and it is their own `leave` or a `remove` by the same admin. (A `remove` by somebody else has lost no force by that `add`. Whoever is in against one is in because the owner has refused it.) The admins of the new list stay (the last `admins` of these orders, else those of the state).
    2. The ban of everybody about whom an `unban` is taken back, and of everybody whom the state bans and about whom a `ban` is taken back, follows from the last `ban` or `unban` of what is left. After a `ban` they are banned, by the owner if one of the bans since the last `unban` is the owner's, else by the author of the earliest of these. After an `unban` they are not; that of an admin has no say after a ban by the owner. With neither, a ban by an undone admin goes and any other stays as it is. With *s* more than 28 days before now, a ban of A's goes too if no `ban` of A's about the person is left.
    3. Who is not on the list now, is not banned, and has just gone or has something about them taken back that is no `add` may come in. They have an *old entry* if a state had them (`Book::once`) and `known.people` does not say that an undone admin let them in. With an old entry, what arrived before the first P of the newest state that had them does not belong to what is left, because its maker knew it. But not when the last `add`, `remove`, `ban` or `leave` among it is one against them: then another computer of the owner may have made that state without having heard of it, and all of it belongs to what is left. The last `add`, `remove`, `ban` or `leave` of what is left decides. After a word against them they stay out. After an `add` they are in: with the old entry if no word against them is left, else with the day, the author and the key of the earliest `add` since the last word against them. With nothing left they are in with their old entry, if they have one and a `remove` or a `ban` about them is taken back that was said before the first P of a state without them, or at most 3 hours after it (for clocks that go wrong): who had left long before does not come back when the ban of a stranger is undone. Whoever went more than 35 days before the last P comes back only by an `add` that is left, so by one that was said since: the words because of which they went are forgotten, and A can have said since, with a time before that, that it was them.
    4. They come in the order of their addresses, while there is room.
  - For this `settle()` the tags of what is `Done` in the whole book, and of each `leave` that is `Ignored`, are in `applied`: nothing that a state has taken in counts a second time.
  - Known, and left as it is, because no state tells it: what had no effect when a state took it in (the last words of an admin whom the owner was putting out, a `ban` of somebody who was an admin then, an `add` of somebody who was banned then) counts in a later undo like any other word. So does a word that has waited for the owner's answer until it was 28 days old. A ban by A of which no `ban` is known goes with an undo that reaches back more than 28 days, also when it is older than *s*. Whoever was put out by words that are forgotten stays out, and whoever is in against such a word stays in. Whoever another admin has added too, between a `remove` by A and the `add` by A that is taken back, stays in as well. A statement is forgotten when both its time and its arrival are more than 35 days before the last P. The word because of which somebody went is older than the first state without them, by a minute or, if it had to wait for the owner, by days: for so long, 35 days later, a made-up `remove` still brings them back. Where a `leave` or a `ban` and the later `add` or `unban` have both come weeks late, because the computer was off, the older one keeps its say for longer: such a person can go, or be banned again. An honest `remove` that was more than 28 days old when it came to such a computer has no say, so an undo of somebody else there can bring the person back. And what has never come here at all is not known here: a `remove` or a `ban` by A with a made-up time can pass for the reason why somebody went whom a word had put out that only the owner's other computer has seen. What the owner has refused on one computer looks done on their other one, where only its tag in `applied` tells of it, so after an undo of somebody else there that person can be in, or out, by the refused word. And an undo itself is known only to the computer that it was given on: a word of the admin that comes late puts somebody out again at the other one, unless the admin is dismissed. The app shows beforehand who would come in and who would go.
  - The fates for `nextState()` are those of the whole book for what is `Done`, `Ignored` or taken back, but `Refused` for what is taken back and waits. For the others they are those of this `settle()`.
- **`kind`** to private: everybody stays, also those whose key is not known (Task 7). If there are more than 200, the order that asks for it is not carried out at all: it stands in `crowded`, and everything is worked out without it. To public: nobody goes.
- Whoever has no key on the list gets the one that `known.people` has.
- Then `nextState()` with the state's list without the tags in `known.old` that belong to no statement and no order given here, the draft, the statements of the book with their fates and `known.dropped` as `Ignored`, and all orders that are done or carried out, the latter with the time of now: an order that has waited for weeks has to stand in `applied` too.
- The chan moves if `Next::moves` says so or `changeKey` asks for it. `nextState()` has the rule of docs/groups.md for those whom an `add` has let in and who are out again before any state had them: they may have the key.

**When.** With an order that is carried out: now. Otherwise nothing is due unless `Next::due`.

- If the chan moves: 60 seconds after the earliest arrival of a statement that counts and because of which somebody goes (`remove`, `ban`, `leave`; also somebody whom no state had yet, but whom an `add` has let in) or, with `history` off, somebody comes (`add`). But when the group has had as many new numbers today (UTC, by `SeenState::first`, each state against the next older one) as `keyChanges` allows: when the next day begins. With `keyChanges` 0 it waits for an order, but not longer than until the state has to be said again (`kStateAgain` after its last P): a removal must not grow so old that it is forgotten.
- If the chan stays: a day after the earliest arrival among the statements that count, wait or are refused and whose tag the state does not have.
- If a member stands in the state of a private group without a key and `known.people` has it now: an hour after the last P of the state, unless one of the above is earlier. The number stays.
- An arrival later than now, as after a clock that was ahead, counts as the last P of the state. If no such statement is found: a day after the last P.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(group_next_quiet)       // a state that has taken in everything: nothing is due
TEST(group_next_add)         // an add of an admin, arrived at a: at a + 1 day; the number stays
TEST(group_next_remove)      // two removals at a and a + 30: at a + 60, and an add of the day before does not
                             // make it earlier; the number goes up. The same for a leave and a ban of a
                             // member. A ban of a stranger: a + 1 day, the number stays. A removal in a
                             // public group: a + 1 day, the number stays
TEST(group_next_history)     // `history` off: an add moves the chan at a + 60; on: it does not
TEST(group_next_put_out)     // ben lets erin in, and before a state has her she is removed or banned or leaves: a
                             // new number 60 seconds after that, with `history` on and off. The owner refuses
                             // an `add` that waits, or an undo takes ben's back: a new number. In a public
                             // group, and when she stays in: the number stays
TEST(group_next_clock_back)  // a removal has arrived 3 days ahead of now: it is due as if it had arrived at the
                             // last P
TEST(group_next_six)         // six numbers today: the removal waits for 00:00 UTC; five: it does not;
                             // `changeKey` goes at once; `keyChanges` 0: with the next order, or 14 days after
                             // the last P
TEST(group_next_settings)    // each member of an order alone, and what it leaves alone
TEST(group_next_two_orders)  // the later one counts; one that is done is not carried out again, and its tag
                             // stays in `applied`; one that was given 40 days ago gets its tag in too
TEST(group_next_answers)     // 25 removals of ben, the limit 20: 5 wait and get into `held`; allow: they count;
                             // refuse: `applied`; first one answer and then the other: the later
TEST(group_next_undo)        // ben let in erin and removed carol, dave; dave had left himself before, carol is
                             // back with her day, her `by` and her key; erin is out. Then one by one: `except`;
                             // frank whom alice removed as well; gina whom an add of the same day let in and no
                             // state has; hal whom ben let in and put out again; ivan who left after ben had
                             // removed him; judy whom ben removed and carl had removed long before, with an add
                             // or a state in between; ben's bans with and without a statement, and one that
                             // carl has said too; what waits of ben; a group that is full. All of it before a
                             // state has taken it in, and after
TEST(group_next_undo_left)   // carl removed carol, ben let her in and put her out again: out. ben's own ban of
                             // before, then his `unban` and `ban`: his ban stands. An `unban` of ben is undone:
                             // carl's ban is back. ben's own leave stays. A removal by carl that the owner has
                             // refused keeps nobody out. An `add` of carl, whom the owner is putting out, lets
                             // nobody in. erin, let in by ben and then by carl too: she stays, as carl's
TEST(group_next_undo_stranger) // ben bans somebody who left 40 days before, and the leave is forgotten: the
                             // undo lifts the ban, and they stay out
TEST(group_next_undo_race)   // ben's word is of the second before the P of a state that still had carol, and it
                             // arrived after it: she comes back
TEST(group_next_undo_late)   // a removal by ben from before the undo arrives after its state: everybody stays,
                             // and its tag goes into a state a day later. One that he says after it counts
TEST(group_next_undo_dismiss) // both in one order: what ben did is undone, and none of his tags is listed. The
                             // dismissal in one state and the undo in the next: the same list. carl, dismissed
                             // too and not undone, had removed carol as well: she stays out
TEST(group_next_undo_two)    // ben and carl have both removed all others: the undo of one brings nobody back,
                             // that of both everybody, in one state or in two, whichever comes first. ben let
                             // erin in and carl put her out: with both undone she is out, in either order
TEST(group_next_undo_worlds) // 2,000 random histories of some days, each told twice: with all that was said and
                             // the undo of ben, or of ben and carl, at its end; and without what is taken back.
                             // States are made when they are due or some time later, not at the same moments.
                             // Undos with and without `except`, in one state or in two, before, with or after
                             // a dismissal; a part of what is taken back arrives only after the undo. In the
                             // end the same people are members and banned, and who was a member all the time
                             // and has nothing left about them has the same entry. Who had the key and is not
                             // on the list of the next state has it no more: the number goes up. Not compared: people about
                             // whom the others have said opposite things, and those whom the undone have both
                             // put out and let in, or let in after a word of others against them
TEST(group_next_to_public)   // the list, the bans and the admins stay; the number goes up
TEST(group_next_to_private)  // keys from the list of people; who has none stays without one, an admin as an
                             // admin; 201 with or without a key: `crowded`, and the new `about` of another order
                             // still comes; private and public again in two orders at once: nothing moves
TEST(group_next_key_found)   // carol stands in a private state without a key, and `people` has it now: an hour
                             // after the last P, the same number, her key on the list. With a removal that is
                             // due before that: then, with her key. Nothing is due for a key that is still
                             // missing, in a public group, and after a closed state
TEST(group_next_new_admin)   // eve said `remove dave` before she was an admin: with the order that makes her
                             // one its tag is in `applied`
TEST(group_next_old_tags)    // a tag of nobody stays, and goes when it is in `old`; one of a known statement
                             // goes by the rules
TEST(group_next_closed)      // an order closes the group: now, `closed`; after a closed state nothing is due
TEST(group_next_state)       // stateFrom(): the next `rev`; a new number has the key of privateChan() with the
                             // members of the list; else the key stays; `restored` stays; writeState() and
                             // readState() agree
TEST(group_next_first)       // newGroup(), newBook() and planNext() with the wishes: `rev` 1, the number 1, the
                             // owner alone
TEST(group_next_settles)     // 2,000 random groups with random statements and orders, some of them crowded: the
                             // state that comes out of planNext() goes into the book, and nothing more is due.
                             // Who had the key and is not on its list: the number goes up. The same when it was
                             // made by another program that had only half of the statements: at most two more
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `group_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): what the next state of a group says, and when it is due`

### Task 6: The owner's program runs the group

**Files:**
- Create: `bmclient/src/groups_running.cpp`, `tests/bmclient/groups_running_test.cpp`
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h` (comments), `bmclient/src/groups.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_saying.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `tests/bmclient/group_world.h`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1 to 5.
- Produces, in `Groups`:

```cpp
// Opens a new group of this identity and asks for its first state. Gives its address. `wishes`: its
// kind (private if nothing is said), name, about, requests, history and limits. Throws Error(State)
// when this mailbox has the group, unless its creation was taken back, and Error(Argument) for a
// title with a fault, for an identity that the vault does not have, for a chan, and for any other
// wish.
std::string create(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                   const std::string &title, group::Order wishes, int64_t nowMs);
```

  `send()` takes an `Order`. `Group` has, in the owner's program and as the last look knew them, `std::optional<int64_t> due` (when the next state that says something new is to go out; a time that has passed while it is worked on) and `bool full` (`Planned::full`).

**The state row.** A state that this program makes is a row without a command, one at a time: `message` is the SHA-256 of its body, `base` that of the newest state when it was made (empty before the first one), `expires` its P and 28 days. Its `body` stays empty, as the job has the object.

**An order** is given with `send()`, and gets an id and the time like a statement. What it allows and refuses counts in the owner's own program at once, with its lines: `Groups::resettle` uses `answersOf` the orders that have not failed. `Error(State)`: what every command is refused for, and when this program does not have the coordinator's keys, when a server runs the group (`State::server`), for `kind` private with more than 200 members on the list, and for `changeKey` in a public group. `Error(Argument)`: what `writeMessage` refuses, more than 10 admins, one who is not on the list, an `about` of more than 500 code points, an `undo` of the owner, `takeOver`. (`planNext` and `writeState` do not look at these again: such an order would stop every state.)

What becomes of an order, the first line that fits:

1. A state that carries it out is worked on or is out: it works, or it is out. While that state waits for `Later`, so does the order. When the state is dropped, the order waits again.
2. It is **done** when its tag is in `applied` of the newest state. Once done it stays so when the first P of the newest state is more than 28 days after its time, and also while that state's `applied` is full (2,000), because its tag may have given way. Otherwise an order of weeks ago would be carried out again when its tag leaves the states after 28 days, or when an admin has filled the list and is dismissed on the other computer: `admins` would bring them back. In every other case the states that led to the newest one have never carried it out, because another computer of the owner has won: the next lines count for it as for one that waits, but with `Lost` in place of `Old`. It goes when its time is more than 36 days before the last P of the newest state, a day after `Groups::Reading` has forgotten what had arrived by then (35 days): as long as a statement is known, what the owner has refused and undone about it has to be known too.
3. It asks for a new group and there is a state: failed, `Exists` (see *Creating*).
4. The newest state is closed: failed, `Closed`.
5. The `time` in it, which says when it was given, is more than 2 days before the first P of the newest state: failed, `Old`. Another computer of the owner has made that state without it, and the owner may have decided otherwise there since: an order that has waited on a computer that was off must not make a dismissed admin an admin again. With one computer this does not happen, as its next state has what waits. A state that is only said again does not count as new, for it is no newer word of the owner, and a P that lies 3 hours ahead or more does not count either.
6. It was given while the group was private, the group is public now, and there is an `about` or a `name` in it but no `kind`: failed, `Public`. Nothing of the private time goes into a public state.
7. `planNext` names it in `crowded`: failed, `Crowd`. No program can read it, as only in a damaged mailbox: failed, `Gone`.
8. It waits.

The time of an order (`GroupOut::time`) is the P of the state that was made with it last, so that its tag stands in `applied` for the 28 days after that; its id, and so its tag, stay. `Given::done` is line 2. An order was *given* at the earlier of this time and the `time` in it: what others say can push the owner's next time almost 3 hours ahead, and an `allow` must not reach that far. When a state is made with an order, the `time` in it is first set back to that moment, because its row loses it, and the new time of the row is never before it: the clock may have stepped back meanwhile.

**Taking back.** `cancel()` removes an order that waits, works or has failed, and with it the state that is worked on. That state also goes when a statement of the owner is taken back, as it may have it. While a state is out that was made after the statement was said, it is too late for that: `false`.

**Creating** opens the group with `me`, its title as it was typed, a pass for its broadcasts and one for what was sent to the coordinator, and keeps the wishes as an order whose row has no `kind`. `Groups::coordinatorKeys` needs no state for this: the title and the vault's identity give the keys when they make the group's address. When the program is caught up and there is no state, the first one is made from `newGroup()` and `newBook()` with `created` = now and this order: `rev` 1, the number 1. Any other state of the group says that it exists: one that is not listed, one that is older than 28 days, one of a group that a server runs. The group then stays open, as the one that was there, with the title of its state. A group that has neither a state nor such an order (it was taken back) can be created again; its title is set anew.

**The coordinator's part of a look**, after the other rows, with the list as it is then:

1. The state row goes, with its job if it still has one,
   - without the coordinator's keys, and when a server runs the group;
   - when it is out and the book has this state with a `last` of its P or later (its job is `Delivery`'s then), and when it went out an hour ago and the program is caught up: it is lost;
   - when it works, unless its `base` is the newest state, its job is there, it was made less than a day ago (and not 3 hours ahead), no order waits that it does not have, and, if it says a state again, that is still due: another computer of the owner may have done it;
   - when it waits for `Later` and that time has come.
2. The orders are judged by the lines above. If one has failed, the list is settled anew.
3. Nothing more happens while a state row is left, without the coordinator's keys, when a server runs the group, while the program is not caught up, while the newest state is not listed, when its last P is 28 days ago or more (the next plan asks the members then), and when that P lies 3 hours ahead or more (one of two clocks is wrong). An order that waits says `Later` with the time of a state row that does, nothing while a state row works or is out, and `Network` for all the other reasons.
4. The tags of the newest state are noted (`noteTags`), and `planNext` is asked. `Known::dropped` is what the node's store still has of the newest 2,000 dropped statements, a `leave` apart, of those whom an open order makes admins; it is read as `Groups::unfold` reads. `Known::old` is what was noted 28 days ago or earlier.
5. If the next state is due now, it is made (`stateFrom`, `writeState`, `Wire::encodeBroadcast`) and gets a job. It lives exactly 28 days from now, and this now is also the P that `planNext` was asked with. New statements do not start its work again; they come into the one after it. A state is one of the ten objects of a tick. If it cannot be made, whatever throws, its row waits for `Later`: an hour.
6. Otherwise, 14 days after the last P of the newest state, its body goes out once more, byte for byte (`GroupStore::stateObject`), with that state itself as `base`. A closed state is said again too. `planNext` has been asked before: with `keyChanges` 0 a removal is due at just this moment.
7. The next look is due at the earliest of the times above.

`mayGo()` is true for a state row while the group is caught up and its `base` is the newest state (without a base: while the mailbox has no state of the group). `handedOver()` sets the orders that work to out in the same commit.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_create)          // the address is coordinatorOf()'s; nothing goes out before the network is there;
                             // then one state: `rev` 1, the number 1, the wishes, the owner alone. A follower
                             // who opens the address of a public one reads the same. Again with the title in
                             // capitals: State. A bad title, a stranger's identity, a chan, the wish `admins`:
                             // Argument
TEST(groups_create_exists)   // the group is on the network: Exists, no state goes out, the group that was
                             // there is shown with its title, and the leave that somebody has sent to its
                             // coordinator counts. The same with a state of 40 days ago in the node's store, and
                             // with one that has `server`
TEST(groups_create_back)     // taken back before the network was there: nothing goes out; created again: one state
TEST(groups_create_stopped)  // stopped after every step: one group, one first state
TEST(groups_run_day)         // alice's program, ben an admin and dave: ben's add of erin is in the next state a
                             // day later, and erin can open it; his remove of dave gives the next number 60 s
                             // after it, dave cannot open it, and dave's program says it receives nothing more
TEST(groups_run_order)       // an order: a state at once, with its tag; a second order while the first is worked
                             // on: one state with both; one after it is out: a second state
TEST(groups_run_order_refused) // every case of the text above
TEST(groups_run_order_counts)  // what alice allows counts in her program at once, with a line; taken back: it waits
                             // again. In ben's program it counts with the next state
TEST(groups_run_order_once)  // `admins` [ben], then `admins` []: 40 days with a state now and then, ben is never
                             // an admin again; the row is there on day 35 and gone on day 37. A state of the other
                             // computer on day 3 without the tags changes nothing; one of the same minute that
                             // wins brings the order on top of it
TEST(groups_run_order_old)   // given 29 days before the program is back with the network: Old, no state for it
TEST(groups_run_base)        // alice's other computer has made a state while this one worked on its own: that
                             // is dropped, and the order comes on top of the other's
TEST(groups_run_repeat)      // nothing happens for 14 days: the same body, byte for byte, with a later end; not
                             // on day 13; ben's program has one state with a later `last`. Said by the other
                             // computer while this one works on it: the row goes, and nothing goes out
TEST(groups_run_repeat_removes) // `keyChanges` 0, ben removes dave: in 14 days a new state without him, no repeat
TEST(groups_run_rejected)    // `rejected`: an hour later; never came back: an hour later
TEST(groups_run_old)         // the newest state is 28 days old: no state and no repeat; an order waits
TEST(groups_run_clock)       // the clock is 3 hours behind the P of the newest state: nothing; 2 hours: as ever
TEST(groups_run_server)      // a state with `server`: nothing goes out, a state that was worked on goes, an order: State
TEST(groups_run_full)        // `applied` has 2000 tags and none of an order that was done: no new state, `full`
TEST(groups_run_tags)        // a tag of nobody is in every state for 28 days and not in the one after
TEST(groups_run_new_admin)   // eve wrote `remove dave` into the chan as a member; alice makes her an admin: dave
                             // is a member in every program
TEST(groups_run_undo)        // ben's day is undone: every program has the list of before
TEST(groups_run_waits)       // ben removes 25 of 60: 20 go, 5 wait; alice allows them: they go. `due` tells when
TEST(groups_run_close)       // the last state; what waits at ben's: Closed; an order that came too late: Closed; a
                             // repeat after 14 days, no other
TEST(groups_run_cancel)      // an order while its state is worked on: gone, and the state is made without it if it
                             // is still due; when it is out: false. The same for alice's own remove of dave
TEST(groups_run_long_sleep)  // the state was ready when the computer went to sleep for two days: made anew
TEST(groups_run_big)         // 1000 members, 500 banned, 2000 tags in `applied` and 100 in `held` for each of 10
                             // admins: an order still gets its state out
TEST(groups_run_damaged)     // an order that no program can read: Gone, and the next one is carried out
TEST(groups_run_stopped)     // stopped after every step of groups_run_order: every order is carried out once
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): the owner's program runs its group`

### Task 7: From private to public and back

**Files:**
- Modify: `bmclient/src/groups_running.cpp`, `bmclient/src/groups_sending.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_saying.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store_out.cpp`, `bmclient/src/delivery.cpp`, `tests/bmclient/CMakeLists.txt`
- Test: `tests/bmclient/groups_kinds_test.cpp` (new)

**Interfaces:**
- Consumes: Tasks 2, 3, 4 and 6; `Mailbox::publicKey`, `Wire::getPubkey`, `Wire::decodePubkey`, `Delivery::rereadKept`.
- Produces, in `Groups::Reading` for `Delivery`: `const std::string *wanted(ByteView object)` (whose public key this object is, if a group looks for it) and `void found(const std::string &address)` (that key is in the mailbox now: the groups that lack it are looked at). In `GroupStore`: the table `group_awaited`, with `awaited()` (the person and the group, of all groups), `awaited(group)` (the person, and when the next request goes out) and `await(group, person, next)` (0: no more).

**Members whose key is not known.** A private state is sealed with the public key of every member, and the state of a public group names no keys. So when a group becomes private, the owner's program may lack some. `GroupStore::people()` has those of every `add` and of every member who has written. Ahead of `planNext` the coordinator's part asks for the others the vault (the person may be another identity of the owner) and then `Mailbox::publicKey(address, 0)`: an address is the hash of its keys, so one that has expired is as good. It does so always for the admins, for whom a public group wraps its box too, and for every member while the group is private or an order that is not done makes it so.

Whoever has none even so stays on the list as they were, an admin as an admin, with 33 zero bytes in place of the key and without an entry in `wraps` (docs/groups.md). Nothing else is different about them. They count for the 200. What is said about them, what they say, and what the owner takes back go by the same rules as for everybody. And every computer of the owner's sees in the state whose keys are missing, so the one that has them puts them in.

1. *The next state.* When a key is there now for a member who stands in the newest state without one, a state is due an hour after the last P of that state, unless something else makes one due before (`planNext`, Task 5). The number stays. So the keys that come within an hour go into one state.
2. *Asking.* When this program runs the group, no next state is out of reach (the program has caught up; the newest state is listed, less than 28 days old and less than 3 hours ahead), and that state is private and not closed: every member on the settled list whose key is neither there nor in `people()`, the vault or the mailbox is asked for. That is a job of the kind `getpubkey` without an owner that lives a day, the first an hour after the key was found missing, because the node often has it already, and then one a day for as long as it is so. When somebody new is among them, `Delivery::rereadKept` looks through what the node has. Who is asked for stands in `group_awaited`. Whoever is not asked for any more has no row there, also when this program does not run the group, when it is public again and when it is closed. A time of more than a day ahead is from a wrong clock, and has come.

The scan and `catchUpBroadcasts` save a public key that comes for one of these for 28 days from now, as they do with that of a sender, and tell the group (`found`), also when it comes with a letter. What one of these writes to the group, as a request to the coordinator or a chat in the chan of the public time, has their key too: it is kept as that of any member who writes, and the group is looked at. A public key object that is for nobody here must cost next to nothing, however many are asked for: of each address the tag (or the hash, for the old ones) is worked out once for each `Reading`, and only an object that has it is opened.

A mailbox that a build of `main` has opened since 24 December has the table `group_people` without `day` and `by`. `GroupStore::migrate()` adds the two columns where they are missing.

- [ ] **Step 1: Split `coordinate()`** in `groups_running.cpp` into its steps, functions of their own, in a commit ahead (`refactor(core): the coordinator's part of a look in its steps`). No behaviour and no test changes.
- [ ] **Step 2: Write the failing tests**

```cpp
TEST(groups_kind_nothing_leaks) // ben's chat, post, hide and remove of dave wait when alice makes the group
                                // public: Public three times, and the remove goes into the former private chan.
                                // zoe, who follows the public group from its start with everything that was ever
                                // sent in her node's store, opens nothing of ben's and no earlier message
TEST(groups_kind_ready)         // the same with objects that are ready when the state comes
TEST(groups_kind_seven_days)    // ben is off for 8 days: Public; for 6: into the former chan, and alice's program
                                // takes it in
TEST(groups_kind_leave)         // carol's leave waits, private: it goes to the coordinator, and nobody but alice
                                // can read it
TEST(groups_kind_back)          // public, then private again while ben was off: his chat goes into the new chan
TEST(groups_kind_number)        // both ways the number goes up by one and the address stays
TEST(groups_kind_too_many)      // the order was given with 200 members and there are 201 when it is carried out:
                                // Crowd, and another order still comes in
TEST(groups_kind_to_private)    // 5 members, and of two no key is known, carol, who is an admin, and dave: the private
                                // state has all five, carol as an admin. The others open it, these two do not. No
                                // line about them, and nothing in the outbox
TEST(groups_kind_key_asked)     // no request in the first hour, then one a day, also after 40 days; one after 3 days
                                // off; none while the program has not caught up
TEST(groups_kind_key_comes)     // carol's key comes 3 days after the switch: a state at once, with the same number. She
                                // opens it and reads what was said in the chan since the switch, and what she says as
                                // an admin counts. No request for her any more, and dave is still asked for. Two keys in
                                // the first hour: one state, an hour after the switch
TEST(groups_kind_key_known)     // one has written a letter to alice a year ago, one is another identity of alice's:
                                // both can open the first private state, and nothing is asked for. The same for an
                                // admin of a public group: he opens the box of the next state
TEST(groups_kind_key_is_here)   // the node has her key already: found without a request
TEST(groups_kind_key_other_computer) // alice's second computer makes the group private and knows nobody's key. The first
                                // one knows them all: an hour later its state has them, and it asks for nobody
TEST(groups_kind_key_no_more)   // she has left (her leave goes to the coordinator); ben has removed her; she is banned; the
                                // group is closed; it is public again; a server runs it: no request any more, and no
                                // state when her key comes
TEST(groups_kind_key_unsent)    // ben's remove of her and her own leave, written before the switch and not handed over
                                // when the private state comes: alice's program gets them, and she is out
TEST(groups_kind_key_asks)      // months later she sees that the group is private and asks to get in: her request to the
                                // coordinator has her key, and the next state lets her in
TEST(groups_kind_key_undone)    // ben has removed her since the switch and alice takes that back: she is a member without a
                                // key again, is asked for, and her key lets her in
TEST(groups_kind_key_round_trip) // public again before her key has come: she is a member all the time and writes, so her
                                // key is known when the group becomes private once more
TEST(groups_kind_key_stopped)   // stopped after every step of groups_kind_key_comes: one request a day, one state
TEST(groups_say_leave_ignored)  // dave says that he leaves, and alice had closed the group before that: Closed, for he is
                                // still on the list. The same with a clock a year ahead, and then a private state comes
                                // that he cannot open: Gone. Who is on no list any more has nothing left to say: the row
                                // just goes
TEST(group_store_from_main)     // a mailbox with the tables of 24 December: opened, and a group in it works
```

- [ ] **Step 3: Run them** and see them fail.
- [ ] **Step 4: Write the code.**
- [ ] **Step 5: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 6: Commit** as `feat(core): a group becomes public or private, and nothing private gets out`

### Task 8: Several programs together

Tests, and what they bring to light. Every state here is made by alice's own programs, and not by the test.

**Files:**
- Test: `tests/bmclient/groups_together_test.cpp` (new), `tests/bmclient/group_world.h`, `tests/bmclient/CMakeLists.txt`
- Modify: whatever is wrong

**Interfaces:**
- Consumes: everything above. `Reader` can be made twice for one person, with two folders: the two computers of an owner. `handOut()` makes and hands over what one program has to say and brings back nothing, `goOn()` lets all of them talk until nothing moves.
- Produces, in the test file: the group of all these tests, private, with `history` on, alice (two computers), ben as an admin, carol and dave; `late(reader, from, now)`: the node of somebody who was off or cut off gets what another node has and what has not run out yet, all of it arriving now; `same(all, group)`: all of these have the same newest state (its `id`), number, members, admins and settled list; `states(reader, group)`: the objects with a state of the group that its node has.
- When a state follows (Task 5): at once after an order, 60 seconds after a removal has arrived, a day after an `add` has arrived. *Cut off* means that each computer goes on with its own node alone, and that the nodes get what the others have later, with `late()`.

- [ ] **Step 1: Write the tests.** Which of two states with the same `rev` wins follows from a random key. A test in which two computers make one at once is repeated until each of the two has won once, 40 times at most.

```cpp
TEST(groups_together_two_owners_remove)
    // alice's two computers are cut off from each other. At the same second one removes carol and the other one
    // dave, and a minute later each has a state with the number 2. Then all are together. alice, alice and ben
    // have the same state with alice and ben, number 3. carol and dave receive nothing more: ben's next chat is
    // not in their mailboxes. Ten days more, once a day: no other state. The same with the clock of the second
    // computer 10 minutes ahead, and 10 minutes behind
TEST(groups_together_two_owners_orders)
    // Cut off, one sets the description and the other the admins (ben and carol) at the same second. Together
    // again: all have a state with both, both orders are done, the number is still 1. Then both set the
    // description, to different texts: one of them stays, both orders are done. Ten days more: no other state
TEST(groups_together_two_owners_kind)
    // Cut off, one makes the group public and the other removes dave, and each has its state. Together again: the
    // group is public without dave, whichever state has won. What ben wrote while it was private and has not gone
    // out is in no public chan. Then the same the other way: private again, while the other removes carol
TEST(groups_together_owner_off)
    // alice is off for 20 days. ben lets in erin on day 1 and removes dave on day 2, carol and ben talk every
    // day. ben's statements go out once more after 14 days. On day 20 alice's node gets what has not run out: a
    // minute later her program makes one state with all of it (rev 2, number 2), and no other in the ten days
    // after that. erin's program opens it and reads what is written from then on, dave's does not. alice has the
    // chats of the last 7 days, each once
TEST(groups_together_admin_off)
    // ben says without the network that he removes dave, and writes a chat. A day later alice removes carol
    // (number 2). A day after that ben's node gets it, and his program goes on: while it has not caught up,
    // nothing goes out. Then the removal goes into the chan with number 2, with the id and the time that it had,
    // and counts: a minute later number 3, alice and ben. The chat comes to alice once, with the time of now.
    // Nothing of ben's goes into the chan with number 1
TEST(groups_together_missed_add)
    // ben lets in erin, and alice's nodes never get it. An hour later alice removes dave: number 2 without erin.
    // ben's program says the add again in that chan, with its old id and time, a day after that alice's next
    // state has erin, and the number stays 2. At ben's and carol's erin is a member all the time. erin's program
    // receives
TEST(groups_together_old_add)
    // First: erin is let in by ben on day 0 and removed by alice on day 10, everybody has all of it. On day 21
    // the add comes once more as another object, and a new computer of alice's with an empty mailbox gets all the
    // states and the add, but not the removal: erin is out everywhere, and no state is made. Second, with
    // ben's statements made by hand, as his program would send the add again: alice's node gets only the removal
    // of frank (day 1). On day 21 the add of day 0 turns up: frank does not get in, the number goes up once, as
    // he may have had the key, and ten days more bring no other state
TEST(groups_together_wake)
    // carol's computer sleeps with a post that is worked out but not handed over. alice removes dave: number 2.
    // Awake again, carol writes a chat in the same second, before her node has got anything, and her program
    // steps without having caught up, also after it has read the new state: nothing is handed over. Then it has
    // caught up: both go into the new chan, and nothing of hers into the former one. dave gets neither
TEST(groups_together_limits)
    // carol has written 3 chats in this hour. alice sets the limit to 4 an hour. carol writes two more: one goes
    // out, the other waits (Room) until the next hour of the clock. Everybody has all five, nobody folds one
TEST(groups_together_months)
    // 90 days, a round every 3 hours, both computers of alice's, ben and carol. A chat every day and a post every
    // week, from each in turn; the second computer of alice's is off from day 20 to day 55. Nobody says anything
    // about the list: rev and number stay 1, and there are 7 to 14 objects with a state. At the end everybody
    // has every chat and every post once, but the second computer of alice's lacks what had run out by day 55.
    // Every outbox is empty
```

- [ ] **Step 2: Run them.** What fails is a fault of the code or of the test: find out which. A fault of the code gets a test of its own next to those of the code it is in, and is repaired in a commit of its own. A fault in the rules of this plan or of `docs/groups.md` is reported, not worked around.
- [ ] **Step 3: Run all tests of the core.** Expected: 0 failed.
- [ ] **Step 4: Commit** as `test: several programs of one group, and the owner on two computers`, with a commit of its own ahead of it for each fault.

### Task 9: A node whose clock is wrong has not caught up

A state that is made by a clock some hours or days ahead is taken by nobody, and the owner's program cannot go on from it until that time has come. Nobody but the other nodes can tell which of two clocks is wrong, so the node does not say that it has caught up while its own clock is far from theirs.

**Files:**
- Modify: `third_party/notbit/src/ntb-catch-up.h`, `third_party/notbit/src/ntb-network.c`, `third_party/notbit/src/ntb-peer-stats.h`, `bmclient/src/relay_bridge.cpp`, `src/relay_bridge.cpp`, `bmclient/include/bmc/node_status.h`, `bmclient/src/node_status.cpp`
- Test: `tests/catch_up_tests.c`, `tests/node_catch_up_test.py`, `tests/node_harness.py`, `tests/bmclient/node_status_test.cpp`

**Interfaces:**
- Consumes: the `timestamp` of a peer's `version` (`struct ntb_connection_version_event`), `ntb_network_every_second`.
- Produces: `clock_off` in `status.json`, in seconds: how far this computer's clock is ahead of the others (negative: behind), 0 until somebody has told; `NodeStatus::clockOff`. `caught_up` is `false` while it is more than an hour and a half either way, also after the node had caught up.

The rule is pure code in `ntb-catch-up.h`:

```c
/* What the clock of a peer would show when the monotonic clock is at 0, from the time in its version. */
int64_t ntb_peer_clock(int64_t timestamp, uint64_t now_us);
/* How far this computer's clock is ahead of those of n peers, in seconds. May change their order. */
int64_t ntb_clock_off(int64_t *clocks, unsigned n, uint64_t now_us, int64_t wall_now);
/* Whether that is more than an hour and a half, either way. */
bool ntb_clock_wrong(int64_t off);
```

- The differences count of the outgoing peers that are connected and have told what they have, as for the rest of catching up. Nobody else may say that this clock is wrong.
- Of an odd number it is the one in the middle. Of an even number it is, of the two in the middle, the one nearer to 0, and 0 when they lie on both sides of it. Of none it is 0. So one liar among two peers or more changes nothing.
- An hour and a half, because a computer whose time zone is wrong is off by whole or half hours, and one that is exactly at the limit would be right and wrong in turn. The programs of a group allow 3 hours.
- While nobody tells anything, `clock_off` stays as it was last, and with it whether the clock is wrong: when the peers that have told are gone and one is left that has not, a node with a wrong clock has still not caught up.
- Because a peer's clock is kept against the monotonic clock, a clock that is set back while the node runs shows within a second. One that is set forward by more than a minute looks like a sleep: all connections are made anew, and the new ones tell.
- The time of a peer is that of its first `version`. What is below 0 counts as 0 and what is above 2^40 as 2^40, so that nothing overflows.
- `ntb_network_every_second` works it out, and `ntb_network_get_peer_stats` gives it. What the node has counted stays: `caught_up` is true again as soon as the clock is right.
- The node writes one line to its log when its clock turns out to be wrong, with the seconds, and one when it is right again.

- [ ] **Step 1: Write the failing tests:** the policy (none, one, two, three and four peers; both sides of 0; one liar among two and among three; an hour and a half, and a second more, both ways; the same peers after this clock was set two hours back; times of -1 and of the largest number); a node with three peers that are two hours behind it: connected, all lists there, `caught_up` false and `clock_off` about 7200; one of three: caught up; the three go and come back with the right time: caught up; the three go and a fourth stays that has told nothing: still not caught up, with the `clock_off` of before; a peer that sends a second `version` with another time changes nothing; peers that have connected to the node and are two hours off change nothing; the status with and without `clock_off`.
- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run** `catch-up`, `node-catch-up-bmnode`, the other tests of the node in the Qt-free build, and the tests of the status. `node-catch-up-bmnode` takes two minutes, so its time limit in `CMakeLists.txt` is 300 seconds. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(node): a node whose clock is wrong has not caught up`

### Task 10: The whole

Done by whoever runs the plan, not by a worker.

- [ ] **Step 1:** A simulation outside the repository: groups of up to 12 people over 60 days, the owner with two computers, everybody on and off at random, objects that come late or never, orders, statements, chats, switches of the kind. In the end, when everybody has been on for a day: one state and one list everywhere; every chat that a member's program calls sent is at all who were members; nobody who was put out can open what came after; nothing of the private time is in a public chan; the making of states ends.
- [ ] **Step 2:** Change one rule at a time in the new code and see a test fail for each.
- [ ] **Step 3:** The tests of `group` in a build with `-fsanitize=address,undefined`.
- [ ] **Step 4:** What an idle step costs with 0, 10 and 50 groups, and a look with 2,000 rows.
- [ ] **Step 5:** The build with Qt and the whole of CTest; `scripts/compat-check.sh`; `scripts/update-error-catalog.py --check`; `scripts/check-third-party-licences.py`.
- [ ] **Step 6:** `docs/groups.md`, `bmclient/README.md` and both languages of the design say what is there now. In the design: with `keyChanges` 0 a removal goes with the state that is said again anyway; the number also goes up for somebody who was let in and is out again before a state had them. A node whose clock is more than an hour and a half from that of the others has not caught up (section 12).

## For the plans after this one

Getting in and restoring (the third plan of step 4):

- `invite`, `accept`, `key`, `owner` with every state, `state`, `request` and `asks`, `group-recover`; an `add` that goes out again takes a new `key` with it.
- The key goes to whoever has accepted only when the inviter's own `add` counts or is done in their book, never while it waits for the owner. If the person is out again before a state has them, the chan moves (`nextState()`).
- `me` is still fixed at `Groups::open()`; `Groups::create()` is the only way to a group of one's own.
- When the newest state is no longer on the network, the coordinator does nothing: it has to ask the members and wait a day or for the owner's *Go on*, then go on with a `rev` 1000 higher and `restored`.
- The order `takeOver`.
- An order that waits says `Network` for whatever keeps the next state from being made, also when the newest state has run out, when a server runs the group and when P lies hours ahead. *Go on* needs a reason of its own.
- The rows of `group_people` are never removed, and the coordinator reads all of them at each look. An admin can add 50 people a day.

The app (step 5):

- `Session` works out `caughtUp` from a status that it has read before the step: not older than 10 seconds, and `caught_up`.
- The app says what waits and why (`GroupOut::Why`), and beforehand how many of an admin's statements would wait for the owner. A message that a `hide` in the outbox names it shows as folded at once.
- *Undo* needs a function that lists what an admin has done since a day, the messages they hid among it, and what would change: the list of `planNext()` with the order against the one without it. What the admin has done since a day is what has **arrived** since then, for the `time` in it is what the admin has written there. The `since` of the order is the earliest `time` in it, and in `except` stands everybody whom only words are about that had arrived before. A word that came while this computer's clock was wrong stands on another day there: the owner has to see before they press who comes back and who does not. A word that was more than 28 days older than the last P when it arrived has never counted: the app leaves it out of `since` and of `except`. An admin could plant such words, and with them move `since` back by a year or get a stranger into `except`. Where the list says of a member or of a ban that it is by this admin, and no word of theirs about it is known, that word has never come here: the computer was off, and a word can live for some hours only. The app shows these too. The owner says which of the members go, and their day moves `since` back. A ban has no day, so the owner lifts it by hand. The app offers the dismissal with every undo, because the owner's other computer learns only of that. Two things the undo cannot know, and the app says them beforehand: whom the admin had put out and let in again, with a state in between, goes, and a ban from more than 28 days ago does not come back after an `unban`. The order `undo` is about people only; for the messages that the owner leaves in the list the app sends `unhide`, up to 100 in one.
- The lines about who came and went (`Groups::tellLines`) stand at the `time` that the admin has written, and of what is dated before the group was opened here there is none. So a removal that is dated back is seen by nobody. The app has to show a line as new when it comes, wherever it stands, and there has to be one for whatever arrives a day or more after the opening.
- Several statements of one admin that wait with one id are one tag in `held` and get one answer: they are one line with the number of people.
- `applied` is full when it has 2,000 tags: the owner is told. With `keyChanges` 0 a removal waits for *Change key*: the owner is told that too.
- The name of a new group is registered from the coordinator's address, once the first state is out.
- Before a group becomes private the owner is shown who has no known key and who is too many. In the list of a private group it stands with a member whose key is not known that they cannot read yet.

A coordinator on a server (step 7): the orders are messages to the coordinator then, with the rules of a `leave` to it.
