# Public groups in the Qt app (Step 6): implementation plan

> **Design spec:** `docs/superpowers/specs/2026-12-18-group-chats-design.md` (Sections 8, 9, 13, 17)
> **Branch:** `feature/groups-app-public` (stacked on `feature/groups-app-private`)

## Scope

Step 6 adds **public groups**, **following** (reading without joining the member list), **asking to write**, and **switching between Private and Public** to the ynotbit Qt desktop app.

## Tasks

1. **Globe icon, `ChatRow`, and `Session` public/follower hooks:**
   - Add `"globe"` vector icon in `src/letter_render.cpp`.
   - Extend `ChatRow::setGroup(bool group, bool isPublic)` to draw a globe badge for public groups and lock badge for private groups.
   - Update `Session` (`src/session.h`, `src/session_groups.cpp`):
     - Expose `kind`, `isPublic`, `isFollower`, `switchedToPublicAt`, `switchedToPrivateAt`, and `hasWrittenSincePublicSwitch` in `groups()` / `groupInfo()`.
     - Allow `groupCreate(..., bool isPublic)` to create public or private groups.
     - Suppress sound notifications for followers in `checkGroupEvents()` while keeping unread counts active (unless muted).
     - Omit `removedReading` for public groups.
2. **Create, Open, and Invitations for public groups:**
   - `NewGroupDialog`: add Public radio option (`Public — anyone reads, members write`), adapt requests label (*People can ask to write*) and hide private-only history checkbox when Public is chosen.
   - `OpenGroupDialog`: show Public preview, *Read* (follow with empty `me`), and *Ask to write* with public privacy notice.
   - `GroupInvitesPane`: globe icon and *"Everybody will see your address."* for public invites.
   - `DesktopWindow`: pass `isPublic` to `ChatRow` and display `"Public group"` fallback preview.
3. **`GroupPane` follower UX and Private↔Public switch guards:**
   - Header shows globe icon for public groups.
   - Follower bar in **both** Chat and Posts tabs with *Ask to write…* dialog (or waiting / requests-closed status).
   - Banner above composer after Private→Public switch until the member writes: *"The group is public now: anyone can see your address in the list and read what you write."*
   - Outgoing rows with `why == "public"` show *"Not sent: the group is public now"* with an explicit *Send* button.
   - Replying to a pre-switch private post in a now-public group opens a blank new post without quoting the old private subject or text.
   - Banner for former followers after Public→Private switch: *"This group is now private."* with *Ask to join…*.
   - Chat event lines for `Change::Public` and `Change::Private`.
4. **`GroupAboutDialog` & `SwitchKindDialog`:**
   - Globe icon + `"Public"` label; *Unfollow* button for followers; full member list visible to followers.
   - Settings tab adapts labels for public groups (hides history & Change key when public) and offers **Switch to public…** / **Switch to private…**.
   - `SwitchKindDialog`: displays exact Section 9 warning, lists current members (newest first, checkboxes to remove people first, enforcing the 200-member cap when switching to private), and sends removals + kind-switch order.
5. **Tests, all 10 translations, and verification:**
   - Expand `tests/groups_ui_tests.cpp` with public group creation, following, asking to write, public invite card, and Private↔Public switching tests.
   - Translate every new string across all 10 `translations/ynotbit_*.ts` files (`scripts/check-translations.py` clean).
   - Run full Qt CTest, Qt-free core CTest, `compat-check.sh`, leak scan, and update Step 6 in EN/RU design specs.
