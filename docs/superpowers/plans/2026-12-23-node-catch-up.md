# Catching Up With the Network, the Node's Part: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The node says in `status.json` whether it has caught up with the network, and after a sleep it makes new connections at once, so that ordinary mail comes sooner too.

**Architecture:** The judgement is a small pure struct in a header of the node (`ntb-catch-up.h`), tested with made-up times. The network code feeds it once a second: which outgoing peers have told what they have, and how much is left to download. The same call notices a sleep by the clock, closes all connections and starts the count again before the status of that second is written. Both relay bridges make the call and write two new keys, and `bmc::NodeStatus` reads them. Nothing uses the answer yet: the engine for groups will.

**Tech Stack:** C11 (`third_party/notbit`), C++20, CMake, CTest, Python 3 for the tests that run a real node on loopback (asyncio, unittest).

**Spec:** `docs/superpowers/specs/2026-12-18-group-chats-design.md`, section 12, point 4; section 17, step 4.

## Global Constraints

- The numbers of the spec: **3** lists, or **2 minutes** since the first; a peer that has sent nothing **2 minutes** after the connection counts as one that has told what it has; nothing of what is waited for has come for **two minutes**; a sleep is **more than a minute** between two calls that come once a second. A peer whose list comes in pieces of 252 hashes, as ynotbit's own nodes send it, has told what it has with the first piece that is not full.
- What is waited for is written down **once**, when enough lists have come: what the connected outgoing peers have listed and the node does not have. Nothing is added to it later.
- Only **outgoing** peers count, with their lists and with what is left to download of what they listed. When no outgoing peer is connected any more, the count starts again, however many incoming ones there are.
- Two new keys in `status.json`, and no other change to that file: `caught_up` (`true` or `false`) and `lists` (a number). Both bridges write them, `bmclient/src/relay_bridge.cpp` in sorted order between the others.
- `pending` keeps its meaning. What the store has not saved yet counts for the judgement only.
- Linux, macOS and Windows (MSVC): no GNU extensions, `static inline` functions in the header, no new dependency.
- Tests talk to loopback only, never to public peers.
- C in the style of the file it is in (8 spaces, the function's name at the start of a line). C++ with clang-format 18.1.8, 100 columns. Comments say why, in plain English, without em dashes.
- The repository is public: no hosts, paths, logins or addresses of anybody in code, comments or commits.
- `docs/` and `README.md` files are the controller's: do not change them. Do not push.

## Review Focus

- **The computer falls asleep between the node's look at the network and the writing of the status:** no status written after the wake may repeat the answer from before it. The clock reading that goes into the file is the one that decides about the sleep (Task 2, `test_after_a_sleep_the_connections_are_made_again` looks at the first status after it).
- **The connections die in the sleep, and the node hears of that before it knows that it has slept:** the addresses are not put away for a minute or more (Task 2, `test_a_peer_that_is_not_back_yet_is_tried_again_in_seconds` closes them while the node is stopped).
- **A peer sends its list before the handshake is finished** (`tests/relay_test.py` does): it counts once the peer is connected, and once.
- **Five more peers send their lists while the node is still downloading, or one of them names a mass of objects nobody has:** neither hides that the download goes on, nor is waited for (Task 1, C test and Python test).
- **Peers that come and go for hours, with an object nobody delivers:** the judgement still comes to an end (Task 1, C test: a later list does not start the two minutes again).
- **The peer that was asked for an object goes before it has sent it:** the others that listed it are asked, and the node does not say that it has caught up without it (Task 1, Python test).
- **An incoming peer keeps its connection while all outgoing ones are lost:** the count starts again all the same (Task 1, Python test).

---

### Task 1: The node counts lists, judges, and says so

**Files:**
- Create: `third_party/notbit/src/ntb-catch-up.h`, `tests/catch_up_tests.c`, `tests/node_harness.py`, `tests/node_catch_up_test.py`
- Modify: `third_party/notbit/src/ntb-network.c`, `ntb-network.h`, `ntb-peer-stats.h`, `ntb-store.c`, `ntb-store.h`
- Modify: `bmclient/src/relay_api.h`, `bmclient/src/relay_bridge.cpp`, `src/relay_api.h`, `src/relay_bridge.cpp`
- Modify: `bmclient/include/bmc/node_status.h`, `bmclient/src/node_status.cpp`
- Modify: `CMakeLists.txt`, `cmake/qt-app.cmake` (a comment there counts the keys: say "the same keys" instead)
- Test: `tests/bmclient/node_status_test.cpp`, `tests/relay_test.py`, `tests/peer_connectivity_test.py`

**Interfaces:**
- Produces, `ntb-catch-up.h`:

```c
struct ntb_catch_up {
        unsigned lists;     /* outgoing peers that have told what they have */
        uint64_t first_us;  /* when the first of them had */
        bool counting;      /* enough of them have, and what is missing is written down */
        int lowest;         /* the least that was missing of it */
        uint64_t lowest_us; /* since when it has been that little */
        bool done;          /* caught up, until the count starts again */
};
static inline bool ntb_peer_told(uint64_t now, uint64_t connected_us, bool sent_inv);
static inline void ntb_catch_up_reset(struct ntb_catch_up *c);
static inline void ntb_catch_up_list(struct ntb_catch_up *c, uint64_t now);
static inline bool ntb_catch_up_enough(const struct ntb_catch_up *c, uint64_t now);
static inline void ntb_catch_up_judge(struct ntb_catch_up *c, uint64_t now, int left);
```

- Produces, `ntb-network.h` and both `relay_api.h`: `void ntb_network_every_second(struct ntb_network *nw, int64_t wall_now);`
- Produces, `struct ntb_network_peer_stats`: `unsigned lists; bool caught_up;`, filled by `ntb_network_get_peer_stats`.
- Produces, `ntb-store.h`: `int ntb_store_unsaved_objects(struct ntb_store *store);` (`NULL` means the default store, as elsewhere in that file).
- Produces, `bmc::NodeStatus`: `int lists = 0; bool caughtUp = false;`
- Produces, `tests/node_harness.py`: `BINARY`, `BACKEND`, `class NodeCase(unittest.IsolatedAsyncioTestCase)`; Task 2 uses it.

- [x] **Step 1: Write the C test of the judgement**, `tests/catch_up_tests.c`, in the manner of `tests/peer_policy_tests.c` (a `CHECK` that prints the line and returns 1), and register it as the CTest `catch-up` beside `peer-policy`:

```c
#define S(n) ((uint64_t) (n) * UINT64_C(1000000))
    const uint64_t t = S(1000);
    struct ntb_catch_up c = {0};
    int i;

    /* A peer has told what it has with its first inv, or by sending none for two minutes. */
    CHECK(!ntb_peer_told(t, t, false));
    CHECK(ntb_peer_told(t, t, true));
    CHECK(!ntb_peer_told(t + S(119), t, false));
    CHECK(ntb_peer_told(t + S(120), t, false));

    /* Without a list nothing is known, however long that lasts and however little is left. */
    ntb_catch_up_judge(&c, t, 0);
    ntb_catch_up_judge(&c, t + S(600), 0);
    CHECK(!c.done && !ntb_catch_up_enough(&c, t + S(600)));

    /* Three lists and nothing left: at once. Two are not enough. */
    ntb_catch_up_list(&c, t);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 0);
    CHECK(!c.done && c.lists == 2);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 0);
    CHECK(c.done && c.lists == 3);
    /* It stays so: what is new from now on comes by itself. */
    ntb_catch_up_judge(&c, t + S(1), 500);
    CHECK(c.done);
    /* Until the count starts again. */
    ntb_catch_up_reset(&c);
    CHECK(!c.done && c.lists == 0);

    /* One list: two minutes after that list, not after the start. */
    ntb_catch_up_judge(&c, t, 0);
    ntb_catch_up_list(&c, t + S(100));
    ntb_catch_up_judge(&c, t + S(219), 0);
    CHECK(!c.done && !ntb_catch_up_enough(&c, t + S(219)));
    CHECK(ntb_catch_up_enough(&c, t + S(220)));
    ntb_catch_up_judge(&c, t + S(220), 0);
    CHECK(c.done);

    /* What was written down has to come first, as long as it comes. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    for (i = 0; i < 300; i++) {
        ntb_catch_up_judge(&c, t + S(i), 500 - i);
        CHECK(!c.done);
    }
    ntb_catch_up_judge(&c, t + S(418), 201);
    CHECK(!c.done);
    ntb_catch_up_judge(&c, t + S(419), 201);
    CHECK(c.done);

    /* What is not in the store yet comes and goes, and does not hide that the rest cannot be had. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    for (i = 0; i < 120; i++) {
        ntb_catch_up_judge(&c, t + S(i), 3 + i % 2);
        CHECK(!c.done);
    }
    ntb_catch_up_judge(&c, t + S(120), 4);
    CHECK(c.done);

    /* The two minutes start when enough have told, however long ago the first of them did. */
    ntb_catch_up_reset(&c);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_list(&c, t + S(100));
    ntb_catch_up_judge(&c, t + S(100), 300);
    ntb_catch_up_judge(&c, t + S(219), 300);
    CHECK(!c.done);
    ntb_catch_up_judge(&c, t + S(220), 300);
    CHECK(c.done);

    /* A later list changes nothing: peers that come and go must not put it off for ever. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 5);
    ntb_catch_up_list(&c, t + S(50));
    ntb_catch_up_judge(&c, t + S(119), 5);
    CHECK(!c.done && c.lists == 4);
    ntb_catch_up_judge(&c, t + S(120), 5);
    CHECK(c.done);
```

- [x] **Step 2: Build it and see it fail** (`cmake --build build-core --target catch_up_tests`). Expected: `ntb-catch-up.h` not found.

- [x] **Step 3: Write `ntb-catch-up.h`** with the interface above. The three numbers are named constants. The comment at the top says what "caught up" means and why a connection does not say enough. Run `ctest --test-dir build-core -R '^catch-up$'`: PASS.

- [x] **Step 4: Move the harness out of `tests/peer_connectivity_test.py`** into `tests/node_harness.py`: `BINARY`, `BACKEND`, the import of `peer_probe`, and a class `NodeCase` with everything of `Connectivity` that is no test (`asyncSetUp`, `asyncTearDown`, `handler`, `listeners`, `serve_on`, `dead_port`, `saved`, `start`, `inbound`, `status`, `until`). `Connectivity(NodeCase)` keeps its tests word for word. Then teach the harness three things, each off by default:
  - `handler`, `listeners`, `serve_on` and `inbound` take `inv=None`: a list of 32-byte hashes that the peer advertises right after the handshake; an empty list sends an `inv` with none.
  - `handler`, `listeners` and `serve_on` take `objects=None`: a dict from hash to payload with which the peer answers `getdata`.
  - `start` takes `env=None`: variables added to the node's environment.

  Run `python3 -B tests/peer_connectivity_test.py build-core/bmnode` (about 70 s): as many tests as before, all pass.

- [x] **Step 5: Write `tests/node_catch_up_test.py`** (`class CatchUp(NodeCase)`) and register it as the CTest `node-catch-up-bmnode`, `TIMEOUT 180`, beside `peer-connectivity-bmnode`:

```python
    async def test_three_lists_are_enough(self):
        await self.start(await self.listeners(3, inv=[]))
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertEqual(self.status()['lists'], 3)

    async def test_a_connection_is_no_list(self):
        await self.start(await self.listeners(3))
        await self.until(lambda: self.status().get('peers') == 3, 10)
        await self.never(lambda: self.status().get('lists') or self.status().get('caught_up'), 3)

    async def test_two_lists_are_not_enough_yet(self):
        await self.start(await self.listeners(2, inv=[]))
        await self.until(lambda: self.status().get('lists') == 2, 10)
        await self.never(lambda: self.status().get('caught_up'), 3)

    # Anybody can connect to the node, somebody who was removed from a group included.
    async def test_incoming_peers_do_not_count(self): ...
        # three inbound(port, inv=[]) peers, established_incoming == 3, then for 3 s no list and not caught up

    # What such a peer lists does not hold the judgement up either.
    async def test_what_an_incoming_peer_lists_does_not_count(self): ...
        # two outgoing peers with inv=[] and a third port that is dead at first; inbound(port, inv=[a hash
        # nobody has]), pending >= 1; then the third is served with inv=[]: caught up within 15 s

    async def test_an_object_that_is_still_to_come_keeps_it_waiting(self):
        await self.start(await self.listeners(3, inv=[b'\x07' * 32]))
        await self.until(lambda: self.status().get('lists') == 3, 10)
        self.assertGreaterEqual(self.status()['pending'], 1)
        await self.never(lambda: self.status().get('caught_up'), 3)

    # The app reads the node's store after the status: what the answer rests on has to be in there.
    async def test_what_was_listed_is_in_the_store_when_it_says_so(self): ...
        # one object with a real, minimum-difficulty proof of work (make it as tests/relay_test.py
        # does), advertised and delivered by all three peers; the first status with caught_up true,
        # then objects.sqlite (opened with mode=ro) has the payload under that hash

    async def test_an_object_asked_of_a_peer_that_goes_is_asked_of_the_others(self): ...
        # A lists x and never delivers it; only when the node has asked A for x do B and C come, list x and
        # can deliver it; A goes: within 10 s x is in objects.sqlite, and caught_up never without it

    # What is listed once three peers have told is new: it comes by itself, and is not waited for.
    async def test_what_is_listed_later_is_not_waited_for(self): ...
        # three peers list x and none hands it out; a fourth lists a hash nobody has; not caught up; x is
        # pushed over a connection: caught up within 5 s, pending still >= 1

    async def test_the_count_starts_again_with_the_last_connection(self): ...
        # listen=port too, with one inbound(port, inv=[]) peer that stays; three peers with lists;
        # caught up; one connection closed (and its server): still caught_up after 2 s; the other two
        # closed with their servers: lists == 0 and caught_up False within 5 s, while
        # established_incoming is still 1
```

  `never(predicate, seconds)` is a new helper of `NodeCase` beside `until`: it fails as soon as the predicate holds. A status that cannot be read is `{}` there (Windows): a missing key means "does not hold", hence the `get`.

- [x] **Step 6: Run it and see it fail** (`python3 -B tests/node_catch_up_test.py build-core/bmnode`). Expected: the tests that need `lists` or `caught_up` fail.

- [x] **Step 7: Count and judge in the node.**
  - `ntb-store.c`: count what `ntb_store_save_blob` has taken and what is in the file. An object is in the file after the commit of the transaction it was saved in, or right after the save when there was no transaction. `ntb_store_unsaved_objects` gives the difference, under the mutex.
  - `ntb-network.c`: `handle_inv` notes on the peer that an `inv` came from it, whatever the number of hashes in it. `ntb_network_every_second` goes over the outgoing peers in the state `CONNECTED`: one for which `ntb_peer_told` holds (`connected_us` is the time of the connection) is counted once with `ntb_catch_up_list`. With no such peer connected it calls `ntb_catch_up_reset`. At the first look at which `ntb_catch_up_enough` holds it writes down what the connected outgoing peers have listed and is not here (what they are asked for and what waits in their queues), and from then on it calls `ntb_catch_up_judge` with what is missing of that, plus `ntb_store_unsaved_objects(NULL)`. (Tried before and dropped: `ntb_network_pending_objects`, where one peer with a mass of hashes nobody has hides that the others are delivering; and a sum over the peers, where every later list does.)
  - `handle_inv` queues a hash also when it is asked of another peer at the moment. The comment above `pump_requests` promises it, but such a hash was dropped, and a peer that went took up to 500 objects with it until somebody listed them again. `wall_now` is not used before Task 2: `(void) wall_now;`.
  - The bridges call `ntb_network_every_second(nw, now)` before they take any count for the status, and write the two keys.
  - `NodeStatus` reads them; a file without them reads as 0 and `false`.

- [x] **Step 8: Hold both bridges to it.** `tests/relay_test.py`: `caught_up` and `lists` go into `STATUS_KEYS`; every value but `caught_up` is an `int`, that one is a `bool`; at the end `lists` is 1 and `caught_up` is `False` (one peer, less than two minutes). `tests/bmclient/node_status_test.cpp`: the two members in `kFullStatus` and in the checks, a status without them, and one where they are of another type.

- [x] **Step 9: Run what can break**, in parallel: `ctest --test-dir build-core -j 4 -R 'catch-up|relay|peer-policy|peer-connectivity|listen-fallback|proxy-bootstrap|^bmclient$'`, and in the build with Qt `ctest --test-dir build -j 4 -R '^relay|bmclient-parity|node-smoke'`. Expected: all pass.

- [x] **Step 10: Commit** as `feat(node): say in the status whether the node has caught up with the network`.

---

### Task 2: After a sleep the node connects again

**Files:**
- Create: `tests/node_sleep_test.py`
- Modify: `third_party/notbit/src/ntb-network.c`, `CMakeLists.txt`
- Modify: `tests/node_harness.py`, `tests/node_catch_up_test.py` (`lose` moves from the second to `NodeCase` in the first)

**Interfaces:**
- Consumes: `ntb_network_every_second(nw, wall_now)`, `ntb_catch_up_reset`, `drop_awaited`, `NodeCase.start(env=…)` from Task 1.
- Produces: the variable `YNOTBIT_SLEEP_SECONDS`, for tests only, which shortens the minute as `YNOTBIT_LISTEN_RETRY_SECONDS` does for the listen port.

- [x] **Step 1: Write the tests**, `tests/node_sleep_test.py` (`class Sleep(NodeCase)`), a CTest of its own, `node-sleep-bmnode`, `TIMEOUT 180`, so that it runs beside the others. A process that is stopped (`SIGSTOP`) and continued sees what a sleep looks like: its clock has jumped. Skip the file where there is no `SIGSTOP` (Windows). `nap(seconds)` stops the node, waits, continues it and returns the time at which it did.

```python
    async def test_after_a_sleep_the_connections_are_made_again(self): ...
        # YNOTBIT_SLEEP_SECONDS=2, three peers with inv=[]; caught up; woken = int(await self.nap(4)).
        # The first status whose time is >= woken has peers 0, lists 0 and caught_up False.
        # Then: all three old connections are closed, three new ones accepted, caught up again within 10 s.

    async def test_a_short_pause_keeps_the_connections(self): ...
        # YNOTBIT_SLEEP_SECONDS=10; nap(2); 3 s later nothing was closed or accepted anew, and
        # caught_up is still True.

    # Right after a wake it may be our own network that is not back yet.
    async def test_a_peer_that_is_not_back_yet_is_tried_again_in_seconds(self): ...
        # One peer that has worked (peer-state-v1.txt, explicit=False), YNOTBIT_SLEEP_SECONDS=2.
        # Connected; its server and connection are closed while the node is stopped, for 4 s. Within 30 s
        # `attempts` has grown by 2 or more, and the address has no failure on record
        # (saved(port)['failures'] == 0). Then the server is back on the port: connected within 15 s.
        # Without the rule the address waits a minute.

    async def test_a_peer_that_refuses_is_left_alone_as_ever(self): ...
        # The same, but the server is back before the node wakes and answers mode='fatal': the failure is
        # on record within 20 s (failures == 1), and `attempts` does not grow for 10 s after that.
```

- [x] **Step 2: Run them and see them fail** (`python3 -B tests/node_sleep_test.py build-core/bmnode`). Expected: the first and the third fail; the other two pass already and hold the change to what it may not touch.

- [x] **Step 3: Notice the sleep in `ntb_network_every_second`, before anything else is done.** More than `NTB_NETWORK_SLEEP_SECONDS` (60) between this `wall_now` and the last one means that the computer has slept; the first call has no last one, and a clock that was set back is no sleep. Then: one line in the log with the seconds, every connection closed (`free_peers`: incoming and unfinished ones too), the count reset. The comment says why this is here and not in `ntb_network_tick`: the computer can fall asleep between the two, and the time that goes into the status has to be the one that decides.

- [x] **Step 4: For a minute after that (`NTB_NETWORK_WAKE_GRACE_SECONDS`, 60) a connection that fails is not held against the address:** it is tried again after 5 to 9 seconds (what `ntb_peer_backoff_kind` gives an explicit address after its first failure), and no failure is counted. That holds for a connection that cannot be made and for one that is lost, but not for a peer that answers with a refusal (`NTB_CONNECTION_EVENT_REJECTED`), because then the network is there. Two things decide about it:
  - The end of that minute is kept in wall-clock time (`wall_now` + 60): the node's monotonic clock is read once for each turn of the main loop and can still be from before the sleep.
  - Connections that died in the sleep are reported by the first poll after it, before `ntb_network_every_second` has noticed anything. So the rule also holds when the wall clock is already more than `NTB_NETWORK_SLEEP_SECONDS` past the last call.

- [x] **Step 5: Run the file whole**, and beside it `node-catch-up-bmnode`, `peer-connectivity-bmnode`, the relay tests and `peer-policy`. Expected: all pass.

- [x] **Step 6: Commit** as `feat(node): connect again after a sleep`.

---

## What the final review changed

The review of the whole branch ran real nodes and found what the tests of this plan do not show. Each point is a commit of its own; the first four faults are older than the branch.

- **The node could crash when others download from it.** `ntb_main_context_add_idle` showed a new source to the main loop before it was filled in, so that a loaded object could be handed out twice. In the same place the store kept writing into what it had handed over.
- **The node could hang for good when others download from it.** The main loop took the bytes that wake it out of their pipe one at a time, slower than the threads can put them in. With a full pipe the store's thread waited for the loop, and the loop for a lock which that thread held. It takes them all at once now.
- **A connection that fails at once was not noticed** and took one of the 16 places for new ones for 20 seconds.
- **A rejected object that is forgotten stayed in the table of hashes.**
- **PyBitmessage drops requests for longer than the 10 seconds the node waited:** 5.2 seconds for each step of log20 of the nodes it knows, 15.6 seconds for most. The node waits 16 seconds now. The first request was lost before, the peer was given 45 seconds, and a minute without progress was over before anything had come: so it is two minutes.
- **A list can come in pieces** and counts with its last one.
- **A peer could keep the node busy with small lists,** because each one made it look through that peer's whole queue. Only the pump that runs four times a second does that now, and the main loop wakes for it; it slept for up to a second before. A download of 3,000 small objects from two peers on loopback takes 0.8 seconds instead of 2.1.

## What the controller does

- The design in both languages, `bmclient/README.md` (the list of node tests), the boxes of this plan and of those of steps 2 and 3.
- A build with the sanitizers, with the new tests against it; the full CTest in both builds; one run of a scratch node on the real network with a pause of 65 seconds, to see how long both take.
- The final review of the whole branch, then the question about the merge.
