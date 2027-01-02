# Mini apps — Steps 1 & 2 (Cards & Bot Cards) Implementation Plan

Reference specification: `2026-12-21-mini-apps-design.md` (Sections 5, 5.1, 11, 13, 14).
Branch: `feature/mini-apps-cards` (stacked on `feature/groups-coordinator-server`).

## Scope

1. **Step 1 — Card model in `bmclient` (Qt-free) & documentation**
   - `bmclient/include/bmc/card.h` & `bmclient/src/card.cpp` (registered in `bmclient/CMakeLists.txt`):
     - `bmc::Card`, `bmc::CardBlock`, `bmc::CardOption`, `bmc::CardBoardCell`, `bmc::CardDataImage`, `bmc::CardParseResult`.
     - All 11 first-version block types: `text`, `image`, `table`, `bar`, `field`, `choice`, `check`, `picture`, `button`, `row` (one level deep), `board`.
     - 16-name palette (`text`, `muted`, `accent`, `good`, `bad`, `warn`, `light`, `dark`, `c1`..`c8`) validated by `bmc::isCardPaletteName`.
     - Strict limits enforced on parse:
       - `v == 1`;
       - at most 200 blocks (including blocks inside `row` and unknown blocks);
       - at most 64 KiB of JSON, excluding `data:` image URI payloads;
       - at most 4000 Unicode code points in any `text` block;
       - at most 20 images (across `image` blocks and `board` cells with `img`), each `data:` payload decoded <= 64 KiB and verified PNG or JPEG magic bytes (`data:image/png;base64,…` or `data:image/jpeg;base64,…`); `asset:<path>` validated as safe relative `.png`/`.jpg`/`.jpeg` path;
       - `board` dimensions 1..20 × 1..20, `cols * rows <= 400`, cell `t` <= 4 code points, palette names validated;
       - `picture` `size` 64..400 (default 160);
       - `row` nesting rejected;
       - unknown block types skipped while setting `card.hasUnknown = true`.
     - `bmc::parseCard(std::string_view)` and `bmc::parseCardFromTrailer(std::string_view trailerJson)`.
     - Reserved trailer IDs `card` and `miniapp` (`bmc::kCardTrailerId`, `bmc::kMiniAppTrailerId`, `bmc::isReservedBotTrailerId`).
     - Reply formatters `bmc::formatCardButtonReply(...)` and `bmc::formatCardBoardReply(...)` emitting:
       - `▶ <label>\ncard: {"v":1,"to":"<card id>","button":"<id>","values":{...}}`
       - `▶ <label>\ncard: {"v":1,"to":"<card id>","board":"<id>","cell":<index>,"values":{...}}`
   - `tests/bmclient/card_test.cpp` (registered in `tests/bmclient/CMakeLists.txt` under `BMC_AREA_basics`).
   - `docs/bot-trailer.md`: document the `"card"` member in bot trailers and reserve trailer IDs `card` and `miniapp`.
   - `docs/mini-apps.md`: document the card JSON schema, all 11 blocks, 16-name palette, limits, `data:` image rules, bot card replies, and reserved trailer IDs.

2. **Step 2 — Qt `CardView` widget & bot cards in `ChatsPane`**
   - `src/card_view.h` & `src/card_view.cpp` (added to `desktop_target` targets, `chat_scroll_bench`, `qt_add_lupdate`, and new `card_view_tests` target in `cmake/qt-app.cmake`):
     - Renders all 11 blocks with native Qt widgets and the 16-name light/dark theme palette.
     - `text`: Markdown rendered via the same GitHub-no-HTML formatting as chat bubbles; links emit `linkClicked(QUrl)` and never open silently.
     - `image`: decodes `data:image/png;base64,…` / `data:image/jpeg;base64,…` through `QImageReader` enforcing <= 1024 × 1024 px and PNG/JPEG format; optional asset resolver callback for future app packages; `size` caps longer side up to bubble width (536 px).
     - `table`: styled read-only header + rows grid.
     - `bar`: label + progress bar (`value` / `max`).
     - `field`: `QLineEdit` (1 line) or `QPlainTextEdit` (> 1 lines), enforcing `max` characters.
     - `choice`: radio buttons (single) or checkboxes (multi).
     - `check`: `QCheckBox`.
     - `picture`: **Choose a picture…** button + preview thumbnail; `encodePictureDataUri` decodes PNG/JPEG (with 1024+ safe allocation check via `QImageReader`), scales longer side to `size` (64..400), re-encodes as JPEG quality 70 (stripping EXIF/metadata), storing `data:image/jpeg;base64,…` in `values()`.
     - `button`: `QPushButton` styled as `primary`, `normal`, or `danger`, honoring `enabled`.
     - `row`: horizontal layout of child blocks.
     - `board`: custom `CardBoardWidget` with square cells up to bubble width (560 px) and at most 48 px, 16-name light/dark palette, `mark` highlight, `tap` gating, full keyboard navigation (arrow keys + Enter/Space), and mouse click.
     - Preserves user-entered values across `setCard()` redraws unless `block.reset` is true.
     - Shows *"Part of this card requires a newer version of ynotbit."* when `card.hasUnknown` is true.
     - Sets accessible names on every block/control; supports `setDark(bool)`.
   - `src/chats_pane.h`, `src/chats_pane.cpp`, `src/desktop_window.cpp`, `src/session.cpp`:
     - In `ChatsPane::makeRow()`, if an incoming message's trailer JSON contains a valid `"card"`, render `CardView` inside the bubble under the words while keeping the `{ }` JSON copy button.
     - Wire `CardView::buttonClicked` and `CardView::boardClicked` to `ChatsPane::cardReplyRequested(from, formattedReply)`, connected in `DesktopWindow` to `session_.sendChat(...)` + `refreshChannels()` without clearing the user's draft in the composer.
     - Wire `CardView::linkClicked` to `ChatsPane::linkClicked`.
     - Update `shownChat` in `src/session.cpp` so our own outgoing `card:` replies split their `card:` trailer cleanly (keeping `▶ <label>` as the bubble body and `{ }` for the JSON, while leaving stored bytes and all other outgoing messages unchanged).
   - `tests/card_view_tests.cpp`:
     - Offscreen Qt tests covering all 11 blocks, unknown-block notice, 16-name light/dark palette, board click & keyboard navigation, value persistence & `reset: true`, picture encoding (size limit + metadata stripping + `data:image/jpeg;base64,…`), and `ChatsPane` bot card rendering + `{ }` button + `card:` reply emission.

3. **Translations, Formatting & Verification**
   - Update all 10 `translations/ynotbit_*.ts` files and verify `check-translations.py` + `ynotbit_lrelease`.
   - Format with `clang-format` / `git clang-format -f`.
   - Verify full Qt CTest (`build`), Qt-free core CTest (`build-core`), `compat-check.sh`, licence check, error catalog check, group vectors check, and leak scan.
