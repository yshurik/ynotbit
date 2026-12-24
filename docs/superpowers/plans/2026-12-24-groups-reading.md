# Groups: what comes in (implementation plan)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A program that knows a group's address reads everything that comes from the group and keeps it in the mailbox: the states, the list of members, the chat, the posts, and the requests to get in. Nothing is sent, and no window shows any of it.

**Architecture:** Three layers. `group_book` works out the list from the states and the statements a program has, as a pure function, so the order in which they came plays no part. `GroupStore` keeps rows in the mailbox and knows no rules. `Groups` stands between them and `Delivery::scan`: the scan offers it every object, it opens and parses those of its groups, and at the end of each scan call it settles them inside the same commit: states first, then statements, the list, what was dropped of newcomers, and only then chats and posts.

**Tech Stack:** C++20 without Qt (`bmclient/`), SQLCipher, the groups code of step 3 (`bmc::group`), the harness `bmc/test.h`, CTest.

**Spec:** `docs/groups.md` is the exact format and the rules. `docs/superpowers/specs/2026-12-18-group-chats-design.md` says why (sections 6, 8, 10, 12 and 16). This is the first of three plans for step 4 of its section 17. The second is about what goes out and the coordinator, the third about getting in, restoring and the owner's other computers.

## Global Constraints

- **`docs/groups.md` decides**, and after it the design. If a task and one of them disagree, or both leave something open that changes what is stored or shown, stop and report it. No task changes these documents, `tests/group_vectors.py` or the vectors.
- No Qt, nothing in `src/` or `bmbot/`, no new thread.
- **Nothing that comes from the network makes this code throw.** What cannot be read is passed over. Errors of the mailbox or the node's store throw as they do today and roll the batch back.
- A mailbox without a group behaves as before: the same rows, the same checkpoint, no measurable work per object.
- Nothing is published for a message to a group or to its coordinator, an acknowledgment least of all.
- The core throws `Error(Code::..., "...")` for its caller's mistakes. No `require(..., "...")` and no `runtime_error("...")` in new code: that text would go into the translation catalogue (`python3 scripts/update-error-catalog.py --check` stays silent).
- Private keys and content keys live in `Secret`, or are wiped before the memory goes back.
- Times: `sent` and `time` of a message are milliseconds, every other time is in seconds. The day is a UTC day.
- An address of a group is always that of its coordinator.
- Text in the tests that is not ASCII is written as bytes. Lines changed or added are formatted with the repository's `.clang-format`. Comments say why, in short plain English sentences. No em dashes.
- Work on `feature/groups-engine`. Stage named paths only. Nothing is pushed or merged.

A Qt-free build is enough for all tasks: `build-core` in the worktree is one. "Run the tests of X" means `cmake --build build-core --target bmclient_tests && build-core/tests/bmclient/bmclient_tests --filter X`. The last step of every task runs `build-core/tests/bmclient/bmclient_tests` as a whole.

## Review Focus

1. Things come in the wrong order: a message before the state that gives the chan's key, a statement before the state that makes its author an admin, a chat before the `add` that lets its author in. In the end nothing is missing. (Tasks 4, 5 and 6)
2. The app is stopped, the mailbox is closed and another one opened, or a commit fails in the middle: after that everything is there once, and nothing of one mailbox shows in the other. (Tasks 4 and 5)
3. The node's store is made anew, or has dropped old objects: the program goes on with what it has. (Tasks 2, 3 and 4)
4. Somebody with the chan's key, or a hostile admin, sends thousands of messages: the scan stays within its slices, and what strangers send takes a bounded place in the mailbox. (Tasks 5 and 6)
5. A member who was away for three weeks: every state, every key and every message that the network still has comes in, whatever the numbers in between. (Tasks 4 and 6)

## What is there already

- Step 3: `readState`, `writeState`, `newer`, `readMessage`, `writeMessage`, `statementOf`, `listAfter`, `judge`, `momentOf`, `lifeOf`, `publicChan`, `privateChan`, `coordinatorOf`, `addressOf`, `publicKey`, `signOwner`.
- `Delivery::scan` reads the node's store in slices of 512 objects and 150 ms inside one `Mailbox::Batch`. `catchUpBroadcasts` shows how a pass over what the scan has left behind is cut into slices of 50 ms.
- `tests/bmclient/fake_node.h` writes objects into a node's store without proof of work, which the scan does not check.

---

### Task 1: The book of a group

The list, from the states and the statements a program has. It is worked out anew each time, so it cannot depend on the order in which they came. A trial with 84,000 random groups has shown that this gives the same list as the step by step way that `docs/groups.md` describes.

**Files:**
- Create: `bmclient/include/bmc/group_book.h`, `bmclient/src/group_book.cpp`, `tests/bmclient/group_book_test.cpp`
- Modify: `bmclient/include/bmc/group_state.h`, `bmclient/src/group_state.cpp`, `tests/bmclient/group_order_test.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: `List`, `State`, `Statement`, `Fate`, `Answers`, `listAfter`, `Place`, `judge`, `arrivalOf`.
- Produces, in `group_state.h`:

```cpp
// Which state of its coordinator it is.
struct Version {
    int64_t created = 0, rev = 0;
    Bytes sha256; // of the body
    bool operator==(const Version &) const = default;
};
Version versionOf(const State &state);
// Which of two counts (docs/groups.md, "Which state is newer"). newer(State, State) goes by it.
bool newer(const Version &a, const Version &b);
```

- Produces, in `group_book.h`:

```cpp
// A state that came, whether its box opened or not.
struct SeenState {
    Version version;
    int64_t number = 0;
    std::string chan;            // its address; empty when a private group's box stayed closed
    bool listed = false;         // its list is known: always that of a public group
    bool closed = false;
    int64_t first = 0, last = 0; // the earliest and the latest P it came with
};
// A statement that came.
struct SeenStatement {
    Statement statement;
    int64_t expires = 0; // of its object, as its author signed it
    std::string chan;    // the address of the chan it came from; empty: it was sent to the coordinator
};
// What a program has got of one group.
struct Book {
    std::string coordinator;
    List state;            // of the newest listed state
    bool requests = false; // as the newest state says
    std::vector<SeenState> states;         // in any order; at least one is listed
    std::map<std::string, size_t> once;    // who was a member in a state: the place of the newest one
    std::vector<SeenStatement> statements; // in any order
};
const SeenState &newestOf(const Book &book);  // of all states
const SeenState &currentOf(const Book &book); // of the listed ones

struct Settled {
    List list;
    std::vector<Fate> fates; // one for each statement; Ignored also for what judge() does not take
    bool closed = false;
};
// The list with the statements that count. `answers`: only the coordinator's program has them.
Settled settle(const Book &book, const Answers &answers = {});

// Since when the group is not in this chan any more. nullopt while it is.
std::optional<int64_t> leftAt(const Book &book, std::string_view chan);
// Since when the group is closed. nullopt while it is open.
std::optional<int64_t> closedAt(const Book &book);
// When somebody who is not on the list went out. nullopt for who was never a member.
std::optional<int64_t> wentOutAt(const Book &book, const Settled &settled, const std::string &who);
// For judge(), about a message that is no statement. `book`, `settled`, `chan` have to outlive it.
Place placeOf(const Book &book, const Settled &settled, std::string_view chan,
              const std::string &sender, bool boss);
```

- [x] **Step 1: Write the failing tests**

In `group_order_test.cpp` the class `Program` stays as it is: it does step by step what the document says, and is now the witness for `settle()`. `group_order_one_list` also makes a `Book` of what has come after every step and compares `peopleText(program.list())` with `peopleText(settle(book).list)`; a book is made and settled once for each set of things that came (a bit for each thing), not once for each order. The chans are the texts `chan1` to `chan5`, and `expires` of a statement is `time / 1000 + lifeOf(act)`, as `Program::takes` has it. Two states of one `rev` in a world are one `SeenState` with a `first` and a `last`.

```cpp
TEST(group_order_bigger_groups)
// 1500 random groups with 1 to 4 states and 2 to 10 statements (randomWorld gets the two numbers as
// arguments), each in 3 random orders: after every step both lists are the same.
```

In `group_book_test.cpp`, with a small builder for books whose people are called by name:

```cpp
TEST(group_book_newest)       // newer(Version): created, then rev, then the lower sha256. newestOf and
                              // currentOf with the states in any order; the newest one not listed:
                              // the list is that of the listed one before it, `last` of that is P
TEST(group_book_left)         // A in rev 1, B in rev 2 and 3: leftAt(A) is the earlier `first` of 2 and
                              // 3, also when that of 3 is the earlier; leftAt(B) nullopt; then rev 4
                              // unlisted, without a chan: leftAt(B) is its `first`
TEST(group_book_closed)       // open, closed, closed: the earliest `first` of the closed ones
TEST(group_book_old_chan)     // a statement from A that expires 35 days after leftAt(A) counts, one
                              // that expires a second later is Ignored
TEST(group_book_fates)        // four statements, one of them by a stranger: fates in their order,
                              // the stranger's Ignored; `answers.allow` lets a waiting one count
TEST(group_book_leave_first)  // a `leave` sent to the coordinator (chan empty) in a public group puts
                              // its author out; that of a stranger does nothing
TEST(group_book_went_out)     // the table below
TEST(group_book_place)        // every field of placeOf; wentOut unset for a member and for a stranger
```

`group_book_went_out`, with S1, S2, ... for the states by `rev`, all times in seconds:

| What the book has about dave | `wentOutAt` |
|---|---|
| nothing | nullopt |
| only a `ban` by the owner | nullopt |
| in S1 (P 1000), not in S2 (P 5000) and S3 (P 4000) | 4000 |
| in S1, `remove` at 2000 counts | 2000 |
| the same, and S2 (P 5000) without him, the `remove` in `applied` | 2000 |
| in S1, `remove` at 2000, not in S2 (P 5000), in S3 (P 6000), not in S4 (P 9000) | 9000 |
| the same, and a `remove` at 7000 in `applied` of S4 | 7000 |
| in no state; `add` at 2000 and `remove` at 3000, both by ben, both count | 3000 |
| in no state; ben: `remove` at 2000, `add` at 3000; then `leave` at 4000 | 4000 |

- [x] **Step 2: Run the tests of `group_book` and `group_order`** and see them fail: there is no `group_book.h`.

- [x] **Step 3: Write `group_book.cpp`**

A state whose box stayed closed is not known to have any chan, so for `leftAt` it is one without this chan, whatever its number.

`settle` gives `listAfter` what `judge` takes, with `last` of the current state as P. For a `leave` it says that its author was a member (`wentOut` set): `listAfter` ignores the `leave` of a stranger itself, and whether somebody was one depends on what came.

`wentOutAt` is one walk through what is known of the person, in the order of time: the states by their `first`, and the `add`, `remove`, `ban` and `unban` about them that are `Done` or `Counts`, and every `leave` of theirs, whatever became of it. The last time it goes from in to out is the answer. (The rule that stood here went by the last word of each author. Even when mended it was wrong in 5 to 11 of 100 random histories. The walk is not wrong in any with a coordinator that keeps to the rules, and in 3 to 4 of 100 when statements reach it late.)

- [x] **Step 4: Run the tests of `group_`**, then all. Expected: 0 failed. `group_order` takes less than 5 seconds in a Release build.

- [x] **Step 5: Commit** as `feat(core): the list of a group from all that a program has of it`

### Task 2: What the reader needs from the wire, the node's store and the mailbox

**Files:**
- Create: `bmclient/include/bmc/reading_note.h`, `bmclient/src/reading_note.cpp`, `tests/bmclient/reading_note_test.cpp`
- Modify: `bmclient/include/bmc/{wire,cache,group_keys,mailbox}.h`, `bmclient/src/{wire,cache,group_keys,mailbox}.cpp`, `tests/bmclient/fake_node.h`, `tests/bmclient/{wire,cache,group_keys,mailbox}_test.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Produces:

```cpp
// wire.h, in DecodedEnvelope
    // Of a message: the SHA-256 of the bytes its sender signed. The same message sent again in
    // another object, with another nonce, has the same. Empty for a broadcast.
    Bytes id;

// cache.h
struct CachedObject {
    int64_t sequence = 0;
    std::string hash;     // lowercase hex, as Protocol::inventoryHash() spells it
    Bytes payload;
    int64_t received = 0; // seconds: when the node got it
};
    // One object, by its hash. nullopt when the node has it no more, or for what is no hash.
    std::optional<CachedObject> Cache::object(const std::string &hash);

// group_keys.h
// The 33 bytes of a public key that Wire gives with 65.
Bytes compressed(ByteView point);

// mailbox.h
    // How often a file has been opened with this object, so that whoever keeps something of a
    // mailbox in memory sees that it is another one now.
    uint64_t Mailbox::timesOpened() const;

// reading_note.h
// Which object is being read, noted in a small file beside the node's store, so that the next start
// knows it if this one ends in the middle. The file holds the hash of a network object or blanks,
// nothing else. Whatever goes wrong with it, reading goes on without.
class ReadingNote {
  public:
    explicit ReadingNote(std::filesystem::path file);
    // What the last run was reading when it ended; empty when it had finished. Asked for once,
    // before the first begin().
    std::string left();
    void begin(const std::string &hash); // 64 characters
    void end();
};

// fake_node.h: cacheObject() gets the time of arrival
inline void cacheObject(const std::string &root, bmc::ByteView payload, int64_t received = 1'700'000'000);
```

- [x] **Step 1: Write the failing tests**

```cpp
TEST(wire_message_id)      // the id of a message is 32 bytes; the same object with another nonce (its
                           // first 8 bytes) has another hash and the same id; another text another
                           // id; a broadcast has none
TEST(cache_object_by_hash) // finds the object with its sequence, payload and `received`; nullopt for a
                           // hash that is not there, for "", "zz" and for a store that is not there
TEST(cache_received)       // after() gives what cacheObject() was told
TEST(group_keys_compressed)// of Wire::publicIdentity(alice).encryptionKey: publicKeys(alice).encryption
TEST(mailbox_times_opened) // 1 after create(), one more after close() and open()
TEST(reading_note)         // begin(a): another ReadingNote for the file finds a. begin(a), end(): finds
                           // "". begin(a), end(), begin(b): b. No file: "". A file with 3 bytes or
                           // with 64 that are no hash: "". A folder in its place: nothing throws
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the code**

`ReadingNote` keeps its file open and writes the 64 characters at its start, with a flush of the C library and no sync to the disk: a program that crashes leaves what it has written, and a crash of the whole computer is not what this is for. `end()` writes 64 blanks.

- [x] **Step 4: Run all of `bmclient_tests`.** Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the id of a message, an object by its hash, and a note of what is being read`

### Task 3: The rows of a group

What the mailbox keeps of a group's states. No rule of a group is here but which state is newer.

**Files:**
- Create: `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store.cpp`, `tests/bmclient/group_store_test.cpp`
- Modify: `bmclient/include/bmc/mailbox.h`, `bmclient/src/mailbox.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: `Version`, `newer`, `SeenState` of Task 1.
- Produces, in `group_store.h`:

```cpp
// What is still to be looked through of the objects that the scan has passed: those after `from`,
// up to `to`.
struct GroupPass {
    int64_t from = 0, to = 0;
};

// What the mailbox keeps of groups: rows, and no rules.
class GroupStore {
    sqlite3 *db_;

  public:
    // For as long as the mailbox stays open. Throws Error(State) when it is closed.
    explicit GroupStore(Mailbox &mailbox);
    // Makes the tables that are missing. For Mailbox::migrate().
    static void migrate(sqlite3 *db);

    struct Row {
        std::string address, me, title;
        int64_t added = 0; // when it was opened here
        GroupPass pass;    // for the broadcasts of the coordinator
        GroupPass letters; // for what was sent to the coordinator, when `me` is the owner
    };
    bool add(const Row &row); // false: the group is there already
    std::vector<Row> groups() const;
    void setTitle(const std::string &group, const std::string &title);
    void setPass(const std::string &group, GroupPass pass);
    void setLetters(const std::string &group, GroupPass pass);

    struct StateRow {
        int64_t id = 0;
        group::SeenState seen;
        bool requests = false;
        Secret content; // the key of its box; empty when that stayed closed
    };
    // A state that came in the broadcast `object`. One that is there already gets the earlier
    // `first` and the later `last` with its object. Only the newest state and the newest listed one
    // keep their objects. Whether anything has changed.
    bool addState(const std::string &group, const StateRow &row,
                  const std::vector<std::string> &members, ByteView object);
    std::vector<StateRow> states(const std::string &group) const; // by id
    Bytes stateObject(int64_t id) const;                          // empty for an older one
    // Everybody whom a state had as a member, with the id of the newest of these states.
    std::map<std::string, int64_t> once(const std::string &group) const;

    struct Chan {
        std::string address;
        int64_t created = 0, number = 0;
        Secret key;    // the private encryption key
        Bytes signing; // the public signing key
        GroupPass pass;
    };
    void addChan(const std::string &group, const Chan &chan); // nothing when it is there
    std::vector<Chan> chans(const std::string &group) const;  // the newest number first
    void setPass(const std::string &group, const std::string &chan, GroupPass pass);
};
```

- [x] **Step 1: Write the failing tests** in `group_store_test.cpp`, against a mailbox of their own

```cpp
TEST(group_store_groups)       // add() twice: true, false, and the first row stays; title, `me`, `added`
                               // and both passes come back, also after close() and open()
TEST(group_store_states)       // three states, the newest first: states() has all with every field;
                               // stateObject() of the newest listed one and of the newest, which is not
                               // listed, and empty for the third
TEST(group_store_said_again)   // one state three times with P 300, 100, 500: one row, first 100, last
                               // 500, the object that of 500; addState() says true, true, true, and
                               // false for a fourth with 200
TEST(group_store_one_rev)      // two states of one `created` and `rev`: two rows, the lower sha256 is
                               // the newer
TEST(group_store_once)         // dave in rev 1 and 3, not in 2 and 4: once() has rev 3 for him, also when
                               // rev 3 comes before rev 1
TEST(group_store_chans)        // two chans with one number and two addresses; adding one again changes
                               // nothing, its pass least of all; the newest number is first
TEST(group_store_two_groups)   // what is written to one group does not show in the other
TEST(group_store_new_cache)    // bindCache() with another id: every pass is 0 to 0; with the same id
                               // they stay
TEST(group_store_older_mailbox)// a mailbox file without these tables (dropped by hand) opens, and has
                               // them
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the store**

The tables are `group_list`, `group_states`, `group_people` (the group, the person, the newest state that had them, their public encryption key if known) and `group_chans`. Every other table refers to `group_list` with `ON DELETE CASCADE`. `Mailbox::migrate` calls `GroupStore::migrate` in its transaction. An older version of the app leaves tables alone that it does not know, so `user_version` stays 2. `Mailbox::bindCache` ends every pass when the store of the node is another one: the whole scan starts over then, with all keys. `GroupStore` is a friend of `Mailbox` and uses its connection.

- [x] **Step 4: Run the tests of `group_store`**, then all. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the mailbox has room for groups and their states`

### Task 4: The states of a group

A program that has opened a group finds its states, also those that came before, and keeps the keys of every chan they give.

**Files:**
- Create: `bmclient/include/bmc/groups.h`, `bmclient/src/groups.cpp`, `tests/bmclient/group_world.h`, `tests/bmclient/groups_test.cpp`
- Modify: `bmclient/include/bmc/{delivery,client,group_state}.h`, `bmclient/src/{delivery,client}.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1, 2 and 3.
- Produces, in `groups.h`:

```cpp
// The groups of a mailbox, read (docs/groups.md). What is in memory follows from what the mailbox
// has and is made again from it, so nothing is lost with it.
class Groups {
  public:
    struct Group {
        std::string address;                       // of its coordinator
        std::string me;                            // the identity that takes part; empty: only reads
        std::string title;                         // the first that came, and the only one shown
        std::shared_ptr<const group::State> state; // the newest listed one; null until one has come
        bool receives = false;                     // the newest state is listed
        bool catchingUp = false; // something that the scan has passed is still looked through
        group::Book book;                          // these two are empty while `state` is null
        group::Settled settled;
    };

    explicit Groups(std::string root);
    // Starts to read a group; what the node has kept is looked through too. false: it is open
    // already. Throws Error(Argument) for what is no address.
    bool open(Mailbox &mailbox, const std::string &address, const std::string &me, int64_t now);
    // Valid until the next call of anything here. nullptr: no such group is open.
    const Group *find(Mailbox &mailbox, const Vault &vault, const std::string &address);
    // Drops all keys and lists from memory: for a mailbox that was closed and a vault that is locked.
    void forget();

    // One call of Delivery::scan(). Made ahead of its batch, because what is written here on the
    // way in has to stay when the batch does not.
    class Reading {
      public:
        Reading(Groups &groups, Cache &cache, Mailbox &mailbox, const Vault &vault, int64_t now);
        ~Reading(); // after an exception the batch rolls back, so forget()
        // Whether the object was one of a group, and so nobody else's.
        bool broadcast(const CachedObject &object, const ObjectHeader &header);
        // Works in what was given since the last time. How many messages were stored.
        int settle();
        // A slice of what the scan had passed before a group or a key came.
        int catchUp(int budgetMs = 50);
    };
};
```

- `Delivery::scan` gets a last parameter `Groups *groups = nullptr`. `Client` owns a `Groups`, gives it to the scan and has `Groups &groups() const`. `Client::step` calls `forget()` when the mailbox is closed or the vault locked, and `StepReport::upToDate` is false while a group is catching up.
- Produces, in `tests/bmclient/group_world.h`, for the tests of all later tasks:

```cpp
namespace fake {
constexpr int64_t kHour = 3600, kDay = 86400;
// Somebody with an address and keys of their own, always the same for a name.
bmc::Identity person(const std::string &name);

// A group whose coordinator's program is the test itself: it makes the objects that the network
// would bring, without proof of work.
struct HandmadeGroup {
    bmc::Identity owner, coordinator;
    bmc::group::State draft; // what the next state says; its list has the owner alone at first
    HandmadeGroup(const std::string &owner, const std::string &title, bmc::group::Kind kind,
                  int64_t created);
    std::string address() const;                        // of the coordinator
    void letIn(const std::string &name, int64_t day);   // into the draft, by the owner
    void putOut(const std::string &name);               // of the draft
    // The draft gets a new number. The key of a private chan comes from the members at this moment
    // and stays while others come in.
    void nextChan();
    bmc::Bytes state(int64_t published);                // the draft as the next `rev`
    bmc::Bytes again(int64_t published) const;          // the last one, byte for byte
};
// A program with one identity, its vault, its mailbox and the store of its node.
struct Reader {
    Reader(const std::string &folder, const std::string &name);
    void get(const bmc::Bytes &object, int64_t received); // into the store of its node
    void read(int64_t now, int times = 3);                // bmc::Client::step()
    void restart();                                       // closes the mailbox, and all of it anew
    const bmc::Groups::Group *group(const std::string &address);
    std::string members(const std::string &address);      // of the settled list, "alice ben carol"
};
} // namespace fake
```

A vault costs 150 ms, a mailbox 80 ms: the vault of a person is made once for all tests, and each `Reader` has a mailbox and a store of its own.

- [x] **Step 1: Write the failing tests** in `groups_test.cpp`

```cpp
TEST(groups_follow_public)     // two states are in the store and scanned; then open(): after read()
                               // title, members, admins and `state->about` are those of the later;
                               // `banned` is nullopt; the chan is publicChan(...)
TEST(groups_live_state)        // a group is open and a state comes: the same at once
TEST(groups_private_member)    // ben opens a private group: list, `chan` key and address (the one that
                               // privateChan gives), title from the box
TEST(groups_private_stranger)  // zoe opens it: `state` null, `receives` false, no chan
TEST(groups_put_out)           // carol has rev 1, rev 2 with the next chan comes without her: her list
                               // is that of rev 1, `receives` false, one chan
TEST(groups_newer_wins)        // rev 2 comes before rev 1; two states with one rev: the lower sha256; a
                               // higher `created` over a higher rev
TEST(groups_said_again)        // first and last after three copies in any order; one row
TEST(groups_admin_of_public)   // ben, a member of a public group: `banned` is nullopt. In the next state
                               // he is an admin with a key: `banned` and who let whom in are known
TEST(groups_every_number)      // rev 1 to 5 with four numbers, all scanned before open(): four chans with
                               // the right addresses, the newest first; `catchingUp` and upToDate before
                               // and after
TEST(groups_no_post)           // the coordinator is subscribed to as well: no letter in Broadcasts; an
                               // ordinary broadcast of the same address is one
TEST(groups_restart)           // after restart() group() gives the same list without reading a thing;
                               // with the vault locked nothing is given, unlocked again it is
TEST(groups_other_mailbox)     // the same Client with another mailbox open: no group of the first
TEST(groups_failed_batch)      // the test makes a Reading and a Batch itself, gives it the state, settles
                               // and throws: the next step() finds the state all the same
TEST(groups_store_made_anew)   // the node's store is deleted and made again: the passes end, the group
                               // stays as it was, a new state comes in
TEST(groups_what_crashed)      // the hash of the state's object stands in the note, as after a crash: it
                               // is not read, now and after a restart, and the state after it is
TEST(groups_note_is_used)      // after a read() the note's file is there and holds 64 blanks
TEST(groups_title_stays)       // a later state with another title: the first one is shown
TEST(groups_no_group_no_change)// a mailbox without a group: scan() writes no row and no setting that it
                               // did not write before, and there is no file for the note
```

- [x] **Step 2: Run the tests of `groups_`** and see them fail.

- [x] **Step 3: Write `Groups`**

- Loading: for each group the rows, and the newest listed state, which is read again from its object with the content key of its row. No identity is needed for that. It is loaded again when `timesOpened()` says that another file is open.
- `broadcast`: finds the group by the tag (`Wire::tagOfAddress`), opens the object, and reads it as a state, with the key of `me` when there is one. A body that is no state of the group and no `group-recover` is not its business (`false`). Around the reading of the body stands `ReadingNote`, in the file `reading-<key id of the mailbox>` in the root. What it had left at the start becomes the setting `group-skip:<hash>` before the batch begins, and such an object is not read again.
- `settle`: stores the states, then the chans they give. A new chan gets a pass from 0 up to the last object that the scan has offered or passed, whichever is higher. A changed group is made again from its rows.
- `catchUp`: one pass at a time, in steps of 256 objects, until the time is up; for now only those of the coordinators' broadcasts. It settles at its end.
- P is the expiry less 28 days: `constexpr int64_t kStateLife` in `group_state.h`. (`lifeOf(Cmd::State)` is something else: the 4 days of the command that sends a state back.)

- [x] **Step 4: Run the tests of `groups_`**, then all of `bmclient_tests`. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): a program finds the states of its groups and keeps the keys of their chans`

### Task 5: Statements

What the owner, the admins and those who leave say in the chan changes the list at once.

**Files:**
- Modify: `bmclient/include/bmc/{group_store,groups}.h`, `bmclient/src/{group_store,groups,delivery}.cpp`, `tests/bmclient/group_world.h`, `tests/bmclient/{group_store,groups}_test.cpp`

**Interfaces:**
- Consumes: Tasks 3 and 4.
- Produces, in `GroupStore`:

```cpp
    // Whether a message with this id was taken or folded before.
    bool known(ByteView message) const;
    // A statement that came, with the id of its message. One that is there already gets the earlier
    // arrival. Whether anything has changed.
    bool addStatement(const std::string &group, ByteView message, const group::SeenStatement &said);
    std::vector<group::SeenStatement> statements(const std::string &group) const; // as they came
    void forgetStatements(const std::string &group, int64_t before); // by their time, milliseconds
    void setKey(const std::string &group, const std::string &person, ByteView encryption);

    // What was dropped because of who sent it: where to find it again, should they turn out to be
    // somebody who may say it.
    struct Dropped {
        std::string object; // the hash of the object; it stands here once
        std::string sender;
        group::Cmd cmd = group::Cmd::Chat;
        std::string chan; // its address; empty: it was sent to the coordinator
        int64_t arrived = 0;
    };
    void drop(const std::string &group, const Dropped &dropped);
    std::vector<Dropped> dropped(const std::string &group) const; // as they came
    // Who has something here, and what: without a row for each message.
    std::set<std::pair<std::string, group::Cmd>> droppedOf(const std::string &group) const;
    // Those of one sender and command, which are removed here.
    std::vector<Dropped> takeDropped(const std::string &group, const std::string &sender, group::Cmd cmd);
    void trimDropped(const std::string &group, int most = 20000); // the oldest go
```

- Produces, in `Groups::Reading`: `bool message(const CachedObject &object, const ObjectHeader &header)`, which `Delivery::scan` asks for a message (type 2, no acknowledgment) that no identity could open. `catchUp` does the passes of the chans too.
- Produces, in `HandmadeGroup`: `bmc::Bytes say(const std::string &who, bmc::group::Message message, int64_t time)` into the chan of the draft, `sayIn(number, ...)` into an earlier one, `tell(...)` to the coordinator, all with the life of the command and, for a statement without an `id`, a new one; and `bmc::Bytes copy(const bmc::Bytes &object)`, the same message as another object (another nonce).

- [x] **Step 1: Write the failing tests**

```cpp
TEST(groups_add_at_once)       // ben, an admin, adds dave: he is on the list with ben's name and the
                               // day; the next state has him and `applied` is empty: still once
TEST(groups_statement_ahead)   // in one scan and in two: a statement of carol, a member, comes before the
                               // state that makes her an admin: it counts then. Until then it is in
                               // dropped(), after that it is not
TEST(groups_leave_ahead)       // dave's `leave` comes before ben's `add` of an earlier time: he is out
TEST(groups_message_ahead)     // statements in chan 2 come before the state that gives its key, in the
                               // same scan and in an earlier one: they count in the end. The pass of a
                               // chan ends at the last object that was offered before its key came
TEST(groups_leave_public)      // sent to the coordinator: the owner's program puts the person out, also
                               // when the letter came before the group was opened and before any state;
                               // a member's program does not see it
TEST(groups_strangers)         // `remove` and `leave` of zoe, a chat of zoe: nothing changes, three
                               // rows in dropped()
TEST(groups_copy)              // a statement and its copy(), one day later: one statement, which arrived
                               // with the first, also when a pass finds the first after the copy
TEST(groups_arrival)           // `limits.add` is 3; 4 adds of ben arrive on one day and are read two days
                               // later: 3 count. `arrived` is the time of the node, not that of the scan
TEST(groups_wrong_group)       // a message in the chan that names another group, one with a subject:
                               // passed over, not in dropped()
TEST(groups_any_order)         // 10 random groups of 3 states and 12 objects: four readers get the
                               // objects in other orders, two in one scan and two in many, one of them
                               // with restarts: one list
TEST(groups_failed_statements) // the batch fails after a statement of a newcomer was taken out of
                               // dropped(): the next step() has it all the same
TEST(group_store_dropped)      // drop() of one object twice: one row; droppedOf(), takeDropped();
                               // trimDropped(3) of 5 leaves the last three, and those of another group
TEST(groups_old_statements)    // P moves on by 40 days: statements from before are gone from the store;
                               // a rescan of the store (another identity in the vault) brings the same
                               // list
TEST(groups_flood)             // 700 `add`s of one admin about 700 people, 700 chats of a stranger: all are
                               // read in the end, 50 people were let in
TEST(groups_letters_as_before) // a letter and a chat to the user, a message to a chan of the vault and
                               // a group's statement in one scan, all but the chat with an
                               // acknowledgment: each where it belongs, and one acknowledgment job
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the code**

- **The keys** that are tried on a message: the chan of the newest listed state; those of earlier ones for an object that expires at most 28 days and 7 days after `leftAt`; a chan with a pass during its pass; and the coordinator's when `me` is the owner. A message is opened with `Wire::decodeMessage`, which needs the address and the encryption key alone.
- **The owner** is known by the title: `coordinatorOf(me, title)` gives the group's address. It is worked out once for each loading and never stored. When the first title comes and shows it, `Row::letters` becomes a pass from 0 up to where a new chan's pass goes.
- A message with a subject, with a body that `readMessage` does not take, or that names another group is passed over. `readMessage` stands inside the note, as `readState` does.
- **Who may say what:** `add`, `remove`, `ban`, `unban`: the owner and the admins of the newest listed state. `leave`: who was a member in a state, is on the list, or has a stored `add` about them. `hide`, `unhide`: the owner and the admins on the list. `chat`, `post`: who is on the list. While no state is listed, nobody may say anything.
- **`settle`, in this order:** the states; then the statements, of which those are stored whose author may say them; then `settle(book)`. What somebody says who may not goes to `drop`. The other commands are nobody's in the chan and are passed over, as is what the chan's own address says.
- **What was dropped:** whenever the list or the state has changed, `droppedOf` shows who may say now what they have said. It is taken out, read again from the node's store and gone through in the same way, until nothing more comes. What the node has no more is gone. So in the end no row is left whose sender may say it, whatever was interrupted.
- What to do with the chats, posts and hides of those who may is Task 6; for now they are passed over.
- At the end `forgetStatements` with P less 35 days, a week more than the rules look at, and `trimDropped`.
- The public encryption key of whoever an `add` lets in, and of every member who writes, goes to `setKey`.
- When more than 4 MB of messages wait in memory, `message` settles by itself.

- [x] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): what admins say in the chan changes the list at once`

### Task 6: Chat, posts and what is folded

**Files:**
- Modify: `bmclient/include/bmc/{group_store,groups}.h`, `bmclient/src/{group_store,groups}.cpp`, `tests/bmclient/groups_test.cpp`
- Create: `tests/bmclient/groups_chat_test.cpp` (and in `tests/bmclient/CMakeLists.txt`)

**Interfaces:**
- Consumes: Tasks 4 and 5.
- Produces, in `group_store.h`:

```cpp
// A chat message or a post of a group.
struct GroupMessage {
    int64_t seq = 0; // its row
    bool post = false;
    std::string author, subject, body;
    int64_t time = 0;     // milliseconds: the moment it counts for, and its place in the chat
    int64_t arrived = 0;  // seconds
    bool unread = false;
    std::string hiddenBy; // who has folded it for everybody; empty: it shows
    Bytes id;             // SHA-256 of what its author signed
    std::string object;   // the hash of the network object it came in
};
// Messages that are not kept: one line for each person, day (of the moment) and reason.
struct GroupFold {
    std::string author;
    int64_t day = 0;
    bool post = false, former = false; // former: written while they were a member; else over a limit
    int count = 0;
};
```

- Produces, in `GroupStore`: `addMessage(group, GroupMessage)`, `addFold(group, id, object, chan, author, day, post, former)`, `group::Taken taken(group, author, post, moment)`, `std::vector<GroupMessage> messages(group, bool post)` by time and row, `std::vector<GroupFold> folds(group)`, `std::vector<std::pair<std::string, std::string>> foldedObjects(group, const GroupFold &)` (the hash of the object and its chan), `int unread(group, bool post)` without what is hidden, `void markRead(group, bool post)`, and for hiding `addHide(group, id of the message that says it, author, time, tag, hide or unhide, the ids it names)`.
- Produces, in `Groups`: `std::vector<GroupMessage> unfold(Cache &, Mailbox &, const Vault &, const std::string &group, const GroupFold &)`: what stands behind such a line, read again from the node's store and stored nowhere.

- [x] **Step 1: Write the failing tests**

```cpp
TEST(groups_chat_and_post)     // both taken, in messages(false) and messages(true) with their text and
                               // time; unread 1 and 1, markRead(chat) leaves the post
TEST(groups_own_is_read)       // what `me` wrote (on another computer) and what arrived before the group
                               // was opened here is not unread
TEST(groups_chat_of_a_day)     // 121 chats of one person in an hour: 120 and a fold of one; 6 posts: 5
                               // and one; 4 posts in the first week: 3 and one, but all 4 of the owner
TEST(groups_same_on_every_computer) // a computer that reads each hour and one that reads everything a
                               // week later fold the same number
TEST(groups_moment)            // `sent` a day in the future: at its arrival. `sent` before the expiry less
                               // the life: at that moment
TEST(groups_too_big)           // a chat of 4097 bytes: folded; the limit changed to 5000 by a state:
                               // the next one is taken, the first stays folded
TEST(groups_former)            // dave writes, is removed, and all of it comes after the `remove`: a line
                               // with `former`; what he writes later: in dropped() alone. He is let in
                               // again: that is taken
TEST(groups_chat_before_add)   // a chat of dave comes before the `add`: taken once he is in
TEST(groups_outsider)          // zoe has the chan's key and writes; the chan itself writes (anonymous):
                               // no message, no fold
TEST(groups_after_the_change)  // in the chan the group has left: a chat that expires 14 days after is
                               // taken, a second later not; a post 35 days
TEST(groups_three_weeks)       // a reader comes back after three weeks: three numbers, posts under each
                               // of them, all there once
TEST(groups_chat_copy)         // copy() of a chat, of a folded one: nothing new; after a rescan neither
TEST(groups_closed)            // a chat made after the closing is dropped, one from before is taken
TEST(groups_hide)              // a `hide` before and after its message; unread goes down; `unhide` with
                               // two ids brings both back; two at one time: the higher tag, then `unhide`
TEST(groups_hide_who)          // an admin's `hide` of the owner's message does nothing, also when it
                               // comes first; the owner's own does; a member's is dropped; when ben is no
                               // admin any more what he hid stays, a later one of his does nothing
TEST(groups_unfold)            // the texts behind a fold, in the order of time; after the node's store
                               // was emptied: none. Nothing is stored by it
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the code**

- After the statements of `settle` have come to rest, the other messages are judged in the order of their objects: `known` first, then `judge` with `placeOf`, `boss` being the owner or an admin on the list. `Take` stores, `Former` and `Over` fold. `Drop` goes to `drop` when the sender may not say it, and is the end of it when they may: another line of the rules is against it then.
- `time` is `sent` where `momentOf` is `sent / 1000`, otherwise `momentOf * 1000`.
- `unread`: the author is no identity of the vault, and the object arrived when the group was open here already.
- **Hiding:** every `hide` and `unhide` that `judge` takes is kept with the messages it names. What counts for a message is the last of them (time, then tag, then `unhide`), without an admin's `hide` when the author of the message is the owner. `hiddenBy` is written when a message comes and when a `hide` or an `unhide` does.
- Tables: `group_messages` (folded ones with an empty text and their reason, so that `known` finds them), `group_hides`. `known` looks at the ids of statements, messages and hides.

- [x] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the chat and the posts of a group, and what is folded`

### Task 7: The lines about the group itself

Everybody sees who came, who went and who did it: "@ben removed @dave".

**Files:**
- Create: `bmclient/include/bmc/group_lines.h`, `bmclient/src/group_lines.cpp`, `tests/bmclient/group_lines_test.cpp`
- Modify: `bmclient/include/bmc/group_store.h`, `bmclient/src/{group_store,groups}.cpp`, `tests/bmclient/groups_chat_test.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: `Book`, `Settled` of Task 1; `settle` of Tasks 5 and 6.
- Produces, in `group_lines.h` (namespace `bmc::group`):

```cpp
enum class Change {
    Added, Removed, Left, Banned, Unbanned, Appointed, Dismissed, Limits, Public, Private, Closed
};
struct Line {
    Change change = Change::Added;
    std::string person, by; // empty: nobody, or not known
    int64_t time = 0;       // milliseconds
    bool operator==(const Line &) const = default;
};
// What to say about the difference between two lists of a group. `book`: with which `is` was made.
// By time, then in the order of Change, then by person.
std::vector<Line> linesBetween(const Settled &was, const Book &book, const Settled &is);
```

- Produces, in `GroupStore`: `addLine(group, const group::Line &)`, `std::vector<group::Line> lines(group)` by time and row.

- [x] **Step 1: Write the failing tests**

| What happened | Lines |
|---|---|
| ben's `add` of dave counts | Added dave by ben, at the time of the `add` |
| a state brings dave, `by` says carol, no statement is known | Added dave by carol, at `first` of that state |
| the same for somebody who cannot open the box | Added dave by nobody |
| ben's `remove` counts, and in the next state it is done | Removed dave by ben, once |
| a state is without dave, nothing is known | Removed dave by nobody |
| dave's `leave` | Left dave, by nobody |
| ben's `ban` of dave, a member | Banned dave by ben, and no Removed |
| the ban of zoe, no member | Banned zoe by ben |
| the `unban`; a list without `banned` after one with it | Unbanned zoe by who said it; nothing |
| a state with carol as an admin, then without | Appointed carol, Dismissed carol, by the owner |
| an admin who is put out | Removed alone, no Dismissed |
| other limits; the other kind; closed | Limits, Public or Private, Closed, by the owner |

```cpp
TEST(group_lines_cases)    // the table, one case a row
TEST(group_lines_none)     // the same list twice; the days or the applied tags alone differ
TEST(groups_lines)         // through a Reader: opening a group whose five states came before gives no line,
                           // in one step and in many; `add`, `remove`, a state that takes both in: two
                           // lines, also after a restart
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the code**

Whom a change comes from: for Added the list says it (`Member::by`), and where that is empty the last `add` about the person that is `Done` or `Counts`. For Removed, Banned and Unbanned the last such statement about the person that asks for it, or for Banned the list. Who has left and was removed by nobody is `Left`. The time is that of this statement, or `first` of the current state. In `settle` of `Groups` the lines are made from the list before the call and the one after it, and only if there was one before. A line about a time before the group was opened here (`Row::added`) is not kept: how the first pass was cut into slices must not show.

- [x] **Step 4: Run the tests of `group_lines` and `groups_`**, then all. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the lines about who came into a group and who went`

### Task 8: Requests to get in, and a key that has leaked

**Files:**
- Modify: `bmclient/include/bmc/{group_store,groups}.h`, `bmclient/src/{group_store,groups}.cpp`, `tests/bmclient/CMakeLists.txt`
- Create: `tests/bmclient/groups_requests_test.cpp`

**Interfaces:**
- Consumes: Tasks 5 and 6.
- Produces, in `groups.h`:

```cpp
// Somebody who asks to get in. Their words stay in the node's store.
struct GroupRequest {
    std::string person;
    int64_t until = 0; // seconds: then it runs out
    std::string object; // the hash of the object it came in
};
    // Those who wait, the ones that run out first in front: not yet let in, refused or banned.
    std::vector<GroupRequest> Groups::waiting(Mailbox &, const Vault &, const std::string &group, int64_t now);
    // What they have written; empty when the node has it no more.
    std::string Groups::words(Cache &, Mailbox &, const Vault &, const std::string &group, const GroupRequest &);
    void Groups::refuse(Mailbox &, const std::string &group, const std::string &person);
    void Groups::refuseAll(Mailbox &, const std::string &group);
    // The number of the current chan of a private group, if somebody who was never a member under it
    // has written there more than a day ago and is still none. 0: nobody has.
    int64_t Groups::leaked(Mailbox &, const Vault &, const std::string &group, int64_t now);
```

- [x] **Step 1: Write the failing tests**

```cpp
TEST(groups_request_public)    // zoe asks in the chan: it waits at the owner's and ben's (an admin), not
                               // at dave's (a member) until he is an admin; words() gives them
TEST(groups_request_private)   // sent to the coordinator: it waits at the owner's
TEST(groups_request_passed_on) // `asks` of the coordinator and of the owner in the private chan: it waits
                               // at ben's until `until`; an `asks` of dave: nowhere
TEST(groups_request_rules)     // requests off; from a member; from somebody banned; an object that
                               // expires 7 days and 4 hours after its arrival: none waits
TEST(groups_request_again)     // a second one of zoe with a later expiry takes the place of the first,
                               // also of a refused one; an older one and a copy do not
TEST(groups_request_200)       // while 200 wait the next stranger is not taken, a second one of those
                               // who wait is; after refuseAll() there is room
TEST(groups_request_ends)      // it runs out; zoe is let in; zoe is banned: it waits no more
TEST(groups_request_no_words)  // the node's store has dropped the object: words() is empty, the request
                               // still waits
TEST(groups_leaked)            // a private group: zoe writes into the chan: 0 at once, the number after a
                               // day; 0 when she is let in meanwhile, for a member who was put out
                               // under this number, after the next number, and in a public group
```

- [x] **Step 2: Run them** and see them fail.

- [x] **Step 3: Write the code**

One table `group_requests` with one row for each group and person: the hash of the object, `until`, and the answer (none or refused). `until` is the expiry of a `request`, and for an `asks` what it says. `leaked` goes by the rows of `dropped()` with the current chan: a member under its number is who was one in a state with it or has an `add` about them. A `request` in the chan may be said by anybody where this program is the owner's or an admin's; elsewhere it goes to `drop`, and comes back when this program becomes an admin's. `judge` decides about a `request` in the chan and about an `asks`. For a `request` that was sent to the coordinator of a private group the rules are those of line 5 there with the owner's list. A newer one is one with a later `until`. Who is on the list or known to be banned does not wait, so nothing has to be done when they are let in. Refused rows go when their time is over.

- [x] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): who asks to get into a group, and whether its key has leaked`

### Task 9: The whole

Done by whoever runs the plan, not by a worker.

- [x] **Step 1:** A simulation outside the repository: random groups of up to 12 people over 60 days with states, statements, chats, posts, hides and requests, read by programs that are on at different times, get things in other orders and are restarted. All end with the same list, and with the same messages and folds where the document says so.
- [x] **Step 2:** Change one rule at a time in the new code and see a test fail for each.
- [x] **Step 3:** The tests of `group` in a build with `-fsanitize=address,undefined`; random and damaged bytes as the body of a state and of a message in the store.
- [x] **Step 4:** How long a scan of the store takes with 0, 10 and 50 groups.
- [x] **Step 5:** The build with Qt and the whole of CTest; `scripts/compat-check.sh`; `scripts/update-error-catalog.py --check`; `scripts/check-third-party-licences.py`.
- [x] **Step 6:** `docs/groups.md` ("does not send or read any of it yet") and `bmclient/README.md` say what is there now.

## What came out otherwise

Where this and a task above differ, this and the comments in the code count.

1. **What was dropped** (Tasks 4 to 6) comes back by one rule: its sender may say it now (`Groups::may`). Statements come first, and while some of a group still wait, its other messages are set aside as well. One call reads back at most 256 objects or 4 MB. A statement whose own time and expiry do not fit together is kept nowhere.
2. **The title** (Task 4) is the first one that this program has stored, as section 5 of the design says, and not the first in the order of the objects.
3. **Lines** (Task 7): who went out and by whose doing is what the statement of the second says that `wentOutAt` gives. If there is none, a state did it and the line names nobody. The last line about somebody always says what the list says. For that a line gets the time of the one before it when it would be earlier, and then it names nobody.
4. **Requests** (Task 8): `judge` also takes a `request` that was sent to the coordinator of a private group. A request ends as well when the person has gone out since they asked. An `asks` is stored in every member's program, but only the owner's and the admins' show who waits. `leaked` goes by what was dropped with the current chan, a day after it came. Whoever an `add` from that chan is about is no outsider.
5. **Known and left so:** two programs can differ in what they fold of somebody who came and went between two readings; a removal by a state that comes before the statement it has taken in is told without a name; a new admin reads old requests back by address, so of more than 200 others may wait there; the owner's program does not notice an outsider who writes nothing but a `request`.
6. **What the review of the whole changed.**
   - A message goes to the group that it names. A private state can name the chan of another group, so a message that opens with the key of a chan but names another group goes on to that one.
   - `group_chans` says whether a chan is that of a public state: two computers of the owner can make a private and a public state with the same number.
   - Each group knows how far the node's store was read with it. Version 0.9.0 and older move the checkpoint of a mailbox on without knowing about groups; what they have passed is read when the mailbox is bound to its store again.
   - Of one person's `leave`s a program keeps the 100 latest (`docs/groups.md`): a former member of a public group can send them without end.
   - A leaked key is told by the chan and not by its number, which begins at 1 again in a group that was made anew.
   - No row of a `hide` goes for its age. The node keeps objects for months, so a message can come long after the `hide` that names it. Of the rows whose message is not here a group keeps the 20,000 newest.
   - `Group::catchingUp` is worked out from what is in memory, so an idle step costs the same with 50 groups as with none.

## For the plans after this one

What goes out, and the coordinator:

- `me` is fixed at `Groups::open()`, so somebody who only follows a group cannot become a member of it yet, and a group can be neither closed here nor removed. `Groups` has no list of its groups; `GroupStore::groups()` has it.
- `Groups::resettle()` works the list out without the owner's answers (`group::Answers`), which the program of the owner needs.
- `GroupStore::setKey()` keeps the keys of the members, and nobody reads them yet. The coordinator needs them for the boxes of a state.
- Every scan of a mailbox has to be given its groups, as `Client::step` does. What a scan without them has passed is read again only when the mailbox is bound to its store.
- Whoever writes an `add` looks first whether the person is banned.
- The `until` of an `asks` is the expiry of the request that it passes on. A `request` is sent with its full 7 days.
- Nothing is sent and no state is made while a pass of the group is not at its end (`Group::catchingUp`), and the chan is looked at once more before a job is handed to the node.
- What `judge` dropped of somebody who is an admin now goes to `nextState` as `Ignored`. `applied` and `held` go into the draft before the state is written.

The app (step 5):

- `Session::lock()` has to call `client.groups().forget()`.
- `Groups::Reading::settle()` counts chats and posts only, so a page learns of a new list, a new line or a new request in another way.
- `Groups::unfold()` has no limit, and `GroupStore::messages()` reads every row of a group.
- "Removed" without a name is also what a program shows of somebody who left through the coordinator, so the words have to be neutral: "@dave is no longer in the group".
- One notification for requests until their list was opened, and one warning about a leaked key for each number of the chan.
