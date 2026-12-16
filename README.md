# Personal Wiki

A personal knowledge base where plain markdown files on disk are the source
of truth. Write in a WYSIWYG/markdown editor, link pages with
`[[wiki-links]]` and automatic backlinks, find them with full-text and
optional semantic search, plan with tasks and a calendar, and publish some
pages while keeping the rest private.

One C++ binary, no database server. Runs on a Raspberry Pi or any other
ARM/x86_64 Linux machine.

Optionally, the same vault works as long-term memory for an LLM agent: an
MCP server lets Claude Code or another client search, read and, if allowed,
write your notes, and follow the link graph instead of re-deriving it from
text. The wiki is complete without it: no LLM provider is configured,
remote MCP is off and MCP write access is disabled until you turn them on.

## What you can use it for

- **A public site and private notes in one vault.** Per-document
  visibility; a private page is a `404` to anonymous visitors.
- **Tasks and a calendar.** Due dates, recurring tasks, an overdue list.
- **Dashboards.** Live ` ```query ` tables: overdue tasks, open
  checkboxes, recent changes, links to missing pages.
- **Technical notes.** Mermaid, circuit simulations, KaTeX, highlighted
  code, nested tags.
- **Bookmarks.** One page per link, or every link in every note collected
  into one table.
- **Self-hosting on small hardware.** Static ARM and x86_64 binaries, the
  vault is a plain directory, scheduled backups.

With an LLM (optional):

- **One memory for you and your agent.** You edit notes in the browser; an
  MCP client such as Claude Code searches, reads and writes the same files.
  What you write is context for the agent's next session; what the agent
  writes is a page you can open, correct and restore from history.
- **Instructions for agents.** A `type: skill` page is served to Claude
  Code as an Agent Skill; you edit it like any other page.
- **Tasks from your agent.** An MCP client can create tasks and close
  them.
- **Saving text from anywhere.** `POST /mcp/agent` turns a line of text
  into a new note or task through your configured LLM.
- **Questions about your notes.** A Chat panel with read-only vault access.

Setup for each: [`docs/use-cases.md`](docs/use-cases.md).

![License: MIT](https://img.shields.io/badge/license-MIT-green)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![Drogon](https://img.shields.io/badge/framework-Drogon-orange)
![SQLite FTS5](https://img.shields.io/badge/search-SQLite%20FTS5-lightgrey)

---

## Screenshots

| | |
|---|---|
| ![Document view](docs/screenshots/document-view.png) **Document view** — namespaced tags (`lang/cpp`, `lang/python`…), resizable document tree, print/export | ![Backlinks](docs/screenshots/backlinks.png) **`[[wiki-links]]` + backlinks** — a "Linked from" section is generated automatically |
| ![Search](docs/screenshots/search.png) **Full-text search** — FTS5 with prefix matching, `bm25()` ranking, tag/type filters | ![Editor](docs/screenshots/editor.png) **WYSIWYG editor** — Toast UI Editor, undo/redo, highlighted code blocks |
| ![Graph view](docs/screenshots/graph.png) **Graph view** — every `[[wiki-link]]` as an edge, force-directed layout | ![Account page](docs/screenshots/account-mcp.png) **Admin panel** — vault backup, remote MCP with bearer tokens and an IP allowlist |
| ![Calendar](docs/screenshots/calendar.png) **Calendar** — month/week/day view of due dates, recurring events included | ![Calendar event picker](docs/screenshots/calendar-picker.png) **Date/time/recurrence picker** — themeable, no native `<input type="date">` |
| ![Mermaid diagram](docs/screenshots/mermaid-diagram.png) **Mermaid diagrams** — ` ```mermaid ` blocks in the active theme's colors | ![Circuit simulator](docs/screenshots/circuit-sim.png) **Circuit simulator** — ` ```circuit ` blocks embed a running CircuitJS1 simulation |

Three themes, picked from the 🎨 icon in the sidebar and remembered per
browser:

| Green (default) | Dark | Classic |
|---|---|---|
| ![Green theme](docs/screenshots/theme-green.png) | ![Dark theme](docs/screenshots/theme-dark.png) | ![Classic theme](docs/screenshots/theme-classic.png) |

## Features

**Storage and search**

- Each document is a `.md` file with YAML front matter (`title`, `tags`,
  `visibility`, `type`) in the vault, a plain directory (`./vault_data` by
  default). The SQLite search index is rebuilt from it on startup.
- Full-text search: FTS5 with prefix matching, `bm25()` ranking, tag and
  type filters.
- Optional semantic search, blended with full-text ranking: `beet soup`
  finds `borscht.md`. Embeddings run locally (llama.cpp) or through any
  OpenAI-compatible API. [`docs/embeddings.md`](docs/embeddings.md)

**Writing and linking**

- `[[wiki-links]]` with automatic backlinks; a graph view of the whole
  vault and a local graph per document.
- Namespaced tags: `lang/cpp` groups into a tree in the sidebar, and
  filtering by `lang` includes it.
- Toast UI Editor (WYSIWYG and markdown), drag-and-drop uploads, document
  history with diff and restore.
- Rendered blocks: ` ```mermaid `, ` ```circuit `, ` ```latex `/` ```math `
  (KaTeX), syntax highlighting (Prism), `![youtube](url)` embeds.
  [`docs/demo.md`](docs/demo.md)
- Heading zoom (experimental): "Zoom" next to an h2–h6 hides everything
  outside that section; `#zoom=<slug>` links open zoomed.
- ` ```query ` blocks: live tables of documents filtered by tag, type or
  folder, an embedded search box, task lists.
  [`docs/query-blocks.md`](docs/query-blocks.md)

**Planning**

- Calendar (admin only): any document can have a `due` date and a
  recurrence rule. [`docs/calendar.md`](docs/calendar.md)
- Tasks: `type: task` documents can be done or overdue; recurring ones are
  closed one occurrence at a time. [`docs/tasks.md`](docs/tasks.md)

**Operations**

- Fail-safe-private visibility: missing or malformed front matter means
  `private`, and a private document is a `404` to anonymous visitors.
- Vault backup from the admin panel or a systemd timer.
- Static ARM and x86_64 release binaries.

**LLM and MCP (optional)**

- MCP over stdio (`wiki-mcp`) and over HTTPS (`POST /mcp`, bearer tokens,
  IP allowlist, rate limit). Write tools are opt-in and audit-logged.
  Supports MCP 2025-03-26 and 2026-07-28.
- `type: skill` documents are served as Agent Skills to MCP clients; the
  web UI writes them, and MCP clients can too once the admin allows it.
- **Draft** and **Chat** agents backed by an OpenAI-style API (Chat
  Completions or Responses, picked automatically).
  [`docs/llm.md`](docs/llm.md)

## Quick start

Requirements (Debian/Ubuntu package names):

```sh
sudo apt install build-essential cmake ninja-build git curl zip unzip tar \
  pkg-config perl ca-certificates python3
```

The first build compiles all dependencies (Drogon, OpenSSL, …) and takes
a while; later builds are incremental.

```sh
git clone https://github.com/ashevchuk/personal-wiki.git wiki && cd wiki

# Full clone: vcpkg.json pins a baseline commit a shallow clone may lack.
git clone https://github.com/microsoft/vcpkg.git vcpkg
./vcpkg/bootstrap-vcpkg.sh -disableMetrics

cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build -LE stress --output-on-failure

cp config.example.toml config.toml
./build/wiki-server --create-admin   # asks for a username and a password (12+ characters)
./build/wiki-server                  # http://127.0.0.1:8080
```

Open `http://127.0.0.1:8080` and sign in with that account. Documents are
saved as `.md` files under `./vault_data`; existing markdown files copied
there are picked up automatically (as private unless their front matter
says `visibility: public`). There is one admin account; running
`--create-admin` again replaces its username and password.

With Docker, in the cloned repository (first `git clone` line above):

```sh
mkdir -p vault_data
docker compose up -d
docker compose exec wiki wiki-server --create-admin
```

The compose file publishes port 8080 on all interfaces. Read the warning
in [`docker.md`](docs/docker.md#quick-start) before using it on a network
you don't trust. The first `up` builds the image from source, which takes
a while.

Without building anything: `tools/wiki-install.sh` installs a release
binary on the device. See
[Path C](docs/sbc-deployment.md#path-c--download-a-prebuilt-release-binary).

## Connecting an LLM agent (optional)

Setup for Claude Code, Claude Desktop, claude.ai and Docker, and which
transport fits which install: [`docs/mcp.md`](docs/mcp.md). For a local
build, Claude Desktop's `claude_desktop_config.json`:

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

`wiki-mcp` reads the index that `wiki-server` builds, so start
`wiki-server` at least once first. Read tools: `search_documents`, `get_document` (with outgoing links and
backlinks), `list_tags`, `list_documents`, `run_query`,
`get_calendar_events`, `list_attachments`, `get_attachment`. Write tools, enabled by `[mcp].write_access`:
`create_document`, `update_document`, `attach_file`, `complete_task`,
`move_document`.

For network access, enable Remote MCP on the Account page. Details:
[`docs/mcp.md`](docs/mcp.md).

## Documentation

| | |
|---|---|
| [Use cases](docs/use-cases.md) | What to turn on for each way of using the wiki, with blocks to copy |
| [Demo documents](docs/demo.md) | Working samples of every block, links, queries, events and tasks, and how to write them |
| [Behavior and limits](docs/behavior.md) | Soft delete, visibility, attachments, what MCP can touch |
| [Deployment](docs/sbc-deployment.md) | Release binaries, native and cross builds, systemd, TLS, reverse proxy, backup |
| [wiki-ops.sh](docs/wiki-ops.md) | Build and deploy automation |
| [Docker](docs/docker.md) | Container image and compose |
| [MCP](docs/mcp.md) | Tools, remote transport, skills |
| [Draft and Chat](docs/llm.md) | LLM agents |
| [Semantic search](docs/embeddings.md) | Embeddings configuration |
| [Query blocks](docs/query-blocks.md) | ` ```query ` syntax |
| [Calendar](docs/calendar.md), [Tasks](docs/tasks.md) | Due dates, recurrence, tasks |
| [Security](docs/security.md) | Threat model, defenses, accepted risks, tests |
| [Architecture](docs/architecture.md) | Components, data flow, threads, trust boundaries |
| [Changelog](CHANGELOG.md) | |

## Tech stack

[Drogon](https://github.com/drogonframework/drogon) (HTTP),
SQLite + FTS5, [md4c](https://github.com/mity/md4c) (raw HTML disabled),
[yaml-cpp](https://github.com/jbeder/yaml-cpp),
argon2id ([libargon2](https://github.com/P-H-C/phc-winner-argon2)),
[toml++](https://github.com/marzer/tomlplusplus),
[cpp-httplib](https://github.com/yhirose/cpp-httplib) (outbound HTTPS),
[Toast UI Editor](https://github.com/nhn/tui.editor),
[sqlite-vec](https://github.com/asg017/sqlite-vec) and
[llama.cpp](https://github.com/ggml-org/llama.cpp) (optional),
[mermaid](https://mermaid.js.org/), [Prism](https://prismjs.com/),
[KaTeX](https://katex.org/), [Catch2](https://github.com/catchorg/Catch2),
[vcpkg](https://github.com/microsoft/vcpkg), [zig](https://ziglang.org/)
for cross builds.

## License

[MIT](LICENSE).
