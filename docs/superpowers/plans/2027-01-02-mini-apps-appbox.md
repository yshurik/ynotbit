# Mini apps — Step 3 (quickjs-ng & `--appbox`) Implementation Plan

Reference specification: `2026-12-21-mini-apps-design.md` (Sections 6.2, 6.3, 7, 8, 11, 13, 14).
Branch: `feature/mini-apps-appbox` (stacked on `feature/mini-apps-cards`).

## Components

1. **Vendored `quickjs-ng` 0.19.0 (`third_party/quickjs/`)**
   - Core engine sources only (`dtoa.c`, `libregexp.c`, `libunicode.c`, `quickjs.c` and their headers); no `quickjs-libc`, `std`, `os`, or `bjson`.
   - `licenses/quickjs.txt`, `third_party/quickjs/README.md`, `THIRD_PARTY.md`, and `scripts/check-third-party-licences.py` updated.

2. **Qt-free `appbox` library (`appbox/`)**
   - `appbox/CMakeLists.txt`: builds static `qjs` and `appbox` libraries (linked by `ynotbit` and `appbox_tests`; builds cleanly in both Qt and `-DYNOTBIT_QT=OFF` trees, and on macOS/Linux/Windows).
   - `appbox/include/appbox/appbox.h`: constants, `appbox::Engine`, pipe framing helpers, and `appbox::runAppboxPipe(argc, argv)`.
   - `appbox/src/engine.cpp`:
     - Up to 20 concurrent instances, each in its own `JSRuntime` + `JSContext`, with LRU eviction.
     - Per-instance limits: 32 MB memory (`JS_SetMemoryLimit`), 1 MB JS stack (`JS_SetMaxStackSize`), 200 ms per call (`JS_SetInterruptHandler` + job queue draining).
     - `api` 1 host object `ynotbit`: `render`, `onEvent`, `send` (event-only, readOnly/maxSendsPerEvent/maxSendBytes/30-per-hour/200-char words checks), `onUpdate`, `storage` (`get`/`set`, 256 KiB cap), `me` (`{address}` or `null`), `instance` (`{id, from, time}`), `lang`, `onSnapshot`, `openChat` (event-only), plus bounded `console.log` capture.
     - Commands: `ping`, `load`, `event`, `updates`, `snapshot`, `unload`, `check` (group door checker).
   - `appbox/src/pipe.cpp`: 4-byte big-endian length-prefixed JSON framing over stdin/stdout (binary mode on Windows) with 60-second idle auto-exit (configurable via `--idle-ms` for tests).

3. **Executable entry & Qt client (`src/main.cpp`, `src/appbox_client.h/.cpp`)**
   - `src/main.cpp`: `--appbox` invokes `appbox::runAppboxPipe(argc, argv)` before creating `QApplication` (no window, no Qt GUI).
   - MSVC linker `/STACK:8388608` on `ynotbit` and `appbox_tests` so Windows' 1 MB default native stack cannot collide with QuickJS's 1 MB JS stack.
   - `src/appbox_client.h/.cpp`: `bm::AppboxClient` manages the `QProcess` running `ynotbit --appbox`, enforces the 2-second response timeout (kills and restarts on hang or crash, returning `"The app stopped"`).

4. **Tests (`tests/appbox/appbox_test.cpp` & `tests/appbox_client_tests.cpp`)**
   - Core Qt-free tests: endless loop, memory bomb, stack overflow, forbidden globals (`std`, `os`, `bjson`, `fetch`, `XMLHttpRequest`, `require`, timers), full `api` 1 surface, `send` rules (outside event, read-only, 16 KiB limit, 30/hour rate limit with test clock), 256 KiB storage limit, 20-instance LRU eviction, group door `check`, and pipe framing.
   - Process tests against real `ynotbit --appbox`: end-to-end RPC, endless loop & memory bomb isolation, kill-and-auto-restart after crash, and 2-second hang timeout recovery.
