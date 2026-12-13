# Local API, event stream and MCP server: design

Date: 2026-12-13. Status: approved by the request ("plans are ready then start the implementation").

## Intent

ynotbit gets a door for programs. Scripts, bots, dashboards and home servers on the same computer
read and send mail through a REST API, and hear about new mail as it comes through a WebSocket
stream of events. AI assistants (Claude Code, Claude Desktop and others) get the same powers through
an MCP server. The user decides, on a new settings page, whether each door is open and what each
program may do: everything, only reading, or a chosen set of sections (identities, subscriptions,
chans, sending, posts, nickbots, contacts).

## Goals

- REST API (JSON over HTTP/1.1) on the loopback interface, off by default.
- Keys: one per program, named, each with its own access. Shown once, stored as a SHA-256 hash,
  revoked with one click. The page shows when each was last used.
- Access is a set of scopes; two presets: Read only and Full access.
- Events: WebSocket (`GET /v1/events`, RFC 6455) and, for curl and shell scripts, Server-Sent
  Events on the same path. Missed events are replayed after a reconnect.
- MCP server (protocol 2025-06-18, also 2025-03-26 and 2024-11-05) over Streamable HTTP at `/mcp`,
  with a scope set of its own and its own token; plus `ynotbit --mcp-stdio` for clients that start
  a command (Claude Desktop).
- "Ask me before an assistant sends": an MCP tool that sends a letter, a chat or a post, or
  registers a nickname, waits for the user's Allow in a dialog (on by default).
- A settings page "API & AI" for all of it, translated into the app's six languages.
- Documentation: docs/local-api.md with curl, Python and MCP setup examples.

## Non-goals

- Access from other computers. The server binds 127.0.0.1 and ::1 only. Remote use goes through an
  SSH tunnel; plain HTTP over a LAN would expose the keys.
- TLS, OAuth, user accounts.
- Exporting private keys, deleting identities, leaving chans, deleting letters permanently. These
  stay in the window, where they ask first. Moving a letter to Trash is offered (it can be undone).
- Importing private keys through MCP: keys would pass through the AI provider's servers.
- PyBitmessage's XML-RPC API. Many old tools speak it; a compatibility layer can come later on top
  of the same operations.
- A web interface.

## Anti-goals (would be a failure even if it works)

- A web page in the user's browser can reach the API. Every request with a foreign `Host` or a
  foreign `Origin` header is refused (DNS rebinding, cross-site requests).
- An assistant sends mail in the user's name without the user seeing it, while "Ask me" is on.
- An API error shows up in the window's error line, or an API call waits on a dialog of the window.
- A new Qt module or library dependency. The Flathub manifest, the snap and the installers must
  not change: the HTTP and WebSocket server is written on QTcpServer (QtNetwork, already linked).

## What the user may not have considered (and how the design answers)

1. Browser attacks on localhost servers: Host/Origin checks above; tokens are never in cookies.
2. Prompt injection: letters come from strangers and an assistant reads them. MCP results mark
   bodies as other people's words, the server's instructions say so, sends need Allow, and MCP
   never touches private keys.
3. Proof of work: sending takes seconds to minutes. Sends answer 202 with an id; the state follows
   in `message.state` events and in the message itself. More than 100 letters waiting in Outbox
   answer 429.
4. Retries: `Idempotency-Key` on sending requests returns the first answer instead of sending twice.
5. Reconnects: every event has a sequence number; `?since=` (WebSocket) or `Last-Event-ID` (SSE)
   replays the last 500.
6. A locked vault or no open mailbox: data endpoints answer 423 with a code saying which;
   `/v1/status` still answers; events `vault.locked`, `vault.unlocked`, `mailbox.opened`,
   `mailbox.closed`.
7. Attachments: letters list their files and pictures; a file downloads as raw bytes; files can be
   sent (base64 in JSON) within the letter limit (261,000 bytes of text).
8. Claude Desktop starts MCP servers as commands: `--mcp-stdio` bridges stdin/stdout to the
   running app. The setup dialog writes the right command for a .app, AppImage, Flatpak or snap.
9. Several data folders (`--data-dir`, `--portable`): the API settings live in the node folder's
   desktop.ini, so they go with the folder.
10. Seeing what programs did: a list of recent requests on the page (time, key, request, status).

## Approaches considered

1. **Own HTTP + WebSocket server on QTcpServer** (chosen). About 700 lines, no new dependency,
   full control of limits and checks. Cost: we own the parser.
2. QtHttpServer + QtWebSockets. Less code, but two Qt modules the Flatpak runtime, snap, Windows
   and macOS bundles and CI must all ship; the Flathub manifest may not be edited by Claude.
3. A separate daemon process talking to the vault. The vault and mailbox are SQLCipher files the
   app holds locks on; a second process would need its own unlock and would fight the app.

The REST layer and the MCP layer share one set of operations (ApiOps) on the Session, so the two
cannot drift. Both run on the GUI thread, like every other user of the Session.

## Design

### Server

- One HttpServer listens on 127.0.0.1 and, when the system has it, ::1, port 8446 by default
  (configurable 1024-65535). It serves `/v1/...` when the REST API is on and `/mcp` when MCP is on;
  with both off it does not listen.
- HTTP/1.1 keep-alive, `Content-Length` bodies only (chunked request bodies: 411), `Expect:
  100-continue`, headers at most 16 KB, bodies at most 8 MB, 64 connections, idle connections closed
  after 120 s. Responses carry `Cache-Control: no-store` and `X-Content-Type-Options: nosniff`.
- `Host` must be 127.0.0.1, localhost or [::1] (any port); an `Origin`, when present, must be
  http://127.0.0.1:<port>, http://localhost:<port> or http://[::1]:<port>. Otherwise 403.

### Access

- Scopes: `read`, `messages`, `posts`, `identities`, `chans`, `subscriptions`, `contacts`,
  `nickbots`. Read only = {read}; Full access = all eight.
- Tokens: `ynb_` + 43 characters of base64url (32 random bytes from libsodium). Stored as the
  SHA-256 of the token, compared with `sodium_memcmp`.
- REST: `Authorization: Bearer <key>`; for `/v1/events` also `?token=`. A missing or unknown key:
  401. A missing scope: 403 `insufficient_scope`.
- MCP: one token, made when the user opens "Connect an assistant…" (a new one each time, which
  replaces the old). Its scopes and "Ask me" are separate from the keys.
- Settings in `<node folder>/desktop.ini`, group `api`: `rest`, `port`, `keys` (array of id,
  name, hash, scopes, created, lastUsed), `mcp`, `mcpTokenHash`, `mcpScopes` (default: read),
  `mcpConfirm` (default: true). Last-used times are written at most once a minute per key.
- Activity: the last 200 requests in memory (time, client, `METHOD path` or `tool name`, status).

### REST API v1

All bodies are JSON (UTF-8, snake_case names, times ISO 8601 UTC). Errors:
`{"error": {"code": "...", "message": "..."}}`.

| Method and path | Scope | Does |
|---|---|---|
| GET /v1/status | any key | app version, vault, mailbox, network, unread counts, the key's scopes |
| GET /v1/identities | read | own identities (not chans): address, label, default, nickname |
| POST /v1/identities | identities | new identity: random keys, or `passphrase` for a deterministic one |
| POST /v1/identities/import | identities | `keys_dat` text (PyBitmessage/notbit); the addresses added |
| PATCH /v1/identities/{address} | identities | `label`, `default: true` |
| GET /v1/identities/{address}/nickname | read | registration state at the nickbot |
| POST /v1/identities/{address}/nickname | nickbots | ask the nickbot for `nickname` |
| GET /v1/contacts | read | address book |
| PUT /v1/contacts/{address} | contacts | add or rename (`label`) |
| DELETE /v1/contacts/{address} | contacts | remove from the book |
| GET /v1/messages | read | `folder` (inbox, sent, outbox, drafts, channels, subscriptions, archive, trash, starred), `search`, `unread`, `source` (a chan or a sender), `limit` (≤ 500), `offset`; with `total` |
| GET /v1/messages/{id} | read | the letter: `text` without data definitions, `attachments` |
| GET /v1/messages/{id}/attachments/{ref} | read | the file's bytes, its type, `Content-Disposition` |
| GET /v1/messages/{id}/delivery | read | delivery history of an outgoing letter |
| POST /v1/messages | messages | send: `from` (default identity if absent), `to`, `subject`, `body` (Markdown), `attachments` [{name, type?, data (base64)}] |
| PATCH /v1/messages/{id} | messages | `read: true`, `starred`, `folder: archive or trash` |
| POST /v1/messages/{id}/restore, /cancel, /retry | messages | Trash back; stop or retry a delivery |
| GET /v1/chats | read | conversations |
| GET /v1/chats/{identity}/{peer} | read | messages, `limit` |
| POST /v1/chats/{identity}/{peer} | messages | send `body` |
| POST /v1/chats/{identity}/{peer}/read | messages | mark the conversation read |
| GET /v1/chans | read | chans: address, name, unread |
| POST /v1/chans | chans | join or create: `passphrase`, `name`, optional `address` to check |
| GET /v1/subscriptions | read | subscriptions with nickname and last post time |
| POST /v1/subscriptions | subscriptions | `address`, `label` |
| DELETE /v1/subscriptions/{address} | subscriptions | unsubscribe |
| GET /v1/posts | read | received posts (the Feed), `from`, `limit`, `offset` |
| POST /v1/posts | posts | publish: `from`, `body`, optional `subject` (else the first line), `attachments` |
| GET /v1/nicknames | read | nicknames known for addresses |
| GET /v1/nickbots | read | the nickbots listed |
| POST /v1/nicknames/lookups | nickbots | `nickname`, `address` or `search`; 202, the answer comes as an event |
| GET /v1/nicknames/lookups | read | the last 50 answers |
| GET /v1/events | read | WebSocket or SSE |

Sending answers 202 `{"id": ..., "state": ...}`. `Idempotency-Key` is honoured on the POSTs that
send (24 h, 1000 keys).

### Events

Envelope `{"id": <seq>, "type": "...", "time": "...", "data": {...}}`. Types:
`hello` (on connect), `message.received` (Inbox, Channels, Subscriptions), `message.state`
(outgoing letters and posts), `chat.received`, `chat.state`, `vault.locked`, `vault.unlocked`,
`mailbox.opened`, `mailbox.closed`, `nickname.lookup`. `?types=a,b` filters. New letters are found
by their store time (the mailbox writes `received = now`), checked when the mailbox changes and
every 1.5 s while anyone listens. WebSocket: server pings every 30 s; SSE: a comment line every
25 s.

### MCP

`POST /mcp` with JSON-RPC 2.0 (single or batch); answers `application/json`; notifications get
202. GET and DELETE: 405. Methods: initialize, ping, tools/list, tools/call. Tools (scope):
get_status, list_identities, list_contacts, list_messages, read_message, read_attachment,
list_chats, read_chat, list_subscriptions, list_posts (read); send_message, send_chat, mark_read,
move_message, star_message (messages); publish_post (posts); create_identity, rename_identity,
set_default_identity (identities); join_chan (chans); subscribe, unsubscribe (subscriptions);
save_contact, remove_contact (contacts); lookup_nickname, lookup_address, search_nicknames,
nickname_lookup_results, register_nickname (nickbots). tools/list shows only the allowed tools.
Results carry the JSON as text and as `structuredContent`. With "Ask me" on, send_message,
send_chat, publish_post and register_nickname open a dialog in the app (Allow / Deny, 5 minutes,
then Deny) and answer when the user has.

`ynotbit --mcp-stdio` reads JSON-RPC lines on stdin, posts each to the running app's `/mcp` with
the token from `YNOTBIT_MCP_TOKEN` (port from `YNOTBIT_API_PORT` or the settings) and writes the
answers as lines on stdout; with the app not running it answers each request with an error.

### Settings page "API & AI"

Port and status at the top; "REST API" (switch, keys table, New key…, Change access…, Revoke);
"AI assistants (MCP)" (switch, access, Ask me, Connect an assistant…); "Recent activity". A shared
access editor: a preset (Read only, Full access, Custom) and one checkbox per scope.

### Session changes

`dataRoot()`; `forProgram(f)` (runs actions for a program: the failure is returned, the window's
error line is kept, a dialog of the window does not hold it up); `relabelIdentity`,
`createRandomIdentity`, `importIdentitiesFrom(path)` (the window's actions without their dialogs);
list rows carry `storedAt`.

## Left to the builder

Wording of notes, layout spacing, the exact JSON of status, tool descriptions, test fixture names.
