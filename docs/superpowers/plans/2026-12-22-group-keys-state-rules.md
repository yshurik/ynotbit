# Groups in the core (keys, state, messages, rules): implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `bmclient` makes a group's keys, writes and reads its states and messages, and works out who is a member and what to take from a chan, exactly as `docs/groups.md` says. Nothing is sent, stored or shown.

**Architecture:** Seven units in the namespace `bmc::group`, each with a header, a source and a test: title, keys, seal, state, message, rules, chan. They turn values into values. They have no clock, no storage and no network: the time, what has arrived and the random numbers come in as arguments. A second implementation in Python, written before them, gives the test vectors.

**Tech Stack:** C++20 without Qt (`bmclient/`), libsecp256k1 0.6.0, libsodium, OpenSSL (HMAC), utf8proc 2.12.0 (new, vendored), the harness `bmc/test.h`, CTest, Python 3 for the vectors.

**Spec:** `docs/groups.md` is the exact format and the rules. `docs/superpowers/specs/2026-12-18-group-chats-design.md` says why (sections 5 to 7, 10, 15 and 16); this is step 3 of its section 17.

## Global Constraints

- **`docs/groups.md` decides.** Write from it. The vectors in `tests/golden/groups.json` and `tests/golden/group-rules.json` come from `tests/group_vectors.py`, a second implementation. Its worth is that it was written apart, so do not translate it. If a vector and the document disagree, or the document leaves something open, stop and report it. No task changes the script, the vectors or the document.
- No Qt, nothing in `src/`, no new thread, no global state besides a `static const` one that never changes.
- **A reader never throws, whatever comes in.** It gives `nullopt` or `false`. A document with one known part wrong is not believed at all; members nobody knows are ignored.
- A writer throws `Error(Code::Argument, "...")` when it is asked for something a reader would refuse. The text is for whoever writes the caller. It must not reach the translation catalogue: no `require(..., "...")` and no `runtime_error("...")` in the new files. `python3 scripts/update-error-catalog.py --check` stays silent.
- Private keys and content keys live in `Secret`, or are wiped before the memory goes back (`wipe`, `OPENSSL_cleanse`).
- Times: `sent` and `time` of a message are milliseconds, every other time is in seconds.
- Text in the tests that is not ASCII is written as bytes (`"\xEF\xB7\xBA"`): the Windows compiler reads the tests in its own code page.
- Lines changed or added are formatted with the repository's `.clang-format`. Comments say why, in short plain English sentences. No em dashes.
- Work on `feature/groups-core`. Stage named paths only. Nothing is pushed or merged.

A Qt-free build is enough for all tasks: `cmake -S . -B build-core -DYNOTBIT_QT=OFF -DCMAKE_BUILD_TYPE=Release`. "Run the tests of X" means `cmake --build build-core --target bmclient_tests && build-core/tests/bmclient/bmclient_tests --filter X`.

## Review Focus

1. A member's program meets a damaged, cut off or hostile state or message: it is refused, and nothing throws, crashes or hangs. (Tasks 3 and 4)
2. The largest group there can be (1000 members, 500 banned, `applied` with 2000, ten admins with 100 in `held` each): its state is written within 190,000 bytes and read back. (Task 3)
3. A later version of ynotbit writes members this one does not know, in another order: read as if they were not there. (Tasks 3 and 4)
4. Two programs get the same statements in another order, or one of them twice: the same list. (Task 5)
5. An admin, or a thief with their key, sends 100,000 statements in a day: the list is still there at once. (Task 5)

## What is there already

`docs/groups.md`, `tests/group_vectors.py`, the two vector files, and the test `group-vectors`, which fails when the files are not what the script writes. The core has `Wire::validAddress`, `Secret`, `hash`, `randomBytes`, `json::parse` and `json::quote`, `text::isBlank`, `splitBotTrailer`, `nickbot::parseNick`, `ntb_address_from_network_keys` and `ntb_address_encode`.

## Left for step 4 (the engine)

- **What a program keeps:** the id of every message that it took or folded, because a copy is dropped ahead of `judge`. Every statement until it is more than 28 days older than P, which can be long ago, with the moment when the node first had it. The latest and the earliest P of every state. When somebody went out (`Place::wentOut`): the earliest `time` among the `remove`, `ban` and `leave` about them that count, or the P of a state without them. The members' public keys by address: a public state has none, and they are needed for a new admin and when a group becomes private.
- **The order of work:** judge the statements, call `listAfter`, judge again what was dropped of those who are new on the list, and only then the chats and the posts. Whenever a state comes, all statements again. `tests/bmclient/group_order_test.cpp` has a small program that does it.
- **The next state:** what `judge` dropped of a new admin's goes to `nextState` as `Ignored`. `applied` and `held` go into the draft before it is written. A `State` cannot be copied, so the body is read again for a draft. `writeState` fills neither `sha256` nor `contentKey`. The expiry is exactly 28 days after *now*, without the random part.
- **A pace for the coordinator:** an admin who says more than 2000 things can make a new state due at every look. The owner is told (`Next::full`).
- **The owner's answers** hold for a tag. The app shows every statement with that tag, and asks again when another one turns up. *Undo* does not put back who has left by themselves.
- Lines such as "@ben removed @dave" follow the fates, not `judge`. A post of 261,000 bytes may be too large once it is escaped and wrapped, so the real size counts.
- Also open: what a `hide` does, storage, sending and repeating, *Take over*, how often the key changes (`keyChanges`), and dropping tags of the old state after 28 days.
- For step 7: the coordinator checks an `order` before it writes a state (`about` with more than 500 code points, more than 10 admins, the owner or somebody twice among them).

---

### Task 1: The title

**Files:**
- Create: `third_party/utf8proc/` (`utf8proc.c`, `utf8proc.h`, `utf8proc_data.c`, `LICENSE.md`, `README.md`), `licenses/utf8proc.txt`, `bmclient/include/bmc/group_title.h`, `bmclient/src/group_title.cpp`, `tests/bmclient/group_vectors.h`, `tests/bmclient/group_title_test.cpp`
- Modify: `bmclient/CMakeLists.txt`, `tests/bmclient/CMakeLists.txt`, `scripts/check-third-party-licences.py`, `THIRD_PARTY.md`

**Interfaces:**
- Produces, in `group_title.h`:

```cpp
namespace bmc::group {
constexpr int kMaxTitle = 64; // code points
enum class TitleFault { None, Empty, Long, Character };
// Character: one that no title may hold, or text that is no UTF-8. Looked for first, then Long.
TitleFault titleFault(std::string_view title);
// T of docs/groups.md. Throws Error(Argument) for a title with a fault.
std::string titleForm(std::string_view title);
} // namespace bmc::group
```

- Produces, in `tests/bmclient/group_vectors.h`, for the tests of all tasks: `const json::Value &bmc::test::groupVectors()` (`groups.json`) and `const json::Value &bmc::test::groupRuleVectors()` (`group-rules.json`), each read and parsed once.

- [x] **Step 1: Bring in utf8proc**

The release `https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v2.12.0.tar.gz` has the SHA-256 `f564011d38b2888d583d510b08e69ffa15aa117155db1b9b49ef1dfe1fa25111`. Copy the three sources and `LICENSE.md` byte for byte. The README follows `third_party/swagger-ui/README.md`: what it is for, version, archive with checksum, a table of the files with SHA-256, licence (MIT, and Unicode's for the data). In place of "Updating" it says that this version stays: `v1` of the groups is bound to Unicode 18.0, and tables of another version would refuse or allow other titles. `bmclient/CMakeLists.txt` gets a static library `utf8proc` with `UTF8PROC_STATIC` as a public definition, which `bmclient` links privately.

- [x] **Step 2: Let the licence check ask for it, and see it fail**

In `check-third-party-licences.py`: `"utf8proc": "licenses/utf8proc.txt"` in `SHIPPED`, a row that compares `licenses/utf8proc.txt` with `third_party/utf8proc/LICENSE.md`, and `utf8proc X.Y.Z` in `names`, with the version taken from `UTF8PROC_VERSION_MAJOR`, `_MINOR` and `_PATCH` in the header.

Run: `python3 scripts/check-third-party-licences.py SECP256K1 MINIUPNPC`, with the directories the two are built from: the submodules, or `_deps/secp256k1-src` and `_deps/miniupnpc-src` of a build with Qt.
Expected: it names the missing licence text and the missing entry in `THIRD_PARTY.md`, and nothing else.

- [x] **Step 3: Add `licenses/utf8proc.txt` and the entry in `THIRD_PARTY.md`, and see those lines go**

- [x] **Step 4: Write the failing tests**

```cpp
TEST(group_title_forms)    // titles: every spelling has no fault and gives the form of its row
TEST(group_title_faults)   // badTitles: the fault that is named; titleForm throws
TEST(group_title_counts_characters)
{
    std::string wide, plain; // U+FDFA is one character here, and eighteen in T
    for (int i = 0; i < 64; ++i)
        wide += "\xEF\xB7\xBA", plain += "\xF0\x9D\x94\x98"; // U+FDFA, U+1D518
    CHECK(titleFault(wide) == TitleFault::None);
    CHECK(titleFault(plain) == TitleFault::None);
    CHECK(titleFault(wide + "a") == TitleFault::Long);
    CHECK_EQ(titleForm(plain), std::string(64, 'u'));
}
TEST(group_title_broken_text) // "\xff", "a\xc0\x80", "a\xed\xa0\x80", "a\xe2\x82": Character
TEST(group_title_tables)
```

`group_title_tables` goes through all code points from 0 to 0x10FFFF without the surrogates, takes those for which `"x" + c + "x"` has no fault, and hashes `titleForm("x" + c + "x") + "\n"` of each in one `Hasher`. The result is `unicode.sha256` of the vectors, and the number of characters is 172,806.

- [x] **Step 5: Run the tests of `group_title`** and see them fail: the functions are not there.

- [x] **Step 6: Write `group_title.cpp`**

`utf8proc_map` with `UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_COMPAT | UTF8PROC_CASEFOLD | UTF8PROC_IGNORE` gives `NFKC_Casefold`; its result is freed with `free`. `utf8proc_category` gives the category. Only U+0020 counts as a space afterwards: the form has turned the others into it, all but U+1680, which stays.

- [x] **Step 7: Run the tests of `group_title`.** Expected: 5 run, 0 failed.

- [x] **Step 8: Commit** as `feat(core): the title of a group, and the form that goes into its keys`

### Task 2: Keys, the owner's signature, wraps and the box

**Files:**
- Create: `bmclient/include/bmc/group_keys.h`, `bmclient/src/group_keys.cpp`, `bmclient/include/bmc/group_seal.h`, `bmclient/src/group_seal.cpp`, `tests/bmclient/group_keys_test.cpp`
- Modify: `bmclient/include/bmc/bytes.h`, `bmclient/src/bytes.cpp`, `tests/bmclient/foundation_test.cpp`, `tests/bmclient/group_vectors.h`, both `CMakeLists.txt`

**Interfaces:**
- Consumes: `titleForm`.
- Produces, in `bytes.h`:

```cpp
// Base64 with the standard alphabet and padding.
std::string base64(ByteView b);
// nullopt for anything base64() would not have written: white space, a missing or an extra '=',
// another alphabet, bits left over.
std::optional<Bytes> unbase64(std::string_view text);
```

- Produces, in `group_keys.h`:

```cpp
// The group's own address. Everything here is worked out as docs/groups.md says, "Keys".
Identity coordinatorOf(IdentityRef owner, std::string_view title);
// `members`: all addresses on the list, the owner's among them, in any order.
Identity privateChan(IdentityRef coordinator, int64_t created, int64_t number,
                     std::vector<std::string> members);
Identity publicChan(std::string_view coordinator, int64_t created, int64_t number);

struct PublicKeys {
    Bytes signing, encryption; // 33 bytes each (compressed)
    bool operator==(const PublicKeys &) const = default;
};
Bytes publicKey(ByteView secret); // of 32 bytes; throws if they are no private key
PublicKeys publicKeys(IdentityRef identity);
// Whether 33 bytes are a public key: a point of the curve.
bool isPublicKey(ByteView key);
// The version 4 address of two public keys. A member finds the address of a private chan so.
std::string addressOf(const PublicKeys &keys);
// Whether they are the keys of this address, of any version.
bool keysMake(std::string_view address, const PublicKeys &keys);

struct OwnerRecord {
    std::string address;
    PublicKeys keys;
    Bytes signature; // 64 bytes, r and s
    bool operator==(const OwnerRecord &) const = default;
};
OwnerRecord signOwner(IdentityRef owner, std::string_view coordinator, int64_t created);
bool ownerSigned(const OwnerRecord &record, std::string_view coordinator, int64_t created);
```

- Produces, in `group_seal.h`:

```cpp
// The random numbers that go into one state.
struct Seal {
    Secret contentKey{32};
    Bytes nonce = Bytes(24); // in front of the box
    Secret ephemeral{32};    // e of docs/groups.md
    static Seal draw();
};
// `readers`: public encryption keys.
Bytes wrapKey(const Secret &contentKey, const Secret &ephemeral, std::string_view associated,
              const std::vector<Bytes> &readers);
// Whether these can be wraps at all: E is a point, and one or more whole entries follow.
bool wrapsWhole(ByteView wraps);
// The content key, if one of the entries is for this private encryption key.
std::optional<Secret> unwrapKey(ByteView wraps, std::string_view associated, ByteView secret);
Bytes sealBox(std::string_view text, const Seal &seal, std::string_view associated);
std::optional<std::string> openBox(ByteView box, const Secret &contentKey,
                                   std::string_view associated);
```

- `group_vectors.h` gets `Identity groupPerson(const std::string &name)`: somebody of `people`, with their address and private keys.

- [x] **Step 1: Write the failing tests**

```cpp
TEST(base64_known)   // "", "f", "fo", "foo", "foob", "fooba", "foobar" of RFC 4648, both ways;
                     // the 256 bytes 0 to 255 come back
TEST(base64_strict)  // nullopt: "Zg", "Zg=", "Zg===", "Zh==" (bits left over), "Zm9v\n", " Zm9v",
                     // "Zm 9v", "Zm-_", "Zg==Zg==", "====", "Z"

TEST(group_keys_coordinator)  // coordinators: address, both private keys, publicKeys, and
                              // addressOf(publicKeys) == address
TEST(group_keys_private_chan) // privateChans: the coordinator is alice's "Friends"; the same keys
                              // with `members` in the opposite order
TEST(group_keys_public_chan)  // publicChans
TEST(group_keys_make_address) // keysMake is true for everybody in `people` (erin has version 3),
                              // false with the two keys swapped, for another's address, "BM-ben",
                              // and for keys of 32 and of 65 bytes
TEST(group_keys_owner)        // owners: signOwner gives `record`; ownerSigned takes it, and
                              // `otherSignature` in its place. It refuses another coordinator,
                              // created + 1, another address, swapped keys, one changed byte in the
                              // signature, 0, 63, 65 and 64 zero bytes of signature
TEST(group_seal)              // seal: wrapKey gives `wraps`, sealBox gives `box`; each of `secrets`
                              // unwraps the content key, `stranger` does not; openBox gives `text`
TEST(group_seal_refuses)      // openBox, and unwrapKey of wraps made for one reader, give nullopt for
                              // another `associated` and for any one byte changed; openBox for the box
                              // cut anywhere; wrapsWhole is false for 0, 33, 80 and 82 bytes and for an
                              // E of 33 zeros
TEST(group_seal_draws)        // two draws differ in all three parts; what one seals opens again
```

- [x] **Step 2: Run them** with `--filter group_` and `--filter base64` and see them fail.

- [x] **Step 3: Write the code**

libsodium has base64 (`sodium_bin2base64`, `sodium_base642bin` with `sodium_base64_VARIANT_ORIGINAL`), and the cipher `crypto_aead_xchacha20poly1305_ietf_*`. libsecp256k1 makes the public keys, the shared point (as `sharedFast` in `wire.cpp` does, x only) and the signature: its default nonce is that of RFC 6979 and its s is the lower one. Its verifier takes only the lower s, so bring the signature there first (`secp256k1_ecdsa_signature_normalize`). `secp256k1_context_static` can do neither public keys nor signatures: use one context made for that, as `phrase.cpp` does. The keys of a search are wiped, also those of the tries that did not fit.

- [x] **Step 4: Run them again**, then all of `bmclient_tests`. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the keys of a group, the owner's signature and the seal of a state`

### Task 3: The state

**Files:**
- Create: `bmclient/include/bmc/group_state.h`, `bmclient/src/group_state.cpp`, `bmclient/src/group_json.h`, `bmclient/src/group_json.cpp`, `tests/bmclient/group_state_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Consumes: everything of Tasks 1 and 2.
- Produces, in `group_state.h`:

```cpp
enum class Kind { Private, Public };
using Tag = uint64_t; // the first 8 bytes of SHA-256(author || id), big-endian

struct Limits {
    struct Part {
        int64_t hour, day, first, bytes;
        bool operator==(const Part &) const = default;
    };
    Part chat{120, 1000, 100, 4096}, post{5, 20, 3, 261000};
    int64_t add = 50, removePercent = 10, removeMin = 20; // for one admin and one day
    int64_t keyChanges = 6;
    bool operator==(const Limits &) const = default;
};
struct Member {
    int day = 0;    // of joining, since 1970-01-01
    std::string by; // who let them in; empty in a public group whose box is closed
    Bytes key;      // the public encryption key; empty where the state does not tell it
    bool operator==(const Member &) const = default;
};
// The list, and what else of a state the rules need (group_rules.h).
struct List {
    Kind kind = Kind::Private;
    bool history = false; // private groups: newcomers may read what was written before
    std::string owner;
    std::vector<std::string> admins; // without the owner
    std::map<std::string, Member> members; // by address, as `banned`, which says who banned them
    std::optional<std::map<std::string, std::string>> banned; // nullopt: the box is closed
    Limits limits;
    std::vector<Tag> applied, held;
    bool operator==(const List &) const = default;
};
struct Restored {
    int64_t rev = 0;
    Bytes sha256;
    int64_t next = 0;
    bool operator==(const Restored &) const = default;
};
struct ChanKeys {
    Secret key{32}; // the private encryption key
    Bytes signing;  // the public signing key
};
struct State {
    int64_t created = 0, rev = 0, number = 0;
    bool closed = false, requests = false;
    std::string name, title, about;
    std::optional<Restored> restored;
    OwnerRecord owner;
    List list;                    // in a private group whose box is closed only `kind` is known
    std::optional<ChanKeys> chan; // of a private group, from the box
    Bytes server;                 // 8 bytes when a server runs the group
    // What readState() adds, and writeState() does not look at.
    bool opened = false;
    Secret contentKey; // 32 bytes when the box was opened: what a `key` message carries
    Bytes sha256;      // of the body
};

// What opens the box: the private encryption key of somebody it is wrapped for, or the content key.
struct Opener {
    ByteView reader, content; // 32 bytes, or nothing
};
// nullopt for what is no state of this coordinator, for one with anything wrong, and when `content`
// does not open the box. A `reader` it is not wrapped for gets the state with the box closed.
std::optional<State> readState(std::string_view body, std::string_view coordinator,
                               const Opener &opener = {});
// The body of the broadcast. The box is wrapped for the coordinator and for the owner, the admins
// or members whose key is known; a private group needs the keys of all.
std::string writeState(const State &state, IdentityRef coordinator, const Seal &seal);

bool newer(const State &a, const State &b);
// Whether the group has gone on without `mine`.
bool goneOnWithout(const State &current, const State &mine);
```

- Produces, in `src/group_json.h`, for Task 4 as well: a writer of one object with its members in the order they are added (text, whole number, yes or no, bytes in base64, a ready piece of JSON), and readers of a `json::Value` that give `nullopt` for anything else: a whole number between two bounds, bytes of a given length, a whole number of records of a given length, a valid address, a public key, a title, the name of a group (`parseNick` with `Sigil::Group`), the `limits` (capped at the highest allowed). `limits` can be written with it too.

- [x] **Step 1: Write the failing tests**

The helper `stateOf(const json::Value &opened)` turns `opened` of a vector into a `State`. In a public group it puts in the keys of the people the vector's `people` has. `sameState(const State &, const json::Value &expected)` compares every part with `opened` or `closed` of a vector: what is missing there is empty here.

```cpp
TEST(group_state_read)     // states and otherStates: opened with the key of `reader` and of the
                           // coordinator (alice's "Friends"), closed for dave and for nobody; sha256.
                           // states: contentKey is drawn.contentKey, and that opens the box as well
TEST(group_state_written)  // states: writeState(stateOf(opened), coordinator, drawn) == body
TEST(group_state_refused)  // badStates: nullopt with the coordinator's key. With no key: nullopt
                           // unless `hidden`, and then a state with the box closed
TEST(group_state_wrong_content_key) // the first state with a content key of zeros: nullopt
TEST(group_state_of_another_group)  // the first state read for another coordinator: nullopt
TEST(group_state_chan)     // the chan of the first state is the one a member can write to:
                           // addressOf({chan->signing, publicKey(chan->key)}) is the address of
                           // privateChan(coordinator, created, number, members)
TEST(group_state_full)     // public: 1000 members, 10 admins, 500 banned by 200 different people,
                           // 2000 applied, 1000 held, 500 characters of `about`; private: 200
                           // members, the rest the same. Written, at most 190,000 bytes, read back equal
TEST(group_state_too_much) // writeState throws for one more of each of these (201 and 1001 members,
                           // 11 admins, 501 banned, 2001 applied, 501 characters of `about`), for a
                           // title with a fault, for a member of a private group without a key, an
                           // admin who is no member, a banned member
TEST(group_state_by)       // a public group of the owner and 299 others, each let in by a different
                           // stranger: written. In the order of the list the first 255 of them keep
                           // who it was, and for the rest it is the owner
TEST(group_state_damaged)  // of each states[].body: every prefix is refused; 2000 times one byte at a
                           // place from std::mt19937(1) becomes another: no exception
TEST(group_state_newer)    // created before rev before the lower sha256; no state is newer than itself
TEST(group_state_gone_on)  // current has restored {17, h, 1018} and rev 1020, the same created. True
                           // for mine: rev 18; rev 17 with a hash below h; rev 1019 without `restored`;
                           // rev 1019 with next 1019. False for: rev 17 with h; rev 17 above h; rev 16;
                           // rev 1019 with next 1018; rev 18 of another created; current without
                           // `restored`
```

Where a full group needs addresses in numbers, make them from counted hashes with `ntb_address_encode` (version 4). A key can be the same for all of them.

- [x] **Step 2: Run the tests of `group_state`** and see them fail.

- [x] **Step 3: Write `group_json` and `group_state.cpp`**

`writeState` reads its own work with `readState` before it returns it and throws if that refuses: nobody publishes what others will not take. The order in lists is that of the 20 bytes of the hash and then of the version, not that of the address as text.

- [x] **Step 4: Run the tests of `group_state`**, then all of `bmclient_tests`. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the state of a group, written and read`

### Task 4: The messages

**Files:**
- Create: `bmclient/include/bmc/group_message.h`, `bmclient/src/group_message.cpp`, `tests/bmclient/group_message_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Consumes: `Kind`, `Tag`, `Limits`, `PublicKeys`, `keysMake`, `titleFault`, `group_json.h`, `splitBotTrailer`.
- Produces, in `group_message.h`:

```cpp
enum class Cmd {
    Chat, Post, Add, Remove, Ban, Unban, Leave, Hide, Unhide, Asks, Request,
    Accept, Key, Owner, State, Order
};
struct Undo {
    std::string admin;
    int64_t since = 0;
    std::vector<std::string> except;
};
// What the owner asks of a coordinator on a server. What is not set is not asked for.
struct Order {
    std::optional<std::vector<std::string>> admins;
    std::optional<std::string> name, about; // name: "" for none
    std::optional<bool> requests, history;
    std::optional<Limits> limits;
    std::optional<Kind> kind;
    std::vector<Tag> allow, refuse;
    std::optional<Undo> undo;
    Bytes takeOver; // 32 bytes, or nothing
    bool changeKey = false, close = false;
};
// One message of a group. Only what its command has is set (the table in docs/groups.md).
struct Message {
    Cmd cmd = Cmd::Chat;
    std::string group;   // the coordinator's address
    Bytes id;            // 8 bytes
    int64_t time = 0;    // `time`, or `sent` of a chat and a post: milliseconds
    std::string subject, body;
    std::string address; // whom it is about
    PublicKeys keys;     // of `address`
    std::vector<Bytes> messages; // 32 bytes each
    std::string words;
    int64_t until = 0;
    Bytes token, state, key, object;
    std::string title;
    Order order;
};
// nullopt for what is no message of a group and for one with anything wrong.
std::optional<Message> readMessage(std::string_view body);
std::string writeMessage(const Message &message);

struct Invite {
    std::string group, title, name; // name: "" for none
    Kind kind = Kind::Private;
    Bytes token; // 16 bytes
};
std::optional<Invite> readInvite(std::string_view body); // from the last line of a letter
std::string writeInvite(const Invite &invite);           // that line

struct Recover {
    int64_t created = 0, rev = 0;
};
std::optional<Recover> readRecover(std::string_view body);
std::string writeRecover(const Recover &recover);
```

- [x] **Step 1: Write the failing tests**

```cpp
TEST(group_message_round)     // messages.messages, .invites and .recovers: read, and written again to
                              // the same text (of an invite with words above it: the last line)
TEST(group_message_parts)     // the parts of messages 0, 2, 9 and 16, by hand: chat (time
                              // 1797552000250, body), add (id 0..7, dave's address and keys), asks
                              // (until), the order with everything (admins {ben}, name "+friends",
                              // about "", requests false, history true, limits the default ones,
                              // kind Public, two tags to allow, one to refuse, undo, takeOver,
                              // changeKey, close)
TEST(group_message_refused)   // badMessages, all three lists: nullopt
TEST(group_message_later)     // each good message and recover with `"later":{"a":[null]},` behind its
                              // first '{': read as without it
TEST(group_message_any_order) // {"cmd":"leave","group":...,"time":...,"id":...,"version":1,
                              // "type":"group","app":"ynotbit"} is a leave
TEST(group_message_limits_capped) // an order with chat.hour 5000: 1200
TEST(group_message_wrong)     // writeMessage throws for a chat without words, an add whose keys do not
                              // make the address, an order for nothing, a token of 15 bytes
TEST(group_message_damaged)   // every prefix of every good text is refused by all three readers; 200
                              // changed bytes each from std::mt19937(1): no exception
```

- [x] **Step 2: Run the tests of `group_message`** and see them fail.

- [x] **Step 3: Write `group_message.cpp`**

The members stand in the order of the table in `docs/groups.md`, those of an `order` in the order in which the text below the table names them. As in Task 3, a writer reads its own work and throws if that refuses.

- [x] **Step 4: Run the tests of `group_message`**, then all of `bmclient_tests`. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): the messages of a group`

### Task 5: The list and the next state

**Files:**
- Create: `bmclient/include/bmc/group_rules.h`, `bmclient/src/group_rules.cpp`, `tests/bmclient/group_rules_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Consumes: `List`, `Member`, `Kind`, `Tag`, `Cmd`, `Message`.
- Produces, in `group_rules.h`:

```cpp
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
Tag tagOf(std::string_view author, ByteView id);
// nullopt for a message that is no statement about the list.
std::optional<Statement> statementOf(const Message &message, std::string_view author,
                                     int64_t arrived);

enum class Fate { Ignored, Done, Refused, Waits, Counts };
// The owner's answers to what waits. Only the coordinator's program has them.
struct Answers {
    std::set<Tag> allow, refuse;
};
struct Outcome {
    List list;               // `applied` and `held` are those of the state
    std::vector<Fate> fates; // one for each statement, in the order they came in
};
// The list of a state with the statements that count. `published`: P of docs/groups.md.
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
    bool full = false;  // some had to leave `applied`
};
// What the next state lists. `draft`: its list, which is that of listAfter() with what the owner has
// changed. `fates`: from listAfter(). `now`: its time. Tags of the old state that belong to nothing
// given here stay.
Next nextState(const List &state, const List &draft, const std::vector<Statement> &statements,
               const std::vector<Fate> &fates, int64_t now,
               const std::vector<OrderMade> &orders = {});
```

- [x] **Step 1: Write the failing tests**

A case of `cases` is about people by name; `people` has their addresses. A statement is a row as `about` at the top of the file says. A failed check names the case (`about`).

```cpp
TEST(group_rules_lists)       // cases: listAfter gives `after` and `fates`. `banned` null: nullopt
TEST(group_rules_any_order)   // cases, with the statements reversed: the same list, and each
                              // statement keeps its fate
TEST(group_rules_next)        // cases with `next`: nextState gives applied, held, moves and due. Its
                              // draft is `draft` of the case, or the list of listAfter
TEST(group_rules_tag)         // tagOf(ben, id 0..7) is the first 8 bytes of the SHA-256 of both
TEST(group_rules_statement)   // of an `add` (with its key), a `leave` (about the author); nullopt for a
                              // chat and for a `hide`
TEST(group_rules_key)         // whoever an `add` lets in has its key in the new list
TEST(group_rules_said_twice)  // each case of `cases` with every statement twice, the copy a day later:
                              // the same list, the same fate for both, the same `next`
TEST(group_rules_daily_limits) // the limits of a new group: of 51 people let in by one admin on one
                              // day one waits. Of 209 members of a public group an admin can put out
                              // 20 on one day, of 300 it is 30
TEST(group_rules_room)        // private with 199 members and two new ones: the earlier gets in.
                              // Public with 1000: nobody. 500 banned and one more ban: out, not listed
TEST(group_rules_lists_are_bounded) // 101 of one admin wait: 100 in `held`, the last to arrive in
                              // `applied`. 2001 orders: 2000 in `applied` without the first, `full`
TEST(group_rules_many)        // 100,000 adds of one admin on one day, each for somebody else: 50 count,
                              // the rest wait, listAfter and nextState take less than 10 seconds
                              // together (it is a fraction of one; a quadratic step takes minutes)
```

The document says that a statement that comes again is one statement, which arrived when the first copy did. Both functions see to that themselves: a caller may give them every copy.

- [x] **Step 2: Run the tests of `group_rules`** and see them fail.

- [x] **Step 3: Write `group_rules.cpp`**

Three steps that can be read against the document: the fate of each statement, the list, the next state. Nothing is quadratic in the number of statements. With `banned` at `nullopt`, the new list has `nullopt` too until a ban is entered; then it has those the program knows of. A list differs from another when somebody is on only one of them or has another day, or another who let them in or banned them. The key does not count, as a public state does not tell it.

- [x] **Step 4: Run the tests of `group_rules`**, then all of `bmclient_tests`. Expected: 0 failed.

- [x] **Step 5: Commit** as `feat(core): who is a member of a group, and what the next state lists`

### Task 6: What a program takes from the chan

**Files:**
- Create: `bmclient/include/bmc/group_chan.h`, `bmclient/src/group_chan.cpp`, `tests/bmclient/group_chan_test.cpp`
- Modify: both `CMakeLists.txt`

**Interfaces:**
- Consumes: `List`, `Cmd`, `Message`.
- Produces, in `group_chan.h`:

```cpp
int64_t lifeOf(Cmd cmd); // seconds: 7 days or 28
// The moment a message counts for, in seconds. `sent` is in milliseconds.
int64_t momentOf(Cmd cmd, int64_t sent, int64_t expires, int64_t arrived);

// One object from a chan, opened.
struct Arrival {
    Cmd cmd = Cmd::Chat;
    std::string sender;
    int64_t sent = 0; // milliseconds: `sent` or `time`, 0 where the message has none
    int64_t expires = 0, arrived = 0;
    size_t bytes = 0; // of the body, of a post with the subject
};
Arrival arrivalOf(const Message &message, std::string_view sender, int64_t expires,
                  int64_t arrived);

// The group as it is, and the chan the object came from.
struct Place {
    const List &list; // of listAfter()
    std::string_view coordinator, chan;
    int64_t published = 0; // P of the newest state
    bool closed = false, requests = false;
    bool boss = false;              // this program is the owner's or an admin's
    std::optional<int64_t> left;    // when the group left this chan
    std::optional<int64_t> wentOut; // when the sender went out, if they were a member once
};
// How many of this sender's messages of the same command were taken in the hour and on the day of a
// moment. Asked for only when it matters.
struct Taken {
    int64_t hour = 0, day = 0;
};
enum class Verdict { Drop, Former, Over, Take }; // Former and Over are folded
Verdict judge(const Arrival &arrival, const Place &place,
              const std::function<Taken(int64_t moment)> &taken);
```

- [x] **Step 1: Write the failing tests**

```cpp
TEST(group_chan_verdicts)   // chans: the messages of a case one after the other; what is taken of
                            // `chat` and `post` is counted by sender, command, hour and day. A failed
                            // check names the case and the place of the message
TEST(group_chan_new_group)  // the limits of a new group, for somebody who joined 30 days ago: of 121
                            // chats in an hour one is over, of 1001 on a day one, of 6 posts in an hour
                            // one, of 21 on a day one; 4096 bytes are taken, 4097 are over. For
                            // somebody who joined today 100 chats and 3 posts are taken
TEST(group_chan_moment)     // sent before expiry - life: expiry - life. After the arrival: the arrival.
                            // Else sent / 1000. For a chat 7 days, for a post 28
TEST(group_chan_arrival)    // of a chat (the bytes of two Cyrillic letters are 4), of a post (subject and body), of a
                            // request (sent 0)
TEST(group_chan_asks_little) // `taken` is not called for a stranger's chat, a statement or a chat that
                            // is too long
```

- [x] **Step 2: Run the tests of `group_chan`** and see them fail.

- [x] **Step 3: Write `group_chan.cpp`**: `judge` is the numbered list of the document, in its order.

- [x] **Step 4: Run the tests of `group_chan`**, then all of `bmclient_tests` and `ctest --test-dir build-core -R "group-vectors|bmclient"`. Expected: all pass.

- [x] **Step 5: Commit** as `feat(core): what a program takes from the chan of a group`

### Task 7: The whole

Done by whoever runs the plan, not by a worker.

- [x] **Step 1:** Change one rule at a time in the C++ code (a sorted list left unsorted, `<` for `<=` at each time bound, the owner not looked at, a cap off by one, `held` not looked at, a wrong byte order) and see at least one test fail for each. What no test notices gets a vector or a test.
- [x] **Step 2:** Run the tests of `group_` and `base64` in a build with `-fsanitize=address,undefined`.
- [x] **Step 3:** Build with Qt and run the whole of CTest; `scripts/check-third-party-licences.py` and `scripts/update-error-catalog.py --check` pass.
- [x] **Step 4:** Section 17 of the design says in both languages that step 3 is done. The plan's boxes are ticked.
- [x] **Step 5:** The merge waits for the user's word. Given on 2026-12-23, merged as `9c9ac1b`.
