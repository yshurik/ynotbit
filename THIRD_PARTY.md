# Third-party components

- notbit: https://github.com/bpeel/notbit, commit
  `7f50ab3dcc3344c7fc9c4740cd50924a9d128c6f`. License is preserved in
  `third_party/notbit/COPYING` and the source headers. Modifications disable
  keyring/IPC creation in the desktop relay, disable Maildir creation, retain
  expired local objects without reintroducing them into network inventory, bound
  EC coordinate parsing, compare ECIES MACs in constant time, clear selected
  cryptographic work buffers, and port `ntb-netaddress.c`/`.h` to Winsock2 and
  guard the POSIX-only thread/fd helpers in `ntb-util.c`/`.h` for the Windows
  build (both unused by the notbit_engine relay, which stays Unix-only).
  `ntb-network.c` also drops its hard-coded 2014 default-node list (verified
  dead, 0/10 reachable by direct TCP connect, and actively slowed discovery
  of real peers since random candidate selection kept picking them over live
  DNS-bootstrap addresses) and now sends `getaddr` to a peer once connected
  instead of only waiting on unsolicited `addr` gossip, closing most of the
  connected-peer-count gap observed against PyBitmessage.
- The user's Docker integration https://github.com/yshurik/docker-bitmessage and
  its `yshurik/notbit` smtp branch were inspected as prior art. The new desktop
  does not embed SMTP or Dovecot and does not copy their container-specific patch.
- Qt 6.8.3: https://www.qt.io, dynamically linked desktop libraries and QML
  modules. Qt's license terms apply to those components; obtain the corresponding
  source from https://download.qt.io/archive/qt/6.8/6.8.3/single/ . The source
  project and build instructions allow rebuilding/relinking this application.
- FFmpeg 7.1: https://ffmpeg.org, LGPL 2.1 or later (`licenses/ffmpeg.txt`). Not used
  by ynotbit's code: Qt Multimedia's FFmpeg media plugin uses it, and Qt's packaging
  tools put Qt's build of it (libavcodec, libavformat, libavutil, libswresample,
  libswscale; unchanged, dynamically linked) into the macOS, Windows and AppImage
  packages. Each release attaches its source, `ffmpeg-7.1.tar.xz`. The Snap and the
  Flatpak take Qt, and with it FFmpeg, from the KDE runtime instead.
- libsodium 1.0.20: https://github.com/jedisct1/libsodium, ISC license, commit
  `9511c982fb1d046470a8b42aa36556cdb7da15de`.
- SQLCipher 4.6.1: https://github.com/sqlcipher/sqlcipher, BSD-style license,
  commit `c5bd336ece77922433aaf6d6fe8cf203b0c299d5`.
- OpenSSL 3.6.1: https://www.openssl.org, Apache License 2.0.

- zlib 1.3.2: https://zlib.net, zlib license (bundled transitive dependency).
- coolname: https://github.com/alexanderlukanin13/coolname, BSD-2-Clause
  (`licenses/coolname.txt`), commit `7f895eed330e39830d7042ee03395a332495480c`.
  Its word lists and patterns are kept unchanged in `third_party/coolname/data/`
  and give each address a name; `src/coolname.cpp` ports its default generator's
  indexing, and ynotbit leaves out the words in `third_party/coolname/excluded.txt`.
- miniz 3.0.2: https://github.com/richgel999/miniz, MIT (`licenses/miniz.txt`).
  Vendored unchanged in `third_party/miniz/`; it reads the ZIP archives users
  install as sound themes (`src/sound_theme.cpp`).
- libsecp256k1 0.6.0: https://github.com/bitcoin-core/secp256k1, MIT
  (`licenses/secp256k1.txt`). Built static, unchanged, from the `third_party/secp256k1`
  submodule (tag `v0.6.0`), or from the checksummed release archive when the submodule
  is not checked out; it does the ECDH that decrypting tries on every incoming message.
- miniupnpc 2.3.3: https://github.com/miniupnp/miniupnp, BSD-3-Clause
  (`licenses/miniupnpc.txt`). Built static, unchanged, from the `third_party/miniupnp`
  submodule (tag `miniupnpc_2_3_3`), or from the checksummed release archive; it asks a
  home router to open the node's port (UPnP IGD).
- qrcodegen, the QR Code generator library (C++) by Project Nayuki:
  https://github.com/nayuki/QR-Code-generator, MIT (`licenses/qrcodegen.txt`).
  `qrcodegen.hpp` and `qrcodegen.cpp` are vendored unchanged in `third_party/qrcodegen/`
  from commit `8329a7108fc22be3e1eec0a9f9318978579e3621` (after v1.8.0); they draw the
  QR codes of addresses.
- Swagger UI 5.36.0 (`swagger-ui-dist`): https://github.com/swagger-api/swagger-ui,
  Apache License 2.0 (`licenses/swagger-ui.txt`, with its NOTICE and the licences of
  the code its bundle contains). Vendored unchanged in `third_party/swagger-ui/`, whose
  README lists the checksums; the app serves it at `/docs/` for the API explorer
  (Settings → API & AI).
- utf8proc 2.12.0: https://github.com/JuliaStrings/utf8proc, MIT, and Unicode's licence
  for its data (`licenses/utf8proc.txt`). Vendored unchanged in `third_party/utf8proc/`,
  whose README lists the checksums; it brings a group's title to the form its keys come
  from, so the version stays at Unicode 18.0.
- quickjs-ng 0.19.0: https://github.com/quickjs-ng/quickjs, MIT (`licenses/quickjs.txt`).
  Core engine files vendored unchanged in `third_party/quickjs/`, whose README lists the
  checksums; it runs mini app JavaScript inside the isolated `--appbox` process without
  standard OS/filesystem modules.
- chess.js 1.4.0: https://github.com/jhlywa/chess.js, BSD-2-Clause (`licenses/chess.js.txt`).
  `dist/cjs/chess.js` is vendored unchanged in `third_party/chess.js/`, whose README lists
  the checksums; it validates moves in the built-in Chess mini app.

The built-in sound theme's clips are synthesized by `scripts/make-default-theme.py`,
which is part of this project, so they carry no third party's rights and ship under
the same terms as the rest of the code. `assets/sounds/README.md` records this.

Dependency license texts are included under `licenses/`.

The ynotbit 0.2 relay also adds a ciphertext-only publication bridge, a bounded
one-second event-loop wakeup, connected-peer status, and support for either
version/verack handshake order. The expanded Qt/OpenSSL wire implementation is
original code. Its independent fixture generator follows the documented wire
layout and PyBitmessage v0.6 worker behavior; it does not vendor PyBitmessage code.
