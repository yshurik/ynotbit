# Contributing to ynotbit

Build instructions are in README.md. Run `ctest --test-dir build --output-on-failure`
before submitting changes. Use temporary vaults and loopback peers in tests;
never commit real vaults, mailboxes, keys.dat, passwords, or personal messages.

While you work on one part, run only its tests. Every test has a label for its part:
`groups`, `mail`, `node`, `basics` (all of the library `bmclient`: `core`), `bots`,
`app`, `tools`, `checks`.

- `ctest --test-dir build -j 4 -L groups` runs one part, `-LE app` leaves one out.
- `build/tests/bmclient/bmclient_tests --suite groups_chat --stop` runs the tests of
  one file, up to the first that fails. `--suites` lists the files.

Two tests read real data when asked to, and are skipped otherwise: set
`YNOTBIT_PYBM_SAMPLE` to a folder holding a copy of a PyBitmessage `keys.dat` and
`messages.dat` (keep it outside the repository, readable by you alone) to import it whole,
and `YNOTBIT_PYBM_BIG_ROWS` to a number of letters to time an import of that size.

The relay must remain keyless. Persist message bodies, identity associations,
acknowledgment tokens and delivery state only inside the encrypted mailbox.
Changes to document formats need migration and reopen tests that preserve old data.
Protocol changes need malformed-input tests and interoperability evidence.

Development is ongoing. Check the README before assuming that a feature is available
end to end. Open an issue describing observable behavior,
platform, and version; omit secrets and private message contents from diagnostics.
