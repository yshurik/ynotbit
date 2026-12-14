# Chan posts that every client reads: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A chan post from ynotbit is a msg (type 2) to the chan, signed by the chan (Anonymous) or by one of the user's identities (Personal); no chan ever sends a broadcast.

**Architecture:** The core refuses a broadcast from a chan (every caller); the local API refuses a chan as a post's sender up front; the composer decides its switch by the recipient (a chan of the vault: Personal | Anonymous, picking the signer; else Private | Public mail) instead of by the sender.

**Tech Stack:** C++20, Qt 6.8 Widgets, the Qt-free core in bmclient/, its TEST() runner, the desktop widget tests, Qt Linguist .ts files edited by hand.

**Spec:** docs/superpowers/specs/2026-12-14-chan-posts-design.md

## Global Constraints

- Every new `tr()` or catalogue string is finished in all six translations/ynotbit_*.ts by hand (no `update_translations` run); strings the code no longer has are removed from them (`check-translations.py` fails on vanished entries).
- Tests and docs use neutral names (Mine, #news, Alice, Bob); no hosts, paths or live addresses.
- Receiving is unchanged: chan broadcasts from older versions still show.
- Commits name their paths; the untracked design/uiux-canvas/, reports/, research_notes/ and the Android docs are never staged.

## Review Focus

1. A draft an older version saved as a chan broadcast (kind `broadcast`, From and To the chan) reopens as an Anonymous chan post, is saved as a letter, and sends. (Task 3 test)
2. A vault with no identity of its own: in a chan post Personal is off and says why; Public mail is off. (Task 3 test)
3. Typing a chan's address into To, then typing it away: the switch follows, and To never hides while typed in. (Task 3 test)
4. From a chan with Public mail chosen: From moves to the default identity. (Task 3 test)
5. A post refused by the API leaves no draft, no Trash entry and no Outbox entry. (Task 2 test)

---

### Task 1: the core refuses a broadcast from a chan

**Files:** Modify `bmclient/src/client.cpp` (Client::sendLetter); test `tests/bmclient/client_test.cpp`; regenerate `src/i18n/error_catalog.cpp` (`scripts/update-error-catalog.py`); add the string to the six `translations/ynotbit_*.ts`, in the context the other catalogue strings use.

**Interfaces:** Produces the refusal `"A chan cannot send public mail"` thrown by `Client::sendLetter` for draft kind `broadcast` from a chan of the vault (Task 2 relies on nothing else).

- [ ] **Step 1: failing test** `TEST(a_chan_posts_with_a_letter_never_a_broadcast)` with the Fixture (`f.me`, `f.chan`): a draft from `f.chan`, no To, kind `broadcast` → `threwMessage(sendLetter) == "A chan cannot send public mail"`, `f.mailbox->outbox().empty()`, the draft still in Drafts; then a draft from `f.chan` to `f.chan` (kind default) → sent, `outgoing(id).kind == "direct"`.
- [ ] **Step 2:** `cmake --build build --target bmclient_tests && build/tests/bmclient/bmclient_tests --filter a_chan_posts` → FAIL ("no exception").
- [ ] **Step 3:** in `Client::sendLetter`, note whether the sender is a chan while finding it; after the kind is read, `require(kind != "broadcast" || !chan, "A chan cannot send public mail")`.
- [ ] **Step 4:** same command → PASS; whole `bmclient_tests` → PASS.
- [ ] **Step 5:** `python3 scripts/update-error-catalog.py`; translate the string in the six .ts; `ctest --test-dir build -R "^(translations|i18n)$"` → PASS.
- [ ] **Step 6:** commit.

### Task 2: the API refuses a chan as a post's sender

**Files:** Modify `src/api_ops.cpp` (ApiOps::publishPost); test `tests/api_tests.cpp` (opsPublishPost); doc `docs/local-api.md`.

**Interfaces:** Consumes `ApiOps::own(address, chans)`. Produces `400 refused` for `POST /v1/posts` with a chan `from`, thrown before `queue()`.

- [ ] **Step 1: failing test** in `opsPublishPost`: counts of Drafts, Trash and Outbox taken; `post.from = kChan` → `failureOf(publishPost) == {400, "refused"}`; the three counts unchanged.
- [ ] **Step 2:** `cmake --build build --target api_tests && ctest --test-dir build -R "^api$" --output-on-failure` → FAIL (the core's refusal already gives 400, but the draft lands in the Trash: the counts differ).
- [ ] **Step 3:** in `publishPost`, after `sender(in.from, true)`: `if (!own(from, false)) throw ApiFailure(400, "refused", from + " is a chan: a chan cannot publish posts. To post in it, send a letter to it");`.
- [ ] **Step 4:** same command → PASS.
- [ ] **Step 5:** docs/local-api.md: the `POST /v1/posts` row says `from` is one of your identities, not a chan; after the letters' `from` line, one sentence on posting in a chan (a letter to it: from the chan to stay anonymous, as PyBitmessage does, or from one of your identities to sign it).
- [ ] **Step 6:** commit.

### Task 3: the composer decides the switch by the recipient

**Files:** Modify `src/desktop_window.cpp` (class Composer); tests `tests/widgets_tests.cpp` (new `testChanPosts(temp)` called from main after `testPostBoxFailure(temp)`, and the chan compose block near "channel sender shows Personal/Anonymous labels"); the six .ts (three new DesktopWindow strings, the two old chan hints removed).

**Interfaces:** Composer members added: `QSet<QString> chans_` (the vault's chans), `QString ownDefault_` (default identity, else first own, else empty), `QString ownSender_` (last own identity chosen here), `bool chanPost_`, `bool syncing_`; `bool toChan() const` (To trimmed is in `chans_`); `void syncMode()` (labels, hint, border, To visibility, From choice and enabled items); `save()` writes kind `broadcast` only for Public mail outside a chan post. Strings exactly as the spec's Hints.

- [ ] **Step 1: failing test** `testChanPosts`: a FeedWorld whose vault also has a chan `#news` and a second identity; `window->compose({{"to", chan}, {"from", chan}})` →
  - labels Personal/Anonymous, Anonymous checked, From == chan and disabled, `letterKind` 2, To visible, hint == the Anonymous hint;
  - click Personal → From == the default identity, enabled, the chan's From item disabled, `letterKind` 1, To visible; choose the second identity, click Anonymous, click Personal → From == the second identity;
  - subject and body typed, Send → the Outbox letter has `from` the second identity, `to` the chan, `kind` direct; a second compose from the chan sent as is → `from` the chan, `kind` direct;
  - mail: `compose({{"from", chan}})` → Private mail with From the chan allowed; click Public mail → From == the default identity, the chan's item disabled;
  - typing: `compose({})`, `to->setText(chan)` → Personal/Anonymous with Personal checked (From kept); `to->setText("")` → Private mail checked, To visible;
  - legacy: `s.saveLetter({}, chan, chan, "Old", "Body", "broadcast")`, `compose(s.message(id))` → Anonymous checked; reject → `s.message(id)["kind"] == "direct"`;
  - no own identity: a second FeedWorld whose setupVault deletes "Mine" and adds a chan → Personal disabled with tooltip "Make an identity of your own to sign posts with it.".
  Update the old chan block: default `letterKind` 2 (Anonymous), clicking Personal gives 1.
- [ ] **Step 2:** `cmake --build build --target desktop_tests && (cd build && QT_QPA_PLATFORM=offscreen ./desktop_tests)` → FAIL on the first new assertion.
- [ ] **Step 3:** implement: replace `updateModeLabels` and `showRecipient` with `syncMode()`, called after To is filled and on To `textChanged`, From changes (not while `syncing_`) and switch toggles; on entering a chan post set the switch from From, on leaving it check Private mail; disable chan items of From through its `QStandardItemModel`; after the first sync, a draft whose saved kind was `broadcast` and now saves `direct` is dirty.
- [ ] **Step 4:** same command → PASS (whole run).
- [ ] **Step 5:** strings into the six .ts, old hints out; `ctest --test-dir build -R "^(translations|i18n)$"` → PASS.
- [ ] **Step 6:** commit.

### Task 4: the READMEs say how chan posts go out

**Files:** `README.md`, `README.ja.md`, `README.ko.md`, `README.ru.md`, `README.uk.md`, `README.zh-CN.md`, `README.zh-TW.md`.

- [ ] **Step 1:** in each, the Feed post box sentence's "(not a chan: its posts are anonymous, so those stay in the composer)" becomes "(not a chan: a chan has no followers; write in it from its page)", and the Channels bullet gains one sentence: a post in a chan is a letter to it, Anonymous (signed by the chan, as PyBitmessage posts) unless Personal is chosen (signed by one of your identities).
- [ ] **Step 2:** `git diff --check` clean; each README has the new sentence (grep), `ctest --test-dir build -R "^translations$"` → PASS.
- [ ] **Step 3:** commit.
