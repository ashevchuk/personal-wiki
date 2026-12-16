# Draft and Chat agents

The edit page can show a **Draft** button that talks to an
OpenAI-style chat API (Chat Completions or Responses). `wiki-server` is
the HTTP *client* here — the
model itself never sees MCP (neither the stdio `wiki-mcp` nor
`POST /mcp`). Tools called during the chat request run in-process against
the vault, and `propose_draft` only fills the editor — **Save** is still
the only thing that actually writes to disk.

If `[llm]` is left out of `config.toml`, or set to `provider = "none"`,
both the Draft button and the sidebar Chat icon stay hidden, and
`/api/agent/*` returns `404` — guessing the URL isn't a working back
door.

## Config

This follows the same shape as `[embeddings]`'s cloud settings: names go
in `config.toml`, but the actual API key lives in an environment variable
(see `systemd/wiki.env.example`, typically loaded from
`/etc/opt/wiki/wiki.env` or whatever `EnvironmentFile=` the live unit
points at). Never put the raw key in `config.toml` itself.

```toml
[llm]
provider = "cloud"                          # "none" | "cloud"
api_key_env = "ANTHROPIC_API_KEY"           # NAME of an env var, not the key
api_base = "https://api.anthropic.com/v1"   # OpenAI itself: https://api.openai.com/v1
model = "claude-sonnet-4-6"
# api = "auto"                              # "auto" | "chat_completions" | "responses"
# reasoning_effort = "low"                  # optional; sent only when set
# user_agent = "example-client/1.0"         # optional; no User-Agent header when unset
# system_prompt = """ ... """               # optional full replacement
# chat_system_prompt = """ ... """          # optional; Chat panel only
```

- `api_base` is an absolute `http(s)` URL, including the version prefix
  (usually `/v1`). Anthropic's OpenAI-compatible layer is
  `https://api.anthropic.com/v1`; OpenAI itself is
  `https://api.openai.com/v1`.
- `api` picks the request format; see [Choosing the API](#choosing-the-api).
  Any other value stops `wiki-server` at startup.
- `reasoning_effort`, if set, is passed to the provider as is: as
  `reasoning.effort` on Responses and as `reasoning_effort` on Chat
  Completions. Accepted values depend on the provider and model (OpenAI
  uses `none`, `minimal`, `low`, `medium`, `high`, `xhigh` on various
  models); an unsupported value comes back as the provider's error. With it
  set, Chat Completions requests leave out `temperature`, which reasoning
  models reject.
- `user_agent`, if set, is sent as the `User-Agent` header of every LLM
  request; it must be a single line. Unset, the requests carry no
  `User-Agent` at all. Some providers accept only requests from specific
  client programs and recognize them by this header; sending another
  program's name may be against that provider's terms.
- `api_key_env` can be left empty, for a local proxy that doesn't
  authenticate. If a name *is* set, that environment variable must exist
  at startup, or `wiki-server` refuses to start — the same fail-loudly
  rule `CloudEmbeddingProvider` follows.
- `system_prompt`, if it's a non-empty string, replaces the compiled
  default prompt used for Draft. Leave it unset, commented out, or blank
  to keep the built-in prompt (`src/llm/AgentRuntime.cpp`).
- `chat_system_prompt` is the equivalent setting for the sidebar Chat
  panel (vault Q&A — it never writes to the editor). It's kept separate
  from `system_prompt`. Leaving it empty keeps the compiled Chat default.

Restart `wiki-server` after changing any of this. On a target deployed
with `tools/wiki-ops.sh`, `wiki-ops.sh llm` sets these keys from
`deploy.local.env` and restarts the service
([`wiki-ops.md`](wiki-ops.md#llm)).

## Choosing the API

| `api` | Requests go to | Fallback |
|---|---|---|
| `"auto"` (default) | `{api_base}/chat/completions` first | to `{api_base}/responses`, see below |
| `"chat_completions"` | `{api_base}/chat/completions` | none |
| `"responses"` | `{api_base}/responses` | none |

With `"auto"`, the first request goes to Chat Completions. The client
switches to Responses only when the answer says that endpoint is not
available: HTTP 404 that does not mention a model, 405 or 501, or a 4xx
whose error text names Chat Completions together with "disabled", "not
supported", "unsupported", "not allowed", "not available", "not enabled"
or "only supported". A bad key (401), a rate limit (429), an unknown model,
a bad parameter or a server error is shown as it is, without trying the
other API. The same rule applies in the other direction once Responses has
been chosen.

The API that worked is kept until `wiki-server` restarts and written to the
log once:

```
llm: using the Responses API (POST /v1/responses) because POST /v1/chat/completions: HTTP 400 (...): ...
```

The Draft/Chat panels and `POST /mcp/agent` each keep their own choice, so
the line can appear twice; the `/mcp/agent` one is prefixed with
`/mcp/agent: `. Set `api` explicitly to skip the probe, or when a provider
reports a missing endpoint in a way the rule above doesn't recognize.

On Responses the request carries:

- system prompts as `instructions`, the conversation as `input` items
  (tool calls as `function_call`, tool results as `function_call_output`);
- the full history on every turn, with `store: false` and no
  `previous_response_id`, so nothing is kept on the provider's side;
- function tools with `strict: false` (Responses makes them strict by
  default, and the wiki's tool schemas have optional parameters);
- `max_output_tokens: 8192`, no `temperature`.

Reasoning items the model returns are not sent back on the next turn; the
model reasons again from the visible history.

A Chat Completions request that fails with a 4xx is retried once without
streaming, unless the error says the endpoint is not available. A Responses request is retried without streaming only when the
error says streaming is not supported.

### Errors

When a request fails, the Chat or Draft panel shows the error and
`wiki-server` logs it at `warn` as `llm request failed: ...`. The message
names the request, the HTTP status, the provider's error code and the start
of its message, never the API key. When `"auto"` tried both APIs, the
message contains both answers:

```
POST /v1/chat/completions: HTTP 400 (...): ...; then POST /v1/responses: HTTP 401 (invalid_api_key): ...
```

If neither endpoint exists, it starts with `neither Chat Completions nor
Responses is available at llm.api_base`. `POST /mcp/agent` returns only
`502 agent request failed` to its caller; the full text goes to the server
log and `mcp_audit_log`.

## What the model can do

Both Draft and Chat get a set of read-only vault tools. Draft additionally
gets write-*shaped* tools that still never touch disk directly — they
only edit what's currently in the browser's editor.

| Tool | Where | Effect |
|---|---|---|
| `search_documents` | both | Same search as `/api/search`: FTS5, plus semantic ranking when embeddings are enabled (admin scope: public + private) |
| `get_document` | both | One document's **source** markdown, with front matter stripped. A `query` fence returned here is DSL text, not the live rendered table — use `run_query_block` for that |
| `list_tags` / `list_types` / `list_documents` | both | Browse the vault |
| `run_query_block` | both | Executes a query-block body (`key: value` lines), using the same `QueryBlocks::parseAndRun` engine as `GET /api/query` (admin, public+private). A typo in the block is an error, never a silently empty list |
| `list_document_history` | both | Lists past snapshots of one path, newest first (`document_snapshots`) — the live file itself is not in this list |
| `diff_document_history` | both | A line diff of one snapshot's body against the current content (the same thing the History page shows). `snapshot_id` is optional and defaults to the newest. This never restores anything |
| `get_current_view` | Chat only | The wiki page open behind the panel (`page` / `path` / `title`). The server can't see the browser's URL on its own — the client sends `view` on every Chat message |
| `propose_draft` | Draft only | Replaces the whole editor — for new notes or full rewrites |
| `append_to_draft` | Draft only | Appends markdown at the end of the current body |
| `insert_in_draft` | Draft only | Inserts markdown at the editor's caret position (when there's no selection) |
| `replace_in_draft` | Draft only | Replaces one unique span of text (or the current editor selection) |

`propose_draft` is the full-document tool. A follow-up like "add a
paragraph" or "fix the examples" should use `append_to_draft`,
`insert_in_draft`, or `replace_in_draft` instead, so the rest of the
editor is left untouched.

### Selection and caret

Text selected in the editor when you open Draft becomes the target of
`replace_in_draft`, so the model doesn't need to quote it. The editor loses
its highlight and caret once the panel takes focus, so the panel keeps the
last selection, or the caret position (**Insert at caret**), as a chip;
`insert_in_draft` inserts there. **Clear** drops the chip; selecting text
again brings it back.

Tools always run against the full document. With a selection, the model's
prompt receives only an excerpt around it.

### Applying a draft

A full `propose_draft` does **not** auto-apply if you edited the document
yourself while the model was working. In that case the panel asks you to
choose: Apply anyway, or Keep mine. Surgical edits (`append_to_draft`,
`insert_in_draft`, `replace_in_draft`) don't have this problem — they
always apply to whatever is currently in the editor at the moment they
run.

Applying a draft calls Toast UI's `setMarkdown`, which wipes its own undo
history. **Revert last draft**, in the panel, restores the editor (and
its metadata) back to exactly how it was just before the last applied
draft — a separate undo path for exactly this situation.

### Clarifying questions

If your instruction is ambiguous, the compiled prompt tells the model to
ask one to three short questions **in the panel**, and not to call any of
the draft-writing tools until you answer. A plain text reply from the
model is treated as a normal assistant message, and the editor is left
alone. The model can still call `search_documents`/`get_document` first,
so its questions can be specific rather than generic. A clear request —
a selection plus "fix this," "add a paragraph at the end," "insert here"
at a known caret, an explicit rewrite — shouldn't trigger this at all.

### Stopping and saving

Stop aborts the in-flight call to the cloud API (`POST .../cancel`).
Close only hides the panel — it doesn't cancel anything in flight. Save
stays on the edit page and keeps the current session in memory; **View**
(next to Save) opens the document you just saved. Navigating away from
the edit page drops the session entirely.

### Streaming

The panel streams the model's reply as it's generated (SSE, with polling
as a fallback). Editor changes apply only once a tool call has finished.
The stream sends `X-Accel-Buffering: no`, so nginx doesn't buffer it.

### Session lifetime

The panel keeps the same in-memory session across Close/reopen on one
edit page, and across Save. Each follow-up message sends a fresh snapshot
of whatever is currently in the editor, including the current selection
or caret. A small "?" control in the panel header toggles a short usage
summary.

Every tool call is audit-logged with a `compose:` prefix in
`mcp_audit_log`, whether it succeeded or failed — the Account page lists
these separately from Remote MCP activity.

### Routes

All of these require admin + CSRF on the mutating ones, with `401`/`404`
as appropriate for anything else:

- `POST /api/agent/sessions`
- `GET  /api/agent/sessions` — Chat history: `{sessions:[{id,title,createdAt,updatedAt}]}`
- `GET /api/agent/sessions/{id}`
- `GET /api/agent/sessions/{id}/stream` — SSE; `?after=` skips events already seen.
  The newest assistant reply is sent again, under its own `id`, whenever it
  changes, including once on connect when it is before `after`.
- `POST /api/agent/sessions/{id}/messages`
- `POST /api/agent/sessions/{id}/cancel`
- `POST /api/agent/sessions/{id}/title` with `{title}` — Chat only
- `DELETE /api/agent/sessions/{id}`

`GET /api/session` includes an `agentEnabled` flag, true only when the
agent is both configured *and* the caller is authenticated. That same
flag controls whether the sidebar Chat icon is shown.

## Sidebar Chat

This is a floating panel available on every shell page, opened from a
sidebar icon that only appears when `agentEnabled` is true (admin +
`[llm]` configured). Streaming and Stop work as in Draft, but Chat gets
only the read-only vault tools: `search_documents`, `get_document`,
`get_current_view`, `list_tags`, `list_types`, `list_documents`,
`run_query_block`, `list_document_history`, and `diff_document_history`.
The editing tools are neither offered nor executed.

Every chat turn includes the wiki page currently open in the browser
(`view: {page, path, title}` — a document, folder, search, graph, or
editor page). The compiled prompt tells the model that phrases like
"this document" or "this folder" refer to that view: it calls
`get_current_view` first, then follows up with `get_document` or
`list_documents` using the right `folder`. As with Draft, the server
can't see the URL on its own; the client sends `view` on every message.
The conversation log itself still shows only your actual question, not
the view JSON that was sent alongside it.

`POST /api/agent/sessions` with `{kind:"chat", instruction}` starts a
chat session; follow-up messages go to the same `.../messages` route.
Audit rows for chat use a `chat:` prefix — the Account page lists them separately from both `compose:` and
Remote MCP activity.

### Chat history and session storage

Chat history is stored in the database, not in your vault — rebuilding
the search index never wipes a chat thread. The panel's left sidebar
lists existing threads, with New chat, rename, and delete actions.
Closing the browser tab does **not** delete a chat session, so it's
still there next time; a Draft session, by contrast, is tied to the one
edit page it was opened from and does get cleared when you leave that
page. A new chat's title defaults to its first instruction, truncated.

Only one session can be `running` at a time. Draft and Chat sessions can both exist in memory
simultaneously; sending a message while the other is still working
returns `409`.

Wiki-links that appear in a model's answer render as clickable
`[[path]]` anchors inside the panel — built from text nodes and real
`<a>` elements, never by setting the model's raw text as `innerHTML`.

## Wiki-links in the editor

The model writes normal `[[vault/relative/path.md]]` or
`[[path.md|Label]]` wiki-link syntax, and it round-trips through the
WYSIWYG editor like any link you'd type yourself. Fenced code blocks (including ` ```mermaid ` ones) are left
untouched by this, so a code sample that happens to mention
`[[wiki-links]]` as literal text is never rewritten.

The default system prompt also covers Markdown `>` blockquotes and
fenced ` ```mermaid ` blocks, where the info string must be exactly
`mermaid` with nothing after it.
