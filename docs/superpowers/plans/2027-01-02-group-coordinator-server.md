# Coordinator on a server (Step 7): implementation plan

> **Design spec:** `docs/superpowers/specs/2026-12-18-group-chats-design.md` (Sections 6, 7, 8, 13, 16, 17)
> **Wire format:** `docs/groups.md`
> **Branch:** `feature/groups-coordinator-server` (stacked on `feature/groups-app-public`)

## Scope

Step 7 enables running a group's coordinator on an always-on headless server built on `bmbot`, without placing the owner's identity keys on the server, while the owner continues to administer the group via signed `order` messages and can hand off or reclaim the coordinator at any time.

## Tasks

1. **`bmclient` coordinator server file, server mode, hand-off/take-back, and remote `order`:**
   - Add `bmclient/include/bmc/group_server.h` and `bmclient/src/group_server.cpp` (`ServerFile`, `writeServerFile`, `readServerFile`).
   - Add `Groups::serve(...)`, `Groups::runHere(...)`, `Groups::attachServer(...)`, and `Groups::serverStatus(...)`.
   - Allow `Groups::order(...)` when a server runs the group, delivering `Cmd::Order` directly to the coordinator's address and repeating every 14 days until applied.
   - Allow `Groups::Reading` to open states using coordinator keys alone, accept incoming `Cmd::Order` strictly from the group's owner, and accept private `Cmd::Request` messages in server mode to pass on as `Cmd::Asks`.
   - Keep coordinator keys outside `Vault` so `Delivery::scan` never answers `getpubkey` or acknowledgments for the coordinator.
2. **`bmbot` broadcast/group support and `group_coordinator` binary:**
   - Pass network `caughtUp` from `NodeStatus` into `Client::step` in `bmbot/bot.cpp`.
   - Add `sendBroadcast` to `bmbot` (`bot.h/cpp`, `bmbot.h/cpp`) and coordinator-file support (`Options::coordinatorFile`, `groupStatus()`, `coordinatorStopped()`).
   - Add `tools/group_coordinator.cpp` built on `bmbot_static` alongside `chat_responder` and `bmnode`.
3. **Qt desktop app UI:**
   - Expose `serverRun`, `serverHex`, `serverSilentDays`, `groupExportServerFile`, and `groupRunCoordinatorHere` on `Session`.
   - Add `CoordinatorDialog` (`In this app` / `On a server`, exact Section 8 warning, *Save the file…* with `0600` permissions, *Run it here*, silent-server warning).
   - Show private-group server notice to members in `GroupAboutDialog` Details, *Coordinator…* button in Settings for the owner, and 15-day silent-server banner with *Run it here* in `GroupPane`.
4. **Tests:**
   - Add `tests/bmclient/group_server_test.cpp` covering every Section 16 server-coordinator test (open with coordinator keys alone, wait until named, owner stops publishing, admin removes member with owner offline, owner vs forged `order`, private `request` -> `asks`, *Run it here* / new file stops server even after offline restart, clear state leaks no `server`, no `ack` / `getpubkey` replies).
   - Add `tests/bmbot/coordinator_test.cpp` covering `bmbot` coordinator lifecycle and broadcast API.
   - Expand `tests/groups_ui_tests.cpp` with `CoordinatorDialog`, private-group server notice, and 15-day silent-server banner tests.
5. **Translations, docs, formatting, and full verification:**
   - Update all 10 `translations/ynotbit_*.ts` files, `docs/groups.md`, and EN/RU design specs.
   - Run `git clang-format -f`, full Qt CTest, Qt-free core CTest, `compat-check.sh`, `check-translations.py`, `update-error-catalog.py --check`, `check-third-party-licences.py`, `group_vectors.py --check`, and public-repo leak scan.
