# bmbot

A Bitmessage bot library with a C ABI, for programs in any language. It opens a vault and a mailbox from a phrase (or from the two private keys of an address), runs the node
(`bmnode`) as a child process that it watches and starts again, and hands out the chats and letters that come as JSON events. No Qt.

```
cmake -S . -B build-core -DYNOTBIT_QT=OFF && cmake --build build-core --target bmbot bmnode chat_responder
cmake --install build-core --prefix /usr/local     # libbmbot, bmbot.h, bmbot.pc, chat_responder, bmnode
```

`bmbot.h` is the whole interface: eleven functions, nothing but `bmbot *`, `int`, `const char *` and `char **` across it, no callback, no
thread-local state. A handle may be used from any thread; calls on one handle are serialised inside. Every function that can fail
returns `0` ok, `1` timeout (`bmbot_next` only) or a negative code (`BMBOT_E_ARGUMENT`, `STATE`, `AUTH`, `IO`, `NETWORK`,
`INTERNAL`), and takes an optional `char **error` with English text. Every string it returns is freed with `bmbot_free`.

```c
bmbot *bot; char *error;
bmbot_open("{\"data_dir\":\"/var/lib/echo\",\"phrase_file\":\"/etc/echo.phrase\",\"node\":{\"public\":true}}", &bot, &error);
for (;;) {
    char *event;
    if (bmbot_next(bot, 1000, &event, &error) == BMBOT_OK) {   /* {"id":..,"kind":"chat","from":..,"to":..,"text":..} */
        /* answer it with bmbot_send_chat, then */
        bmbot_done(bot, id, &error);                            /* read only now: a crash before this answers it again */
        bmbot_free(event);
    }
}
```

- **Config** (JSON): `data_dir`; `phrase_file` (the secret phrase; it also makes the vault's password) or `phrase` (public) or `keys_file`
  (the signing key and the encryption key, one to a line, in hex or wallet import format, for an address no phrase made, such as one
  [`tools/vanity`](../tools/vanity/README.md) found; it makes the vault's password too); `label`;
  `hang_seconds` (abort when the driver loop stalls, so that Docker or systemd starts it again); `node`: `bin` (`"auto"`, a path, or
  `""` for no node here), `public` (default true; false links to `peer` alone), `peer`, `proxy`, `listen`, `port`, `max_outgoing`,
  `max_incoming`, `watchdog_minutes`, `retention_mb`, `retention_days`. The full list is in `bmbot.h`.
- **Events**: `chat` and `letter` (`id`, `to`, `from`, `subject`, `text`, `seqno`, `received`), and `note` (`text`, `time`: a problem,
  a watchdog restart, or a chat the mailbox was given and did not keep, with the sender and the reason; it has no `id`, is not
  kept and needs no `bmbot_done`). The inbox is the mailbox's unread chats and letters,
  oldest first. It is durable and **at least once**: an event is handed out once per run and read only by `bmbot_done`; what was not
  done comes back after a crash or a restart.
- **States** (`bmbot_state`) are the strings ynotbit shows for a message's delivery: `queued`, `awaiting_pubkey`,
  `calculating_message`, `awaiting_ack`, `acknowledged`, `failed`, ...
- **One process to a data directory** (`bmbot_open` fails with `BMBOT_E_STATE` for the second), and the phrase (or the keys) have to be the
  ones the data was made with (`BMBOT_E_AUTH`).
- Limits on how much a bot answers are the bot's: `tools/chat_bot.h` is one (rates per peer and in all, a bounded queue, retries; a letter is answered with a letter, once a day to a sender), on
  top of this ABI.

Examples: `bmbot/examples/echo.py` (a complete echo bot on ctypes, the library of `tests/bmbot/ctypes_test.py`),
`tools/chat_responder.cpp` (C++, the reference) and [`nickbot/`](../nickbot/README.md) (Go, a nicknames service: its cgo layer is
`bmbot/go/bmbot` in the Go module `bmbot/go`, about 300 lines, `import "C"` with `#cgo LDFLAGS: -lbmbot` and `#include <bmbot.h>`; the
ABI has nothing a cgo caller has to wrap).

**Go bots, the SDK image and btcbot.**

- The Go module `github.com/yshurik/ynotbit/bmbot/go` (directory [`bmbot/go`](go/README.md), tags `bmbot/go/vX.Y.Z`, 0.x for now) is
  the cgo layer and the request loop that nickbot and btcbot share: `go get github.com/yshurik/ynotbit/bmbot/go@v0.1.0`.
- The SDK image `ghcr.io/yshurik/ynotbit-sdk` (target `sdk` of `docker/Dockerfile`, pushed by the release workflow) is the base of a
  bot's own image: libbmbot, `bmbot.h`, `bmbot.pc`, `bmnode`, SQLCipher, python3, `echo.py`, tini and the `bot` user. A release
  `vX.Y.Z` pushes `X.Y.Z` and `abiN`, the moving tag of the newest build of C ABI N (the label `io.ynotbit.bmbot.abi` says it too); a
  prerelease pushes its own tag only. Pin an exact tag. `scripts/check-sdk-image.sh [ssh-host] IMAGE` checks an image.
- btcbot, Bitcoin Core commands over chat, lives in its own repository, [yshurik/btcbot](https://github.com/yshurik/btcbot), on the
  module and the image above. Its README has the table of which btcbot needs which SDK image and module version.

`bmbot_chan_address(phrase)` is the one call that needs no handle: the address of the chan a phrase makes. A service that registers
chan names uses it to check that a name comes from the chan's own address.

Tests: `tests/bmbot/` (`bmbot_tests` for the runtime, the ABI and the chat bot; `responder_e2e_test.py` for two responders over two real
nodes; `ctypes_test.py` for Python). POSIX only for now (the node supervisor and the data directory lock).
