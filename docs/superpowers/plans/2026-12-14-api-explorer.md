# API Explorer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A button in Settings → API & AI opens a Swagger UI page, served by ynotbit, that documents every REST route, lets you try them, and shows the event stream live.

**Architecture:** Swagger UI 5.36.0 is vendored in `third_party/swagger-ui`; our pages and a hand-written OpenAPI 3.1 file live in `assets/api-explorer`. Both are embedded under `:/api-explorer/` and served by `LocalApi` at `/docs/…` and `/v1/openapi.json`, behind the same loopback rules, without a key, with a strict CSP. A test ties the description to the server's route table.

**Tech Stack:** C++17, Qt 6 (QtNetwork, QtWidgets, rcc), Swagger UI (swagger-ui-dist), plain JS/HTML/CSS.

**Spec:** `docs/superpowers/specs/2026-12-14-api-explorer-design.md` (extends `docs/superpowers/specs/2026-12-13-local-api-design.md`)

## Global Constraints

- Branch `feature/local-api`. Commit with explicit paths; never stage `design/uiux-canvas/`, `reports/`, `research_notes/` or the two untracked Android docs. No push, CI or merge without the user's word.
- Swagger UI: `swagger-ui-dist` 5.36.0, tarball integrity `sha512-Lt6/Kb0gXmLdiabLhvso4VdJP9V7qJWB0zh0gzeXUV3+CMOTzMmvpJRSXN7EAjfwixwmoi9ezDbLHiexC7lA9A==`; its files are copied byte for byte (sha256 `b164c5a2…3c88` bundle, `7eb9f5a1…da5e` css).
- The pages' policy, exactly: `default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'`.
- Every explorer file also gets `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`, `Cache-Control: no-store`.
- No inline `<script>` or `<style>` in our pages (the policy forbids them); text from letters is shown with `textContent`, never `innerHTML`.
- Swagger config: `validatorUrl: null`, `queryConfigEnabled: false`, `persistAuthorization: false`, `layout: "BaseLayout"`.
- New `tr()` strings are translated by hand in all six `translations/ynotbit_*.ts` (ja, ko, ru, uk, zh_CN, zh_TW).
- Examples use the addresses already in `docs/local-api.md`; no private infrastructure in committed files.
- Tests: `tests/api_tests.cpp` (`require()`, `passed()`), run offscreen: `QT_QPA_PLATFORM=offscreen build/api_tests`.

## Review Focus

1. **Execute on a write example as given** (letter, post, subscription, nickname lookup): nothing is sent or changed; the server answers 400. Test `explorerExamplesSendNothing` (Task 2).
2. **Swagger UI under the strict policy** really renders every operation and can call the API; ctest has no browser. Headless Chrome check over the DevTools protocol (Task 4).
3. **Path tricks** (`/docs/../v1/status`, `/docs/%2e%2e/LICENSE`, unknown names) answer 404 and never serve another file. Asserted in `explorerPages` (Task 1).
4. **Text written by others in the events page** (a subject with `<img onerror>`): shown as text. `events.js` uses no `innerHTML`; asserted in `explorerPages` (Task 1) and seen in the Task 4 browser check.
5. **REST off while the page is open, or MCP alone on**: the explorer answers `403 rest_off`, and the button is greyed. Asserted in `explorerPages` (Task 1) and `pageExplorerButton` (Task 3).

---

### Task 1: Swagger UI and the explorer pages at /docs

**Files:**
- Create: `third_party/swagger-ui/{swagger-ui-bundle.js,swagger-ui.css,swagger-ui-bundle.js.LICENSE.txt,LICENSE,NOTICE,README.md}`
- Create: `assets/api-explorer/{index.html,explorer.js,explorer.css,events.html,events.js}`
- Modify: `cmake/qt-app.cmake` (new `add_api_explorer(target)`, called for `ynotbit` and `api_tests`)
- Modify: `src/local_api.h`, `src/local_api.cpp` (`handle()` dispatch, new `explorer()`)
- Test: `tests/api_tests.cpp` (`explorerPages`)

**Interfaces:**
- Produces: resources `:/api-explorer/<name>`; `void LocalApi::explorer(HttpExchange *exchange)` (private); `static constexpr const char *kExplorerPolicy` in `local_api.cpp`; `static void answerFile(HttpExchange *exchange, const QString &name, const QByteArray &type, bool page)` in `local_api.cpp`: answers `:/api-explorer/<name>` with the type, the three headers, and the policy when `page`; reused by Task 2 for `openapi.json`.
- URL map: `/docs` and `/docs/` → `index.html`; `/docs/events` → `events.html`; `/docs/<f>` for `f` in {`swagger-ui-bundle.js`, `swagger-ui.css`, `explorer.js`, `explorer.css`, `events.js`}; anything else under `/docs` → `404 not_found`. Types: `text/html; charset=utf-8`, `text/javascript; charset=utf-8`, `text/css; charset=utf-8`.

- [ ] **Step 1: Write the failing test `explorerPages`**

```cpp
static void explorerPages() {
    Rest rest;
    const auto before = rest.api.access().activity().size();
    Client c(rest.port());
    auto r = c.request("GET", "/docs/");
    require(r.status == 200 && r.headers.value("content-type").startsWith("text/html") &&
                r.body.contains("/docs/swagger-ui-bundle.js") && r.body.contains("/docs/explorer.js"),
            "the explorer page, no key needed");
    require(r.headers.value("content-security-policy") == kExplorerPolicyExpected &&
                r.headers.value("x-content-type-options") == "nosniff" &&
                r.headers.value("referrer-policy") == "no-referrer" &&
                r.headers.value("cache-control") == "no-store",
            "a strict policy, no sniffing, no referrer, no caching");
    require(c.request("GET", "/docs").status == 200, "without the slash too");
    // Swagger UI whole: byte for byte the embedded file (1.8 MB through the server).
    // swagger-ui.css text/css; explorer.js has validatorUrl: null, queryConfigEnabled: false,
    // persistAuthorization: false; /docs/events is HTML naming /docs/events.js; events.js has
    // EventSource and no innerHTML.
    // 404 not_found: /docs/nothing.js, /docs/../v1/status, /docs/%2e%2e/LICENSE, /docs/events/x
    // 405 with "Allow: GET, HEAD": POST /docs/
    // 403 forbidden_origin: GET /docs/ with "Host: evil.example"
    require(rest.api.access().activity().size() == before, "the explorer's files are not in Recent activity");
    // MCP on, REST off: GET /docs/ is 403 rest_off.
    passed("explorerPages");
}
```

`kExplorerPolicyExpected` is the policy string of the Global Constraints, written out in the test.

- [ ] **Step 2: Run it to see it fail**

Run: `cmake --build build --target api_tests && QT_QPA_PLATFORM=offscreen build/api_tests`
Expected: FAIL "the explorer page, no key needed" (404 today).

- [ ] **Step 3: Vendor Swagger UI** — copy the five files from the verified 5.36.0 tarball; `README.md` names the version, the tarball URL and integrity, the sha256 of each file, why it is vendored (offline, no CDN), and how to update (fetch, verify integrity, copy, run `explorerPages`).

- [ ] **Step 4: Write the pages**
  - `index.html`: links `/docs/swagger-ui.css`, `/docs/explorer.css`, scripts `/docs/swagger-ui-bundle.js`, `/docs/explorer.js`; `<link rel="icon" href="data:,">`; `<div id="swagger-ui">`.
  - `explorer.js`: `SwaggerUIBundle({url: "/v1/openapi.json", dom_id: "#swagger-ui", presets: [SwaggerUIBundle.presets.apis], layout: "BaseLayout", deepLinking: true, validatorUrl: null, queryConfigEnabled: false, persistAuthorization: false, displayRequestDuration: true, filter: true})` on `load`.
  - `events.html` + `events.js`: a key field (`type=password`, `autocomplete=off`), a types field, Listen / Stop / Clear, a status line, the events newest first (at most 200), each shown with `textContent` as its type, time and pretty JSON; `EventSource("/v1/events?token=…&types=…")`; a link back to `/docs/`. Status: listening, reconnecting, or "Could not listen: check the key (it needs read) and that the REST API is on" when closed.
  - `explorer.css`: the events page's layout; nothing that hides Swagger's controls.

- [ ] **Step 5: Embed and serve**
  - `cmake/qt-app.cmake`: `add_api_explorer(target)` runs two `qt_add_resources` with `PREFIX "/api-explorer"`, one `BASE third_party/swagger-ui`, one `BASE assets/api-explorer`, listing the files; call it for `ynotbit` and `api_tests`.
  - `LocalApi::handle()`: after the origin check, `request.path.value(0) == "docs"` goes to `explorer()`; it answers `rest_off` while REST is off, else the URL map above, with `exchange->respond()` directly (not `finish()`, so nothing is recorded).

- [ ] **Step 6: Run it to see it pass**

Run: `cmake --build build --target api_tests && QT_QPA_PLATFORM=offscreen build/api_tests`
Expected: `PASS explorerPages`, and every other test still passes.

- [ ] **Step 7: Commit**

```bash
git add third_party/swagger-ui assets/api-explorer cmake/qt-app.cmake src/local_api.h src/local_api.cpp tests/api_tests.cpp
git commit -m "feat(api): the API explorer pages at /docs, with Swagger UI built in"
```

### Task 2: The OpenAPI description at /v1/openapi.json

**Files:**
- Create: `assets/api-explorer/openapi.json`
- Modify: `cmake/qt-app.cmake` (add `openapi.json` to the explorer files)
- Modify: `src/local_api.h`, `src/local_api.cpp` (`routes()`, the spec before the key check in `rest()`)
- Test: `tests/api_tests.cpp` (`explorerDescription`, `explorerExamplesSendNothing`)

**Interfaces:**
- Consumes: `answerFile()` from Task 1.
- Produces: `struct ApiRoute { QByteArray method; QString path; QString scope; };` (path like `messages/*/attachments/*`, scope empty for `status`) and `QList<ApiRoute> LocalApi::routes() const`.
- The description: `openapi` `3.1.0`; `servers: [{"url": "/v1"}]`; `components.securitySchemes.bearer = {"type": "http", "scheme": "bearer"}`; each operation has a unique `operationId`, a `summary`, `tags`, a 2xx response, and `security: [{"bearer": [<scope>]}]` (`[]` for `GET /status`); `GET /events` is described (scope `read`, `text/event-stream`, the `token`, `types`, `since` parameters) though it is not in the route table. Path parameters: `{address}`, `{id}`, `{ref}`, `{identity}`, `{peer}`. Schemas follow the shapes in `docs/local-api.md` and `ApiOps`. Write examples: `POST /messages` `"to": "BM-..."`; `POST /posts` `"from": "BM-..."`; `POST /subscriptions` `"address": "BM-..."`; `POST /nicknames/lookups` `"nickname": "@..."`. Their descriptions say to replace the placeholder.

- [ ] **Step 1: Write the failing tests**

```cpp
static void explorerDescription() {
    Rest rest;
    Client c(rest.port());
    auto r = c.request("GET", "/v1/openapi.json");                  // no key
    require(r.status == 200 && r.json()["openapi"].toString() == "3.1.0" &&
                r.json()["servers"].toArray().first().toObject()["url"].toString() == "/v1",
            "the description, no key needed");
    // ops = every (method, path with {..} as *, bearer scope or "") of r.json()["paths"];
    // routes = rest.api.routes() plus {"GET", "events", "read"}
    require(ops == routes, "the description has exactly the server's routes, with their scopes");
    // every operation: unique operationId, summary, tags, a 2xx response
    // every "$ref" resolves inside the document
    // not in Recent activity; MCP on, REST off: 403 rest_off
    passed("explorerDescription");
}
static void explorerExamplesSendNothing() {
    // For POST /messages, /posts, /subscriptions, /nicknames/lookups: send the request body's
    // example as written, with the full key: each answers 400, the Outbox total, the
    // subscriptions and GET /v1/nicknames/lookups stay as they were.
    passed("explorerExamplesSendNothing");
}
```

- [ ] **Step 2: Run them to see them fail**

Run: as in Task 1. Expected: FAIL "the description, no key needed" (401 today: the route needs a key).

- [ ] **Step 3: Implement `routes()` and serve `openapi.json`** — in `rest()`, before the key check: `path == {"v1", "openapi.json"}` answers the file (`GET`/`HEAD`, else 405), not recorded.

- [ ] **Step 4: Write `openapi.json`** — all 35 operations (34 routes and the event stream), `info.description` in Markdown: requests are real (a letter sent here is sent, without the question AI assistants get), use a Read only key to look around, how to Authorize (the key stays in this page, a reload forgets it), links to `/docs/events`, `/v1/openapi.json` and `docs/local-api.md` on GitHub. Errors: `components.responses` for 400, 401, 403, 404, 409, 413, 422, 423, 429 with the `Error` schema, referenced where each can happen.

- [ ] **Step 5: Run them to see them pass**; Expected: both PASS, the rest still pass.

- [ ] **Step 6: Commit**

```bash
git add assets/api-explorer/openapi.json cmake/qt-app.cmake src/local_api.h src/local_api.cpp tests/api_tests.cpp
git commit -m "feat(api): an OpenAPI description of the REST API, checked against the routes"
```

### Task 3: The button in Settings → API & AI

**Files:**
- Modify: `src/api_page.h`, `src/api_page.cpp`
- Modify: `translations/ynotbit_{ja,ko,ru,uk,zh_CN,zh_TW}.ts`
- Test: `tests/api_tests.cpp` (`pageExplorerButton`, a `UrlCatcher` with `Q_OBJECT`, and `#include "api_tests.moc"` at the end)

**Interfaces:**
- Produces: `QPushButton` named `apiExplorerButton`, text `tr("Open the API explorer")`, tooltip `tr("Read the REST API's documentation and try it, in your browser")`, at the right end of the key buttons' row; enabled exactly when `access.restEnabled() && api_.listening()`; a click calls `QDesktopServices::openUrl(QUrl(QString("http://127.0.0.1:%1/docs/").arg(api_.port())))`.

- [ ] **Step 1: Write the failing test**

```cpp
static void pageExplorerButton() {
    PageWorld p;
    UrlCatcher catcher;
    QDesktopServices::setUrlHandler("http", &catcher, "open");
    const auto button = child<QPushButton>(&p.page, "apiExplorerButton");
    require(!button->isEnabled(), "greyed while the REST API is off");
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(button->isEnabled(), "the REST API on: it can be pressed");
    button->click();
    require(catcher.urls == QList<QUrl>{QUrl(QString("http://127.0.0.1:%1/docs/").arg(p.api.port()))},
            "it opens the explorer in the browser");
    child<QCheckBox>(&p.page, "mcpEnabledCheck")->click();
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(p.api.listening() && !button->isEnabled(), "MCP alone on: greyed");
    QDesktopServices::unsetUrlHandler("http");
    passed("pageExplorerButton");
}
```

- [ ] **Step 2: Run it to see it fail.** Expected: FAIL from `child()` (no such button).
- [ ] **Step 3: Implement the button** in `ApiPage`'s constructor and `refresh()`.
- [ ] **Step 4: Translate the two strings** in the six `.ts` files by hand (context `bm::ApiPage` as the file has it), `type` not `unfinished`.
- [ ] **Step 5: Run `api_tests` and the `translations` test** (`ctest --test-dir build -R translations`). Expected: PASS.
- [ ] **Step 6: Commit**

```bash
git add src/api_page.h src/api_page.cpp translations/ynotbit_*.ts tests/api_tests.cpp
git commit -m "feat(settings): a button that opens the API explorer"
```

### Task 4: Docs, a browser check, the whole suite

**Files:**
- Modify: `docs/local-api.md` (Turning it on: the button; REST API: "Try it in your browser"; Security: the page is served by ynotbit, works offline, strict policy), `README.md` (one phrase in "Programs and AI assistants")
- Scratch only (not committed): a probe program with Alice's test world and the REST API on, and a Node script driving headless Chrome over the DevTools protocol.

- [ ] **Step 1: Write the docs.**
- [ ] **Step 2: Browser check.** With the probe serving on a fixed port and a printed read-and-messages key: open `/docs/` in headless Chrome (fresh profile in the scratchpad); expect one `.opblock` per operation (35), no console message about the Content Security Policy; in the page, `ui.preauthorizeApiKey("bearer", key)` then a `fetch("/v1/status")` and a `PATCH /v1/messages/hello` (with the Origin the browser adds) answer 200; open `/docs/events`, fill the key, Listen: the `hello` event shows; a letter whose subject is `<img src=x onerror=alert(1)>` arrives and shows as text, with no `img` element made.
- [ ] **Step 3: Whole suite**: `ninja -C build` then `ctest --test-dir build -j3 --output-on-failure` (in the background, with caffeinate). Expected: all pass except the known local `i18n` failure (no Qt `.qm` files in the local deps).
- [ ] **Step 4: Commit**

```bash
git add docs/local-api.md README.md
git commit -m "docs: the API explorer"
```
