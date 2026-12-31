# Changelog

Format follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/);
versioning follows [SemVer](https://semver.org/). The version lives in
`CMakeLists.txt`'s `project(... VERSION ...)` and is embedded in both
binaries — check a running/built copy with `wiki-server --version` or
`wiki-mcp --version`.

## [Unreleased]

## [0.27.0] - 2026-12-31

### Added

- `POST /mcp/agent`: `search_documents`, `list_documents` and
  `get_document` report each document's visibility, and
  `search_documents`/`list_documents` take an optional `visibility`
  filter (`public` or `private`).

## [0.26.3] - 2026-12-17

### Changed

- Outbound HTTPS (LLM and cloud embedding APIs) uses cpp-httplib 0.54.1
  from vcpkg instead of the 0.19.0 copy bundled with cpp-mcp; the build no
  longer clones cpp-mcp. Classic-mode cross builds install
  `cpp-httplib[core,openssl]` along with the other dependencies
  (`docs/sbc-deployment.md`).

## [0.26.2] - 2026-12-16

### Fixed

- Random bytes also come from `/dev/urandom` when a seccomp filter blocks
  `getrandom()` with `EPERM`, as some container runtimes do.
- Chat and Draft: a finished reply no longer keeps its streaming cursor
  when the reply's last update and the end of the run reach the live
  stream together.
- Chat and Draft: a change made while the live stream was between reading
  the session and starting to wait no longer goes unseen for up to 15
  seconds (for example, Stop staying visible after the reply ended).

## [0.26.1] - 2026-12-15

### Fixed

- On Linux kernels without `getrandom()` (older than 3.17), random bytes
  for salts, tokens and UUIDs now come from `/dev/urandom`.
  `wiki-server --create-admin` no longer fails there with
  `getrandom() failed while generating salt`.

## [0.26.0] - 2026-12-11

### Added

- `[llm]` can use the OpenAI Responses API. New `api` setting: `"auto"`
  (default) uses Chat Completions and switches to Responses only when the
  provider answers that Chat Completions is not available; the choice is
  logged and kept until restart. `"chat_completions"` and `"responses"`
  use one API only. An unknown value stops startup.
- `[llm] reasoning_effort`, passed to the provider when set. With it set,
  Chat Completions requests no longer send `temperature`.
- `[llm] user_agent` sets the `User-Agent` header of LLM requests. Without
  it no `User-Agent` is sent, as before.
- `wiki-ops.sh llm` sets `provider`, `api_key_env`, `api_base`, `model`,
  `api`, `reasoning_effort` and `user_agent` in the target's `[llm]` from
  `WIKI_DEPLOY_LLM_*`, keeps the old `config.toml` and puts it back if the
  service doesn't restart healthy. `deploy --first-time` applies the same
  settings when `WIKI_DEPLOY_LLM_PROVIDER` is set.

### Changed

- A failed LLM request is logged at `warn` (`llm request failed: ...`).
  The Chat and Draft panels show a shorter error: request, HTTP status,
  provider error code and message instead of the raw response body; with
  `api = "auto"` it includes the answers from both APIs.

## [0.25.0] - 2026-12-09

### Added

- Query blocks: `broken: true` lists documents with a `[[wiki-link]]` to a
  document that doesn't exist (for an anonymous visitor, a private one
  counts as missing too). Combines with `orphans`; `run_query` over MCP
  accepts it as well.

## [0.24.0] - 2026-12-01

### Changed

- Filtering by a tag now includes its subtags: `lang` also finds documents
  tagged `lang/cpp`, but not `language`. This applies to search, `query`
  blocks, the calendar, the MCP tools and the built-in agent. Existing
  `query` blocks that filter by a parent tag can list more documents.
- Tag counts match that filter: a parent's count includes its subtags, with
  each document counted once. `/api/nav/tags` and the `list_tags` tool also
  list a parent that no document carries itself.

### Fixed

- Sidebar: a tag with subtags can be opened, like a folder. Its name opens
  the search for that tag and the arrow expands it. Before, the whole row
  only expanded it, and a parent tag that was in use had a second row.

## [0.23.0] - 2026-11-30

### Added

- Document page: a link to a document that doesn't exist has the error
  color, a dashed underline and a tooltip. Visitors who aren't logged in
  see links to private documents the same way.
- The repository's `demo/` folder has working samples of every block, links,
  queries, events and tasks. `docs/demo.md` explains how to write them and
  how to copy the folder into a vault.

### Fixed

- `[log] level` in `config.toml` now takes effect. Before, the server read
  it but ignored it. Warnings and errors are always logged, so `error` is
  the same as `warn`. An unknown value logs a warning and means `info`. The
  first line (`starting, ...`) is always logged, and the embedding model's
  own output isn't affected.

## [0.22.1] - 2026-11-30

### Fixed

- A change in a vault folder that had become inaccessible, or a link whose
  target can't be accessed, no longer stops the server. A startup or manual
  rescan skips what it can't access instead of failing.
- A new vault folder or document that can't be read at first (for example,
  one copied as root) is indexed as soon as its permissions or owner, or
  those of a folder above it, make it readable. Until then it was ignored
  until its next change (a folder: until a restart).
- Log lines below the error level appear at once. When the output wasn't a
  terminal (with systemd, for example), they could be delayed until much
  later.
- The log names folders that can't be watched, including when the inotify
  watch limit is reached, and documents that can't be read.

## [0.22.0] - 2026-11-30

### Changed

- Search page: the query, filters and page number are in the URL, so a
  reload or returning from a document keeps them. Back and Forward step
  through the pages. The pager shows the page count, and changing the page
  scrolls to the top.
- `GET /api/search` also returns `total`, the number of results on all
  pages.

### Fixed

- Search: documents that rank equally or were updated at the same time
  keep the same order, so none repeats or goes missing between pages.
- Search with embeddings: a filter or a private document could end the
  list of pages too early.
- Search page: a slower, older request no longer replaces newer results,
  and disabled Prev and Next buttons look disabled.

## [0.21.0] - 2026-11-30

### Changed

- Account page: the activity lists page back through every stored entry,
  not only the newest 200.
- Account page, document history and the "updated" tooltip in query blocks
  show times in the browser's time zone instead of UTC. History keeps the
  seconds. Due and completion dates are unchanged.
- `--version`, the startup log and MCP `serverInfo.version` include the
  commit, and `-dirty` for uncommitted changes to tracked files, in a build
  from a git checkout that isn't exactly the release tag
  (`0.20.0+501f14d-dirty`). Container builds still show the plain version.
- `wiki-ops.sh deploy` and `update` keep only the newest five
  `bin.bak-*`/`static.bak-*` pairs on the target. Older pairs are
  permanently deleted without asking; rename a copy to keep it.

### Fixed

- Account page: frequent MCP activity no longer hides the Draft and Chat
  activity lists or deletes their entries. The limits on listed and stored
  entries now apply to Draft, Chat and everything else separately.
- `wiki-ops.sh deploy`/`update` and `wiki-install.sh` no longer reset the
  deletion times shown in the trash: they change the owner only of files
  that don't already have the right one.
- Calendar event dialog: the "All day" checkbox and the repeat end options
  follow the theme colors.
- Account page: disabled Newer and Older buttons look disabled.
- Activity log details, agent chat titles and trash previews no longer end
  in a broken character when the cut falls inside a non-ASCII one.

## [0.20.0] - 2026-11-30

### Changed

- Calendar: the Month and Week views fill the window, and the Day view
  uses its full width.
- Calendar: clicking a day's number opens it in the Day view, the first
  day of a month shows the month's name, and today's Day view opens
  scrolled to the current hour, without a second date heading.
- Calendar: the view and date are in the URL (`?view=week&date=2026-12-07`),
  so a reload keeps them, a link can point to them, and Back and Forward
  step through them.
- Editor: in the green theme, code, active toolbar buttons, Markdown
  syntax and the image dialog use the theme colors, and code uses the
  theme font.

### Fixed

- Editor: the Description field has the same background and focus border
  as the other property fields.
- Editor: task checkboxes follow the theme colors in the green and dark
  themes, and unchecked ones are no longer filled in.
- Calendar: the Month view shows events on the dimmed days of the previous
  and next months.
- Calendar: moving quickly between periods no longer leaves the page
  showing an earlier request's events or error.
- Calendar: opening a day by its number keeps keyboard focus on the date
  in the toolbar.
- Dropdowns and the calendar's date popup no longer leave click listeners
  behind each time they are recreated.
- Date pickers and the calendar: opening a dropdown closes any other open
  one and the "Until" popup it isn't part of, and its list opens scrolled
  to the selected value.
- Editor: the buttons below the editor have the same size and alignment.

## [0.19.0] - 2026-11-29

### Changed

- "Allow creating and editing skills" (Account page, Remote MCP section)
  now applies to the local `wiki-mcp` as well as to remote MCP, each when
  its own write access is on; a running `wiki-mcp` follows the switch
  without a restart. `POST /mcp/agent` never writes skills.

## [0.18.0] - 2026-11-29

### Added

- MCP: `list_attachments` lists the attached files of one document or of
  every document under a folder, and `get_attachment` reads one: text as
  ranged UTF-8 slices, PNG/JPEG/GIF/WebP images up to 5 MiB as image
  content, other files as metadata (stdio and remote). `get_document`
  lists a document's attachments.
- stdio MCP: `get_attachment` with `dest_path` copies a file of any size
  to a new local file without passing it through the model (needs
  `[mcp].write_access`).
- MCP: `move_document` moves or renames a document with its attachments
  and rewrites inbound links, like the web UI's move (stdio and remote,
  write access required). It refuses to move a skill document or a
  document a skill links to unless remote skill writes are on.
- Account page → Remote MCP: "Allow creating and editing skills" (off by
  default, needs remote write access) lets the remote write tools create,
  edit, attach to and move skill documents. stdio and the remote agent
  endpoint still never write skills.
- MCP: `create_document` and `update_document` take a `description`
  (stdio and remote), which a skill needs to be served.
- Remote MCP: `get_attachment_begin` returns a single-use download id for
  `GET /mcp/downloads/{id}`, which serves the file without the Bearer
  token for 15 minutes.

### Fixed

- Moving a document corrupted attachment links: a new path containing the
  old one (`notes/foo` → `archive/notes/foo`) produced
  `assets/archive/archive/notes/foo.assets/…`, and links to another
  document's attachments with a similar path (`subnotes/foo.assets/…`)
  were rewritten too. Link destinations are now matched by path prefix in
  a single pass.
- A document or folder move now also rewrites markdown links to the moved
  documents (`d/…`, `/d/…`, vault-relative `….md`), reference definitions
  and, for a folder, `folder:` lines in query blocks; percent-encoded links
  stay encoded.
- `[[wiki-links]]` and links inside fenced code blocks and inline code are
  no longer rewritten by a move, rendered as links or counted as
  backlinks, and served skills keep links inside code as written.
- Creating a skill, changing a document's type to `skill`, or moving a
  skill to a file name another skill already uses, or one that gives no
  valid skill name, silently stopped serving the skill(s); these are now
  refused with the reason (web UI, API and MCP). A move that changes a
  skill's name reports it (`move_document` result, web UI notice).

## [0.17.1] - 2026-11-29

### Fixed

- `tools/wiki-install.sh` created the admin account from the directory it
  was started in, so `wiki-server --create-admin` could not find
  `config.toml` and failed; it now runs in the install root.
- The backup timer could not write its archive: `wiki-backup.service` runs
  with `ProtectSystem=strict`, which makes `BACKUP_DIR` read-only.
  `tools/wiki-ops.sh systemd install --with-backup-timer` now creates
  `BACKUP_DIR` and writes a `ReadWritePaths=` drop-in for it (plus
  `ProtectHome=read-only` for a vault under `/home`).
- `wiki-server` and `wiki-mcp` aborted with an uncaught exception when
  they could not open their config, database or vault at startup (for
  example `Permission denied` on the vault directory); they now print the
  error and exit with status 1.

## [0.17.0] - 2026-11-29

### Added

- Tasks: a document with `type: task` can be marked done through a new
  `done` front-matter field. A one-off task is open, overdue or done; a
  recurring task is closed one occurrence at a time (`done` is the date it
  is closed through), so missed occurrences stay visible.
- Done button on a task's page, a "Done on" field in the editor, status
  styling on calendar chips and an Overdue list above the calendar.
- `tasks: open|overdue|done|all` query blocks, with new `due` and `status`
  columns.
- MCP: `complete_task` tool and a `done` argument on
  `create_document`/`update_document` (stdio and remote);
  `get_calendar_events` rows carry `kind` and `status`; `get_document`
  shows a document's due date, recurrence, completion and task status.
  The remote agent endpoint can create dated and recurring tasks and
  complete them.
- `POST /api/documents/{path}/complete`; `GET /api/calendar` events carry
  `kind` and `status`; `GET /api/documents/{path}` includes a computed
  `task` object for tasks.
- `docs/tasks.md`: a guide to working with tasks in the web UI, query
  blocks and over MCP.

### Changed

- The editor's document properties (path, title, type, tags, visibility,
  schedule, description, attached files) moved from above the editor to a
  side panel next to it; on a narrow screen the panel sits above the
  editor.

### Fixed

- The MCP `create_document`/`update_document` tool descriptions now say
  that `due` also accepts a time (`YYYY-MM-DDTHH:MM`), not only a date.

## [0.16.1] - 2026-11-28

### Fixed

- Saving a document from the editor no longer corrupts `[[wiki-links]]`
  whose target path contains a space or parentheses (for example
  `[[my notes/foo bar]]` or `[[notes/foo (old)]]`). Such links were
  written back as plain markdown links with an editor-internal `wiki:`
  URL, which dropped them from links, backlinks and the graph.

## [0.16.0] - 2026-11-25

### Added

- MCP protocol revision 2026-07-28 (stateless, per-request `_meta`) on
  both `wiki-mcp` (stdio) and remote `POST /mcp`, next to the existing
  2025-03-26 `initialize` flow: `server/discover`, `tools/list` and
  `tools/call`, with the revision's version, metadata and HTTP header
  checks. Clients that use `initialize` see no change.
- MCP skills: documents with `type: skill` and a `description` are
  served as Agent Skills through the MCP skills extension
  (`skills/list`, `skills/get`, `resources/list`, `resources/read`) on the
  2026-07-28 path of both transports, with their attachments as skill
  files. The skill name comes from the file name. The documents API reads
  and returns the new `description` front-matter field, and `.md` import
  carries it.
- Editor: a Description field for every document and, for `type: skill`,
  a line saying whether MCP clients get the document as a skill, or why
  not (`GET /api/admin/skills`).
- Documents with `type: skill` are read-only to MCP and the remote
  agent: no tool can create one, edit one, change a document's type to
  `skill`, or attach a file to one, even with write access on. Each
  refusal is audit-logged. They are edited in the web UI only.

### Fixed

- Attaching a file through MCP (`attach_file`, `attach_file_begin` +
  upload) no longer clears the document's `due` date and `recur` rule.
- Remote MCP answers a request whose `params` or `arguments` is not an
  object, whose `method` is not a string, or whose tool parameter has the
  wrong type (for example `limit: {}`), with a JSON-RPC error or an
  `isError` tool result instead of an empty `500`. A rejected write of
  this kind is audit-logged like any other failed write, on both
  transports.
- MCP `search_documents` and `list_documents` cap `limit` at 200 and
  treat a negative `limit` or `offset` as the default; a negative limit
  used to return every match.
- stdio `create_document` / `update_document` skip non-string tags, as
  the remote transport does, instead of failing the call.
- The remote agent endpoint (`POST /mcp/agent`) hands a tool call with a
  wrong-type argument back to the model as a tool error instead of ending
  the whole turn with an error.

## [0.15.2] - 2026-11-23

### Fixed

- MCP `initialize` reports `serverInfo.version` as the bare version
  (`X.Y.Z`) instead of `personal-wiki X.Y.Z`, both over stdio and
  remote HTTP; the name stays in `serverInfo.name`.

## [0.15.1] - 2026-11-23

### Fixed

- Rebuilding a damaged index database at startup keeps the remote MCP
  tokens (labels, agent access, last-used time). They were dropped, so
  every remote client needed a new token, although the startup log
  reported remote MCP as restored. The MCP audit log also keeps which
  token made each recorded call.

## [0.15.0] - 2026-11-21

### Added

- `[embeddings] threads` and `query_threads` set the CPU threads for
  embedding documents and search queries with `provider = "local"`
  (default `0`, llama.cpp's own default of 4 each). On a 4-core board
  shared with another busy service, `threads = 2` and `query_threads = 2`
  brought semantic search under load from about 8 seconds to about 2.

### Fixed

- `wiki-server` stops within one embedding chunk instead of waiting for
  every pending embedding. Queued embedding jobs were drained on SIGTERM,
  so on a slow CPU systemd's stop timeout killed the process mid-pass.
- Embedding progress is saved per chunk, so a pass interrupted by a
  restart resumes instead of re-embedding the whole document.
- Search no longer waits for a document embedding to finish. With
  `provider = "local"`, search queries now use their own llama context
  instead of sharing the document context's lock, which on a slow CPU
  delayed every semantic search by up to one chunk (around 30 seconds).
- Release notes state that the prebuilt binaries include both embeddings
  providers. They said embeddings support was compiled out and that the
  installers refuse a non-`"none"` provider, neither of which has been
  true since 0.8.0.

## [0.12.0] - 2026-11-21

### Added

- ` ```latex ` and ` ```math ` fenced blocks render as display formulas
  with KaTeX, vendored under `static/js/katex/` and loaded only on
  documents that contain one.

### Fixed

- Attachment filenames keep non-ASCII letters (Cyrillic and other
  scripts) instead of turning every UTF-8 byte into `_`. Malformed UTF-8,
  Unicode spaces and invisible or bidirectional-control characters still
  become `_`, one per character. A forced download sends the name as an
  RFC 5987 `filename*=UTF-8''...` parameter with an ASCII fallback.

- `docker buildx build --platform ...` (and `docker compose build` with
  `docker-compose.arm.yml`) builds the binaries for the requested platform
  with both `Dockerfile` and `Dockerfile.release`. Previously the
  `TARGETARCH=amd64` default in the Dockerfiles overrode the value BuildKit
  derives from `--platform`, so an ARM image got amd64 binaries unless
  `TARGETARCH`/`TARGETVARIANT` were also passed as build args.
- `tools/wiki-ops.sh deploy` for the container variants checks that the
  loaded image runs on the target before `docker compose up` replaces the
  running container, and stops with the image's platform in the error
  instead of leaving a container that fails with `exec format error`.

### Changed

- `Dockerfile.release` downloads and unpacks the release tarball on the
  build host's own platform, so a cross-platform build no longer runs that
  stage under QEMU emulation.

## [0.11.1] - 2026-11-18

### Fixed

- `tools/wiki-ops.sh deploy` for the container variants uploads the Docker
  image into the same private `mktemp -d` directory as the other staged
  files instead of directly under `/tmp`, so the file that `sudo docker
  load` reads is not in a world-writable directory.

## [0.11.0] - 2026-11-15

### Changed

- `GET /api/documents/{path}` accepts `?content=html` (only `renderedHtml`)
  or `?content=markdown` (only `body`, without rendering the markdown);
  without the parameter the response is unchanged. The view page asks for
  HTML only and the editor and history pages for markdown only, so each
  page load transfers and renders only what it shows.

### Fixed

- In a document's local graph, each label is placed above or below its
  node on the side away from that node's own edges, so edges no longer run
  through labels when the graph reaches neighbours of neighbours or when
  the current document sits above the rest of the graph.

## [0.10.2] - 2026-11-15

### Fixed

- A native build configured without `-DCMAKE_BUILD_TYPE` now links the
  release builds of its vcpkg dependencies. Previously it reported itself as
  Release but linked the unoptimized debug builds of OpenSSL, jsoncpp,
  sqlite3, argon2, brotli and libuuid, which made document API responses
  several times slower. Release artifacts and `tools/wiki-ops.sh` builds
  always pass the build type explicitly and were not affected.
- `wiki-server` no longer fails to start, and no longer exits while
  running, when two vault files share a front-matter `id`. A copied
  document gets a new `id` written into its own front matter (only that
  line changes; the original keeps its `id`). A document renamed outside
  the app while the server was stopped keeps its `id` and its version
  history.
- Renaming a document no longer fails partway when a document that links
  to it has no `id` or carries another document's `id`; that linker gets
  a new `id` of its own.
- A vault change the index cannot record (for example while another
  process holds the index database locked) is logged instead of stopping
  `wiki-server`; the file is picked up on its next change, a restart or a
  reindex.
- The startup reindex no longer stops `wiki-server` when it fails (for
  example on a locked index database); the error is logged and the existing
  index is served. `wiki-server --reindex` reports such a failure and exits
  with status 1 instead of aborting.
- Renaming a document or moving a folder no longer rewrites the front
  matter of the documents that link to it: only their body changes, so
  hand-written keys and comments in those files are kept. Saving a document
  from the editor keeps front-matter keys the app does not manage (YAML
  comments in the block are still not kept).

## [0.10.1] - 2026-11-11

### Security

- Markdown links only keep their target for `http`, `https`, `mailto` and
  `tel` URLs and for relative links. A link with any other scheme
  (`javascript:`, `data:`, ...) renders as plain text, so a document body can
  no longer run script in the reader's session when a link is clicked.
- Paths with a dot-prefixed file or folder name are rejected by every
  document, folder and attachment operation (web API, remote and stdio MCP,
  agent tools). A soft-deleted public document is no longer readable under
  `.trash/`, and an MCP token can no longer read the index database or
  other internal files that live inside the vault directory.
- A file inside a document's `.assets/` folder is never treated as a
  document. A markdown attachment with its own `visibility: public` front
  matter no longer shows up in search or under `/api/documents/` while its
  owning document is private.
- Remote MCP (`POST /mcp`, `POST /mcp/agent`) checks the IP allowlist before
  the bearer token. A caller outside the allowlist gets `403` whether or not
  its token is valid, and the token's "last used" time is not updated.
- The CSRF token is accepted only in the `X-CSRF-Token` header, no longer
  as a `csrf_token` request parameter.
- New passwords (`wiki-server --create-admin`, the Account page) must be at
  least 12 characters. An existing shorter password keeps working until it
  is changed. Passwords over 1024 bytes are rejected without being hashed.
- The login and remote-MCP rate limiters bucket an IPv6 client by its /64
  instead of the full address, so rotating addresses inside one prefix no
  longer yields unlimited attempts, and they drop expired entries once they
  track 10,000 keys instead of growing without bound.
- The index database file (and its `-wal`/`-shm` companions) is created with
  mode `0600` and an existing one is tightened to it at startup, so other
  local users can no longer read the admin password hash.

### Changed

- A single request body, and therefore an attachment uploaded through the
  web UI or remote MCP, is limited to 100 MiB (was 2 GiB). The limit applies
  before authentication, so it also bounds what an anonymous caller can make
  the server receive and spool to disk. The documented nginx configuration
  now sets `client_max_body_size 100m` to match; an existing proxy config
  with `client_max_body_size 0` keeps working. Local `wiki-mcp`
  `attach_file` with `source_path` is not affected.
- Attachment uploads (web UI and `/mcp/uploads/{id}`) no longer copy the
  request body before writing it: peak server memory for an 80 MiB upload
  drops from about 160 MiB to about 80 MiB above baseline.

## [0.10.0] - 2026-11-06

### Added

- Query blocks accept `header: false` to hide the table's header row and
  `columns: title, updated` to choose which columns are shown and in what
  order.

### Security

- The login rate limiter is keyed by the real client IP instead of the TCP
  peer. Behind a reverse proxy every visitor used to share the proxy's
  loopback bucket, so one attacker's failed attempts locked the admin out.
- Session and CSRF cookies are marked `Secure` behind a TLS-terminating
  proxy that sends `X-Forwarded-Proto: https`; before, only standalone TLS
  mode set the flag. The header is ignored in standalone TLS mode.
- Login verifies the password hash even for an unknown username, so response
  time no longer reveals whether the username exists.

## [0.9.5] - 2026-11-06

### Fixed

- Graph layout starts from an ellipse matching the box instead of a
  circle, so a document with a single link is laid out vertically in the
  narrow local-graph panel and its two labels no longer overlap.
- Nodes and labels at the edge of the graph are no longer clipped by the
  canvas: the layout is fitted and centred by the nodes' real bounding
  box instead of the simulation box, which has no walls.
- Overlapping graph labels no longer pile up: a label that would overlap
  one already drawn is hidden (hubs, the centre node and the hovered node
  win) and reappears on hover.
- In the local graph, labels of nodes above the centre are drawn above
  the node instead of below it, where the node's own edge ran through the
  text.

## [0.9.4] - 2026-11-06

### Fixed

- On the Account page's Remote MCP tab, a token row with a long label no
  longer pushes its Agent access / Regenerate / Delete controls onto a
  separate line; the label wraps inside its own block instead.

## [0.9.3] - 2026-11-06

### Fixed

- `DocumentService::update()` now records a `document_snapshots` row only
  when the document's body text actually changed, not on every save — a
  front-matter-only edit (e.g. toggling visibility) no longer leaves a
  snapshot that the history diff view has nothing to show a difference
  for.
- The document-history diff view no longer renders every unchanged line
  as a wall of dimmed text when the body hasn't changed; it now reports
  "No differences." instead.
- The `green` theme's document-history diff view no longer sits on a
  solid dark-green panel background.

## [0.9.2] - 2026-11-05

### Fixed

- Horizontal rules in rendered documents use the theme's dim green in the
  `green` theme instead of the browser's default light gray, matching the
  editor.

## [0.9.1] - 2026-11-05

### Fixed

- Search excerpts stored for documents are now cut on a character boundary.
  The 240-byte excerpt limit could land inside a multi-byte UTF-8 character
  (every Cyrillic letter is two bytes), leaving an invalid sequence in the
  index; serializing a search result carrying it failed, so `POST
  /mcp/agent` answered `502 agent request failed` whenever the model
  searched and a hit had such an excerpt. Existing excerpts are rebuilt by
  the full rescan that runs at every startup.

## [0.9.0] - 2026-11-05

### Added

- Remote MCP (`POST /mcp`) now supports multiple independently labeled bearer
  tokens instead of one singleton token shared by every client. Each token can
  be created, regenerated, or deleted on its own from the Account page's
  Remote MCP section without affecting any other token; `enabled`,
  write-access, and the IP allowlist remain global settings shared by all
  tokens. `GET /api/admin/mcp-audit-log` now records which token's label made
  each remote write. Upgrading carries the previous singleton token forward
  as a migrated row so already-configured clients keep working without
  reconfiguration.
- New remote agent endpoint, `POST /mcp/agent`: hands a short conversation to
  the wiki's own configured `[llm]`, which can search/browse/read documents
  and the calendar, then decides on its own when to call `create_document`.
  Deliberately excludes `update_document`/`attach_file` — letting a model
  rewrite existing content from free text is a bigger mistake-blast-radius
  than creating something new. Gated per-token by a new "Agent access"
  opt-in (default off, independent of a token's existing write access) on
  top of everything `POST /mcp` already requires. Every tool call, reads
  included, is recorded in `mcp_audit_log` with tool name prefixed
  `remote-agent:`.
- Account page: the token list renders as structured per-token rows
  (label, prefix, timestamps, controls) instead of one unstructured line;
  the reveal box for a newly created or regenerated token now has a Copy
  button matching the other connect-examples fields.

## [0.8.2] - 2026-11-04

### Fixed

- 0.8.1's `CMAKE_BUILD_TYPE=Release` default didn't actually produce a
  debug-info-free cross-compiled binary: `zig cc`/`zig c++` emit DWARF
  debug info by default even with no `-g` flag at all (confirmed live —
  a trivial `int main(){}` compiled with zero flags already had
  `.debug_info`; unlike gcc/clang, omitting `-g` is not "no debug info"
  for zig). Every `cross/*/{cc,c++}` wrapper now passes `-g0`
  unconditionally. Verified against a genuinely clean rebuild (shared
  vcpkg install root wiped, `VCPKG_BINARY_SOURCES=clear`, so nothing
  was silently restored from a pre-fix binary cache) for all four
  release triplets: `wiki-server` dropped from ~143MB to ~25-28MB
  unstripped, all `unit_tests` still pass under
  `qemu-arm-static`/`qemu-aarch64-static` with each target's real CPU
  model. A small remainder (~12MB on `x64-musl`) comes from zig's own
  bundled musl runtime (confirmed with a minimal reproduction — a
  statically-linked, already-`-g0`-compiled "hello world" still carries
  it), unrelated to this project's own code or dependencies, and
  already handled by the existing target-side `strip --strip-all` step.

Bump to 0.8.2.

## [0.8.1] - 2026-11-04

### Fixed

- `std::to_string(mtime.time_since_epoch().count())` in
  `LocalEmbeddingProvider.cpp` was an ambiguous overload call under
  zig's libc++ on 64-bit targets (`long`/`long long` both 8 bytes,
  equally viable matches) — a real cross-compile failure found on
  `aarch64-musl`/`x64-musl` once 0.8.0 made local embeddings compile by
  default there. Both arguments now cast to an explicit width before
  `std::to_string`.
- `WIKI_ENABLE_LOCAL_EMBEDDINGS`'s `-mcpu=generic+v7a+fp16` cross-compile
  override (needed for Cortex-A7's NEON) was gated only on
  `CMAKE_SYSTEM_PROCESSOR STREQUAL "arm"`, which `armv6-musl`'s ARM1176
  target also reports despite having no NEON unit at all — applying
  ARMv7+NEON codegen there crash-looped the service with an illegal
  instruction (`qemu-arm-static --cpu arm1176`, confirmed live) rather
  than just running slower, once 0.8.0 made this the default for that
  triplet too. `cross/arm-musl/toolchain.cmake` and
  `cross/armv6-musl/toolchain.cmake` now each set a
  `WIKI_CROSS_ARM_HAS_NEON` flag the override reads instead; without it,
  ggml's own compile-time feature probing correctly falls back to a
  scalar implementation. All four release triplets plus the native build
  verified clean after this fix (`qemu-arm-static`/`qemu-aarch64-static`
  for the ARM targets).

### Changed

- The default `CMAKE_BUILD_TYPE` (when none is passed) is now `Release`,
  not `RelWithDebInfo` — a statically-linked `wiki-server` carried
  roughly 100MB of DWARF debug info under the old default. Pass
  `-DCMAKE_BUILD_TYPE=RelWithDebInfo` explicitly for a build that keeps
  symbols for `addr2line`/`gdb`.

## [0.8.0] - 2026-11-04

### Changed

- `WIKI_ENABLE_LOCAL_EMBEDDINGS`/`WIKI_ENABLE_CLOUD_EMBEDDINGS` now
  default to `ON` (`CMakeLists.txt`), not opt-in — every build this
  project ships, including the GitHub Release binaries
  `.github/workflows/release.yml` publishes, now supports whatever
  `[embeddings]`/`[llm]` provider a `config.toml` sets. This removes the
  crash-loop risk a release binary previously had when swapped onto a
  target that already used either (`release_embeddings_guard`, now
  removed from `tools/wiki-ops.sh`/`tools/wiki-install.sh` along with the
  refusal it enforced — there's nothing left to guard against). Pass
  `tools/wiki-ops.sh build ... --no-local-embeddings
  --no-cloud-embeddings` (or `-DWIKI_ENABLE_LOCAL_EMBEDDINGS=OFF`/
  `-DWIKI_ENABLE_CLOUD_EMBEDDINGS=OFF` directly) for a deliberately
  lighter build without either — flags that didn't exist before this
  change, since there was previously no way to opt back OUT once the
  default flipped.

## [0.7.5] - 2026-11-04

### Fixed

- The "YT" toolbar button's real root cause, found via `getComputedStyle`
  in a real browser (0.7.3/0.7.4 guessed wrong): it sat 7px lower than
  its neighbors because both its own button-level `margin: 7px 5px`
  (from `.toastui-editor-defaultUI-toolbar button`, which every custom
  `el`-based toolbar item still gets) AND its wrapping
  `.toastui-editor-toolbar-item-wrapper` div's own `margin: 7px 5px`
  applied — Toast UI's own built-in buttons don't double up on this.
  Canceled the button's own `margin-top` directly, not the shared
  wrapper rule, so no other toolbar item is affected. It also lacked the
  `toastui-editor-toolbar-icons` class every built-in icon button has,
  which is what recolors the resting-state border for the dark/green
  themes — without it the button kept the vendored default's pale
  `#f7f9fc` border, visible against those themes' dark panels.

## [0.7.4] - 2026-11-04

### Fixed

- The "YT" toolbar button's text still sat visibly lower than its
  neighbors' icons after 0.7.3's box-size fix. The fixed 32x32 box every
  toolbar button gets (`.toastui-editor-defaultUI-toolbar button`) sets
  no `line-height` on the button itself — only on the wrapper `div`
  around it — which every other button never needed since its icon is a
  `background-image`, indifferent to line-height. This button's "YT" is
  real text, so its own vertical position depends on line-height and the
  loaded font's metrics. Set `line-height: 32px` directly on it.

## [0.7.3] - 2026-11-04

### Fixed

- The "YT" toolbar button sat visibly lower than its neighbors.
  `toastui-editor.css`'s own `.toastui-editor-defaultUI-toolbar button`
  rule (a bare element selector) gives every toolbar button a fixed
  32x32 box, which is what keeps them aligned in the row — the button
  added in 0.7.0 set its own inline `width: auto` / padding, overriding
  that box for just this one button. Removed the override; it now
  inherits the same fixed box as every other toolbar button.

## [0.7.2] - 2026-11-04

### Fixed

- The sidebar's theme-selection menu rendered behind the edit page's own
  form fields. `.theme-menu` was a plain `position: absolute` child of
  the (non-positioned) sidebar — a non-positioned ancestor can't win a
  page-level stacking fight against ANY positioned element elsewhere on
  the page with an explicit `z-index`, regardless of what `z-index` the
  menu itself sets. `.field-row` on the edit page (`position: relative;
  z-index: 1`, added for an unrelated reason — beating Toast UI Editor's
  own internal layers) was exactly such an element. Fixed the same way
  as the Type/Tags typeahead dropdown: `theme.js` now moves `#theme-menu`
  to `document.body` as a "portal" and positions it with `position:
  fixed` from the toggle button's own `getBoundingClientRect()`.

## [0.7.1] - 2026-11-04

### Fixed

- The new "YT" toolbar button (added in 0.7.0) did nothing when clicked.
  Toast UI Editor's custom toolbar items are wired up via a real DOM
  element on the item's `el` property, with the click listener attached
  to that element directly — not a declarative `onClick` field the
  library reads itself, which is what the first version passed and which
  the library silently ignored.

## [0.7.0] - 2026-11-04

### Added

- The WYSIWYG editor toolbar has a "YT" button next to Image/Link for
  inserting a YouTube video: prompts for a URL, then inserts it the same
  way an attachment's Image button does (`editor.exec("addImage", ...)`
  with `altText: "youtube"`, the sentinel `util/YouTubeEmbed.h` already
  looks for on save). The existing `customHTMLRenderer.image` preview
  hook (added for hand-typed `![youtube](url)`) shows the real thumbnail
  immediately instead of a broken-image icon.

## [0.6.0] - 2026-11-04

### Changed

- Site themes (classic/dark/green) are no longer hand-maintained in three
  separate places (`shell.html` twice, `theme.js` once). `PageRoutes.cpp`'s
  `discoverThemes()` now scans `static/css/themes/*.css` once at startup
  and generates the theme list, the sidebar's theme-menu buttons, and the
  pre-stylesheet-load anti-FOUC placeholder colors from whatever files
  are actually present. Each theme file declares its own placeholder
  colors via a `fouc-bg`/`fouc-fg` metadata comment near its top (those
  can't be read from the theme's real `--bg`/`--fg` custom properties,
  since the stylesheet hasn't loaded yet at the point they're needed).
  Adding a fourth theme now only needs a new CSS file plus that one
  comment — no JS or HTML to touch.

## [0.5.1] - 2026-11-04

### Fixed

- The Tags/Type dropdowns on the search page could both be open at once,
  with one visually covering the other — opening one now closes any
  other open dropdown of the same kind.
- Account page audit-log pagers (Remote MCP, Draft agent, Chat) jumped
  position page to page because entries wrapped to different line
  counts; entries are now truncated to one line (full text still
  reachable via a hover tooltip). The Trash pager had the same jump for
  a different reason (a short last page having fewer rows than a full
  one) — fixed separately with invisible filler rows, since the path
  column there must stay fully visible (unlike the audit log, truncating
  it would hide the detail the list exists to show).
- Every floating popup that used the same background color as ordinary
  buttons/inputs (account dialogs, the calendar date pickers, the
  month/year dropdown, the trash hover preview, the theme menu) now uses
  a dedicated, theme-defined `--popup-bg` instead, consolidating three
  different ad-hoc copies of the same fix that had drifted across the
  CSS. In the green theme specifically this replaces a green tint that
  read as an unwanted wash on a floating panel-sized surface; the other
  two themes keep their existing color, unchanged.
- The pressed Month/Week/Day calendar view button lost its text on
  hover — its own rule set a background but not a text color, so the
  page-wide hover-invert rule's color won by default and landed on
  near-black against that button's own dark background.

### Added

- The Draft panel has a "Use caret/selection position" checkbox
  (persisted per browser). Unchecked, the editor's caret and any text
  selection are no longer sent as insert-point context, so the agent
  always produces a full rewrite instead of an unexpected caret insert
  or selection replace at a stale cursor position.
- "Attach file" and "Upload" on the edit page now have tooltips
  explaining what each does, since the two were easy to mix up.

## [0.4.1] - 2026-11-04

### Fixed

- The editor's Upload button no longer reads front matter with its own
  hand-written parser. The file is decoded by the new
  `POST /api/documents/parse-import` using the same yaml-cpp reader as the
  vault, so the two can no longer disagree. Values the old reader got wrong
  now import correctly: escapes in double-quoted values (`\n`, `\t`,
  `\x01`), single-quoted values with a doubled apostrophe, tags containing
  a comma, CRLF line endings (the whole block was imported as body text),
  `...` as the block terminator, and block-style tag lists (which cleared
  the Tags field).

## [0.4.0] - 2026-11-04

### Added

- The Account page is split into tabs (Password, Backup & Trash, Remote MCP,
  Agents, Embeddings). The active tab is kept in the URL hash
  (`/account#mcp`), so it survives the full page reload every navigation
  does and can be linked to directly.
- The Remote MCP tab has a "Connect a client" block: the endpoint URL
  derived from the page's own origin and base path, plus copyable examples
  for `claude mcp add`, an `mcpServers` JSON config, and a `curl`
  `tools/list` call. Examples use a `<TOKEN>` placeholder; the token itself
  is never rendered there.

### Changed

- Folder names no longer carry a trailing `/`, and tags no longer carry a
  leading `#`, in the sidebar tree, the folder page (list and heading) and
  search results. A tag group's expand arrow already marks it as a group.
  The `/` inside a multi-level tag such as `lang/python` is the hierarchy
  separator and is unchanged where the full tag is shown.

## [0.3.4] - 2026-10-21

### Added

- `Dockerfile.release` + `docker-compose.release.yml` + `tools/wiki-ops.sh`'s
  new `container-release` variant (`build`/`verify`/`deploy`) (no binary
  change, so no version bump — this only fetches and repackages existing
  release tarballs, never compiles anything): builds the runtime image
  straight from a GitHub Release's static-musl tarball instead of
  compiling from source, verifying it against the release's own
  `SHA256SUMS` before unpacking it. Defaults to the latest release;
  `--release-tag=vX.Y.Z` (or a direct `--build-arg WIKI_VERSION=vX.Y.Z`
  without the script) pins an exact tag. See `docs/docker.md` and
  `docs/wiki-ops.md`.

### Fixed

- Toast UI Editor's `dark` UI mode (used by both `dark.css` and
  `green.css`) carried its own hardcoded palette and font, unrelated to
  the active site theme's CSS variables — most visible on `green.css`,
  where the editor rendered as a plain gray UI instead of the page's
  own green-on-black look. `edit.css` now re-points the editor's
  toolbar, popups, mode-switch tabs, WYSIWYG canvas, and the
  markdown-mode code-block background at the theme's own
  `--bg`/`--panel-bg-2`/`--border`/`--link`/`--fg` variables and font
  stack. `classic.css` is unaffected — its editor runs in Toast UI's
  own light mode and was not touched.
- Every toolbar button in Toast UI Editor lost its icon on hover, in
  all three themes. Each theme's generic `button:hover` rule set
  `background` as a shorthand, which resets `background-image` to
  `none` along with the hover color — and Toast UI's toolbar icons are
  drawn as a `background-image` sprite, so the shorthand wiped them on
  every hover regardless of theme. `classic.css`, `dark.css`, and
  `green.css` now set `background-color` instead, which recolors the
  same way without touching `background-image`.
- `tools/wiki-install.sh` (no binary change, so no version bump — this
  only touches the shell script, fetched from `main` directly, not
  from a tagged release asset):
  - `systemctl enable --now` only starts a unit that isn't already
    running — on an update (a box that already has `wiki.service`
    active, the common case) that's a no-op for the "now" part, so the
    live process kept running the OLD binary indefinitely while the
    new one sat unused on disk, with `systemctl status`/healthz/a
    standalone `--version` run all looking fine. Confirmed live on a
    real deployment. Now restarts explicitly when already active,
    mirroring `cmd_systemd_install`'s own (already-correct) logic in
    `tools/wiki-ops.sh`.
  - Release binaries are the plain `WIKI_ENABLE_LOCAL_EMBEDDINGS=OFF`/
    `WIKI_ENABLE_CLOUD_EMBEDDINGS=OFF` build (`release.yml` never
    passes either flag). Swapping onto a box whose `config.toml`
    already had `embeddings.provider`/`llm.provider` set to anything
    but `"none"` made `wiki-server` exit immediately on startup, and
    `Restart=on-failure` just kept retrying it — a silent crash-loop,
    confirmed live, that took the service down until the pre-swap
    backup was restored by hand. Now refuses up front if it detects
    this, before touching anything.
- `wiki-ops.sh deploy --variant=release` had the exact same
  embeddings-provider gap as `wiki-install.sh` above — it's the same
  release binary, just reached through the SSH path instead of running
  directly on the target. Added the same `release_embeddings_guard`
  check, confirmed against the same real deployment.
- Both embeddings-provider guards only matched a double-quoted TOML
  value (`provider = "local"`) — a single-quoted one
  (`provider = 'local'`, equally valid TOML) silently passed the check.
  Both now match either quote style.

## [0.3.3] - 2026-10-15

### Fixed

- `cross/armv6-musl/{cc,c++}` passed `-mcpu=arm1176jzf-s` (hyphen) to
  zig. zig's `-mcpu` syntax treats a trailing `-name` as "disable
  feature `name`" (the same `+`/`-` syntax `cross/arm-musl/`'s own
  `-mcpu=generic+v7a` uses to add one), so this parsed as "cpu=
  arm1176jzf, disable feature s" and failed immediately with `unknown
  CPU: 'arm1176jzf'` — confirmed live, this broke every CI build of
  this triplet (`.github/workflows/release.yml`'s `v0.3.1`/`v0.3.2`
  runs). The correct spelling is `arm1176jzf_s` (underscore), confirmed
  against zig's own `-mcpu` CPU list and a full local build.

## [0.3.2] - 2026-10-15

### Fixed

- `wiki-ops.sh verify`'s CLI had no way to skip the `--create-admin`
  smoke test (`cmd_verify_cross`/`cmd_verify_container_native` support a
  `skip_admin_smoke` parameter, but only `cmd_update` ever passed `1` to
  it — the standalone `verify` subcommand hardcoded `0` always). That
  smoke test needs a real interactive TTY (password entry, echo
  disabled), which a CI runner's `run:` step never has, so every
  `.github/workflows/release.yml` build job failed on `username must
  not be empty` despite `unit_tests` already passing clean — confirmed
  live on the `v0.3.1` tag's run. Added `--skip-admin-smoke` as a real
  `verify` flag, wired through to `cross`/`cross-container`/
  `container-native`; `release.yml` now passes it.

## [0.3.1] - 2026-10-15

### Fixed

- Both `Dockerfile` and `cross/Dockerfile.builder` had a `COPY cmake
  ./cmake` line referencing a top-level `cmake/` directory that exists
  only as an empty, never-committed leftover on some dev machines —
  nothing in `CMakeLists.txt` actually references it. On an actual
  fresh checkout (any CI runner, any new clone) that directory doesn't
  exist at all, so every containerized build variant
  (`container`/`container-arm`/`container-native`/`cross-container`)
  failed outright with `"/cmake": not found`, confirmed live by
  `.github/workflows/release.yml`'s first real run on a clean GitHub
  Actions checkout (every local test before that happened to have the
  stray directory present and masked it). Removed the dead `COPY` line
  from both Dockerfiles.

## [0.3.0] - 2026-10-15

### Added

- `.github/workflows/release.yml`: builds a fully static `wiki-server`/
  `wiki-mcp` for `arm-musl`, `armv6-musl`, `aarch64-musl`, and the new
  `x64-musl` target on every `vX.Y.Z` tag, and publishes one tarball per
  target plus a `SHA256SUMS` to that tag's GitHub Release.
- `cross/x64-musl/`: a fourth cross-compile triplet, generic static
  x86_64 via the same zig/musl toolchain shape as the existing ARM
  triplets — works through the existing `build cross`/`build
  cross-container` (no `cross/Dockerfile.builder` changes needed, it was
  already generic over the triplet).
- `tools/wiki-ops.sh package` — stages a build's output into the
  cmake-install-shaped tree `deploy` itself stages, as a local directory
  or `.tar.gz`; what `release.yml` uses to produce each release asset.
- `tools/wiki-ops.sh deploy --variant=release --release-tag=vX.Y.Z` —
  downloads and checksum-verifies a GitHub Release tarball and feeds it
  into the existing atomic-swap deploy path, no local build needed.
- `tools/wiki-install.sh` — standalone installer with no dependency on
  this repo's build tooling; downloads, verifies, and installs the
  matching release tarball directly on the target device.

### Fixed

- `cmd_systemd_install`/`cmd_backup_timer_install`'s install-root
  substitution (`sed 's|/opt/wiki|...|g'`) also matched the unrelated
  `/etc/opt/wiki/` FHS convention path inside
  `EnvironmentFile=-/etc/opt/wiki/wiki.env` and `wiki-backup.env`, since
  it contains that same substring. With any `--install-root` other than
  the default, this silently rewrote it to a path that doesn't exist —
  the service then started with none of its `[embeddings]`/`[llm]`
  secrets loaded, with no error at all (`EnvironmentFile=-` makes a
  missing file non-fatal). Both substitutions are now anchored to
  `=/opt/wiki` (right after the `=`), which matches only
  `ExecStart`/`WorkingDirectory`/`ReadWritePaths`/`ReadOnlyPaths`.

## [0.2.1] - 2026-10-12

### Fixed

- Static assets over Drogon's 200 KiB sendfile cutoff (the vendored
  circuitjs1/mermaid/Toast UI Editor bundles) were served fully
  uncompressed: `HttpResponseImpl::shouldBeCompressed()` refuses to
  gzip/brotli a sendfile-backed response, and no `.gz`/`.br` sidecar
  existed for `setGzipStatic`/`setBrStatic` to pick up. New
  `tools/compress-static.sh` generates `.gz` sidecars for qualifying
  files at install/staging time (hooked into `CMakeLists.txt`'s
  `install()`, `tools/wiki-ops.sh`'s cross/cross-container staging, and
  its static-only redeploy path) — nothing generated is committed to the
  repo.

## [0.2.0] - 2026-10-12

### Added

- `get_document` (both the stdio and remote-HTTP MCP transports) now
  includes a document's direct `[[wiki-link]]` neighbors — `Links`
  (outgoing) and `Backlinks` (incoming) — one hop only, so an agent can
  follow one with another `get_document` call instead of re-deriving the
  link graph itself from raw markdown text. New `GraphQueries::directLinks`.

## [0.1.0] - 2026-10-09

First tracked version. Everything before this point shipped without a
version number — see `git log` for that history; this file starts here
going forward.

### Added

- Version tracking itself: `CMakeLists.txt`'s `project(... VERSION ...)`
  as the single source, `wikicore::versionString()` reading it, and a
  `--version` flag on `wiki-server` and `wiki-mcp` that prints it and
  exits without touching config/db/vault.
