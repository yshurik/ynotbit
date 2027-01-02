# Mini apps — Step 4 (Packages, Instances, Updates, Composer Menu, Developer Mode) Implementation Plan

Reference specification: `2026-12-21-mini-apps-design.md` (Sections 6.1–6.5, 11, 13, 14).
Branch: `feature/mini-apps-runtime` (stacked on `feature/mini-apps-appbox`).

## Scope

1. **Core package & store (`bmclient`, Qt-free)**
   - Share vendored `third_party/miniz/miniz.c` via a static `miniz` library linked into `bmclient` (removing the duplicate source from `bmcore`).
   - `bmclient/include/bmc/miniapp.h` & `bmclient/src/miniapp.cpp`:
     - `bmc::AppPackage`, `bmc::AppManifest`, `bmc::parseAppPackage(zipBytes)`, `bmc::packAppFolder(dirPath)`:
       - Enforces <= 190 000 bytes ZIP, <= 1 MB unpacked (checked before & during extraction to block ZIP bombs), <= 200 files, safe relative paths, only `.js`, `.json`, `.png`, `.jpg`, valid `manifest.json` (`v == 1`, `id` matching `[a-z][a-z0-9_-]{1,31}`, `name`, `version`, `api >= 1`, optional `icon` present in ZIP), and required `app.js`.
     - Wire trailer helpers: `parseMiniAppTrailer`, `formatMiniAppPackageMessage`, `formatMiniAppUpdateMessage`, and deterministic `miniAppContentHash(sender, recipient, body, expires)`.
   - `bmclient/include/bmc/miniapp_store.h` & `bmclient/src/miniapp_store.cpp`:
     - Additive SQLite tables in `mailbox.db`: `miniapp_instances`, `miniapp_updates`, `miniapp_storage`.
     - Deterministic update ordering `(expiry ASC, content_hash ASC)`, out-of-order replay detection, duplicate suppression by `content_hash`, 500-orphan-per-conversation cap, 5000-updates-per-instance cap (`full`), storage persistence, and cascade deletion when the app message is deleted.
     - `Mailbox::storeChat` ingests incoming `miniapp:` updates directly into `MiniAppStore` (no chat bubble) and registers incoming `miniapp:` packages; `Mailbox::chatMessages` & `chatSummaries` hide outgoing `miniapp:` update rows while keeping them in `chat_outbox` for delivery.
   - `tests/bmclient/miniapp_test.cpp`: ZIP bombs, invalid extensions/paths, size limits, manifest validation, wire formatting, update ordering, out-of-order replay, deduplication, orphan cap, 5000-update cap, and cascade delete.

2. **Session runtime (`src/session_miniapps.cpp`, `src/session.h`, `src/session.cpp`)**
   - Owns `AppboxClient` and manages instance lifecycle: `openMiniApp`, `triggerMiniAppEvent`, `processPendingMiniAppUpdates`, `inspectMiniAppFile`, `sendMiniAppFile`, `miniAppAsset`, `deleteMiniAppMessage`, and `developerMode` setting.
   - `shownChat` splits both received and outgoing `miniapp` lines and hides the `{ }` JSON button for them.

3. **UI (`src/chats_pane.*`, `src/desktop_window.cpp`, `src/settings_pane.*`, `src/miniapp_dev_dialog.*`)**
   - `ChatsPane` renders mini-app bubbles (placeholder with icon/name/size/sender/stranger warning + **Open** button when closed; *"Needs a newer ynotbit"* when `api > 1`; `CardView` with `asset:` loader + unread dot + *"The app is full"* notice when opened), without `{ }`.
   - Composer gains a **Mini app…** menu (**From a file…** with size & estimated PoW confirmation, plus **Open a mini app from a folder…** when Developer mode is enabled).
   - `SettingsPane` gains the **Developer mode** checkbox.
   - `MiniAppDevDialog` runs a folder as a local instance in `--appbox` without sending over the network and displays live `console.log` output.

4. **Tests & Translations**
   - `tests/bmclient/miniapp_test.cpp` (Qt-free) and `tests/miniapp_ui_tests.cpp` (offscreen Qt + two-session end-to-end mini-app exchange through `AppboxClient` and `ChatsPane`!).
   - Finish all new `tr()` strings across all 10 `translations/ynotbit_*.ts` files.
