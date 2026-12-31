# MCP server

`wiki-mcp` is a separate binary that speaks stdio JSON-RPC 2.0, spawned
directly by an MCP client (Claude Desktop, Claude Code) running on the
*same* machine as the vault. Read tools are always available; write
tools need `[mcp].write_access` (default **off**).

The remote (HTTP) transport offers the same tools over the network (see
"Remote (HTTP) transport" below). Its settings are independent of the
stdio ones.

## Connecting a local client

stdio runs `wiki-mcp` as your own user, on the machine that holds the
vault, and needs write access to the vault's index database. That fits a
wiki you built and run under your account. For a systemd install under
`/opt/wiki` (owned by the `wiki` user), or a wiki on another machine such
as a Raspberry Pi, use the [remote transport](#remote-http-transport)
instead.

`wiki-mcp` reads `config.toml` from its working directory (falling back to
`config.example.toml`) and has no option for another path, so start it
through a shell that changes into the wiki directory first.

**Claude Code:**

```sh
claude mcp add personal-wiki -- sh -c 'cd /path/to/wiki && exec build/wiki-mcp'
```

**Claude Desktop:** add this to `claude_desktop_config.json` (macOS:
`~/Library/Application Support/Claude/`, Windows: `%APPDATA%\Claude\`)
and restart Claude Desktop:

```json
{
  "mcpServers": {
    "personal-wiki": {
      "command": "sh",
      "args": ["-c", "cd /path/to/wiki && exec build/wiki-mcp"]
    }
  }
}
```

**Docker:** `wiki-mcp` is inside the container. Use
`docker compose -f /path/to/wiki/docker-compose.yml exec -T wiki wiki-mcp`
as the command (see [`docker.md`](docker.md#wiki-mcp-from-a-container)).

**Important:** unlike `wiki-server`, `wiki-mcp` does **not** rescan the
vault on start; it uses the existing index. Make sure `wiki-server` has run at least once (it
rescans at startup), or run `wiki-server --reindex` manually, before the
first MCP client connection.

## Tools (read-only)

- **search_documents**(query, tags?, type?, limit?) — full-text search
  (FTS5, BM25 ranking), returning a snippet with matches highlighted as
  `**term**` (markdown bold, not HTML — an MCP client reads text, it
  doesn't render a page). `limit` defaults to 20 and is capped at 200.
- **get_document**(id_or_path) — the full document body plus metadata,
  including its direct `[[wiki-link]]` neighbors (`Links`: outgoing,
  `Backlinks`: other documents linking to this one — one hop only, so a
  client follows one with another `get_document` call rather than
  getting a pre-walked subgraph), and its `Attachments` (path, MIME type
  and size of each file). Accepts either a vault-relative path
  (`notes/foo.md`) or a document `id` (a UUID), resolved through the
  index either way. A document with a schedule also gets `Due`,
  `Repeats` and `Done` lines, and a task (`type: task`) a `Status` line
  such as `overdue since 2026-10-05 (2 missed)`.
- **list_tags**() — every tag with its document count, e.g.
  `[{"tag": "lang/cpp", "count": 3}, {"tag": "meta", "count": 12}, ...]`.
  `/` separates a tag from its subtags. Wherever a tool filters by tag,
  `lang` also matches `lang/cpp`, but not `language`. A parent's count
  includes its subtags, each document once, and a parent is listed even
  if no document carries it itself.
- **list_documents**(tag?, type?, folder?, limit?, offset?) — browsing
  without a search query, with pagination. `folder` is a path prefix
  (`"notes/"` matches both `notes/foo.md` and `notes/sub/bar.md`).
  `limit` defaults to 50 and is capped at 200; a zero or negative `limit`
  means the default, a negative `offset` means 0.
- **run_query**(query) — executes a ` ```query ` fenced block's body
  (the `key: value` DSL — `type`, `tag`, `folder`, `search`, `sort`,
  `order`, `limit`, `orphans`, `broken`, `todos`, `links`, `tasks`; see
  [`docs/query-blocks.md`](query-blocks.md) for the full grammar). Pass
  just the block body, not the surrounding ` ``` ` fences. Same engine as
  `GET /api/query` and the Draft/Chat `run_query_block` tool. A typo in a
  key is a tool error, never an empty result. `tasks: overdue` / `tasks: open` is how a client answers
  "what's overdue" — rows then also carry `due`, `status` and `missed`.
- **get_calendar_events**(start, end, folder?, tags?) — calendar events
  (documents with a `due` date) within an inclusive date range, using the
  same engine as `/calendar` and `GET /api/calendar` (see
  [`docs/calendar.md`](calendar.md)). Recurring series come back
  already expanded into concrete per-day occurrences — one row per
  occurrence, not one per document. Each row's `kind` is `task` or `event`, and a task
  occurrence's `status` is `open`, `overdue` or `done` (see
  [`docs/tasks.md`](tasks.md)).
- **list_attachments**(path?, folder?, limit?, offset?) — the attached
  files (`document`, `path`, `mimeType`, `size`) of one document
  (`path`), or of every document under a path prefix (`folder`; neither
  means the whole vault). The folder form pages over documents, not
  files: `limit` (default 50, at most 200) documents per call,
  `documents_scanned` in the reply, and `next_offset` when more may
  follow.
- **get_attachment**(path, offset?, length?, dest_path?) — one attached
  file, by the path `list_attachments` or `get_document` gives
  (`notes/foo.assets/paper.pdf`). What comes back depends on the type:
  - text (`text/*`, JSON, XML) — UTF-8 text, `length` bytes from
    `offset` (default 64 KiB, at most 1 MiB), trimmed to whole
    characters; a `Bytes: B-E of N` line gives the offset of the next
    part. A file that is not valid UTF-8 is treated as binary.
  - PNG, JPEG, GIF, WebP up to 5 MiB — MCP `image` content.
  - anything else (PDF, archives, office files, larger images) —
    metadata only, plus how to fetch the bytes.

  **dest_path** (stdio only) copies the whole file to an absolute path
  on the machine running `wiki-mcp`, so the bytes never pass through the
  model; a local tool can then open it. The path must not exist yet: an
  existing file or symlink is never replaced, and the parent directory
  must exist. The file is created with mode `0600`. `dest_path` needs
  `write_access`: without it the parameter is absent from the tool's
  schema and refused if passed anyway. The remote
  transport rejects `dest_path` and offers `get_attachment_begin`
  instead (see "Remote (HTTP) transport" below).

All read tools are visibility-aware: a private document appears only when
`[mcp].scope` is `"admin"` (the default). `scope = "public"` restricts
the client to public content. An attachment is visible exactly when its
owning document is; a private document's attachment and a missing one get
the same `attachment not found` answer.

Arguments of the wrong JSON type (`arguments` that is not an object, a
number where a string is expected, `limit: {}`) get an `isError` result
saying so, on both transports, so the model can retry with corrected
arguments; they never make the server fail the request.

## Write tools (off by default)

Set `write_access = true` under `[mcp]` in `config.toml`, then restart the
MCP client (it starts a new `wiki-mcp`), to expose five
more tools:

- **create_document**(path, title?, body?, type?, visibility?, tags?, due?,
  recur?, done?, description?) —
  fails if a document already exists at `path`. `.md` is appended if
  missing. `visibility` defaults to `"private"`. `description` is the
  front-matter summary a [skill](#skills) needs to be served.
- **update_document**(path, title?, body?, type?, visibility?, tags?, due?,
  recur?, done?, description?) —
  a genuine *partial* update: any field you leave out keeps its current
  value. This differs from the HTTP `PUT` route, which always replaces
  every field. It fails if `path` doesn't exist yet.
- **complete_task**(path, occurrence?) — marks a `type: task` document
  done, the same operation as the web UI's Done button (see
  [`docs/tasks.md`](tasks.md)): a one-off task gets
  today's date, a recurring task closes its earliest open occurrence, or
  every occurrence through `occurrence`. It never reopens anything; to
  reopen, `update_document` with `done: ""`. Fails on a document that is
  not a task. With `[mcp].scope = "public"`, a private task is reported as
  not found.
- **move_document**(path, new_path) — moves or renames a document, the
  same operation as the web UI's move: its `<stem>.assets/` folder moves
  with it, links to it and its attachments in every document are
  rewritten to the new path (the full list is in
  [`behavior.md`](behavior.md); code is left alone), and its id and
  history are kept. `path` must
  be the document's exact path; `new_path` gets `.md` appended if
  missing. Fails if a document exists at `new_path`, for a path outside
  the vault, hidden or inside an `.assets/` folder, for a skill document
  or a document a skill links to (see below; allowed while the admin's
  skill-write switch is on), and when a skill would end up with a name another
  skill has or no valid name ([Skills](#skills)). When the move renames a
  skill, the result says so. With `[mcp].scope = "public"`, a private
  document is reported as not found.
- **attach_file**(path, filename?, source_path?, content_base64?) —
  stores the file in the owning document's `<stem>.assets/` folder, like
  the web UI's Attach button (sanitized filename, de-duplicated on
  collision, **no size cap**), and
  appends a markdown link to the document body. Raster images that
  `GET /assets/` serves inline (`png`/`jpg`/`gif`/`webp`) become
  `![name](assets/...)`; everything else becomes `[name](assets/...)`.
  The resulting href is relative to `<base href="{basePath}/">`, the same
  convention wiki-links use.

  Pass **exactly one** of:
  - **source_path** — an absolute path to a file on the machine running
    `wiki-mcp`. The bytes are copied on disk and never pass through the
    model, so large files work.
    `filename` defaults to the source file's basename. This option is
    **stdio only**: the remote HTTP transport rejects `source_path`
    outright, since copying an arbitrary path would let a remote caller
    read arbitrary files off the wiki host. Use `attach_file_begin` +
    `PUT /mcp/uploads/{id}` there instead (see "Remote (HTTP) transport"
    below).
  - **content_base64** — the file's bytes, as standard or URL-safe
    base64 (a `data:` URL prefix is stripped automatically if present).
    For small files only: the encoded string is capped at about 36 MiB.

  The owning document must already exist.

Write tools use the same code path as the HTTP API: same validation, path
checks, atomic write and index update. `update_document` and
`attach_file` snapshot the previous version like any other save, so MCP
edits can be undone from `/history/{path}`.

**Skill documents are read-only to every model-facing write path by
default.** A
document whose front-matter `type` is `skill` (ignoring case and
surrounding whitespace) is instructions that MCP clients may load into
later sessions, so `create_document` and `update_document` refuse to
produce one, `update_document` refuses to touch one, and `attach_file`,
`attach_file_begin` and the `PUT /mcp/uploads/{id}` follow-up refuse to
attach to one; the upload re-checks at `PUT` time, so a document that
became a skill after `attach_file_begin` is refused with `403`. The same
applies to `create_document` in the remote agent endpoint.
`move_document` refuses to move a skill, and also to move a document a
skill links to: the move writes the new path into every inbound link, so
the caller would choose text that lands in the skill. Each refusal
names skill documents as read-only over MCP and is audit-logged as a
failure (`vault::rejectSkillType`, `src/vault/SkillDocuments.h`).

**Allow creating and editing skills** (Account page, Remote MCP section)
lifts these refusals for the write tools on **both** transports: stdio
`wiki-mcp` while `[mcp].write_access` is on, `POST /mcp` while its write
access is on. It is off by default and stored in the database, so a
running `wiki-mcp` picks up a change on its next call, without a restart.
`create_document`/`update_document` may then create, edit or retype a
skill, `attach_file`/`attach_file_begin` may attach to one, and
`move_document` may move one or a document a skill links to. The skill
name rules ([Skills](#skills)) still apply. The upload `PUT` checks the
switch again, so a ticket issued while it was on is refused with `403`
once it is off. `POST /mcp/agent` never writes skills. A skill steers
every later session that loads it, so with this on, a prompt injection in
anything a model reads can become a standing instruction; every such
write is in `mcp_audit_log`.

When `write_access` is `false` (the default), the five write tools are
absent from `tools/list`, and so is `get_attachment`'s `dest_path`.

**Every call through any of these write tools (reads are not) is recorded in the
`mcp_audit_log` SQLite table, whether it succeeds or fails**, including
one rejected for wrong-type arguments (detail `invalid arguments`). Read
it on the Account page or via `GET /api/admin/mcp-audit-log` (admin
session, newest first). Draft (`compose:`), Chat (`chat:`) and all other
entries are limited separately: the newest 2000 of each are kept and the
newest 200 of each are returned. `?source=compose|chat|mcp&before=<entry id>`
returns the next 200 older entries of one of them. Turning `write_access`
off keeps the log.

## Protocol revisions

Both transports serve two MCP revisions side by side, chosen per request:

- **2025-03-26** (`initialize` handshake). An `initialize` request, or
  any request without per-request metadata, gets this behavior.
- **2026-07-28** (stateless). A request whose `params._meta` carries
  `io.modelcontextprotocol/protocolVersion` is served under this
  revision: `server/discover`, `tools/list`, `tools/call`, and the skills
  methods below (`skills/list`, `skills/get`, `resources/list`,
  `resources/read`). Every request
  must carry `io.modelcontextprotocol/protocolVersion` and
  `io.modelcontextprotocol/clientCapabilities` in `_meta`, otherwise
  `-32602`; a version other than `2026-07-28` gets `-32022` with
  `data.supported`. Every result carries `resultType: "complete"` and
  `io.modelcontextprotocol/serverInfo` in its `_meta`; `server/discover`
  and `tools/list` add `ttlMs` and `cacheScope: "public"`. `ping` does
  not exist in this revision (`-32601`).

Remote HTTP only, 2026-07-28 requests only:

- `MCP-Protocol-Version`, `Mcp-Method` and, for `tools/call`, `Mcp-Name`
  must be present and equal the body values (`Mcp-Name` may use the
  `=?base64?...?=` form); otherwise `400` with `-32020`.
- A request whose `MCP-Protocol-Version` header names a revision newer
  than 2025-11-25 is a 2026-07-28 request even without body `_meta`, so
  it fails with `400` / `-32602` instead of being answered under
  2025-03-26 rules.
- `-32602` for missing `_meta` fields and `-32022` are `400`; an unknown
  method is `404` with `-32601`; a notification is `202` with no body.
- An `Origin` header that does not name the request's `Host` gets `403`.
  When `Host` carries no port (nginx's `proxy_set_header Host $host`
  drops it), only the host names are compared, so a page on any port of
  the same host name passes this check; the bearer token is still
  required. Clients that send no `Origin` (non-browser clients, the
  claude.ai connector) are unaffected.
- `GET` and `DELETE` on `/mcp` answer `405`.

The rules live in `src/core/McpProtocol.h`, shared by both transports.

## Skills

On the 2026-07-28 path both transports serve the MCP skills extension
(`io.modelcontextprotocol/skills`, SEP-2640): `server/discover` declares
`resources` and the extension, and documents with front-matter
`type: skill` become Agent Skills that a client such as Claude Code can
load on demand. The 2025-03-26 path does not serve them. Claude Code
2.1.331 and later uses 2026-07-28; the claude.ai connector uses
2025-03-26 and does not see skills.

A document is served as a skill when:

- its `type` is `skill` (ignoring case and surrounding whitespace, the
  same check as the write guard above);
- its file name gives a valid skill name: the basename without `.md`,
  lowercased, `_` turned into `-`, repeated `-` collapsed, leading and
  trailing `-` dropped, and then only `a-z`, `0-9` and `-`, at most 64
  characters (`gpg_sh.md` → `gpg-sh`; a name with a space or non-ASCII
  letters is not served);
- it has a non-empty `description` of at most 1024 characters (what the
  skill does and when to use it; the client chooses skills by it);
- no other skill document gives the same name (if two do, neither is
  served);
- with its attachments it stays within 512 files and 16 MiB;
- it is visible at the transport's scope (`[mcp].scope` for stdio, admin
  for remote), checked against the document's own front matter.

Creating a skill, turning a document into one, or moving or renaming one
(web UI, API or MCP) is refused with the reason when the file name would
give no valid skill name or a name another skill already has. A file
edited outside the app can still break these rules; such a skill is
listed as skipped (see below). Because clients find a skill by name, a
rename that changes the name says so (`move_document` result, a notice in
the web UI); moving to another folder keeps the name.

Each skill is `skill://<name>/SKILL.md` plus `skill://<name>/assets/<file>`
for every file in the document's `.assets/` folder. `SKILL.md` is
generated: a YAML block with exactly `name` and `description`
(double-quoted), a `# <title>` heading unless the body already starts with
one, and the body, with links into the document's own `.assets/` folder
rewritten to `assets/<file>` (every form the app writes: `<stem>.assets/`,
`<vault path>.assets/`, `assets/<vault path>.assets/` and a path-absolute
`/.../assets/<vault path>.assets/`, optionally after `./`; links with a
scheme or host, including the wiki's own full URLs, and links inside code
are left alone).
`skills/list` and `skills/get` return each
skill's frontmatter and the size and `sha256:` digest of every file;
`resources/read` returns `SKILL.md` and text attachments as `text`, other
files as base64 `blob`. Unknown skills, files and cursors are `-32602`.
Results carry `ttlMs: 60000` and `cacheScope` `private` whenever they
include a private skill.

In the editor, the Description field edits `description`; for
`type: skill` a line next to it says whether the saved document is
served, or why not.
`GET /api/admin/skills` (admin session) returns the same: the served
skills with their names, and every skipped `type: skill` document with
its reason.

The catalog is `vault::SkillCatalog` (`src/vault/SkillCatalog.h`); the
wire shapes are built once in `src/core/McpSkills.h` for both transports.

## Versioning

Every `DocumentService::update` call — whether triggered by the HTTP
`PUT` route, the MCP `update_document` tool, or `attach_file` appending
a link — snapshots the document's *pre-edit* content into
`document_snapshots` before overwriting it. `create`/`create_document`
snapshot nothing, since there's no "before" state for a brand-new
document.

The web UI's `/history/{path}` page lists every past version of a
document, can diff any of them against the current live content (a
client-side line diff), and can restore an older version. Restoring
snapshots the current state first, so a restore can be undone too. No MCP
tool exposes history.

## Remote (HTTP) transport

This is a separate, admin-toggleable `POST /mcp` route inside
`wiki-server` itself (`src/controllers/RemoteMcpRoutes.cpp`) that serves
the same tools over HTTPS. It's off by default; every setting below is
managed on the Account page and stored in SQLite, without a restart:

- **Enabled** — the master switch. While it's off, `POST /mcp`,
  `PUT /mcp/uploads/{id}` and `GET /mcp/downloads/{id}` answer `404` to
  everyone, as if the routes didn't exist.
- **Write access** — independent of `[mcp].write_access` above, which
  only controls the local stdio server. Enables `create_document`,
  `update_document`, `attach_file`, `complete_task` and `move_document`
  over the network.

  Remote write access also adds **attach_file_begin**, which isn't
  registered on stdio at all: it returns an `upload_id`, and the client
  then `PUT`s the raw file bytes to `/mcp/uploads/{upload_id}` on the
  same origin. That follow-up request does **not** send the Bearer
  token: the UUID is a one-hour capability secret, so an agent can
  `curl -T file.pdf` without the token in shell history, and the bytes
  never enter the model's context. `source_path` is rejected on this
  transport, since it would let a remote caller read files off the wiki
  host. A multipart
  `POST` with a file field also works as an alternative. Upload tickets
  live in `<vault>/.mcp-uploads/` — a dotdir, skipped by the indexer and
  excluded from backups. The server's 100 MiB request-body limit and the
  reverse proxy's own `client_max_body_size` bound the upload.
- **Allow creating and editing skills** — off by default. Lets the write
  tools of both transports, stdio included, write skill documents (see
  "Write tools" above); on this transport it needs write access too.
- **Bearer tokens** — any number of labeled tokens, one per client. Each
  is a 64-character random hex string sent as `Authorization: Bearer
  <token>` on every `POST /mcp`. Only its SHA-256 hash is stored; the list
  shows an 8-character prefix. "Create token" and "Regenerate" show the
  raw value once. Regenerating or deleting a token affects only that
  token.
- **IP allowlist** — optional, and additional to the token rather than a
  replacement for it. Leaving it empty means no IP restriction at all. It
  accepts IPv4 and IPv6, either as a CIDR range or a bare address
  (treated as `/32` or `/128` respectively) — see `src/auth/CidrMatch.h`.
  It is checked before the token: a caller outside the list gets `403`
  whether or not its token is valid.

The remote read tools add **get_attachment_begin**(path), which isn't
registered on stdio: it returns a `download_id`, and the client then
`GET`s `/mcp/downloads/{download_id}` on the same origin (`curl -o
paper.pdf ...`). Like the upload follow-up, that request sends no Bearer
token: the id is the capability. It works once and expires after 15
minutes; tickets are kept in memory, so a restart drops them. The file is
served as `application/octet-stream` with `Content-Disposition:
attachment`. The IP allowlist applies to the download as well; write
access does not, since this is a read. The attachment is looked up again
when the download starts, so one deleted in between is `404`.

**This requires TLS**, from a reverse proxy or from standalone TLS mode
(see [Remote MCP](sbc-deployment.md#remote-mcp) and
[Standalone TLS](sbc-deployment.md#standalone-tls-no-reverse-proxy)). The
bearer token travels in a header on every request.

### Connecting a client

Create a token on the Account page (Remote MCP → Tokens), then:

**Claude Code:**

```sh
claude mcp add --transport http personal-wiki-remote https://wiki.example.com/mcp \
  --header "Authorization: Bearer <token>"
```

**claude.ai:** Plugins → Add → custom connector. Enter a name and
`https://wiki.example.com/mcp`, then Continue. Under Authentication choose
**No sign-in**; under Request headers add `authorization` with the value
`Bearer <token>` (scheme included). The connector uses MCP 2025-03-26, so
it does not see [skills](#skills).

Use a separate token per client, so one can be revoked without touching
the others. A token pasted into a config file is stored there as plain
text: keep such files out of version control.

**Every write through the remote tools is recorded in the same
`mcp_audit_log` table the local stdio write tools use** (see "Write
tools" above), with tool names prefixed `"remote:"`
(`remote:create_document`, `remote:update_document`,
`remote:attach_file`, `remote:attach_file_begin`, `remote:complete_task`,
`remote:move_document`),
with the label of the token that made the call.

The remote endpoint is a single stateless `POST /mcp`: every tool call
is independently authenticated, with nothing carried across requests.

## Remote agent endpoint

`POST /mcp/agent` (`src/controllers/RemoteAgentRoutes.cpp`,
`src/llm/RemoteAgentRuntime.cpp`) is a second, deliberately separate endpoint
on the same bearer-token transport. Instead of naming a tool, the caller
sends a short conversation to the wiki's own `[llm]`, and the model
decides what to do: answer a question about the wiki, or turn some text
into a document, without the client running its own LLM.

Tools available to the model: `search_documents`, `list_documents`,
`list_tags`, `get_document`, `get_calendar_events` (read), and two writes:
`create_document` (with `due`/`recur`, so "remind me to pay X on the 5th
every month" becomes a recurring task) and `complete_task`. `complete_task`
changes one field of an existing task and nothing else; the turn ends right
after it, as after `create_document`, so the model cannot call it twice and
close the next occurrence of a recurring task as well. `update_document`
and `attach_file` are not available, so free text cannot rewrite existing
content. `get_document` here omits links and backlinks. Search, list and
`get_document` results carry each document's visibility;
`search_documents` and `list_documents` take an optional `visibility`
filter (`public` or `private`).

Request body: `{"messages": [{"role": "user" | "assistant", "content":
"..."}, ...]}` — the caller's own plain conversational turns so far (no
`system`/`tool` roles). Response:
`{"reply": "...", "documentsCreated": ["path", ...]}` — `documentsCreated`
is empty unless `create_document` actually ran this turn. A tool call the
model makes with wrong-type arguments is answered to the model as a tool
error, and the turn goes on. The model may ask
one clarifying question instead of creating anything immediately (e.g. "public
or private?"); the client answers by sending the whole conversation again
with that answer appended as a `user` turn — the server has no memory of
its own between calls.

**This is gated on top of, not instead of, everything `POST /mcp` already
requires** (enabled, rate limit, IP allowlist, bearer token, write access) —
plus a second, token-specific opt-in: each token's own **Agent access**
checkbox on the Account page (default off). If no LLM is configured on this server at all
(`[llm].provider = "none"`), a permitted call still gets a `503`, never a
`200` with an empty reply.

Every tool call through this endpoint — reads included, not just
`create_document` — is recorded in the same `mcp_audit_log` table as
everything else, tool name prefixed `remote-agent:` (distinct from
`remote:`, which is reserved for a directly-named tool call on `POST
/mcp`). Unlike on `POST /mcp`, reads are audited too, so the log shows
what the model looked at before acting. Entries carry the token label.
