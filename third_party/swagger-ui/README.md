# Swagger UI

The API explorer (Settings → API & AI → **Open the API explorer**) shows the local REST API's
OpenAPI description with [Swagger UI](https://github.com/swagger-api/swagger-ui). The files here
are built into the app as resources (see `add_api_explorer` in `cmake/qt-app.cmake`) and served
by ynotbit itself at `http://127.0.0.1:<port>/docs/`, so the page needs no internet and no CDN
learns that it is used.

- Package: `swagger-ui-dist` 5.36.0, Apache License 2.0 (`LICENSE`, `NOTICE`; the licences of
  what the bundle contains are in `swagger-ui-bundle.js.LICENSE.txt`).
- Tarball: https://registry.npmjs.org/swagger-ui-dist/-/swagger-ui-dist-5.36.0.tgz
- Integrity: `sha512-Lt6/Kb0gXmLdiabLhvso4VdJP9V7qJWB0zh0gzeXUV3+CMOTzMmvpJRSXN7EAjfwixwmoi9ezDbLHiexC7lA9A==`
- The files, copied byte for byte from the tarball's `package/` folder (SHA-256):

| File | SHA-256 |
|---|---|
| `swagger-ui-bundle.js` | `b164c5a22535e40dae08c00271674a67e437ec195098c55fcedf8ffac7ac3c88` |
| `swagger-ui.css` | `7eb9f5a125e4bc9b3f0b71869b66d1a3d7c501f972f53d44ef91c2ae6c5bda5e` |
| `swagger-ui-bundle.js.LICENSE.txt` | `37eb6e7e59aed57b2c1acf076574b818ea07b74265717e0bd67b59e0baf9abbb` |
| `LICENSE` | `cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30` |
| `NOTICE` | `0d20d1adef18aee3f40dd258172155521ce702ac445cb5f7b7d60ed32dad2fb2` |

Our own pages (`assets/api-explorer/`) set Swagger UI up without its validator (which would send
the description to validator.swagger.io), without configuration from the URL and without stored
keys, under a Content-Security-Policy that lets the page reach this server only.

## Updating

1. Look up the version: `curl -s https://registry.npmjs.org/swagger-ui-dist/latest` (its
   `version`, `dist.tarball`, `dist.integrity`).
2. Download the tarball and check it:
   `echo "sha512-$(openssl dgst -sha512 -binary swagger-ui-dist-X.Y.Z.tgz | base64)"` must equal
   `dist.integrity`.
3. Copy the five files above from `package/`, and update this README (version, integrity,
   SHA-256).
4. Run `api_tests` (`explorerPages`) and open the explorer: every operation is listed, and the
   browser's console shows no Content-Security-Policy message.
