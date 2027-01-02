# Cards and mini apps

ynotbit can draw interactive cards inside a chat bubble, below the message's words, using native widgets and the app's own theme.
Bots can send cards in their chat replies without running any code on the receiver.

## Card format

A card is a JSON object:

```json
{"v":1,"id":"reg","blocks":[...]}
```

- `v` must be `1`.
- `id` is an optional string identifying the card (bots use it in `to` when a reply comes back).
- `blocks` is an array of block objects, drawn from top to bottom.

### Blocks

| `type` | Fields | Notes |
|---|---|---|
| `text` | `text` | Markdown, rendered like a chat bubble (no HTML; links ask before opening). At most 4000 characters. |
| `image` | `src`, `alt`, `size` | `data:image/png;base64,…`, `data:image/jpeg;base64,…`, or `asset:<path>`. `size` is the longer side in px (1 to 1024; by default natural size, capped at the bubble width). |
| `table` | `header`, `rows` | `header` is an optional array of strings; `rows` is an array of arrays of strings. |
| `bar` | `label`, `value`, `max` | Progress bar; `max` must be greater than `0`. |
| `field` | `id`, `label`, `lines`, `max`, `value`, `reset` | Text input (`lines` 1 to 20, default 1; `max` 1 to 4000). |
| `choice` | `id`, `label`, `options` (`[{id, text}]`), `multi`, `value`, `reset` | Radio buttons when `multi` is false, checkboxes when `multi` is true. `value` is a string or (when `multi` is true) an array of strings. |
| `check` | `id`, `text`, `value`, `reset` | Checkbox (`value` is a boolean). |
| `picture` | `id`, `label`, `size`, `reset` | **Choose a picture…** button with a preview. `size` is 64 to 400 px (default 160). |
| `button` | `id`, `text`, `style`, `enabled` | `style` is `"normal"` (default), `"primary"`, or `"danger"`. `enabled` defaults to `true`. |
| `row` | `blocks` | Draws child blocks side by side, one level deep (rows cannot be nested). |
| `board` | `id`, `cols`, `rows`, `cells` | Square-cell grid for games and pickers (see below). |

Input blocks (`field`, `choice`, `check`, `picture`) keep what the user entered when a card is redrawn, unless the block sets
`"reset":true`.

### The `board` block

```json
{"type":"board","id":"b","cols":8,"rows":8,"cells":[{"t":"♜","bg":"dark","fg":"text","mark":true,"tap":true}]}
```

- `cols` and `rows` are whole numbers from `1` to `20`, with `cols * rows <= 400`.
- `cells` lists cells row by row (any omitted trailing cells are blank and not tappable).
- Each cell accepts:
  - `t`: up to 4 characters;
  - `img`: optional `asset:` or `data:` image;
  - `bg`, `fg`: optional palette names;
  - `mark`: boolean highlight (selection, last move);
  - `tap`: boolean (default `true`) saying whether pressing the cell emits an event.
- Cells are square, fitted to the bubble width and at most 48 px. Arrow keys move focus and Enter or Space activates the cell.

### The `picture` block

When the user picks a PNG or JPEG file, ynotbit decodes it, scales its longer side to `size` pixels, and re-encodes it as a JPEG at
quality 70. The card receives only `data:image/jpeg;base64,…` in `values`—never the file path, original bytes, or EXIF metadata.

### Palette

Cards cannot specify arbitrary colours or CSS. `bg` and `fg` accept only 16 named palette entries, mapped by ynotbit to its light
and dark themes:

`text`, `muted`, `accent`, `good`, `bad`, `warn`, `light`, `dark`, `c1`, `c2`, `c3`, `c4`, `c5`, `c6`, `c7`, `c8`.

### Limits and forward compatibility

- Unknown block types are skipped while the rest of the card is drawn, together with a note that part of the card requires a newer
  version of ynotbit.
- At most **200 blocks** in total (counting children inside `row` and skipped unknown blocks).
- At most **64 KiB of JSON**, excluding `data:` image strings.
- At most **4000 characters** in any `text` block.
- At most **20 images** per card (across `image` blocks and `board` cells with `img`), each `data:` image at most **64 KiB**
  decoded and at most **1024 × 1024 pixels**.
- No password block exists, and cards always render inside their message bubble.

## Bot cards

A bot can attach a card to any chat reply by putting `"card"` inside its trailer JSON (`docs/bot-trailer.md`):

```text
Choose a plan:
mybot: {"v":1,"cmd":"plans","card":{"v":1,"id":"p1","blocks":[{"type":"choice","id":"plan","options":[{"id":"a","text":"Basic"},{"id":"b","text":"Pro"}],"value":"a"},{"type":"button","id":"go","text":"Continue","style":"primary"}]}}
```

- ynotbit renders the card under the words and keeps the `{ }` JSON copy button in the bubble footer.
- Clients that do not understand cards still show the bot's words cleanly.
- Bot cards use `data:` URIs for images; the complete chat message must still fit within Bitmessage's 261 000-byte chat limit.

### Replies from a bot card

Pressing a button sends a chat message back to the bot:

```text
▶ Continue
card: {"v":1,"to":"p1","button":"go","values":{"plan":"a"}}
```

Pressing a tappable board cell sends:

```text
▶ e2
card: {"v":1,"to":"g1","board":"b","cell":12,"values":{}}
```

`values` contains the current value of every `field`, `choice`, `check`, and `picture` block in the card.

### Reserved trailer IDs

The trailer IDs `card` and `miniapp` are reserved by ynotbit (`docs/bot-trailer.md`) and must not be used by third-party bots for
their own trailers.

## Isolated runner (`--appbox`) and JavaScript interface (`api` 1)

Mini-app JavaScript never runs inside the main ynotbit process. ynotbit spawns itself with
`ynotbit --appbox` (no window, no Qt GUI) and talks to it over a 4-byte big-endian length-prefixed
JSON pipe on stdin/stdout.

### Host object (`ynotbit`)

The QuickJS runtime is built without `std`, `os`, or `bjson` modules, and provides no `fetch`,
`XMLHttpRequest`, `require`, or timers. Its only host object is `ynotbit` (plus `console.log` for
developer diagnostics):

- `ynotbit.render(card)` — validates and stages a card for the current batch (the last card rendered
  during a load, event, or updates batch is returned).
- `ynotbit.onEvent(fn)` — registers `fn({type, id, cell, values})` for button and board presses.
- `ynotbit.send(payload, words)` — queues an update; allowed **only** inside `onEvent`, rejected for
  read-only Feed readers, and bounded by payload size (16 KiB in chats, up to 250 000 bytes for Feed
  authors), per-event send count (1 in chats, up to 10 for Feed authors), hourly rate (30/hour in
  chats), and `words` length (≤ 200 characters).
- `ynotbit.onUpdate(fn)` — registers `fn({from, self, time, payload, snapshot})`.
- `ynotbit.storage.get(key)` / `ynotbit.storage.set(key, value)` — local per-instance JSON storage
  capped at 256 KiB.
- `ynotbit.me` — `{address}` in chats/groups or for a Feed app's author; `null` for a Feed reader.
- `ynotbit.instance` — `{id, from, time}`.
- `ynotbit.lang` — UI language code (e.g. `"en"`, `"ru"`).
- `ynotbit.onSnapshot(fn)` — registers `fn()` returning up to 10 snapshot pages (≤ 250 000 bytes
  each).
- `ynotbit.openChat()` — requests opening the chat with the app's sender (allowed only inside
  `onEvent`).

### OS network sandbox

Before evaluating any mini-app JavaScript, `--appbox` enforces an operating-system network sandbox:

- **macOS:** Seatbelt (`sandbox_init`) denying network access (`network*`), system sockets, file
  writes, and `process-exec*` / `process-fork`.
- **Linux:** `seccomp-bpf` (`PR_SET_NO_NEW_PRIVS` + `SECCOMP_MODE_FILTER`) refusing socket/network
  syscalls, `io_uring_setup`/`io_uring_enter`/`io_uring_register`, and `execve`/`execveat` with
  `EPERM`.
- **Windows:** launched inside a capability-free AppContainer (`CapabilityCount = 0`) and verified
  inside the child token (`TokenIsAppContainer` + zero `TokenCapabilities`).

If the sandbox cannot be set up, `--appbox` fails closed without starting QuickJS and reports why
(with developer mode as the explicit exception).

### Runtime limits

- Each loaded instance has its own `JSRuntime` with **32 MB** memory limit (`JS_SetMemoryLimit`),
  **1 MB** stack limit (`JS_SetMaxStackSize`), and **200 ms** per-call timeout
  (`JS_SetInterruptHandler`, covering both synchronous calls and Promise microtasks).
- At most **20** instances stay loaded concurrently (LRU eviction).
- `--appbox` exits automatically after **60 seconds** idle, and `AppboxClient` kills and restarts
  the process if a request goes unanswered for **2 seconds** (reporting *"The app stopped"*).

### Feed mini apps (the shop window)

- Feed mini apps are published from `PostBox` (**Mini app…**) as 28-day Bitmessage broadcasts.
- A Feed instance is keyed by `(author address, manifest.id)`: a later package from the same author
  updates the code in place while keeping local storage, updates, and opened state.
- Only the author can call `ynotbit.send(...)` (up to 250 000 bytes per update, 10 sends per event,
  20 sends per hour; presses whose estimated proof of work exceeds 1 minute ask first). At readers,
  `ynotbit.me` is `null` and `send` fails.
- Snapshots (`ynotbit.onSnapshot`) emit 1 to 10 pages tagged with `"s":{"n":<n>,"page":k,"of":N}`.
  Copies replay from the highest complete snapshot `n` followed by later regular updates, and the
  card menu offers **Free the space** to delete skipped older snapshots and updates.
- Authors can opt in to **Publish again every 21 days** (on by default for the built-in **Catalog**
  app) to keep the package and latest snapshot alive on the 28-day network.
- **Remove the app** in a Feed card's menu deletes the instance, updates, and storage and makes
  later posts of that app from that author render only their fallback words.

### Group doors

- A group's state may carry an optional open `door` (`{"v":1,"card":{...}}`) visible to outsiders,
  limited to **8 KiB**, plain blocks only (no `board`, `picture`, or `image`), and at most **5**
  question inputs (`field`, `choice`, `check`). No code runs at the outsider.
- Submitting the door form sends a `request` carrying compact JSON `values` (at most **2000 bytes**)
  in place of bare `words`. In a public group the form warns that everybody can read the answers.
- The state's encrypted `box` may carry an optional JavaScript `doorChecker` (at most **16 KiB**)
  defining `function check(req)` where `req` is `{from, values, time, contact}` and the return value
  is `{show: true|false, note: "..."}`.
- The checker runs inside `--appbox` (with the same memory, stack, time, and OS network sandbox
  limits, and cannot send anything). Requests with `show: true` appear under **Waiting** with their
  note; requests with `show: false` go to the folded **Set aside by the check** list where **Allow**
  still works and do not count against the 200-request cap or the 20/day `asks` forwarding budget.
- If the checker fails or times out, the request stays visible in **Waiting** with the note
  *"The check failed"*. The checker never admits anybody on its own.

## Implementation

- `bmclient/include/bmc/card.h` and `bmclient/src/card.cpp`: Qt-free parser, validator, data-URI checks, and reply formatting.
- `appbox/include/appbox/appbox.h`, `appbox/src/engine.cpp`, and `appbox/src/pipe.cpp`: QuickJS (`third_party/quickjs/`) runner, limits, and length-prefixed pipe.
- `src/appbox_client.h` and `src/appbox_client.cpp`: Qt `QProcess` client with 2-second timeout and crash recovery.
- `src/card_view.h` and `src/card_view.cpp`: Qt widget rendering all blocks, the board, the picture picker, and light/dark themes.
- `tests/bmclient/card_test.cpp`, `tests/appbox/appbox_test.cpp`, `tests/appbox_client_tests.cpp`, and `tests/card_view_tests.cpp`: unit, process, and widget tests.
