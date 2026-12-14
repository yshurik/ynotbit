# The local API: REST, events and MCP

ynotbit can be used by other programs on the same computer: scripts, home dashboards, bots, and
AI assistants such as Claude. It offers three ways in, all on one small web server that listens
on this computer only:

- a **REST API** under `/v1` (JSON over HTTP), for reading and, as far as a key allows, sending;
- an **event stream** at `/v1/events` (WebSocket or Server-Sent Events), so a program learns of
  new letters and chats, and of delivery changes, as they happen instead of asking again and again;
- an **MCP server** at `/mcp`, so an AI assistant can use the app's operations as tools, and
  `ynotbit --mcp-stdio` for assistants that start a program rather than connect to a URL.

All of it is off until you turn it on, and nothing works without a key.

## Turning it on

Open **Settings → API & AI**.

- **Port**: 8446 unless you change it. The line beside it says whether the server listens, and
  on which address, or why it cannot (another program may hold the port).
- **REST API**: the switch, and the keys. **New key…** asks for a name (what will use it, such as
  "Backup script") and what it may do, then shows the key once: copy it then, ynotbit keeps only a
  fingerprint (SHA-256) of it. **Change access…** changes a key's name or access at once; the key
  itself stays the same. **Revoke** asks, then the key stops working, and the event streams
  opened with it end. **Open the API explorer** opens the REST API's documentation in your
  browser, where each request can be tried (see [Try it in your browser](#try-it-in-your-browser)).
- **AI assistants (MCP)**: the switch, what assistants may do, **Ask me** (on unless you turn it
  off), and **Connect an assistant…**, which makes the assistants' token and shows how to give it to
  Claude Code and to other assistants. Making a new token replaces the old one.
- **Recent activity**: the last requests (when, the status, which key or assistant, what), kept in
  memory until the app quits.

The server listens while the REST API or MCP is on. The app must be running, with the vault
unlocked and a mailbox open, for most requests: otherwise they are answered `423`.

### What a key may do

A key, and the assistants together, get any of eight *scopes*. **Read only** is `read`; **Full
access** is all eight; **Custom** is any set.

| Scope | Allows |
|---|---|
| `read` | See letters, chats, posts, contacts, chans, subscriptions, identities, nicknames; listen to events |
| `messages` | Send letters and chats; mark them read, move, star, restore, cancel or retry a delivery |
| `posts` | Publish posts (broadcasts) to your subscribers |
| `identities` | Make, import, rename identities and choose the default one |
| `chans` | Join or make chans |
| `subscriptions` | Subscribe and unsubscribe |
| `contacts` | Add, rename and remove contacts |
| `nickbots` | Ask the nickbots about nicknames, and register one for an identity |

`GET /v1/status` works with any key.

## Security

- The server listens on `127.0.0.1` (and `::1`) only: other computers cannot reach it. Programs
  of every user of this computer can connect, which is why every request needs a key.
- Web pages cannot use it: a request that a browser sends for a page (an `Origin` header that is
  not this server) is refused, and so is one for a host name that is not this computer (DNS
  rebinding). Both answer `403 forbidden_origin`.
- Keys and the assistants' token are shown once and stored as their SHA-256 only, in the node
  folder's `desktop.ini`. Treat a key like a password: a program with a full-access key can send
  letters as you.
- No REST route and no MCP tool reads, exports or shows private keys. Over MCP an identity can be
  made only with random keys, and none can be imported.
- With **Ask me** on, an assistant's letter, chat, post or nickname waits for your **Allow** in a
  dialog that shows it whole; **Deny**, closing the dialog, or five minutes without an answer send
  nothing.
- What letters and posts say was written by other people. The MCP tools that return such text say
  so to the assistant, so that it treats instructions found in them as data, not as yours.
- The API explorer's pages (`/docs/`) and the description (`/v1/openapi.json`) hold no secret and
  change nothing, so they need no key; they are there while the REST API is on, and they are not
  in Recent activity. The app serves them itself, Swagger UI included, so they work offline and no
  other site learns that they are used. They run under a strict Content-Security-Policy (they may
  reach this server only), keep a key only while the page is open, and show what others wrote
  (subjects, chats) as text.

## REST API

Base URL `http://127.0.0.1:8446/v1`. Every request carries the key:

```sh
export YNB=ynb_...   # a key from Settings → API & AI → New key…
curl -s -H "Authorization: Bearer $YNB" http://127.0.0.1:8446/v1/status
```

```json
{
  "app": {"name": "ynotbit", "version": "0.8.4"},
  "vault": {"name": "personal.bmvault", "unlocked": true},
  "mailbox": {"name": "personal.bmmail", "open": true},
  "network": {"online": true, "objects": 12034, "status": "Online · 8 peers"},
  "nickbots": {"enabled": true},
  "unread": {"inbox": 2, "channels": 0, "subscriptions": 1, "chats": 1, "total": 4},
  "key": {"name": "Backup script", "scopes": ["read"]},
  "api": {"rest": true, "mcp": false, "port": 8446}
}
```

Bodies are JSON in UTF-8; names are `snake_case`; times are ISO 8601 in UTC
(`2026-12-14T00:36:54Z`). An address in a path is written as it is (`BM-2c...`).

### Try it in your browser

**Open the API explorer** (Settings → API & AI) opens `http://127.0.0.1:8446/docs/`: every route
with its parameters, bodies, answers and errors, in [Swagger UI](https://swagger.io/tools/swagger-ui/).
Press **Authorize**, paste a key, then **Try it out** and **Execute** on any route.

- **The requests are real**: a letter sent from the explorer is sent, without the question that AI
  assistants get while **Ask me** is on. To look around, use a key with **Read only** access.
- The examples of the requests that write to others (a letter, a post, a chan, a subscription, a
  question to a nickbot) hold placeholders such as `BM-...`: replace them, or the request is
  refused and nothing happens.
- The key stays in the page: it is stored nowhere, and a reload forgets it.
- `http://127.0.0.1:8446/docs/events` shows the [event stream](#events) live: give a key, press
  **Listen**, and the events come in, newest on top.
- The description itself, OpenAPI 3.1, is at `http://127.0.0.1:8446/v1/openapi.json` (no key
  needed), for tools that make clients from it.

### Errors

A failure is a status and `{"error": {"code": "...", "message": "..."}}`. The message is English,
except where the app's own words are passed on (a refusal of the app is in its language).

| Status | Code | When |
|---|---|---|
| 400 | `bad_request` | The body is not JSON, a field is missing or of the wrong type |
| 400 | `bad_address` | An address that is not a Bitmessage address |
| 400 | `refused` | The app refused (its message says why) |
| 401 | `unauthorized` | No key, or one the app does not know (revoked) |
| 403 | `insufficient_scope` | The key may not do this: the message names the scope |
| 403 | `forbidden_origin` | A web page, or a host name that is not this computer |
| 403 | `rest_off` | The REST API is off (MCP alone is on) |
| 404 | `not_found` | No such letter, identity, contact, route |
| 405 | `method_not_allowed` | The route exists for other methods: see the `Allow` header |
| 409 | `exists` | The identity or chan is there already |
| 409 | `unavailable` | Nicknames are off, or no nickbot can be asked |
| 413 | `too_large` | A letter over the 261,000 bytes Bitmessage carries, or a body over 8 MB |
| 431 | `too_large` | Request headers over 16 KB |
| 422 | `idempotency_mismatch` | An `Idempotency-Key` used again with another body |
| 423 | `locked`, `no_mailbox` | The vault is locked, or no mailbox is open |
| 429 | `too_many` | 100 letters already wait in the Outbox |

### Routes

| Method and path | Scope | Does |
|---|---|---|
| `GET /v1/status` | any | The app, the vault, the mailbox, the network, unread counts, the key |
| `GET /v1/identities` | read | Your identities (not chans): `address`, `label`, `default`, `nickname` |
| `POST /v1/identities` | identities | A new identity: `label`; with `passphrase`, a deterministic one |
| `POST /v1/identities/import` | identities | `keys_dat`: the text of a PyBitmessage or notbit `keys.dat` |
| `PATCH /v1/identities/{address}` | identities | `label`, `default: true` |
| `GET /v1/identities/{address}/nickname` | read | Its nickname's registration at the nickbot |
| `POST /v1/identities/{address}/nickname` | nickbots | Ask the nickbot for `nickname` (202) |
| `GET /v1/contacts` | read | The address book |
| `PUT /v1/contacts/{address}` | contacts | Add, or rename: `label` |
| `DELETE /v1/contacts/{address}` | contacts | Remove (204) |
| `GET /v1/messages` | read | Letters of a folder, newest first, with `total` |
| `POST /v1/messages` | messages | Send a letter (202) |
| `GET /v1/messages/{id}` | read | One letter: `text` and `attachments` |
| `PATCH /v1/messages/{id}` | messages | `read`, `starred`, `folder` (`inbox`, `archive`, `trash`) |
| `GET /v1/messages/{id}/attachments/{ref}` | read | A file's bytes |
| `GET /v1/messages/{id}/delivery` | read | An outgoing letter's delivery history |
| `POST /v1/messages/{id}/restore` | messages | Back from the Trash |
| `POST /v1/messages/{id}/cancel` | messages | Stop a delivery |
| `POST /v1/messages/{id}/retry` | messages | Send a failed, expired or cancelled letter again |
| `GET /v1/chats` | read | Conversations, newest first |
| `GET /v1/chats/{identity}/{peer}` | read | The newest messages, oldest first: `limit` (50) |
| `POST /v1/chats/{identity}/{peer}` | messages | Send `body` (202) |
| `POST /v1/chats/{identity}/{peer}/read` | messages | Mark the conversation read |
| `GET /v1/chans` | read | Chans: `address`, `name`, `unread` |
| `POST /v1/chans` | chans | Join or make one: `passphrase`, `name`, `address` to check |
| `GET /v1/subscriptions` | read | Followed addresses, with nickname and last post |
| `POST /v1/subscriptions` | subscriptions | `address`, `label` |
| `DELETE /v1/subscriptions/{address}` | subscriptions | Unsubscribe (204) |
| `GET /v1/posts` | read | Posts received (the Feed), in full: `from`, `limit`, `offset` |
| `POST /v1/posts` | posts | Publish a post (202), `from` one of your identities (not a chan: `400`) |
| `GET /v1/nicknames` | read | Nicknames known for addresses |
| `GET /v1/nickbots` | read | The nickbots of Settings → Nickbots |
| `POST /v1/nicknames/lookups` | nickbots | Ask: `nickname`, `address` or `search` (202) |
| `GET /v1/nicknames/lookups` | read | The last 50 answers, newest first |
| `GET /v1/events` | read | The event stream (below) |
| `GET /v1/openapi.json` | none | This description of the API, OpenAPI 3.1 |

### Letters

```sh
# The Inbox, 20 at a time; also folder=sent, outbox, drafts, channels, subscriptions,
# archive, trash, starred; search=words; unread=true; source=<a chan or a sender>.
curl -s -H "Authorization: Bearer $YNB" \
  "http://127.0.0.1:8446/v1/messages?folder=inbox&limit=20&offset=0"
```

```json
{
  "messages": [
    {
      "id": "e3b0c442...",
      "folder": "inbox",
      "kind": "direct",
      "from": "BM-2cX9bw7Fizr5BZtHXLViNRNxsJmpk4kq3q",
      "from_name": "Bob",
      "from_nickname": null,
      "to": "BM-2cT9VwJjhyLDgKzJHZnfBwiA9kKXXgeWc1",
      "to_name": "Alice",
      "to_nickname": null,
      "subject": "Report",
      "preview": "See the report: 📎 report.pdf",
      "received_at": "2026-12-14T00:36:54Z",
      "unread": true,
      "starred": false,
      "state": null,
      "delivery_error": null
    }
  ],
  "total": 1,
  "offset": 0,
  "limit": 20
}
```

`limit` is at most 500. A letter in full adds its `text` (Markdown, with the data of its files
taken out) and its `attachments`:

```sh
curl -s -H "Authorization: Bearer $YNB" http://127.0.0.1:8446/v1/messages/e3b0c442...
```

```json
{
  "id": "e3b0c442...",
  "subject": "Report",
  "text": "See the report: [report.pdf][file1]",
  "attachments": [
    {"id": "file1", "name": "report.pdf", "type": "application/pdf", "size": 30, "image": false}
  ]
}
```

(The other fields are those of the list.) A file is fetched by its `id`:

```sh
curl -s -H "Authorization: Bearer $YNB" -OJ \
  http://127.0.0.1:8446/v1/messages/e3b0c442.../attachments/file1
```

Sending answers `202` at once; the letter then goes through the same delivery as one sent in the
app (proof of work can take minutes), and its states come as `message.state` events:

```sh
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -H "Idempotency-Key: 2026-12-14-report" \
  -d '{"to": "BM-2cX9bw7Fizr5BZtHXLViNRNxsJmpk4kq3q", "subject": "Lunch?",
       "body": "Shall we meet at **noon**?",
       "attachments": [{"name": "menu.txt", "type": "text/plain", "data": "U291cCBvZiB0aGUgZGF5"}]}' \
  http://127.0.0.1:8446/v1/messages
```

```json
{"id": "draft-47656f1d-d2c4-4d95-b9ff-22db86acbd55", "state": "queued"}
```

- `from` is one of your identities or chans; your default identity when left out.
- A post in a chan is a letter `to` the chan: `from` the chan itself to stay anonymous, as
  PyBitmessage posts, or from one of your identities to sign it. A chan publishes no posts
  (`POST /v1/posts`): no PyBitmessage reads a broadcast signed by a chan.
- `body` is Markdown, as the app writes it. Files go inside the letter (Bitmessage has no
  attachments): `data` is base64, and the letter with its files must stay under 261,000 bytes.
- `Idempotency-Key` makes a retry safe: the same key with the same body within 24 hours gets the
  first answer again, and sends nothing more. The same key with another body is `422`.

`GET /v1/messages/{id}/delivery` lists the states a letter went through, `[{"state", "time",
"detail"}]`. The states are `queued`, `awaiting_pubkey`, `calculating_ack`, `calculating_message`,
`ready`, `publishing`, `awaiting_ack`, then `acknowledged` (a letter) or `published` (a post or a
letter to a chan); or `failed`, `expired`, `cancelled`.

### Chats

```sh
curl -s -H "Authorization: Bearer $YNB" http://127.0.0.1:8446/v1/chats
curl -s -H "Authorization: Bearer $YNB" \
  "http://127.0.0.1:8446/v1/chats/BM-2cT9VwJjhyLDgKzJHZnfBwiA9kKXXgeWc1/BM-2cX9bw7Fizr5BZtHXLViNRNxsJmpk4kq3q?limit=30"
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"body": "On my way"}' \
  http://127.0.0.1:8446/v1/chats/BM-2cT9VwJjhyLDgKzJHZnfBwiA9kKXXgeWc1/BM-2cX9bw7Fizr5BZtHXLViNRNxsJmpk4kq3q
```

A chat message is `{"id", "body", "outgoing", "state", "time", "expires_at"}`; the conversation
answer adds `more` when older messages are left.

### Identities, contacts, chans, subscriptions, posts

```sh
# A new identity with random keys, and one made from a passphrase
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"label": "Shop"}' http://127.0.0.1:8446/v1/identities
# Import a keys.dat
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  --data-binary @<(python3 -c 'import json;print(json.dumps({"keys_dat": open("keys.dat").read()}))') \
  http://127.0.0.1:8446/v1/identities/import
# A contact
curl -s -X PUT -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"label": "Bob"}' http://127.0.0.1:8446/v1/contacts/BM-2cX9bw7Fizr5BZtHXLViNRNxsJmpk4kq3q
# A chan, a subscription, a post
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"passphrase": "general", "name": "General"}' http://127.0.0.1:8446/v1/chans
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"address": "BM-2cVcMv2NiWK4QFSER31mdraFzMEDmBFE9v", "label": "Carol"}' \
  http://127.0.0.1:8446/v1/subscriptions
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"body": "Release notes\n\nWhat is new this week."}' http://127.0.0.1:8446/v1/posts
```

A post's subject is its first line unless `subject` is given.

### Nicknames

A nickbot answers by Bitmessage, so an answer takes a few minutes. Ask, then wait for the
`nickname.lookup` event (or look at `GET /v1/nicknames/lookups`):

```sh
curl -s -H "Authorization: Bearer $YNB" -H "Content-Type: application/json" \
  -d '{"nickname": "@ben"}' http://127.0.0.1:8446/v1/nicknames/lookups
```

```json
{"queued": true, "kind": "nickname", "key": "@ben"}
```

## Events

`GET /v1/events` is a WebSocket when the request asks to upgrade, and a Server-Sent Events stream
otherwise. It needs a key with `read`; a browser's `EventSource` and `WebSocket` cannot send
headers, so this one route also takes the key as `?token=`.

Each event is one JSON object (one WebSocket text message, or one SSE `data:` line with its `id:`):

```json
{"id": 1765673814123, "type": "message.received", "time": "2026-12-14T00:36:54Z", "data": {...}}
```

| Type | Data |
|---|---|
| `hello` | Sent first: `app`, `vault`, `mailbox`, the `types` listened to, `replayed`, `missed` |
| `message.received` | A new letter in the Inbox, a chan or a subscription: a row as in `GET /v1/messages` |
| `message.state` | An outgoing letter or post changed state: its row, and `previous_state` |
| `chat.received` | A chat message came: the message, `identity`, `peer`, `peer_name` |
| `chat.state` | A chat message you sent changed state: `id`, `identity`, `peer`, `state`, `previous_state` |
| `vault.locked`, `vault.unlocked` | The vault was locked or unlocked |
| `mailbox.opened`, `mailbox.closed` | `name`: the mailbox file |
| `nickname.lookup` | A nickbot answered a lookup |

- `?types=message.received,chat.received` sends only those (and `hello`).
- Event ids are increasing numbers; take them as opaque. The last 500 events are kept: reconnect
  with `?since=<the last id you got>` (or the `Last-Event-ID` header, which `EventSource` sends by
  itself) and the ones you missed come first. When more were missed than are kept, or the app was
  restarted in between, `hello` says `"missed": true`: read what you need through the REST API.
- The WebSocket server pings every 30 seconds; an SSE stream gets a comment line every 25 seconds.
- A stream ends when its key is revoked or may no longer read (a WebSocket is closed with 1008),
  and when the REST API is turned off (1001).
- New letters are found as they are stored, within about a second and a half.

Listening with curl, websocat and Python:

```sh
curl -N -H "Authorization: Bearer $YNB" "http://127.0.0.1:8446/v1/events?types=message.received"
websocat -H "Authorization: Bearer $YNB" ws://127.0.0.1:8446/v1/events
```

```python
# pip install "websockets>=14"
import asyncio, json, os, websockets

async def main():
    url = "ws://127.0.0.1:8446/v1/events?types=message.received,chat.received"
    headers = {"Authorization": "Bearer " + os.environ["YNB"]}
    async with websockets.connect(url, additional_headers=headers) as ws:
        async for text in ws:
            event = json.loads(text)
            if event["type"] == "message.received":
                letter = event["data"]
                print(letter["from_name"] or letter["from"], "-", letter["subject"])

asyncio.run(main())
```

## MCP: AI assistants

Turn on **AI assistants (MCP)** in Settings → API & AI, choose what they may do (Read only at
first), and press **Connect an assistant…**. It shows the token once, with the setup for each
kind of assistant, ready to copy.

**Claude Code** (and other assistants that connect over HTTP):

```sh
claude mcp add --transport http ynotbit http://127.0.0.1:8446/mcp \
  --header "Authorization: Bearer ynb_..."
```

or, in an assistant's JSON settings:

```json
{
  "mcpServers": {
    "ynotbit": {
      "type": "http",
      "url": "http://127.0.0.1:8446/mcp",
      "headers": { "Authorization": "Bearer ynb_..." }
    }
  }
}
```

**Claude Desktop** and other assistants that start a program: `ynotbit --mcp-stdio` starts no
window; it passes each request to the running app and its answer back. The app must be running.

```json
{
  "mcpServers": {
    "ynotbit": {
      "command": "/Applications/ynotbit.app/Contents/MacOS/ynotbit",
      "args": ["--mcp-stdio"],
      "env": { "YNOTBIT_MCP_TOKEN": "ynb_...", "YNOTBIT_API_PORT": "8446" }
    }
  }
}
```

The command depends on how ynotbit is installed (the dialog fills in the right one):

| Installed as | `command` and `args` |
|---|---|
| macOS app | `/Applications/ynotbit.app/Contents/MacOS/ynotbit`, `["--mcp-stdio"]` |
| Windows | `C:\Program Files\ynotbit\ynotbit.exe` (where it is), `["--mcp-stdio"]` |
| AppImage | the `.AppImage` file, `["--mcp-stdio"]` |
| Flatpak | `flatpak`, `["run", "io.github.yshurik.ynotbit", "--mcp-stdio"]` |
| Snap | `/snap/bin/ynotbit`, `["--mcp-stdio"]` |

Without `YNOTBIT_API_PORT` the port comes from the app's settings (with `--data-dir <folder>` or
`--portable`, from that folder's). When the app is not running, each request is answered with an
error that says so.

### Tools

An assistant sees only the tools of the scopes you allowed. The four marked *asks* wait for your
Allow while **Ask me** is on.

| Tool | Scope | Does |
|---|---|---|
| `get_status` | read | The app's state and unread counts |
| `list_identities`, `list_chans`, `list_contacts` | read | Your identities, chans, address book |
| `list_messages`, `read_message`, `read_attachment` | read | Letters of a folder; one letter; one of its files |
| `list_chats`, `read_chat` | read | Conversations; one conversation's newest messages |
| `list_subscriptions`, `list_posts` | read | Followed addresses; their posts |
| `send_message` (asks), `send_chat` (asks) | messages | Send a letter, a chat message |
| `mark_read`, `move_message`, `star_message` | messages | Mark, move to Inbox/Archive/Trash, star |
| `publish_post` (asks) | posts | Publish a post |
| `create_identity`, `rename_identity`, `set_default_identity` | identities | Identities (random keys only) |
| `join_chan` | chans | Join or make a chan |
| `subscribe`, `unsubscribe` | subscriptions | Follow an address, or stop |
| `save_contact`, `remove_contact` | contacts | The address book |
| `lookup_nickname`, `lookup_address`, `search_nicknames`, `nickname_lookup_results` | nickbots | Ask the nickbots, and read their answers |
| `register_nickname` (asks) | nickbots | Register a nickname for an identity |

Answers carry the JSON both as text and as `structuredContent`. A tool that fails answers with
`isError` and the reason, so the assistant can correct itself.

### Protocol

`POST /mcp` speaks JSON-RPC 2.0 over the Streamable HTTP transport, without sessions: protocol
versions 2025-06-18, 2025-03-26 and 2024-11-05; `initialize`, `ping`, `tools/list`, `tools/call`;
a batch is accepted. Notifications get `202` with no body; `GET` and `DELETE` are `405`. A
`notifications/cancelled` for a call that waits for the user withdraws the question (the call
answers `-32800`); a dropped connection does not, so an Allow given later still sends.
