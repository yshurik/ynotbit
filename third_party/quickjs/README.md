# quickjs-ng

Mini apps run their JavaScript in a separate `--appbox` child process (`docs/mini-apps.md`) powered
by [quickjs-ng](https://github.com/quickjs-ng/quickjs), with no `std`, `os`, or `bjson` modules
compiled in. Only the four core engine C files and their headers are vendored here.

- Version: quickjs-ng 0.19.0.
- Licence: MIT (`LICENSE`, copied verbatim to `licenses/quickjs.txt`).
- Archive: https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.19.0.tar.gz
- SHA-256 of the archive: `99e20b45dc75293abad3a795957de1a5302e16bdbc707c93550aaf20c9891baf`
- The files, copied byte for byte from the archive (SHA-256):

| File | SHA-256 |
|---|---|
| `LICENSE` | `96f73f9d2a16c21a36b418f06073be26e7d6d5e7c1bc99756b21a4f2c74ef171` |
| `builtin-array-fromasync.h` | `288fcf79d9e1ad22e971e00aca3dca6415738ee973673d9ad5f0f90ec4825c4d` |
| `builtin-iterator-zip-keyed.h` | `7a0bce40d14bfda77c7d452854f049792ee25ea7d18f3ca5a8440821ead81ae4` |
| `builtin-iterator-zip.h` | `37e913719e2706c29e717a6f4429527ed0d8d6f3800377dd9c9beaaff77a5409` |
| `cutils.h` | `e667dc56eff19ae041a57cf51cbe2ec049e17060b5a298208520a3c64a12c050` |
| `dtoa.c` | `a8d2cf2d04db406e0c16acdd95ab0e709d309902865722f41dac07a1ba5676af` |
| `dtoa.h` | `1c4a4540c0038632c8a4c225472fbc21bd476fb35c4da4a857a11965b58231b9` |
| `libregexp-opcode.h` | `2a98d646089f3a72f25480116297c5fdb5b28fd9f815447273951f4ade4a115e` |
| `libregexp.c` | `4486d1065d4ef9c932858c1514e3d09c7b06f454b93f0dba32aa87384c976fde` |
| `libregexp.h` | `8e2fdae8b0672b2631c2a1a2f965c7b291add6ddb9b34b38beaaa979eeb1689c` |
| `libunicode-table.h` | `5840a921ac11664b505ee37b1219f518fff2a04972fe848b4bdf1e85c5a0bd83` |
| `libunicode.c` | `17bf9a5085e3aaed1662476b5f780837b80de87d841dd681658248ed8f60556d` |
| `libunicode.h` | `ad13f66aaea3fab1616e84b9c048f2a315e1bdbab628b966617a7a3e55bcba2b` |
| `list.h` | `3482eabf43faf412686dbfea420d3c8e432fe4e2b9d28b3fb23b1a817d6bcd0f` |
| `quickjs-atom.h` | `1e5d12f778bdf0f9b36ffe6bba2900dd4ad726a3fea9da59d180e167ce1183e4` |
| `quickjs-c-atomics.h` | `29883c742a5c512278fce54d19b1b9af949006e1d7dfc9ffa2e0946b184d8c5c` |
| `quickjs-opcode.h` | `0054b0c45fd091afa308c3fb93b5862e0b071235918d3d73e413d23fce388bbc` |
| `quickjs.c` | `32679631ebfb4cf759f09271f4f68972a8898e89ec596fa715c2841688c13ad6` |
| `quickjs.h` | `4776d697ac12b4ce8e6568c7f7a234dd9028d003e0ec7e610af1dec2d501a82f` |
