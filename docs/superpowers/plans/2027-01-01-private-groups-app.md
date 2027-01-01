# Private groups in the Qt app (Step 5): implementation plan

> **Design spec:** `docs/superpowers/specs/2026-12-18-group-chats-design.md` (Sections 11, 12, 13, 17)
> **Engine API:** `bmclient/include/bmc/groups.h`, `group_store.h`, `group_next.h`, `group_lines.h`, `group_message.h`
> **Branch:** `feature/groups-app-private` (worktree `/Users/user/w/ynotbit-step5`)

## Scope

Step 5 brings **private groups** into the ynotbit Qt 6.8 desktop app on top of the completed Qt-free group engine (`bmclient`). Public groups, following, and private/public switching belong to Step 6; the standalone server coordinator belongs to Step 7; join forms (`door`) belong to Step 8.

## Tasks

### Task 1: Core & Session hooks for private groups
- **Core (`bmclient`, Qt-free):**
  - `Mailbox::store()`: do not call `noteArrival(from)` when `folder == "Inbox"` and `group::readInvite(body)` is present, so a 51st stranger invite left in Inbox never promotes the stranger into the address book.
  - `Groups::coordinatorIdentity(Mailbox&, const Vault&, const std::string &group)` returning `std::optional<Identity>`, and `Delivery::plan(m, v, time, groups)` falling back to coordinator keys so a group's coordinator can send nickbot chats (`/register +name`, `/unregister +name`) without being a vault identity.
  - `Client::sendCoordinatorChat(group, peer, body, now)` queueing a 24-hour chat from the coordinator's address.
  - `Groups::Reading::hear()`: when a chat with a nickbot trailer arrives for the coordinator (`chan.empty()`), store it in `"Service"` so `NickClient::processService()` receives the reply without unread counts or sounds.
- **NickClient (`src/nick_client.*`):**
  - Add `lookupGroupAddress`, `registerGroupName`, `unregisterGroupName`, `groupRegistration`, `isGroupNameConfirmed`, `confirmGroupName`, and `groupNameMismatch` signal. Keep existing `lookupAddress` / `registerNickname` rejecting `+name` for personal identities.
- **Session (`src/session.*`):**
  - Call `client_->groups().takeLetters(true)` on startup and `client_->groups().forget()` on `lock()`, `closeMailbox()`, `createMailbox()`, `openMailboxPath()`.
  - Compute `caughtUp` from `lastNodeStatus_` (`fresh(now) && caughtUp && std::abs(clockOff) <= 5400`) and pass it to `client_->step(now, online, caughtUp)`.
  - Expose wrong-clock warning (`clockWarning()`) when `clockOff` exceeds 90 minutes or peers stay unreachable despite known addresses.
  - Provide a clean `Session` facade for groups (list, messages, folds, lines, outgoing, invitations, invited, requests, request words, sentBack, leaked chan, create, open, restore, remove, sendChat, sendPost, sendOrder, sendStatement, hide/unhide, cancel, retry, invite, uninvite, join, decline, declineAllStrangers, askToJoin, allow/refuse requests, keepList, unfold, markRead, mute chat/posts/person, duplicate-name disambiguation, pending `+name` coordinator registration after first state).
  - Warn before deleting an identity that owns an open group.
  - Include unmuted group chat + post unreads in `UnreadCounts::chats`; emit notifications for new unmuted group messages, join requests (once until Waiting is opened), and leaked chan key (once per chan number).
- **Tests:** Core tests for invite-letter arrival guard + coordinator nickbot round-trip, and initial `tests/groups_ui_tests.cpp` for Session hooks.

### Task 2: Chats rail integration, Invitations & Requests, and Inbox invite banner
- Extend `ChatRow` (`src/chats_pane.*`) to render group rows with a lock badge, `+name` (with `?` if unconfirmed) or title, last preview, combined unread count, and collapsed mode.
- Integrate open groups and a **Requests (N)** row into `DesktopWindow`'s Chats rail alongside 1-to-1 chats, with **New chat**, **+ New group**, and **Open a group…** actions.
- Build the Invitations & Requests pane (`src/group_invites_pane.h/.cpp`): contact invite cards and stranger request cards with *Join* / *Decline* / *Decline all*, letter subject/words, privacy warning (*"The members will see your address. If the owner makes the group public, everybody will see it."*), duplicate-title warning, clickable `?` on unconfirmed `+name`, and Joined / NoRight / inviter-received states.
- Add a banner in `LetterPane` (`src/desktop_window.cpp`) when reading a kept Inbox invite letter offering to show the group invitation and join/decline it.

### Task 3: New group, Open a group, and Restore group dialogs (`src/group_dialogs.h/.cpp`)
- `NewGroupDialog`: permanent Title (validated; reminder that restoring needs owner identity + title), optional `+name`, Owner identity selector (non-chan only), Private mode, link to *Restore group…*.
- `OpenGroupDialog`: `+name` (via `NickClient::lookupGroupAddress`) or coordinator `BM-` address -> opens group to show title/about/kind (or Private without name), *Ask to join* with words and privacy notice (opens directly if already on list), catching-up status.
- `RestoreGroupDialog`: Title + Owner identity -> live coordinator address to compare with members, newest list received (sender, date, member count, *Show*), *Restore* / *Go on*.

### Task 4: Group pane with Chat & Posts tabs (`src/group_pane.h/.cpp`)
- Header with lock icon, title / `+name` (with clickable `?`), **Chat** & **Posts** tab buttons with separate unread counts, **New post** button on Posts tab, and **About / …** button.
- Status banners: wrong clock, owner silent >= 21 days, silent-group recovery (asked since, list sender/date, *Go on*, remove & recreate option), leaked key (*Change key*, once per chan number), removed member still reading, closed / no longer receiving, owner took over another identity's place, pending join/invite state.
- **Chat tab:** sender names with owner/admin `*` mark and duplicate-name address suffix, group event lines (`lines()`, neutral removal text when `by` is empty), folded flood lines with *Show* (`unfold()`, safety page cap), hidden messages (*"Hidden by …"* + *Show*, immediate display for pending `hide`, owner/admin *Hide for everyone* / *Unhide*), inline **Post cards** (subject, author, preview, reply count, *Open*), outgoing rows with why-waiting status, *Cancel*, *Retry* / *Copy* fallback, and chat composer with 4 KB (or `Limits::chat.bytes`) check offering *"Make it a post"*.
- **Posts tab:** post list + `LetterView` / `SafeDocument` reader + *New post* / *Reply* composer dialog using `MarkdownEdit` + `LetterDocument` (up to `Limits::post.bytes`, images & files).

### Task 5: Group About / Details, Members, Waiting, Undo, Settings & Limits (`src/group_about_dialog.h/.cpp`)
- **Details:** permanent title, description, `+name` (with `?` confirm), coordinator address + *Copy address*, last state date, mute toggles (chat / posts), *Add people* invite dialog + *Invited* list & *Cancel invite*, *Leave group* / *Remove group* (warn when this program runs it).
- **Members:** owner, admins, members, banned; *"added, has not written yet"* note; *Make admin*, *Dismiss*, *Undo…*, *Remove*, *Ban*, *Unban*, mute/unmute; admin daily-limit heads-up.
- **Waiting:** join requests (words, *Allow*, *Refuse*, *Refuse all requests*), collapsed over-limit admin statements (*Show*, *Allow*, *Refuse*), and late state (`sentBack()` with sender, date, diff, *Take it over* only when `canTakeOver`, *Keep the list*).
- **Undo dialog:** admin + arrival day (only statements that counted), item toggles (`except`), mandatory preview via `bmc::group::planNext()` showing who comes in and who goes out, plus *"Also dismiss admin"* checkbox.
- **Settings & Limits:** edit description & `+name` (with warning when changing/giving up `+name`), toggle *People can ask to join* / *New members see earlier messages*, *Change key*, *Close group*, and *Limits* dialog (*Defaults*, read-only for non-owners, no-op save guard, disabled until first state exists).

### Task 6: Translations, Widget Tests, Docs & Full Verification
- Update `cmake/qt-app.cmake` and `scripts/check-translations.py` with all new `.cpp` sources.
- Translate every new string across all 10 `translations/ynotbit_*.ts` files; verify `scripts/check-translations.py` passes.
- Add comprehensive offscreen tests in `tests/groups_ui_tests.cpp` covering all Step 5 workflows.
- Run clang-format, full Qt CTest, Qt-free core CTest, `update-error-catalog.py --check`, `compat-check.sh`, `check-third-party-licences.py`, and public-repo leak scan.
- Update Step 5 status in EN/RU design specs.
