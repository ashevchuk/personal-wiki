# Use cases

Recipes for an installed wiki: what each setup gives you, what to turn on,
and a block to copy. Every section links to the reference page for its
feature. The sections after the Raspberry Pi one need an MCP client or
an LLM provider; the wiki works without them.

- [Public and private notes in one vault](#public-and-private-notes-in-one-vault)
- [Tasks and calendar](#tasks-and-calendar)
- [A dashboard page](#a-dashboard-page)
- [Technical notes and cheat sheets](#technical-notes-and-cheat-sheets)
- [Bookmarks](#bookmarks)
- [Finding notes by meaning](#finding-notes-by-meaning)
- [Running it on a Raspberry Pi](#running-it-on-a-raspberry-pi)

With an LLM (optional):

- [Shared memory for you and your agent](#shared-memory-for-you-and-your-agent)
- [Instructions for agents as wiki pages](#instructions-for-agents-as-wiki-pages)
- [Saving text without opening the editor](#saving-text-without-opening-the-editor)
- [Asking questions about your notes](#asking-questions-about-your-notes)

## Public and private notes in one vault

`visibility: public` documents are visible to anyone who opens the wiki;
everything else is private. A document with missing or malformed front
matter is private, and a private document is a `404` to anonymous visitors
in pages, search, the graph and query blocks. One vault can hold a
public site and your private notes side by side.

```yaml
---
title: Build notes
visibility: public
---
```

Reference: [`behavior.md`](behavior.md), [`security.md`](security.md).

## Tasks and calendar

Any document can have a `due` date and a `recur` rule; `type: task` makes
it a task that can be done or overdue. The calendar page (admin only) shows
both.

```yaml
---
title: Pay internet
type: task
visibility: private
due: 2026-12-05
recur: monthly
---
```

Reference: [`tasks.md`](tasks.md), [`calendar.md`](calendar.md).

## A dashboard page

Query blocks are live tables, evaluated each time the page is shown. One
page with several blocks works as a start page:

````
## Overdue
```query
tasks: overdue
```

## Open checkboxes
```query
todos: open
```

## Recently changed
```query
sort: updated
limit: 10
```

## Links to missing documents
```query
broken: true
```

## Nothing links here
```query
orphans: true
```
````

The same blocks run over MCP with `run_query`, so an agent can read the
dashboard too.

Reference: [`query-blocks.md`](query-blocks.md).

## Technical notes and cheat sheets

Fenced blocks render in the page: ` ```mermaid ` diagrams, ` ```circuit `
simulations, ` ```math ` / ` ```latex ` formulas, highlighted code in 14
languages. Namespaced tags (`lang/cpp`, `lang/rust`) group into a tree,
and filtering by `lang` includes both.

````
```query
tag: lang/cpp, cheatsheet
```
````

Reference: [`demo.md`](demo.md), with one working document per block.

## Bookmarks

Two ways, both listed by query blocks:

- one `type: bookmark` document per link (the sidebar's **New bookmark**);
- links written anywhere in a note, collected vault-wide by `links: true`.

````
```query
type: bookmark
sort: updated
```

```query
links: true
```
````

Reference: [`query-blocks.md`](query-blocks.md#embedded-bookmarks-with-links).

## Finding notes by meaning

Semantic search adds meaning-based matches to full-text search: `beet soup`
finds `borscht.md`. Embeddings are computed on the device with
`provider = "local"` or by any OpenAI-compatible endpoint with
`provider = "cloud"`.

Turn on: `[embeddings]` in `config.toml`.

Reference: [`embeddings.md`](embeddings.md).

## Running it on a Raspberry Pi

The release ships static binaries for `arm-musl`, `armv6-musl`,
`aarch64-musl` and `x64-musl`. One `wiki-server` process, SQLite inside it,
no database server; the vault is a plain directory you can copy, sync or
put under git.

- Install: [`sbc-deployment.md`](sbc-deployment.md#path-c--download-a-prebuilt-release-binary).
- Scheduled backup into a directory you choose (`BACKUP_DIR`, for example a
  USB disk):
  ```sh
  tools/wiki-ops.sh systemd install --with-backup-timer
  ```
  or Account page → **Download backup** for a one-off `.tar.gz`.

Reference: [`sbc-deployment.md`](sbc-deployment.md#backup), [`wiki-ops.md`](wiki-ops.md).

## Shared memory for you and your agent

The vault is one set of markdown files with two readers. You read and edit
it in the browser; an MCP client such as Claude Code searches, reads and
writes the same files. A note you write is context the agent can find in
its next session; a note the agent writes is an ordinary page you can open,
correct, link to and restore from history. Neither side keeps a separate
copy.

Turn on:

- Local, on the same machine: `wiki-mcp` over stdio. It sees private
  documents by default (`[mcp].scope = "admin"`). For writes, set
  `[mcp].write_access = true` in `config.toml`.
  ```sh
  claude mcp add personal-wiki -- sh -c 'cd /path/to/wiki && exec build/wiki-mcp'
  ```
- Over the network: Account page → Remote MCP: enable it, allow write
  access, create a token per client.
  ```sh
  claude mcp add --transport http personal-wiki-remote https://wiki.example.com/mcp \
    --header "Authorization: Bearer <token>"
  ```

What the agent gets: `search_documents`, `get_document` (with outgoing
links and backlinks), `list_documents`, `list_tags`, `run_query`, and with
write access `create_document`, `update_document`, `move_document`,
`attach_file`, `complete_task`. Every MCP write is recorded in the audit
log, and every change keeps the previous version in the document's
history, with a diff and a restore button.

To keep what the agent writes consistent, give it the rules as a
[skill](#instructions-for-agents-as-wiki-pages): where a fact came from,
how to record a superseded value, how to link.

Reference: [`mcp.md`](mcp.md), [`behavior.md`](behavior.md).

## Instructions for agents as wiki pages

A document with `type: skill` and a `description` is served to MCP clients
as an Agent Skill. You edit it in the wiki like any page; Claude Code loads
it when its description matches the task.

```yaml
---
title: Wiki Writing
type: skill
visibility: private
description: Rules for writing reference notes into this wiki. Use before create_document or update_document on a note that records facts.
---
```

- The skill's name comes from the file name: `skills/wiki-writing.md` is
  `wiki-writing`.
- Files in the document's `.assets/` folder are served with it.
- Claude Code 2.1.331 and later sees skills (MCP 2026-07-28). The claude.ai
  connector (MCP 2025-03-26) does not.
- MCP clients cannot change skills unless the admin turns on **Allow
  creating and editing skills** in the Remote MCP section.

Reference: [`mcp.md`](mcp.md#skills).

## Saving text without opening the editor

`POST /mcp/agent` sends text to the wiki's own `[llm]`, which can create a
document from it (with `due`/`recur`, so "pay X on the 5th every month"
becomes a recurring task) or answer a question about the vault. It cannot
change existing documents. A script, a shortcut or a share menu can call
it.

Turn on: `[llm]` in `config.toml`, Remote MCP with write access, and
**Agent access** on the token.

```sh
curl -s https://wiki.example.com/mcp/agent \
  -H "Authorization: Bearer <token>" \
  -H "Content-Type: application/json" \
  -d '{"messages":[{"role":"user","content":"Save as a private note: the router admin page moved to port 8443."}]}'
```

The response lists the paths it created in `documentsCreated`.

Reference: [`mcp.md`](mcp.md#remote-agent-endpoint).

## Asking questions about your notes

- **Chat** (sidebar, admin): a model with read-only vault tools answers
  about the vault and the page you have open.
- **Draft** (editor): a model writes or rewrites markdown into the editor;
  nothing is saved until you save.

Reference: [`llm.md`](llm.md).
