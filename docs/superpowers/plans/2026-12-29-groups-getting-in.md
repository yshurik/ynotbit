# Groups: getting in, and getting a group back (implementation plan)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The owner and the admins let people into a group, by an invite or after a request, and an owner gets a group back on another computer, after a long silence or from an old copy of the mailbox. All of it in the core, tested without a window.

**Architecture:** What two people tell each other about a group (`invite`, `accept`, `key`) is a third kind of letter beside letters and chats: it has rows of its own, `Delivery` brings it to its reader as it brings any letter, and a hook of the scan reads it, so it never shows as mail. Everything else goes through the outbox that is there: a request, an `asks`, the `owner` message, the question to the members and their answers are rows that `Groups::tick` makes, sends and ends. How a group goes on after a gap, and how two lists become one, is worked out by pure functions beside `planNext`.

**Tech Stack:** C++20 without Qt (`bmclient/`), SQLCipher, the groups code of step 3 and of the first two parts of step 4 (`bmc::group`, `bmc::Groups`), the harness `bmc/test.h`, CTest.

**Spec:** `docs/groups.md` is the exact format and the rules. `docs/superpowers/specs/2026-12-18-group-chats-design.md` says why (sections 5 to 9, 12, 14 and 16). This is the third of three plans for step 4 of its section 17. The first was about what comes in ([2026-12-24-groups-reading.md](2026-12-24-groups-reading.md)), the second about what goes out ([2026-12-24-groups-sending.md](2026-12-24-groups-sending.md)); its sections *The outbox* and Task 6 hold here too.

## Global Constraints

- **`docs/groups.md` decides**, and after it the design. If a task and one of them disagree, or both leave something open that changes what is sent, stored or shown, stop and report it. No task changes these documents, `tests/group_vectors.py` or the vectors.
- No Qt, nothing in `src/` or `bmbot/`, no new thread.
- **What goes into a chan, and what the coordinator says, waits until `Client::step` was told that the program has caught up with the network**, and so does a `key`. An `invite`, an `accept`, a `leave` of a public group and a `request` to the coordinator do not wait. What a member gives back to the coordinator does.
- **Nothing of the private time goes into a public chan.**
- **Nobody gets in without a word of the owner or an admin in their own program**: an invite that they wrote, or an *Allow*. What others send never makes an `add`.
- **A program in which `Groups::takeLetters(true)` was not called behaves as before**: an invite is a letter in the Inbox. The app calls it from step 5 on, the bots never.
- Only an `invite`, an `accept` and a `key` ask for an acknowledgment. Nothing is published for a message to a group or to its coordinator.
- **Nothing that comes from the network makes this code throw.** Errors of the mailbox or the node's store throw as they do today and roll the batch back.
- A mailbox without a group behaves as before: the same rows, the same jobs, no measurable work per step. An idle step with groups reads no row of them.
- Nothing is removed from the mailbox by itself but what this code has written for itself. `Groups::remove()` is for the user's own word.
- The core throws `Error(Code::..., "...")` for its caller's mistakes. No `require(..., "...")` and no `runtime_error("...")` in new code: that text would go into the translation catalogue (`python3 scripts/update-error-catalog.py --check` stays silent). Why something waits, was not sent or did not work is an enum, never a text.
- Private keys and content keys live in `Secret`, or are wiped before the memory goes back.
- Times: `sent` and `time` of a message are milliseconds, every other time is in seconds. The day is a UTC day.
- Text in the tests that is not ASCII is written as bytes. No committed test asks for the time of day or measures time. Lines changed or added are formatted with the repository's `.clang-format`. Comments say why, in short plain English sentences. No em dashes.
- Work on `feature/groups-getting-in`. Stage named paths only. Nothing is pushed or merged.

A Qt-free build is enough for all tasks: `build-core` in the worktree is one. "Run the tests of X" means `cmake --build build-core --target bmclient_tests && build-core/tests/bmclient/bmclient_tests --filter X`. The last step of every task runs all tests of the core.

## Review Focus

1. Somebody hostile writes: a stranger, somebody who was put out, a member who is no admin. Invites, `accept`s with a token that is not theirs, `key`s, `asks`, `owner` messages and old states: nobody gets in, no list changes by them, and nothing of ours goes out again and again. (Tasks 2, 3, 4, 7 and 8)
2. Things come in another order, twice or weeks late: a `key` before its state, an `accept` after the removal, an answered invite in a new scan, an old state after a newer one. (Tasks 2, 3, 7 and 8)
3. The program is stopped between any two writes. One `accept` gives one `add`, one press of *Go on* one state, and a restore goes on where it was. (Tasks 1, 3, 4, 7 and 8)
4. The owner's mailbox is an old copy, or the group has been silent for a month: nothing is published and nothing goes into the chan before the members have been asked. (Tasks 7 and 9)
5. The message of a group is shown to somebody as a letter, counts as unread, or makes its sender a contact. (Tasks 1, 2 and 5)

## What is there already

- The outbox (`GroupOut`, `GroupStore::addOut/outs/setOut`), the look at a group (`Groups::Sending::look`), `make()`, `mayGo()`, `handedOver()` and `rejected()`, the statements (`Groups::say`), the coordinator's part (`groups_running.cpp`: the state row, the orders, `planState`, `makeState`). `Sending::coordinatorOf()` gives the coordinator's public keys from its newest broadcast, `whereTo()` says where a row goes.
- `Delivery::plan()` goes through `Mailbox::outbox()`: it asks for the reader's key, makes the acknowledgment and the message, and after four days tries again, three times. `Delivery::retry()` starts the whole scan again (`Mailbox::advance(0)`) and takes the time of day.
- `Delivery::scan()` opens a message with the identities first. What none of them opens goes to `Groups::Reading::message()`.
- `readInvite`/`writeInvite`, `readMessage`/`writeMessage` for every command, `readRecover`/`writeRecover`, `readState` with a content key (`Opener::content`), `goneOnWithout`.
- `Groups::Reading::broadcast()` knows a `group-recover` and does nothing with it. Of what was sent to the coordinator only a `leave` and a `request` are kept, and `waiting()`, `words()` and `refuse()` are there for requests.
- The coordinator does nothing while the newest P is 28 days old or more, and an order with `takeOver` is refused.
- `tests/bmclient/group_world.h`: people by name, `HandmadeGroup`, `Reader`, `Run`, `goOn()`, `handOut()`, `outbox()`.

## Letters about a group

`invite`, `accept` and `key` go from person to person. Each is a row with an id that begins with `group-`, beside the letters and the chats. `Delivery` treats it like a letter: it asks for the reader's public key, wants an acknowledgment if that key says so, and tries again when four days are over, three times. So the last object ends 16 days after the first was made. It is in no folder, `Mailbox::outbox()` and `Mailbox::outgoing()` for others do not have it, and it has no delivery events.

On the way in the hook of the scan takes them out of the mail, after the acknowledgment has gone out as for every letter: a body that `readMessage()` takes, with an empty subject, and a letter whose last line is an invite that waits here from then on or that is here already (Task 2; every other one stays a letter, because an answer can quote an invite at its end). What is taken is never stored as a message, never counted and never makes anybody a contact or a subscription, also when nothing comes of it.

## What a program says by itself

These are rows of the outbox too. No user has written them, so none of them fails: when the reason for one is gone, it goes.

| Row | From, to | Lives | It goes when |
|---|---|---|---|
| `asks` | the owner into the private chan | 7 days | it has come back, its request waits no more or was made anew, or the group takes no requests any more |
| `owner` | the coordinator to the owner | 28 days | it has come back |
| the question, no command, with the body of `writeRecover()` | a broadcast of the coordinator | 28 days, and again | the group goes on |
| the answer, `state` | a member to the coordinator | 4 days, and again until 12 days after it was written | the coordinator has that state or a newer one |

An `asks` and an `owner` that were handed over an hour ago and have not come back are lost: the row goes, and the next look makes another one if it is still wanted. All four wait for the network. A row without a command and without a body is a state, as before.

## The owner's program while the group is silent

The owner's program *runs* a group when it has the coordinator's keys and no server runs it. A group that it runs is **silent** while it has no state (after a restore), or while the last P of its newest state is 28 days ago or more. It is not silent while its creation waits, and a closed group never is.

While it is silent, nothing goes into the chan: chats, posts, statements, hides and `asks` wait with `Why::Members`, `mayGo()` says no for them, and orders wait with the same. No state goes out, no public key is asked for, no `owner` is said and nobody is let in. The members are asked for a newer state (Task 7). As soon as a state is there that is not that old, everything goes on as ever.

---

### Task 1: Letters about a group

**Files:**
- Create: `bmclient/src/groups_people.cpp`, `bmclient/src/group_store_people.cpp`, `tests/bmclient/groups_letters_test.cpp`
- Modify: `bmclient/include/bmc/records.h`, `bmclient/include/bmc/mailbox.h`, `bmclient/src/mailbox.cpp`, `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store.cpp`, `bmclient/include/bmc/groups.h`, `bmclient/src/groups_sending.cpp` (`mayGo`, `look`), `bmclient/src/delivery.cpp`, `tests/bmclient/group_world.h`, both `CMakeLists.txt`

**Interfaces:**
- Produces:

```cpp
// GroupStore. A letter about a group from one person to another. The mailbox delivers it as it
// delivers a letter, and no list of letters has it.
struct Letter {
    enum class What { Invite, Accept, Key };
    std::string id; // "group-" and a uuid: addLetter() gives it
    std::string group, from, to, subject, body;
    What what = What::Invite;
    Bytes of;          // of a key: the SHA-256 of the state that it opens
    std::string state; // of the delivery, as in OutboxItem
};
std::string addLetter(const Letter &letter, int64_t now); // its first four days begin
std::vector<Letter> letters(const std::string &group) const; // without the bodies, in their order
void forgetLetters(int64_t now); // those whose last try ended 30 days ago

// Mailbox, for Delivery: those whose delivery is not over, in the form of outbox().
std::vector<OutboxItem> groupLetters() const;
// Another try: until `expires`, with another acknowledgment object of the same token, as retry()
// does it. The scan does not start again.
void renewLetter(const std::string &id, int64_t expires);

// Groups. Whether this program shows groups. Only then are invites, and what people tell each other
// about a group, taken out of the mail. false when it starts.
void takeLetters(bool takes);

// Groups::Reading. A message that an identity of the vault has opened, and no chan. true: it is
// about a group, so it is no mail. It also works in a mailbox without groups.
bool letter(const DecodedEnvelope &read, const CachedObject &object, const ObjectHeader &header);
```

`OutboxItem` gets `bool group = false`. The functions of `Mailbox` that tell a chat by its id (`outgoing`, `setDelivery`, `setAck`, `setObjectHash`, `acknowledge`, `cancel`, `recordMilestone`) know the third kind, by one helper that names the table of an id.

- `Delivery::plan()` and `takeKey()` go through these letters as well. When the four days are over, `plan()` renews one that was renewed less than three times, by the time that it was given, and else sets it to `expired`. One that has failed (the node refused the object, the identity is not in the vault) is renewed at the end of its four days too: nobody is there to press *Retry*. What `groupLetters()` gives of a `key` holds a content key, so `plan()` wipes it.
- A look at a group forgets the letters whose last try ended 30 days ago (`forgetLetters()`).
- `processJobs()` ends a job whose letter is gone, and asks `Groups::mayGo()` before the object of such a letter is written for the node; without `groups` none goes. `mayGo()` is true here for an `invite` and an `accept` of a group that is open here, and for a `key` also only while the program has caught up. Task 3 adds the rest.
- The hook stands in `Delivery::scan()` behind the job of the acknowledgment and `noteRelease()`, for what no chan was sent and what no service address gets. It notes the object while its body is read, as `hear()` does. One that ended the program once is not read again: it stays the letter that it is today, so nothing is lost. In this task the hook says what is no mail and does nothing with it.
- The rows go with their group (`ON DELETE CASCADE`), as those of all new tables that name an open group. New columns of tables that are there come with a look at `pragma_table_info`, as in `GroupStore::migrate()` now.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_letters_goes)    // alice's program writes to dave, whose key it does not have: getpubkey, his key, the
                             // letter, his acknowledgment: `acknowledged`. It is in no folder, not in outbox(), not
                             // unread, and there are no delivery events
TEST(groups_letters_again)   // nobody answers: another object after 4, 8 and 12 days, each with an end 4 days later,
                             // on day 16 `expired`. The checkpoint never goes back
TEST(groups_letters_refused) // the node refuses the first object: another one when the four days are over
TEST(groups_letters_gone)    // the row of a letter is deleted while it is mined, and while it waits for the node: its job
                             // ends, nothing is left in `publish`, and other letters and chats go on
TEST(groups_letters_taken)   // with takeLetters(true): an accept, a key, an owner, a chat sent to a person, an accept
                             // about a group that nobody knows, an invite: no letter, no unread, no pending
                             // subscription, and what asked for an acknowledgment got one
TEST(groups_letters_mail)    // with takeLetters(true) these stay letters: an accept with a subject, a letter with an
                             // invite in the middle, one with a damaged invite, a chat between people, a message to a
                             // chan of the vault, a service's answer
TEST(groups_letters_skipped) // the program ended while it read such a letter: after the next start it is in the Inbox
TEST(groups_letters_off)     // without takeLetters() all of groups_letters_taken are letters in the Inbox
TEST(groups_letters_gates)   // without groups in Delivery::tick nothing of them is handed over; a key waits for the
                             // network, an invite and an accept do not
TEST(groups_letters_stopped) // stopped after every step: one letter is taken in the end
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): letters about a group go from person to person, and are no mail`

### Task 2: Invites and what becomes of them

**Files:**
- Create: `tests/bmclient/groups_inviting_test.cpp`
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/groups_people.cpp`, `bmclient/src/group_store_people.cpp`, `bmclient/src/group_store.cpp`, `bmclient/src/groups.cpp`, `tests/bmclient/group_world.h`, `tests/bmclient/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1.
- Produces, in `bmc/groups.h`:

```cpp
// Somebody who was invited from this program and has not answered yet.
struct GroupInvited {
    std::string person;
    int64_t until = 0;     // seconds: then the invite has run out
    bool received = false; // their program has the letter
};
// An invite that has come here: one for each letter.
struct GroupInvitation {
    enum class State {
        Waits,  // for the user. When it has run out, or the identity is on the list by now, it can
                // only be declined
        Joined, // the user has joined, and the group has not let them in yet
        NoRight // the same, and whoever invited them may not let anybody in
    };
    int64_t row = 0;                // of the mailbox: join() and decline() know it by this
    std::string subject, words;     // of the letter, without the line about the group
    std::string group, title, name; // as that line says it; name: empty for none
    group::Kind kind = group::Kind::Private;
    std::string me, inviter; // which identity is invited, and by whom
    int64_t until = 0;       // seconds
    State state = State::Waits;
    bool received = false;   // the inviter's program has the answer
};

// Invites somebody. `subject` and `words` are what a program without groups shows of the letter; the
// line about the group is put under them. Throws Error(State) for who is neither the owner nor an
// admin, for a closed group, and for somebody who is on the list or banned, and Error(Argument) for
// what is no address and for an address of this vault.
void invite(Mailbox &mailbox, const Vault &vault, const std::string &group,
            const std::string &person, const std::string &subject, const std::string &words,
            int64_t nowMs);
std::vector<GroupInvited> invited(Mailbox &mailbox, const Vault &vault, const std::string &group,
                                  int64_t now); // the latest first
void uninvite(Mailbox &mailbox, const std::string &group, const std::string &person);
// Private: the delivery of a letter ends, with its jobs and what the node would still send of it.
// Nothing for one that is over.
void endLetter(Mailbox &mailbox, const std::string &id);

// The newest first.
std::vector<GroupInvitation> invitations(Mailbox &mailbox, const Vault &vault, int64_t now);
// Takes part in the group from now on as the identity that was invited, and tells the inviter.
// Throws Error(State) when the invite has run out or does not wait any more, and when another
// identity takes part in the group already.
void join(Mailbox &mailbox, const Vault &vault, const GroupInvitation &invitation, int64_t nowMs);
void decline(Mailbox &mailbox, const GroupInvitation &invitation);
```

**The sender's side.** Each invite has a new token and a row with the person, the moment and its letter. An earlier one to the same person stays good, as either letter may be the one that is answered. An invite can be answered for 14 days, and `invited()` has each person once until then, unless they are on the list or banned. `uninvite()` ends the letters and makes the tokens unknown. Rows go 28 days after they were written. A look at the group ends the letters of invites to whoever is on the list or banned by now, and all of them once the group is closed.

**The reader's side.** One row for each letter: the identity, the group, the inviter and the token name it. It keeps all that the letter says, and the SHA-256 of its subject, a line break and its whole body. `until` is 14 days after the earlier of its arrival and its signed end less 4 days. The first line that fits:

1. The token is that of such a row: when it is the same letter, which is one with the same SHA-256, it is taken, and nothing changes. With other words it is not taken. So neither the second object of a letter nor a new scan brings back what was answered, and whoever quotes an invite below new words, the inviter too, has written a letter.
2. It has run out, or is about a group in which this identity is on the list here, or is by this identity itself: not taken.
3. 50 invites that have not run out wait here whose inviters are not in the address book, and this inviter is not in it either: not taken.
4. It is among the mail already, by the id that it has there or by the one that is signed in it: not taken. The 51st invite stays a letter, and when a new scan meets it again there may be room by then. A letter that the user has erased is not there, and nothing stands against its invite.
5. Otherwise the row is written, and waits: taken.

What is not taken stays the letter that it is, for `letter()` says false. Somebody who answers an invite with a program that quotes below its own words sends a letter whose last line is that invite, and it goes to whoever wrote it, who is on the list. Nobody's words may be lost, so the row keeps the words of the letter too, and what waits stays until the user declines it: also when it has run out, and when the identity is on the list by now because of another invite.

A row is over when the user has declined it, and when it was joined and the identity is on the list. Its subject, its words, its title and its name go then, and what names it stays for good: the node keeps objects for 90 days, or as long as the user has set, and a new identity has them all read again. That is a small row for each click of the user.

`invitations()` has the rows that are not over. One that was joined stays `Joined` until the identity is on the list or the user declines it, however long that takes; `decline()` takes its answer back, as far as that has not gone out. The `accept` ends once the identity is on the list.

**One identity of a vault takes part in a group.** So `join()` throws `Error(State)` while another one is on the list here, while another one has joined and waits to be let in (that one can be declined), and while a `leave` of another one still has to go out, for what the user has said is not dropped without a word. These checks are a function of their own, `checkPart()`, that Task 4 uses too.

An answer that has gone out lets its identity in, whatever becomes of the card. So when the user declines a joined invitation whose `accept` was handed to the node, the row keeps the id of that `accept`, and `checkPart()` refuses another identity until 14 days after `until`. That is 28 days after the invite was written or later, and no `accept` of it counts then (Task 3).

`join()` writes in one commit: the group, opened with the identity (or the identity is set where the group is only read or where the one that is set is not on the list), the `accept` with the token, and that the row is joined. The title of the letter is the inviter's word: the group has none until a state tells it. The part that sets the identity is a function of its own, `takePart()`, that Tasks 4 and 5 use. It checks nothing, for in Task 5 the owner takes the place of whoever had it. It opens the passes over the broadcasts and over what was sent to the coordinator again, so that every state that the node has is read with the new key.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_inviting_letter)    // alice invites dave: the letter has the subject and the words, and its last line reads
                                // back as the group, its title, name, kind and token. invited(): dave, until day 14,
                                // `received` once he has acknowledged it. On the list, or on day 15: nobody
TEST(groups_inviting_refused)   // every case of the text above, also by a plain member
TEST(groups_inviting_taken_back) // uninvite() while a letter waits for dave's key, while it is mined, while it waits for the
                                // node and after it went out: no object of it goes out later, nothing is left in
                                // `publish`, and invited() has nobody
TEST(groups_inviting_over)      // three letters nobody has acknowledged: dave is let in by ben, erin is banned, the group is
                                // closed: each ends, and nothing of it goes out again. So does the accept of whoever is
                                // on the list
TEST(groups_inviting_waits)     // dave sees one invitation with all that it says, the words too; no letter, no contact, no
                                // pending subscription. The same letter in another object, and all objects read again
                                // from the first one: still one. A second invite by alice with other words: two
TEST(groups_inviting_answers)   // declined: gone, also when the last object of the letter comes on day 15 and after a new
                                // scan on day 80; a new invite waits again. Joined: `Joined`, an accept with the token goes
                                // to alice, the group is open with dave. Joined twice: State. `received` when alice's
                                // program has it. On the list: gone, also after a new scan on day 80
TEST(groups_inviting_quoted)    // dave's program knows no groups. He answers with a letter that has the invite at its end,
                                // below a line of dashes: it is in alice's Inbox, unread, word by word. He sends the same
                                // on to erin: she has an invitation with all these words
TEST(groups_inviting_quotes_itself) // alice writes to dave again, with the line of her first invite below new words: it is in
                                // his Inbox, unread, word by word, whether that invitation waits, was joined or is over,
                                // and nothing changes about it. The same after a new scan
TEST(groups_inviting_runs_out)  // day 15: it is still there, join() throws State, and it takes none of the 50 places.
                                // Declined: gone. One that was joined and never answered is there on day 60, and can be
                                // declined
TEST(groups_inviting_two)       // alice and ben both invite dave: two invitations; he joins by one of them. Once he is
                                // on the list it is gone. The other one is there with its words: join() throws State, and
                                // declined it is gone
TEST(groups_inviting_second)    // two identities of dave are invited. Joined as the first: State for the second. The first is
                                // declined: its accept does not go out any more, and the second joins
TEST(groups_inviting_left)      // dave has left, and the leave has not gone out: State for his other identity, and the leave
                                // goes out. Then the other one joins
TEST(groups_inviting_strangers) // 50 of strangers wait: the 51st is a letter in the Inbox, one of a contact is an
                                // invitation; one is declined: the next stranger's is taken
TEST(groups_inviting_follower)  // dave reads a public group; he joins by an invite: the same group with him, and what
                                // it had is still there. With another identity of his on the list: State
TEST(groups_inviting_private)   // dave has opened a private group by its address, as nobody. A state comes that has him, and
                                // it is closed. He joins by an invite: it is read again with his key, and opens
TEST(groups_inviting_wrong)     // an invite to a member, by oneself, about an address that is no coordinator's, with an
                                // end 28 days ahead, with a token that was there from somebody else: what the text says,
                                // and nothing throws
TEST(groups_inviting_stopped)   // stopped after every step of a join: one group, one accept, one row
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): somebody is invited to a group, and answers`

### Task 3: Letting in, and the key

**Files:**
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/groups_people.cpp`, `bmclient/src/group_store_people.cpp`, `bmclient/src/group_store.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `tests/bmclient/group_world.h`
- Test: `tests/bmclient/groups_inviting_test.cpp`

**Interfaces:**
- Consumes: Tasks 1 and 2, `Groups::say`, `group::wentOutAt`, `GroupStore::StateRow::content`.
- Produces: `bool Groups::letIn(Mailbox &mailbox, Entry &entry, const std::string &person, const group::PublicKeys &keys, int64_t nowMs)`: says the `add`; false when the list does not let it be done. Task 4 uses it. And one function that says whether a group is silent, as *The owner's program while the group is silent* has it: Tasks 4, 5 and 7 use it.

**An `accept`** is noted with its invite as it comes: the sender's two public keys and the end of its object. It counts only from the person whose token it is, and the first one stays. A look carries it out, once caught up and not silent, ahead of the rows, so that the `add` goes out in the same look. The first line that fits:

1. It is 28 days since the invite was written, or the group is closed: refused. Nobody is told.
2. This identity has said an `add` about them since the invite, whatever has become of it: done.
3. The newest state is closed to this identity: the `accept` stays, for this program does not know the list.
4. The person is on the list, as somebody else has let them in: the `accept` stays. If it turns out that they had left before they answered, it lets them in again.
5. This identity is neither the owner nor an admin, the person is banned, they were put out at the moment of the invite or later, or they have left since they accepted it (`outSince`, below): refused.
6. The `add` is said, with the keys of the `accept`. When the list does not let it be done, for a removal from before the invite is in no state yet or the group is full, the `accept` stays. Else it is done, in the same commit.

What stays is tried again by the next looks. The 28 days are those for which a statement counts, so no removal since the invite can have been forgotten. The token is used up by 1, 2, 5 and 6 alike. One look says ten `add`s at most, and the next tick goes on.

`outSince(book, settled, who, put, went)` in `group_book.h` says whether somebody was put out at `put` or later, or went by themselves at `went` or later. What was said tells it: a `remove` or a `ban` about them that counts or is done, and every `leave` of theirs, each with its time. A ban that was lifted since then counts too: whoever lifts it can invite again. Only when no such word is known here, or when somebody has said an `add` about them after the last one, whatever has become of that, do the states tell it (`wentOutAt`): an undo puts people out without a word about them, and takes back the `add` that had let them in. For `wentOutAt()` a state that was made before its program had heard the word brings them in once more, and the next one puts them out: that is right for their chats, but here it would refuse an invite from after the word. `stillWaits()` of a request goes by the same function, with the moment when it was written for both.

**The `key`.** One rule for all who were let in from here, whether by an invite, by *Allow* or by an `add` that goes out again: at the end of a look, once caught up, in a private group that is neither closed nor silent and has `history`, whose newest state is listed, for everybody whom a statement `add` of this identity is about that counts or is done, who is on the list, and whom the newest state does not have as a member: one `key` with the content key of this state. One, that is, for each state and person: `letters()` knows them. Any other `key` that is not over ends, as when the person has been put out, or a newer state has come. `mayGo()` asks the same once more. While the `add` waits for the owner, and without `history`, there is no `key`: the next state lets the person in.

**A `key` that comes** is for a group that is open here with the identity that it was sent to, else it is nothing. If the state that it names is here and listed, it is nothing either. When that state is here with a closed box and still has its object, the content key is tried on it at once; when it has given that up to a newer state, the `key` is nothing. When the state is not here yet, the `key` waits for it with its sender, at most 20 for each group, and the oldest goes; it is tried when the state comes, and goes then. It counts only when it opens the box and its sender is the owner or an admin of the state that it opens. Then the state is taken in with its list and its chan, as if the identity had opened it. If the box opens and the sender has no right, the state stays closed, and the joined invitation of this sender says `NoRight`.

In a public group the state says it by itself: `invitations()` gives `NoRight` for an inviter who is neither the owner nor an admin in the newest one. While the newest state is closed to the identity it says nothing: the list that is here is from the time before they were put out.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_letting_in)       // ben, an admin, invites erin; she joins; alice, the owner, is off: erin gets the key,
                              // is on the list at ben's, carol's and her own, reads what was written before under this
                              // number and writes. A day after alice is back a state has her, and no more keys go
TEST(groups_letting_public)   // the same in a public group: no key goes out. By an inviter who is no admin there: NoRight
TEST(groups_letting_history)  // without `history`: no key; the next state (a new number) lets her in, and what was
                              // written before stays closed to her
TEST(groups_letting_refused)  // every case of line 2, with an invite written 28 days ago and one a second earlier
TEST(groups_letting_token)    // mallory sends an accept with erin's token, erin one with a token of nobody, erin the
                              // right one twice: one add, for erin
TEST(groups_letting_removed)  // ben invites erin, alice bans her or removes her, erin joins: nothing. Removed before the
                              // invite: she gets in
TEST(groups_letting_limit)    // ben has let in his 50 today: the add waits for alice, and no key goes. alice allows it: the
                              // next state has erin, and again no key goes
TEST(groups_letting_moves)    // the number changes before a state has erin: ben's add goes out again, and a key for the
                              // new state with it; the former key ends if it has not gone out
TEST(groups_letting_gone)     // erin is put out while the key waits for her public key: it never goes
TEST(groups_letting_offline)  // the accept comes while ben has not caught up: nothing; then the add and the key
TEST(groups_key_early)        // the key comes before its state, and before erin's node has anything of the group: it
                              // waits; the state comes: open. 20 others in between: it is gone, nothing breaks
TEST(groups_key_wrong)        // from a member who is no admin: closed, NoRight. With another key, for a state that is
                              // open, for an unknown group, to another identity, from one who was an admin of an
                              // earlier state: nothing, and none of them waits when the state is here
TEST(groups_key_older)        // the key of a state that a newer closed one has followed: nothing. One that waits for a
                              // state which comes behind a newer one: that one opens, with its chan
TEST(groups_letting_stopped)  // stopped after every step: one add, one key, and erin is in
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): who has accepted an invite is let in, and gets the key`

### Task 4: Asking to get in

**Files:**
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/groups_requests.cpp`, `bmclient/src/groups_people.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_saying.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `bmclient/src/groups_running.cpp`, `bmclient/src/group_store.cpp`, `bmclient/src/group_store_out.cpp`, `tests/bmclient/group_world.h`
- Test: `tests/bmclient/groups_requests_test.cpp`

**Interfaces:**
- Consumes: Tasks 2 and 3 (`checkPart`, `takePart`, `letIn`, the rule of the `key`).
- Produces:

```cpp
// Asks to get into a group that is open here, as this identity, which takes part from now on. Gives
// the row of the outbox. Throws Error(State) while no state is here, when the newest one is closed or
// takes no requests, when an identity of this vault is on the list, and while a request is on its way;
// Error(Argument) for an identity that the vault does not have or that is a chan, and for words that
// no program takes.
int64_t ask(Mailbox &mailbox, const Vault &vault, const std::string &group, const std::string &me,
            const std::string &words, int64_t nowMs);
// Lets in somebody who waits (waiting()). They wait no more. Throws Error(State) when they do not
// wait, when the node has their words no more, and when the list does not let it be done.
void allow(Cache &cache, Mailbox &mailbox, const Vault &vault, const std::string &group,
           const std::string &person, int64_t nowMs);
```

  `GroupOut::Why` gets `NoAnswer` (a request whose 7 days are over). `again()` takes a request that has failed too.

**A request** is a row like a chat, with the kind that the group has. In a private group it goes to the coordinator (`whereTo()`) and does not wait for the network, but for the group's own passes: a state that the node had already may have this identity in it. In a public one it goes into the chan, once caught up. It goes out once. The first line that fits: the identity is on the list: the row goes. It has failed: nothing. It is out and its object has ended: failed, `NoAnswer`. The group is closed, or takes no requests any more: failed, `Closed` or `Gone`. It was written while the group was private, and that is public now: failed, `Public`. Its object is made and goes out like that of a chat, without limits. It never counts as lost.

**`asks`.** The program that runs a private group with at least one admin besides the owner passes on each request that waits (`stillWaits`) and is not refused, once and while the group takes requests: a row with the person, their two public keys and their words, read from the object of the request, and the request's `until`. A row that has not gone out yet is made anew when the person has asked once more. The mailbox keeps for each person until when the last `asks` about them runs that has come from the chan, or its request if that ends earlier, and nothing is passed on about them before that. So neither the owner's other computer nor a person who asks every hour makes a second one. At most 20 a day (UTC) are made, a number that the mailbox keeps.

**`allow()`** reads the object once more, as `words()` does (one function gives the words and the keys for both), says the `add` and marks the request as answered. For a `request` it also keeps what the sender's public key says about the work that they want, as the scan does for a letter, so that the `key` can go out at once. For an `asks` nobody has told that, and `Delivery` asks for the key.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_asking_private)   // erin opens the address of a private group and asks: her request goes to the coordinator
                              // while she has not caught up, and nobody else can open it. alice sees her and her words;
                              // alice allows: add, key; erin is in, and the row is gone
TEST(groups_asking_public)    // into the chan once caught up; the owner and the admins see it; ben allows; two of them
                              // at once: one member
TEST(groups_asking_refused)   // every case of the text above
TEST(groups_asking_member)    // erin is on the list, on a new computer: ask() before the state was read with her key:
                              // the group opens and nothing goes out
TEST(groups_asking_no_answer) // 7 days: NoAnswer; again(): a new request with the same words
TEST(groups_asking_switch)    // private to public while it waits: Public. Requests turned off while it waits: Gone.
                              // Closed: Closed
TEST(groups_asking_passed_on) // ben and carol are admins: one asks in the chan, with erin's words and her `until`; ben
                              // allows while alice is off: erin gets the key from ben and is in
TEST(groups_asking_twenty)    // 25 ask in a day: 20 asks, 5 the next day; alone as the owner: none; public: none
TEST(groups_asking_again)     // erin asks every hour with a later end: one asks until the first request has run out
TEST(groups_asking_two)       // both computers of alice's have the request: one asks, or two of the same person, and no
                              // third one in the days after that
TEST(groups_asking_lost)      // an asks that never came back: another one after an hour; refused in between: none
TEST(groups_asking_ends)      // a request that ends in 2 days: its asks says so, and after that day nobody waits
                              // anywhere, although the asks is still on the network
TEST(groups_asking_late)      // allow() for who does not wait any more, whose object the node has lost, or who is
                              // banned by now: State, and nothing changes. Beyond ben's limit: the add waits for alice
TEST(groups_asking_stopped)   // stopped after every step: one request, one asks, one add
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): somebody asks to get into a group, and is let in`

### Task 5: The owner's other computer

**Files:**
- Create: `bmclient/src/groups_restoring.cpp`, `tests/bmclient/groups_restoring_test.cpp`
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/groups.cpp`, `bmclient/src/groups_people.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_running.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `bmclient/src/group_store.cpp`, `bmclient/src/group_store_people.cpp`, `tests/bmclient/group_world.h`, `tests/bmclient/groups_running_test.cpp`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1 to 4.
- Produces:

```cpp
// Opens a group of this identity by its title, on a computer that does not have it, and gives its
// address. What the node has is looked through. In a group that is here already the owner takes part
// from now on, whoever did before. Throws Error(Argument) for a title with a fault, and for an
// identity that the vault does not have or that is a chan.
std::string restore(Mailbox &mailbox, const Vault &vault, const std::string &owner,
                    const std::string &title, int64_t now);
// Removes a group from this mailbox with all that was written in it, on the user's word. Nothing of
// it goes out any more. A group of one's own does not come back by itself.
void remove(Mailbox &mailbox, const std::string &group);
```

**The `owner` message** tells the owner's other computers of the group. The program that runs a group says it when it takes letters (`takeLetters()`; otherwise it would stand in the owner's own Inbox), once caught up, while the group has a state, is neither closed nor silent, and none has been heard for 14 days. *Heard* is what counts, and the mailbox keeps the P of the latest (its end less 28 days, but not after now): the own one comes back through the node, and that of another computer counts too. The object is signed by the coordinator, for the owner's address, without an acknowledgment.

**When one comes** to an identity of the vault that is no chan, it counts if its sender is the group that it names, and that is the coordinator of this identity and this title. If the group is here, the P is kept, and the owner takes part from now on, whoever did before: a group of one's own has to be run. If it is not here, and the user has not removed it, it is opened with the identity as the owner and the title, with both passes. A reading is at work at that moment and points into memory, so the group comes in when that is through.

**Removing.** The jobs of its rows and letters end, with what the node would still send of them. All rows of the group go, an invitation to it that was joined is over, one that waits stays, and its address is noted. `create()`, `restore()`, `open()` and `join()` take the note away.

**A creation that is taken back** (`cancel()` of the order without a kind, while the group has no state) removes the group in the same way, but for the note. A group without a state and without such an order is a restore from now on, so `create()` throws `Error(State)` for every group that is here.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_restoring_itself)  // alice's second computer with an empty mailbox and her vault, 10 days later: the group
                               // is there with its title, its list and what the node still had; it runs the group: an
                               // order there gives the next state
TEST(groups_restoring_owner)   // the owner message goes out after the first state, then every 14 days, not more often
                               // with two computers; it is no letter, not unread, and asks for no acknowledgment. Not
                               // for a closed group, not without takeLetters(), and not for a group of others
TEST(groups_restoring_lost)    // it never came back: another one an hour later
TEST(groups_restoring_forged)  // an owner message by somebody else, with another title, about a group of ben's, to a
                               // chan: nothing is opened, and it is no letter
TEST(groups_restoring_title)   // the state is on the network and the owner message is not: restore() with the title in
                               // capitals gives the address, and the group opens. Twice: the same address. A bad title,
                               // a stranger's identity, a chan: Argument
TEST(groups_restoring_other)   // alice's vault has a second identity, which has joined the group on this computer: the owner
                               // message comes, and the program runs the group. The same by restore()
TEST(groups_restoring_scan)    // several owner messages in one scan, of two groups and in both orders with their
                               // states: both are there, with their lists
TEST(groups_removing)          // a group with rows in every table, a chat that is mined and an invite on its way:
                               // nothing of it is left in any table, no object goes out, the others are untouched. The
                               // owner message of the other computer does not bring it back; restore() does
TEST(groups_removing_creation) // a creation is taken back: no group; created again: one first state
TEST(groups_restoring_stopped) // stopped after every step of the first and of the removal
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.** `groups_create_back` in `groups_running_test.cpp` follows the new rule.
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): a group comes to the owner's other computer, and leaves this one`

### Task 6: What members give back

**Files:**
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_store.h`, `bmclient/src/groups_restoring.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_saying.cpp` (`whereTo`), `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `bmclient/src/group_store.cpp`, `tests/bmclient/group_world.h`
- Test: `tests/bmclient/groups_restoring_test.cpp`

**Interfaces:**
- Consumes: Task 5; the answer row of *What a program says by itself*.
- Produces: `HandmadeGroup::question(created, rev, now)` in the tests: the object of a `group-recover`.

**Who gives a state back:** a program whose identity takes part and is in the vault, whose newest state is listed and has the identity as a member. The owner's other computer is one too. What goes is the newest state as it came, the whole object, to the coordinator, after a wait of up to an hour that is drawn at random, and once caught up.

**When it is asked.** The question has a P (its end less 28 days) and names `created` and `rev`. The first line that fits:

1. The newest state here is not newer than that (a higher `created`, or the same and a higher `rev`): nothing, and an answer that brings this state goes, for the coordinator has it. It stays when it was written for a question with a later P, as the coordinator may have lost that state in between. One that brings a state which the group has gone on without stays. In a program that runs the group every answer stays: this question may be its own, and the answer is for another computer of the owner.
2. The newest state was said at the P of the question or after it: nothing.
3. This program has written an answer after the P of the question or less than a day before it: nothing. So one question gets one answer, and one group at most one a day, however often the coordinator asks.
4. An answer is written.

**When the group has gone on without it** (`goneOnWithout`, with the state that comes and the newest one here) nobody has to ask: the answer is written, unless this program has written one after the P of the state that comes or less than a day before it. That state takes the place of the newest one, which gives up its object then: so the answer is written ahead of it, with the object in it.

**The answer** is a row with the command `State`; `base` is the SHA-256 of the state that it brings. It stays as long as that is the newest state here, or the newest one has gone on without it, and at most 12 days: its object lives 4 days and is made anew after that. The coordinator publishes nothing about what it has got but its next state, and that ends the row.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(groups_giving_back)        // the coordinator asks for any: carol's answer goes to it within an hour, not in the
                                // first second every time, and what it brings is byte for byte the broadcast that she
                                // had. Nobody else opens it. In a group of 200 with a full list it still fits
TEST(groups_giving_back_who)    // a follower, somebody who was put out, a member whose identity is not in the vault, one
                                // whose newest state is closed to them: nothing
TEST(groups_giving_back_newer)  // asked about the state that she has, a newer one, an older one, one with a higher
                                // `created`: only for the older one. The state was said again after the question: nothing
TEST(groups_giving_back_once)   // the same question again in a new scan, a second question on the same day, one 25 hours
                                // later: one answer, one, two
TEST(groups_giving_back_silent) // carol's answer waits; the coordinator names that state in another question, or its next
                                // state comes: the row goes and nothing goes out
TEST(groups_giving_back_again)  // nobody hears it: on day 4 and day 8 once more, on day 12 the row is gone
TEST(groups_giving_back_owners) // alice's own program has 20 and hears a question about 17: its answer goes out within the
                                // hour, also when a question about 20 comes behind the first
TEST(groups_giving_back_late)   // the program was off for 20 days: the question is answered then; not caught up: it waits
TEST(groups_giving_back_unasked) // the group has gone on from `rev` 17 and carol has 20: she sends it once, also when the
                                // new state does not have her. With 17, with 16 and with another state that has the same
                                // `next`: nothing. The next state names hers in `restored`: the row goes
TEST(groups_giving_back_stopped) // stopped after every step: one answer
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): members give the owner a state back`

### Task 7: The owner asks, and goes on

**Files:**
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_next.h`, `bmclient/src/group_next.cpp`, `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store.cpp`, `bmclient/src/group_store_out.cpp`, `bmclient/src/groups_restoring.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_running.cpp`, `bmclient/src/groups_sending.h`, `bmclient/src/groups_sending.cpp`, `tests/bmclient/group_world.h`
- Test: `tests/bmclient/groups_restoring_test.cpp`, `tests/bmclient/group_next_test.cpp`, `tests/bmclient/groups_running_test.cpp`

**Interfaces:**
- Consumes: Tasks 5 and 6; *The owner's program while the group is silent*.
- Produces:

```cpp
// group_next.h. The next state of a group that goes on from a state which is no longer on the
// network: a `rev` kGap higher than that one, which it names in `restored`.
constexpr int64_t kGap = 1000;
State goingOn(State next, const State &from);
// Whether `state`, or one before it, has gone on from this one: `restored` names it, and `next` is
// its `rev` and kGap. Otherwise `restored` names a state that has turned up since.
bool wentOnFrom(const State &state, const Version &from);

// Groups::Group, in the program that runs the group:
// Since when the members are asked for a newer state, in seconds; 0 until the first question has
// gone out. nullopt: the group is not silent.
std::optional<int64_t> asked;
std::string sentBy; // who has given the newest state back; empty: it came as a broadcast
```

  `GroupOut::Why` gets `Members`: the group is silent, and its members are asked first. An order with `takeOver` alone is taken by `send()`; together with another wish it is `Error(Argument)`.

**The question** is one row. It names the newest state here, or nothing (0 and 0). `time` says when the members were asked first, which is when the first question was handed to the node, and stays for as long as the group is silent. When a newer state has come back and the group is still silent, the body changes, and it goes out anew. It goes out anew when its 28 days are over too. When the group is not silent any more, the row goes. `outs()` gives the body of a row without a command.

**A state that comes back** (`state` to the coordinator): its `object` has to be a broadcast of this coordinator with a state whose box opens here, which is read under the same note as the message. One that is here already, or that is newer than the newest one here, is taken as if the network had brought that broadcast, with the P that is signed in it, and a new one also with who has sent it. Everything else is dropped; Task 8 adds a case.

**Going on.** Once caught up, with no pass of the group open, the next state of a silent group is made at once

- by itself, a day after the members were asked first, if a state was alive while this mailbox had the group (its last P and 28 days are later than the moment when the group was opened here), or
- on an order `takeOver` that names the newest state here.

So a group that comes back by its title, or that turns up when somebody wants to make a new one with an old title, waits for the owner's word, however long that takes. `due` says when a silent group goes on by itself, and is nothing while it waits for that word.

The state is made while the group is silent, and only such a state is made then. So a state row that is as old as the silence or younger is the one that the group goes on with, and it may go out. One from before, which had not gone out yet, may not.

It is what `planNext()` makes of that state and of all that is known, the other orders among it, with `goingOn()`. An order `takeOver` that names another state than the newest, or that finds a group which is not silent, has failed, `Gone`: the list that the owner has agreed to is not the one that would go on. It is done like every order, and also when the newest state went on from what it names (`wentOnFrom`), as the owner's other computer was faster then. Once done it stays done. What waited before the group fell silent is judged by the newest state here, as ever.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(group_next_going_on)       // `rev` 1017 after 17, `restored` with 17, its SHA-256 and 1017; the one after it 1018 with
                                // the same; from a state that had a `restored`: the new one. goneOnWithout() is false for
                                // 17 and true for 18. wentOnFrom(): true for 17, false for 18 also when `restored` names it
TEST(groups_asking_members)     // alice's mailbox is 40 days old: no state, no chat, no statement, no asks and no
                                // getpubkey goes out; the question names what she has; `asked` tells when; orders and
                                // chats wait with Members. After a day: one state with `rev` + 1000 and all of it
TEST(groups_asking_members_day) // the program is closed before the question is made, and opened three days later: it goes
                                // out then, and the day counts from there
TEST(groups_asking_members_newer) // carol gives back a newer one after an hour: the list is that one's, `sentBy` carol, the
                                // question goes out again with its number, and the day still counts from the first one
TEST(groups_asking_members_owners) // both computers of alice's ask, one knows `rev` 17 and the other one 20, and no member is
                                // on: the first gets 20 from the second, and in the end both have the same state
TEST(groups_asking_members_live) // what carol gives back is not 28 days old: the question goes, and the next state is
                                // one higher, without `restored`
TEST(groups_asking_members_go_on) // *Go on* after ten minutes: the state at once. With the hash of the state before: Gone, and
                                // the group still waits. *Go on* on both computers: one group, one list, both done
TEST(groups_restoring_members)  // by the title, 50 days after the last state: nothing is known, so nothing goes on by
                                // itself, also after a week. dave, who was put out, gives an old state with him in it;
                                // then carol the last one: that is the newest, and dave's changes nothing. *Go on*: all
                                // members read the next state, dave does not
TEST(groups_restoring_reads)    // what ben has said in the last weeks is in the chan of the state that came back: the
                                // state after *Go on* has the person whom he let in and not the one whom he put out
TEST(groups_restoring_wrong)    // a state message with no object, a broadcast of another group, a question, a chat, a
                                // damaged one and one of 260,000 bytes: dropped, and the next object is read
TEST(groups_restoring_closed)   // a group that was closed long ago: no question, and nothing goes on
TEST(groups_restoring_dead)     // a new group with the title of one whose last state the node has, 40 days old: Exists, the
                                // members are asked, and nothing goes on without the owner's word, also after a week
TEST(groups_restoring_old_copy) // a mailbox that is 10 days old: no question, the newer states come by themselves, and
                                // what waited goes out into the new chan
TEST(groups_going_on_stopped)   // stopped after every step: one question, one state
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.** `groups_run_old` in `groups_running_test.cpp` follows the new rule.
- [ ] **Step 4: Run the tests of `groups_`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): after a silence the owner's program asks the members, and goes on`

### Task 8: A newer state turns up after the group has gone on

**Files:**
- Modify: `bmclient/include/bmc/groups.h`, `bmclient/include/bmc/group_next.h`, `bmclient/src/group_next.cpp`, `bmclient/include/bmc/group_store.h`, `bmclient/src/group_store.cpp`, `bmclient/src/group_store_people.cpp`, `bmclient/src/groups_restoring.cpp`, `bmclient/src/groups_reading.cpp`, `bmclient/src/groups_running.cpp`, `bmclient/src/groups_sending.h`, `tests/bmclient/group_world.h`
- Test: `tests/bmclient/groups_later_test.cpp` (new), `tests/bmclient/group_next_test.cpp`

**Interfaces:**
- Consumes: Tasks 6 and 7.
- Produces:

```cpp
// group_next.h. The state `sent`, which the group has gone on without, with all that has changed from
// `base`, the state that it went on from, to `current`. planNext() goes on from it.
State takenOver(const State &sent, const State &base, const State &current);
// Whether two states say the same of the group: its people, admins, bans and settings, without the
// tags, the numbers and who let somebody in on which day.
bool sayTheSame(const State &a, const State &b);

// bmc/groups.h. A state that a member has given back after the group had gone on without it.
struct GroupSent {
    std::string sender;
    int64_t published = 0;    // its P
    group::State state;       // its list, for the owner to compare
    bool canTakeOver = false; // this program knows where the two parted
};
// In the program that runs the group: the one that waits for the owner's answer, if any.
std::optional<GroupSent> sentBack(Mailbox &mailbox, const Vault &vault, const std::string &group);
void keepList(Mailbox &mailbox, const std::string &group); // the owner's answer: nothing changes
```

**Kept aside.** The program that runs a group keeps two states beside those of the group, with their objects, for a gap, which is known by its `next`. The *base* is the state that the group went on from. The program that goes on keeps it when it makes the next state, and the owner's other computer when a state comes that went on from its newest one (`wentOnFrom`). The *sent* one is the newest that a member has given back and that the group has gone on without: `goneOnWithout` with the newest state here, or the one that this names in `restored`, unless the group went on from that very one. They are no states of the group: no list, no line and no chan follows from them. They count while the newest state has their `next`, and go when a newer one has another. In a closed group nothing is kept.

A sent state can be taken over only when it comes from the base: both have the same `next` in `restored`, or neither has one. Two computers of the owner that were cut off from each other may have gone on from two different states. What the one had done in between would then look as if the other had taken it back. The owner sees the list and puts it right by hand.

**So that the others stay silent,** the next state names the newest one that has been given back in `restored`, with the same `next`, whatever the owner's answer is. This alone is a reason for a state: at once, but not before an hour after the last P.

***Take it over*** is the order `takeOver` with the SHA-256 of the sent state. The next state is planned from `takenOver()` in place of the newest one, and the book's list is that one's. When it cannot be taken over, or another state has been sent since: failed, `Gone`. In everything else it is an order like any: done by its tag, `Closed`, `Old` and `Lost`, and in a silent group it waits for the state that goes on, which carries it out.

**It is over with a sent state** when a newest state comes that taking over would leave as it is (`sayTheSame(takenOver(sent, base, it), it)`): this computer has done it, or the owner's other one, or there never was a difference. It is marked as taken then, and `sentBack()` has nothing. An order about it that was never carried out is done. Both states stay, for another state may still win against that one, and then the order that was done is carried out once more. When a newer one of the same branch is given back, the one that is taken becomes the base, and the newer one waits for an answer. `keepList()` marks a sent one as kept: the base stays the base, and a newer one waits again.

**`takenOver()`**: for each person (member, banned and by whom, or neither) and for each of kind, limits, name, about, requests, history and closed: what `current` has if it differs from `base`, else what `sent` has. A member keeps the day, the `by` and the key of the state that they come from. Who is an admin goes in the same way, person by person; who is no member is none, and beyond 10 admins and 500 bans those of `sent` stay out. `applied` and `held` have the tags of both, those of `sent` first, no tag twice. `created`, `title`, `owner` and `rev` are those of `current`, and so is `server`. The number is the higher one of the two, and the next state takes the one after it if the group is private or if the two differ in number or kind. With more members than its kind has room for there is no such state: the order has failed, `Crowd`. If the result is closed, the next state is the last one.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(group_next_taken_over)   // a table: each of the three states of a person in base, sent and current; the same for an
                              // admin; one line for each setting. Nothing has changed: the list of `sent`. sent = base:
                              // the list of `current`. Private: a number above both; public with the same number: it stays
TEST(group_next_taken_twice)  // taken over, and once more with the same: the same list. A newer one of the same branch,
                              // with the first as the base: somebody whom that branch let in and put out is out
TEST(group_next_taken_full)   // 11 admins, 501 banned, 201 members in a private group, 2,100 tags: what the text says,
                              // and writeState() takes what is made
TEST(groups_later)            // alice has gone on from 17. Two months later carol comes back with 20: the next state
                              // names 20 at once and ben, who has it too, sends nothing. sentBack(): carol, the day and
                              // the list. Nothing else changes
TEST(groups_later_over)       // *Take it over*: erin, whom 20 has, and frank, whom alice has let in since, are both
                              // members; dave, whom alice has put out since, is not; the number is above both, and
                              // everybody opens the state
TEST(groups_later_keep)       // *Keep the list*: nothing goes out, sentBack() is empty, also after a new scan. mallory
                              // sends an older one: nothing. carol sends 21: it waits again
TEST(groups_later_two)        // both computers of alice's get it: one state names it in the end. Taken over on one: the
                              // other has nothing to answer any more, and takes over the next one of the branch rightly:
                              // whoever alice has put out since does not come back
TEST(groups_later_rival)      // taken over on one computer, while a state of the other one without it has the same `rev`
                              // and wins: the next state has it all the same, and the order is done
TEST(groups_later_silent)     // the group falls silent once more before the owner answers: the order waits for the
                              // members, and the state that goes on carries it out
TEST(groups_later_same)       // 20 has the same people and settings as 17: it is named, and nobody is asked
TEST(groups_later_no_base)    // a computer of alice's that never had 17, one that went on from 20 while 1017 is sent, and
                              // one that saw only the state which names 20: canTakeOver is false, the order: Gone
TEST(groups_later_closed)     // 20 is closed: taken over, the group is closed everywhere
TEST(groups_later_race)       // 20 comes back while the state that goes on from 17 is on its way: it comes back once more,
                              // from alice's own program, and can be taken over
TEST(groups_later_storm)      // 30 states of the branch come one after another: at most one state an hour
TEST(groups_later_higher)     // what comes back has a higher `rev` than the newest here: taken as it is, nothing is asked
TEST(groups_later_gap)        // the group goes on a second time after another silence: what was kept aside is gone
TEST(groups_later_stopped)    // stopped after every step of groups_later and groups_later_over
```

- [ ] **Step 2: Run them** and see them fail.
- [ ] **Step 3: Write the code.**
- [ ] **Step 4: Run the tests of `groups_` and `group_next`**, then all. Expected: 0 failed.
- [ ] **Step 5: Commit** as `feat(core): the owner takes over a state that turned up late`

### Task 9: Several programs together

Tests, and what they bring to light. Every state, letter and answer here is made by the programs, and not by the test.

**Files:**
- Test: `tests/bmclient/groups_together_in_test.cpp` (new), `tests/bmclient/group_world.h`, `tests/bmclient/CMakeLists.txt`
- Modify: whatever is wrong

**Interfaces:**
- Consumes: everything above, and `late()`, `same()` and `states()` of `groups_together_test.cpp`, which move into `group_world.h`.
- Produces: `lost(readers, now)`: the nodes forget what has run out, as the network does. `copyOf(reader)`: a program with a copy of the mailbox as it is now, for another day.

- [ ] **Step 1: Write the tests**

```cpp
TEST(groups_together_founding)
    // alice creates a private group and invites ben, carol and dave. ben answers at once, carol after three days
    // with alice off, dave after 15 days. alice makes ben an admin. In the end alice, ben and carol have the same
    // state and list, dave is not in it, everybody has every chat of theirs once, and no mailbox has a letter
TEST(groups_together_owner_off_join)
    // alice is off for 20 days. ben invites erin on day 1; she reads the last week, writes, and carol answers. ben
    // removes dave on day 2. alice comes back: one state with erin, without dave, a new number; erin reads on
TEST(groups_together_missed_join)
    // ben lets in erin, and alice never gets that add. alice removes dave: a number without erin. ben says the add
    // again in the new chan and sends erin the key of the new state: she reads on within the hour, and the next
    // state has her
TEST(groups_together_uninvited)
    // ben invites erin; alice bans her; erin joins with an older computer that has not heard of it: she is in no
    // list and can open nothing. alice lifts the ban and invites her: she is in
TEST(groups_together_second_computer)
    // alice's second computer starts with an empty mailbox while the first one is on, and then the first one goes
    // off for good. The second one runs the group from then on: removals, orders, requests. The first one comes
    // back after ten days: one list, and the making of states ends
TEST(groups_together_by_title)
    // alice's computer is lost. 60 days later she restores the group by its title. carol, ben (an admin) and dave
    // (put out on day 50) come online one after the other over two days. *Go on* after the last: the list of the
    // last state with what ben has done since; the next chat reaches all members, and dave opens none of it
TEST(groups_together_old_copy)
    // alice goes on with a copy of her mailbox that is 40 days old, while the group has gone on for 30 of these days
    // and then fell silent: nothing of hers goes into the former chan; carol gives back the last state; a day later
    // the group goes on from it. With a copy of 10 days: no question, and she is where the others are
TEST(groups_together_branches)
    // alice's laptop is off from day 0. Her desktop goes on with the group until day 30 and is off then. On day 90 the
    // laptop is on, and nobody who has anything newer: a day later it goes on from day 0 and lets in frank. Then the
    // desktop and all the others come on: every program has the laptop's state, the last one of the desktop has come
    // back, once. The laptop can take it over, the desktop cannot. Taken over: everybody whom either had let in is a
    // member, whoever was put out by either is out, and all have the same state. The desktop shows what came back until
    // *Keep the list* is pressed there too
TEST(groups_together_anew)
    // alice makes the group anew with the same title after everything has run out: the former members' programs say
    // that they receive nothing more, answer no question of the new group, and get in by an invite
TEST(groups_together_public_door)
    // a public group: erin follows it, asks, ben allows her; frank asks and is refused; mallory asks a hundred times
    // under a hundred addresses: erin is a member everywhere, frank and mallory are not, invites go on working
```

- [ ] **Step 2: Run them.** What fails is a fault of the code or of the test: find out which. A fault of the code gets a test of its own next to those of the code it is in, and is repaired in a commit of its own. A fault in the rules of this plan or of `docs/groups.md` is reported, not worked around.
- [ ] **Step 3: Run all tests of the core.** Expected: 0 failed.
- [ ] **Step 4: Commit** as `test: people get into a group, and a group comes back`, with a commit of its own ahead of it for each fault.

### Task 10: The whole

Done by whoever runs the plan, not by a worker.

- [ ] **Step 1:** The simulation outside the repository learns invites, requests, removals of whole groups, computers that are lost, old copies of a mailbox, silences of more than 28 days and a member who sends old states, foreign tokens and keys. In the end, when everybody has been on for a day and the owner has pressed *Go on*: one state and one list everywhere; everybody whom somebody has let in and nobody has put out is a member and reads; nobody else ever opened a box that was not for them; no message of a group is in a mailbox as a letter; the making of states, questions and answers ends.
- [ ] **Step 2:** Change one rule at a time in the new code and see a test fail for each.
- [ ] **Step 3:** The tests of `group` in a build with `-fsanitize=address,undefined`.
- [ ] **Step 4:** What an idle step costs with 0, 10 and 50 groups, and with 200 letters about groups on their way.
- [ ] **Step 5:** The build with Qt and the whole of CTest; `scripts/compat-check.sh`; `scripts/update-error-catalog.py --check`; `scripts/check-third-party-licences.py`.
- [ ] **Step 6:** `docs/groups.md` (what ynotbit sends, and how long a question lives), `bmclient/README.md` and both languages of the design say what is there now, with the decisions of this plan that the design does not have: how long an invite can be answered, one `asks` for a person at a time, that a closed group is not asked about, that the day of waiting counts from the first question, that a group which came back by its title waits for the owner however long that takes, and what a computer of the owner can take over.

## Known, and left as it is

- Only the computer that has sent an invite can answer the `accept`. If it stays off for more than 16 days, the invite is lost, and somebody has to invite again.
- A program of before this plan (0.9.0 too) that opens a mailbox in which a letter about a group is on its way sends nothing until the job of that letter has run out, at most four days: it knows no letter with such an id, and its delivery fails at every step. The chats brought the same when they came.
- An identity that is invited while another one of the same vault is in the group cannot join: joining with a second identity is for later (section 17 of the design).
- A program of 0.9.0 on another computer of the owner shows the `owner` message as a letter with JSON, every two weeks.
- Two computers of the owner that are on at the same time each say the `owner` message every 14 days, and each say the state again. When both ask the members and one of them has a newer state, a member whose state only the other one needs gives nothing for that day; the owner's own computer with the newer state answers.
- Who was put out by an admin while the owner was away, or has left, still gives the owner their last state back until a state has them out. It is one that they had, so it can only be older than the last one.
- *Keep the list* on one computer of the owner is not known to the other one, which goes on asking. A computer that cannot take over what came back also asks until it gets an answer there.
- The rows of `group_people` are never removed, and the owner's program asks once a day for the key of every member who has none, however long that takes.
- A person who has opened a `key` and is put out before they have written keeps the chan's key until the next number, as everybody who is put out does.
- When the `add` of an admin whom the owner has undone has never reached the program of somebody who had invited the same person before, that old invite can still let them in.
- Who has accepted the invites of two admins who have let in their 50 of the day is asked about twice. The second answer changes nothing.
- 20 `key`s of people who may not let anybody in push out one that waits for its state. The next state lets the person in then.
- A request that has failed because the group was switched, or because it takes no requests any more, can still be allowed for the rest of its 7 days by who had it before. When another identity of the vault has asked or joined since, both get in.
- A `leave` that has gone out goes with its row when another identity of the vault takes part. The list here shows who has left until the next state.
- A creation can be taken back while its first state is lost and made anew. Should that one arrive after all, *Open my group* brings the group back.

## For the plans after this one

The app (step 5): calls `takeLetters(true)`; invitations from people who are not in the address book go to *Requests*, without a notification; says while the group is silent since when the members are asked, whose list it is and of which day, and offers *Go on* (an order `takeOver` with the SHA-256 of `Group::state`); shows the coordinator's address when a group is restored; offers *Take it over* only when `canTakeOver` is true; warns before `remove()` of a group that this program runs; says, when nobody has given anything back for weeks, that the group can be removed and made anew with the same title. When a joined group does not open, `GroupInvitation` says whether the inviter has the answer. A letter in the Inbox that ends with an invite does not bring its sender into the address book (`Session::addArrivedPeople`), else the 51st invite of a stranger makes them a contact, and no more of theirs are counted; and it needs a button that shows it as an invitation. By an `owner` message the owner takes the place of another identity in their own group: what that one had waiting fails, and what is said from then on is signed by the owner, which the app has to say. `again()` refuses what another identity has written, so the app offers its words to copy.

A coordinator on a server (step 7): says the `owner` message, but cannot see it come back, so it goes by the time when it has said it. The owner's program does not ask the members while the newest state names a server; *Run it here* has to go on from a state that has run out.
