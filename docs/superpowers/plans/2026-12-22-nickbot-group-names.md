# Group names (`+name`) at the nickbot: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The nickbot holds names of groups, `+friends`, keeps `+bitmessage`, `+general` and `+ynotbit` free, and goes live before any app has groups, with nothing changed for ynotbit 0.9.0 and older.

**Architecture:** One more value of `Sigil` in the Go service and in the C++ core, held together by the shared table of cases. The registry finds a group only when the search has the `+`, and the answers leave a group's name out unless the command asked for one. The app, which has no groups yet, goes on refusing `+` wherever it takes a nickname.

**Tech Stack:** Go 1.24 (`nickbot/`), SQLite, C++20 (`bmclient/`), Qt 6.8 Widgets (`src/`), CTest, Docker for the service.

**Spec:** `docs/superpowers/specs/2026-12-18-group-chats-design.md`, section 11 and step 2 of section 17. Russian text beside it (`.ru.md`).

## Global Constraints

- `+name`, no suffix. The name is 3 to 32 ASCII characters: a letter, then letters, digits, `_` and `-`. Case is ignored as for `@`; the spelling that was registered is kept for show.
- An address has one name, of any sigil. A name that is given up is free at once. Neither rule changes.
- **A `+` name stands in the last line of an answer, the one for programs, only when the command had a `+`** (`/address +name`, `/search +term`, `/register +name`, `/unregister +name`), or when an address asks for its own name with `/whoami`, which no released app sends. ynotbit up to 0.9.0 throws away a whole last line with a prefix it does not know, and then waits for an answer in vain.
- The protocol stays `"v":1`: no new field, command or error code. The registry's schema stays 2.
- No new `tr()` string: the app refuses `+` in the words it has for a nickname that is none.
- `/help` and the bot's message about a bad nickname do not speak of `+` yet **(my call)**. A person who typed `/register +friends` by hand would lose their own `@name` and get nothing for it. The plan of step 5 changes both texts, when the app has groups.
- The repository is public: no host names, folders, logins or addresses of the running service in files or commit messages.
- `gofmt -l nickbot` prints nothing (CI checks it). Changed C++ lines are formatted with the repository's `.clang-format`; the rest of a file stays as it is.
- Work on `feature/nickbot-groups`, branched from `main`. Stage named paths only.

## Review Focus

1. Somebody with 0.9.0 searches for `crowd` while a dozen groups are called that: the people are all shown, and "there are more" speaks of people only. (Task 3)
2. Somebody typed `/register +benders` by hand and later takes `@ben` in the app: the app sees the answer, and the words say which name is gone. (Task 3)
3. An identity asks for `+friends` in *Nickname...*, in *New identity* or through the local API: refused, nothing is sent, and it keeps the nickname it has. (Task 2)
4. The nickbot answers somebody else's question about `+friends`, and the address is a contact called `@ann`: the contact stays `@ann`. Every app hears every answer. (Task 2)
5. `/register +General` while `+general` is reserved: refused. `@general` is another name and stays free. (Task 3)

---

### Task 1: `+` in the syntax, in both languages

**Files:**
- Modify: `nickbot/internal/nick/nick.go`, `bmclient/include/bmc/nickbot.h`, `bmclient/src/nickbot.cpp`
- Test: `nickbot/testdata/nick_cases.txt`, `nickbot/internal/nick/nick_test.go`, `tests/bmclient/nickbot_test.cpp`

**Interfaces:**
- Produces (Go): `nick.Group Sigil = '+'`; `func IsGroup(nickname string) bool`, true for a written nickname that begins with `+`.
- Produces (C++): `bmc::nickbot::Sigil::Group = '+'`. `parseNick`, `parseTerm` and `parseTrailer` take it with no change of signature.

- [x] **Step 1: Write the failing tests**

In `nick_cases.txt` the comment says "A person (@), a bot (/) and a group (+) are case-insensitive", and these lines are new (kind TAB input TAB key):

```
ok	+friends	+friends
ok	+Friends	+friends
ok	+My_Group-2	+my_group-2
ok	+abc	+abc
no	+
no	+ab
no	++friends
no	+@friends
no	+1friends
no	+friends!
no	+ friends
```

In `nick_test.go`: `"+": Group` in the map of `TestSigilsAndKinds`; in the table of `TestParseTerm`

```go
{"+Bena", Group, "bena", nil},
{"+ben", 0, "", ErrTooShort},
{"++bena", 0, "", ErrSyntax},
```

and a new test:

```go
func TestIsGroup(t *testing.T) {
	for text, want := range map[string]bool{"+friends": true, "@friends": false, "/friends": false, "#friends": false, "": false} {
		if IsGroup(text) != want {
			t.Errorf("IsGroup(%q) = %v", text, !want)
		}
	}
}
```

In `nickbot_test.cpp`: `a_nickname_has_a_kind_a_name_and_a_key` checks that `parseNick("+Ben")` has `Sigil::Group` and the key `+ben`; `search_terms_have_a_least_length_and_a_narrow_alphabet` gets `{"+Bena", Ok, '+', "bena"}`, `{"+ben", TooShort}` and `{"++bena", Syntax}`.

- [x] **Step 2: Run them to see them fail**

Run: `(cd nickbot && go test ./internal/nick)` and `cmake --build build --target bmclient_tests`
Expected: `undefined: Group`, and `no member named 'Group' in 'bmc::nickbot::Sigil'`.

- [x] **Step 3: Add the value in both languages**

`validSigil` in Go and `isSigil` in C++ accept it. `Key` and `key()` need no code: only a chan keeps its case. The comments that list the sigils name the fourth one.

- [x] **Step 4: Run the tests to see them pass**

Run: `(cd nickbot && go test ./...)` and `cmake --build build --target bmclient_tests && build/tests/bmclient/bmclient_tests`
Expected: every Go package `ok`; the last line of the C++ run says `0 failed`.

- [x] **Step 5: Commit**

```bash
git add nickbot/internal/nick nickbot/testdata/nick_cases.txt bmclient/include/bmc/nickbot.h bmclient/src/nickbot.cpp tests/bmclient/nickbot_test.cpp
git commit -m "feat(nickbot): +name, the nickname of a group, in the syntax"
```

### Task 2: the app goes on refusing `+`

The core reads `+friends` as a nickname since Task 1, so without this the app would register one for an identity, which would lose its own.

**Files:**
- Modify: `src/nick_client.cpp` (`lookupAddress`, `search`, `registerNickname`, `learn`), `src/nickname_dialog.cpp` (`check`), `src/new_vault_dialog.cpp` (`registerOk`)
- Test: `tests/widgets_tests.cpp` (`testNickbots`, `testNicknameDialog`, `testNewIdentityRegisters`)

**Interfaces:**
- Consumes: `bmc::nickbot::Sigil::Group` (Task 1).
- Produces: nothing new. *Find people*, *Subscribe*, the local API and the MCP server ask through `NickClient`, so they refuse with it.

- [x] **Step 1: Write the failing tests**

`testNickbots`, after the check that `ann` got `@ann` from the nickbot:

```cpp
// Everybody who looks names up hears every answer, also one about a group.
answer(
    bot,
    R"({"v":1,"cmd":"address","ok":true,"query":"+friends","found":true,"nick":"+friends","address":")" +
        ann + R"("})");
nick.tick();
require(nick.nicknameOf(ann).text == "@ann", "a group's name is no contact's nickname");
```

`testNickbots`, after the check of the refused nickname, address and term:

```cpp
require(nick.lookupAddress("+friends") == nick.lookupAddress("ben") &&
            nick.search("+frie") == nick.search("b%n_") &&
            nick.search("+fr") == nick.search("b%n_") &&
            nick.registerNickname(me, "+friends") == nick.registerNickname(me, "mine"),
        "so is the name of a group, in the same words: an identity that took one would lose its "
        "own nickname");
```

`testNicknameDialog`, after the check of `#mine`:

```cpp
field->setText("+mine");
require(!ok->isEnabled(), "nor can an identity ask for a group's name");
```

`testNewIdentityRegisters`, after the check of `#chan`:

```cpp
field->setText("+group");
require(!create->isEnabled(), "nor is a group's");
```

- [x] **Step 2: Run them to see them fail**

Run: `cmake --build build --target desktop_tests`, then in an empty folder `QT_QPA_PLATFORM=offscreen <build>/desktop_tests` (2 to 5 minutes)
Expected: `FAIL: a group's name is no contact's nickname`.

The program has no filter and stops at the first failure. To see the other three checks fail, each before its guard is in, call only the three tests at the top of the `try` block in `main` while you work, and take that out before the commit.

- [x] **Step 3: Refuse a group's name in the six places**

`lookupAddress` and `registerNickname` treat a parsed `Sigil::Group` as no nickname. `search` answers any text that begins with `+` as it does today, with the words for `TermResult::Syntax`. `learn` keeps no such name. `NicknameDialog::check` leaves *Register* off and says nothing, as it does for any text that is no nickname. `NewVaultDialog::registerOk` takes a person's or a bot's name only, which is what its message says.

**Added after the last review, a seventh place:** `NickClient::checkRegistrations` skips an answer whose `query` begins with `+`. Without it, the answer to a `/register +name` typed by hand could be taken for the answer to the app's own request that was waiting, and the real answer was lost. The check is in `testNickbots`.

- [x] **Step 4: Run the tests to see them pass**

Run: all of `desktop_tests` as in step 2, and `cmake --build build --target api_tests && ctest --test-dir build -R '^(api|translations)$' --output-on-failure`
Expected: exit status 0 and no line with `FAIL`; both CTest tests pass.

- [x] **Step 5: Commit**

```bash
git add src/nick_client.cpp src/nickname_dialog.cpp src/new_vault_dialog.cpp tests/widgets_tests.cpp
git commit -m "feat(desktop): a group's name is no nickname for an identity or a contact"
```

### Task 3: what the nickbot answers

**Files:**
- Modify: `nickbot/internal/store/store.go` (`Search`), `nickbot/internal/service/service.go` (`register`, `nickname`)
- Test: `nickbot/internal/store/store_test.go`, `nickbot/internal/service/service_test.go`, `nickbot/internal/service/golden_test.go`, `nickbot/testdata/trailers.txt` (written by the test), `tests/bmclient/nickbot_test.cpp`

**Interfaces:**
- Consumes: `nick.Group`, `nick.IsGroup` (Task 1).
- Produces: `trailers.txt` with 28 lines. The six new ones come last, so the numbers of the old ones stay.

- [x] **Step 1: Write the failing tests**

`store_test.go`: `+Benders` joins the names of `TestSearchFindsPartsOfNamesWhateverTheCase`, with the cases `{"+bend", []string{"+Benders"}}`, `{"bend", nil}` and `{"@bend", nil}`. New test `TestGroupsTakeNoPlaceInASearchForPeople`: 12 names `+crowd00` to `+crowd11` and one `@my_crowd`; `searchNames(t, s, "crowd", 10)` gives `[@my_crowd]` and no more, `searchNames(t, s, "+crowd", 10)` gives 10 and more.

`service_test.go`, two new tests. Each row is a chat, its first line and what the last line must hold:

| `TestAGroupsNameIsHeldLikeAnyOther` | Expected |
|---|---|
| A: `/register +Friends` | `nick` `+Friends` |
| B: `/address +FRIENDS` | `found` true, `nick` `+Friends`, A's address |
| B: `/search +frie` | one result, `query` `+frie` |
| B: `/register +friends` | code `taken` |
| A: `/register +others` | `replaced` `+Friends` |
| B: `/register +friends` | no error: free at once |

| `TestAnswersToOlderAppsHaveNoGroupInThem` (A has `+benders`, B has `@benedict`) | Expected |
|---|---|
| shared address: `/search bend` | `No names for "bend".` |
| shared address: `/search @bend` | `No names for "@bend".` |
| shared address: `/search bene` | `1 name for "bene":` |
| shared address: `/nickname A`, `/nickname A B` | `A has no nickname.` |
| A: `/register @ben` | `Registered @ben for A (it replaces +benders).`; `nick` `@ben`, **no** `replaced` |

In the first four rows no `+` stands anywhere in the whole answer.

`TestReservedNames` seeds `+general` too: `/register +General` gives code `reserved` and `+General is reserved.`; `/register @general` succeeds.

`golden_test.go`: six steps at the end of the script: C `/register +Friends`, B `/address +friends`, B `/search +frie`, B `/search frie`, B `/nickname C`, C `/register @carol`.

- [x] **Step 2: Run them to see them fail**

Run: `(cd nickbot && go test ./internal/store ./internal/service)`
Expected: `bend = [+Benders] (more false), want []`; `crowd = [+crowd00 ...] (more true), want [@my_crowd]`; `TestAnswersToOlderAppsHaveNoGroupInThem` fails for `/nickname` and for `replaced:+benders`; `22 lines in the file, 28 in the conversation`.

- [x] **Step 3: Leave groups out where nobody asked for them**

`Search`: the condition on the sigil becomes `(sigil = ?2 OR (?2 = '' AND sigil <> '+'))`. It has to be in the query, before `LIMIT`: groups taken out afterwards would push people out of the ten. `nickname`: an entry for which `nick.IsGroup(e.Nick)` holds is not listed. `register`: `replaced` goes into the last line unless it is a group's name and the new name is not; the words name it always.

- [x] **Step 4: Write the shared file and read it in the core**

Run: `(cd nickbot && go test ./internal/service -update && git diff --stat testdata/trailers.txt)`
Expected: 6 lines added, none changed.

`nickbot_test.cpp`: 28 rows. Row 22 is `+Friends` of C, row 23 is found with that name, row 24 has one hit and the query `+frie`, row 25 has none, row 26 has no nickname for C, row 27 is `@carol` with `replaced` empty. The keys of rows 23 and 24 equal `keyOfAddressRequest(*parseNick("+friends"))` and `keyOfSearchRequest(Term{'+', "frie"})`.

- [x] **Step 5: Run everything to see it pass**

Run: `(cd nickbot && gofmt -l . && go vet ./... && go test -race ./...)` and `cmake --build build --target bmclient_tests && build/tests/bmclient/bmclient_tests`
Expected: no file named by `gofmt`, five packages `ok`, `0 failed`.

- [x] **Step 6: Commit**

```bash
git add nickbot/internal/store nickbot/internal/service nickbot/testdata/trailers.txt tests/bmclient/nickbot_test.cpp
git commit -m "feat(nickbot): a group is found only by its +"
```

### Task 4: the reserved names, the operator's numbers and the documents

**Files:**
- Modify: `nickbot/seed.example.txt`, `nickbot/internal/store/store.go` (`Stats`), `nickbot/cmd/nickbot/admin.go`, `docs/nickbot.md`, `nickbot/README.md`, `docs/superpowers/specs/2026-10-25-nickbot-design.md`
- Test: `nickbot/cmd/nickbot/seed_test.go`, `nickbot/cmd/nickbot/admin_test.go`, `nickbot/internal/store/store_test.go`

**Interfaces:**
- Produces: `store.Stats` with the field `Groups int` after `Chans`; `nickbot admin stats` prints `groups: N` after `chans: N`.

- [x] **Step 1: Write the failing tests**

- `TestTheExampleSeedKeepsGroupNamesFree` reads `../../seed.example.txt` with `parseSeed`: no error, and `+bitmessage`, `+general` and `+ynotbit` are there without an address.
- `TestAdminStats` registers `+friends` as a fourth name and expects `names: 4`, `groups: 1`, `addresses: 4`.
- `TestStatsExportAndAdminRemoval` registers `+friends` for `BM-group` and expects `Total` 4, `Groups` 1, `Addresses` 4 and four lines in the export.

- [x] **Step 2: Run them to see them fail**

Run: `(cd nickbot && go test ./...)`
Expected: `st.Groups undefined`; `stats lack "groups: 1"`; `+bitmessage is not kept free`.

- [x] **Step 3: Count the groups and reserve the names**

`seed.example.txt` ends with a comment, "Names of groups that nobody should be able to take.", and the three names, one a line.

- [x] **Step 4: Run the tests to see them pass**

Run: `(cd nickbot && gofmt -l . && go vet ./... && go test -race ./...)`
Expected: no file named, five packages `ok`.

- [x] **Step 5: Bring the documents up to date**

- `docs/nickbot.md`, *Nicknames*: a row `+`, a group, held by any address, and ynotbit will register it from the address of the group's coordinator; "one name for a person, a bot or a group".
- `docs/nickbot.md`, *Commands*: `/nickname` leaves a group's name out, and `/search` finds groups only for a term that begins with `+`.
- `docs/nickbot.md`, *Answers*: the rule on `+` from the Global Constraints, with its reason.
- `docs/nickbot.md`, *Operating on the registry*: `stats` counts groups. An image from before groups does not start with a seed file that has a `+` line, and would put groups into every search. So to go back, remove the `+` names with the newer image (`admin export` lists them), then put the older seed file back.
- `nickbot/README.md`: `+friends` for a group in the first sentence. The nickbot spec, 3.1: one line under the table, "Revised 2026-12-22: `+` for a group", with a link to section 11 of the group chats design.

- [x] **Step 6: Commit**

```bash
git add nickbot/seed.example.txt nickbot/internal/store nickbot/cmd/nickbot docs/nickbot.md nickbot/README.md docs/superpowers/specs/2026-10-25-nickbot-design.md
git commit -m "feat(nickbot): three group names kept free, groups in the operator's numbers"
```

### Task 5: merge and go live

Each of the two parts waits for the user's word. The host, its folders and the start script are in the operator's notes, not here.

**Merge**

- [ ] **Step 1:** Commit the approved design in both languages and this plan. Run all of `ctest --test-dir build` in parts.
- [ ] **Step 2:** Push the branch and run CI on its exact tip: Linux, macOS, Windows and the Qt-free core (which builds the nickbot and runs its end-to-end test) are green. Merge with `--no-ff`.

**Go live**

- [ ] **Step 3:** Build the image from a clean checkout of the merged commit: `scripts/build-image.sh [ssh-host] ynotbit-nickbot:[date] nickbot`.
- [ ] **Step 4:** Keep a consistent copy of the registry, the seed file, and the output of `admin stats` and `admin export`.
- [ ] **Step 5:** Rehearse with the new image. On the copy of the registry `admin export` is the same as before and `admin stats` has `groups: 0`. In an empty data folder, with a throwaway phrase, `--public=false --peer 127.0.0.1:1` and the live seed file plus the three names, the log says `seed: N names`, three more than before.
- [ ] **Step 6:** Stop the service, put the new seed file in place, start the new image. Expected: healthy within about a minute, the same address in the first line of the log, the same number of names, `reserved` three higher.
- [ ] **Step 7:** Check it live from ynotbit 0.9.0, with an identity made for the test:
  1. A chat `/register +general` is answered with `+general is reserved.`
  2. A chat `/register +ynotbit_test` succeeds.
  3. *Find people* for `ynotbit_test` gets an answer and shows no group. This is the case that must not break.
  4. A chat `/search +ynotbit_test` shows the name.
  5. A chat `/unregister +ynotbit_test` removes it.

**To go back:** remove the `+` names with the new image, stop it, put the old seed file back, start the previous image. The registry's schema is the same.

## What this plan leaves to later steps of the design

*Open a group...*, the "?" beside a name nobody has confirmed, the warning when a name is given up, registering `+name` from the coordinator's address, and `+` in `/help`: all with groups in the app (step 5 of section 17).
