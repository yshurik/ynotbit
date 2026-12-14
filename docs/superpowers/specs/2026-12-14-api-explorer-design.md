# API explorer: Swagger UI for the local REST API

A short design, approved in conversation on 2026-12-14. It extends the local API of
`2026-12-13-local-api-design.md` on the same branch.

## Intent

A program author should see what the REST API offers and try it without writing code. One button
in **Settings → API & AI** opens a page in the browser with the documentation of every route,
a way to call each one ("Try it out"), and a live view of the event stream.

## Goals

- **Open the API explorer** button in the REST section of the API & AI page, next to the key
  buttons. Greyed while the REST API is off. It opens `http://127.0.0.1:<port>/docs/` in the default
  browser.
- `/docs/`: Swagger UI, served by ynotbit itself from files built into the app. No internet, no
  CDN.
- `/v1/openapi.json`: an OpenAPI 3.1 description of every REST route, with its scope, parameters,
  bodies, answers and errors. It is also usable by client generators.
- `/docs/events`: a small page that listens to `/v1/events` (EventSource) with a key and shows the
  events as they come. Swagger UI cannot show a stream.

## Non-goals

- No MCP explorer.
- No second way to authenticate: the page uses the same keys (Swagger's **Authorize**).
- No translation of the explorer pages: Swagger UI is English only, and so is the API description.

## Anti-goals (a failure even if it works)

- The page leaks anything to a third party: a CDN, `validator.swagger.io`, fonts from the web.
- A key is put in the page's address (which browsers keep in their history), in browser storage,
  or in the activity list. (The events page's own request carries the key in its query, as the
  API allows for browsers, whose EventSource cannot send headers; such a request is not kept in
  the history, and the activity notes paths only.)
- Pressing **Execute** on an example as given sends a letter or publishes a post.
- The description drifts from the routes the server has.

## Approaches

1. **Swagger UI vendored in `third_party/swagger-ui`, embedded as a Qt resource** (picked).
   Works offline, nobody learns that the API is used, the familiar UI. About 2 MB more in the
   repository, about 0.5 MB more in the app (resources are compressed).
2. Swagger UI from a CDN: a smaller repository, but it needs internet and tells the CDN; a
   Tor-only user would see an empty page.
3. Our own small explorer page: no dependency and the app's look, but much more work for less, and
   unfamiliar to people who know Swagger.

The user asked for Swagger; 1 keeps the app's privacy promise.

## Design

- **Files.** `third_party/swagger-ui/`: `swagger-ui-bundle.js`, `swagger-ui.css`, their licence
  files and a README (version 5.36.0 of `swagger-ui-dist`, its tarball's integrity, how to update).
  `assets/api-explorer/`: `index.html`, `explorer.js`, `explorer.css`, `events.html`, `events.js`,
  `openapi.json`. Both are embedded under `:/api-explorer/`.
- **Serving.** `GET`/`HEAD` only (others `405`). Same loopback-only rules as the API (Host must be
  this computer, an Origin must be this server). While the REST API is off: `403 rest_off`. No key
  needed for these files; the API calls the page makes need one, as always. These static requests
  are not recorded in **Recent activity** (they carry no key and change nothing).
- **Headers.** The pages get a strict Content-Security-Policy: scripts, styles and connections
  from this server only (inline styles allowed for Swagger UI), images from this server or `data:`,
  no frames, no forms, no base URL. All files: `X-Content-Type-Options: nosniff`,
  `Referrer-Policy: no-referrer`, `Cache-Control: no-store`.
- **Swagger configuration.** `validatorUrl: null`, no configuration from the URL, no stored
  authorization, the base layout (no top bar with a URL box), deep links on.
- **The description.** Hand-written JSON. `servers` is `/v1`, so it works on any port. Each
  operation's `security` is `[{"bearer": [<scope>]}]` (`[]` scope list for `GET /status`, which any
  key may call). The `info` text warns that requests are real and suggests a Read only key.
  Examples of writes use placeholders that the server refuses (`"to": "BM-..."`), so **Execute**
  as given sends nothing.
- **A check of the description.** `LocalApi::routes()` lists the routes with their scopes; a test
  requires the description to have exactly those operations, with those scopes, and every `$ref`
  to resolve.

## Constraints

- Same branch `feature/local-api`; nothing pushed or merged without the user's word.
- New `tr()` strings are translated in all six `.ts` files.
- No private infrastructure in committed files; examples use the test addresses already in the
  docs.
- Swagger UI is Apache-2.0: its LICENSE and NOTICE go with it.

## Left to the builder

The page's small styling, the events page's layout, the exact wording of descriptions, and the
error responses listed per operation.
