# utf8proc

A group's keys come from its title, so every program has to bring a title to the same form, which
is `NFKC_Casefold` of Unicode 18.0 (`docs/groups.md`, "The title").
[utf8proc](https://github.com/JuliaStrings/utf8proc) holds Unicode's tables and the
normalization. `bmclient/CMakeLists.txt` builds `utf8proc.c`, which includes `utf8proc_data.c`,
into a static library that only `bmclient` links.

- Version: utf8proc 2.12.0, with the tables of Unicode 18.0.
- Licence: MIT, and Unicode's licence for the data in `utf8proc_data.c`. Both are in
  `LICENSE.md`, and `licenses/utf8proc.txt` is a copy of it that ships with the app.
- Archive: https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v2.12.0.tar.gz
- SHA-256 of the archive: `f564011d38b2888d583d510b08e69ffa15aa117155db1b9b49ef1dfe1fa25111`
- The files, copied byte for byte from the archive (SHA-256):

| File | SHA-256 |
|---|---|
| `utf8proc.c` | `f38438eb986ba7eedad0f2e820a70fae1aaf05197364ba0381a5e84775099ef8` |
| `utf8proc.h` | `08da85e820efaa3613500946c26b2dc427a07f76001ed7c16bc90f298b814c35` |
| `utf8proc_data.c` | `b4911d4162d216afa612317a9b981851e15d672f4d93b25f3a1eb986f8c0aedb` |
| `LICENSE.md` | `3b510150d34f248a221bb88e1d811238d6c6c18b51231822c42974c39bb07256` |

## This version stays

Do not update it: `v1` of the groups is bound to Unicode 18.0, and tables of another version would
refuse or allow other titles. The test `group_title_tables` holds the tables to
`tests/golden/groups.json`.
