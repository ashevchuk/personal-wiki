#pragma once

#include "auth/McpRemoteConfig.h"
#include "embeddings/EmbeddingProvider.h"
#include "index/Database.h"
#include "index/IndexBuilder.h"
#include "index/McpAuditLog.h"
#include "vault/SkillCatalog.h"
#include "vault/VaultRepository.h"

#include <drogon/HttpAppFramework.h>

#include <string>

namespace wikicore::controllers {

// POST /api/admin/reindex - admin+CSRF. Runs IndexBuilder::fullRescan()
// synchronously and returns {"documentsIndexed":N,"staleRowsRemoved":N}.
// Manual recovery path for "the index doesn't match the vault" (external
// edits made outside the app, or a deleted/corrupted index db) — the same
// rescan also runs unconditionally (in the background — see main.cpp) at
// every wiki-server startup.
//
// GET /api/admin/reindex-status - admin only, no CSRF (pure read of
// in-memory atomics, mutates nothing). {"inProgress":bool,
// "documentsIndexed":N} — N is a running count of how far the CURRENT (or
// most recent) rescan got, updated live as it works through the vault.
// Reflects whichever of the three rescan paths (this file's own
// POST /api/admin/reindex, the CLI --reindex flag against a different
// process invocation, or the background startup rescan) most recently
// ran or is still running — see RescanProgress.h. Exists because a large
// vault's first-ever embeddings rescan (or any --reindex on a big vault)
// can take real, human-visible time, and "is it done yet" was previously
// answerable only by tailing server logs.
//
// GET /api/admin/mcp-audit-log - admin only. Every recorded
// create_document/update_document call an MCP client made (success or
// failure, "remote:"-prefixed tool names for calls that came through the
// HTTP transport, RemoteMcpRoutes.cpp), newest first, capped at 200 rows
// per source (Draft, Chat, everything else; see McpAuditLog.h)
// — the accountability half of write access, local or remote alike.
//   -> {entries: [...], totals: {compose, chat, mcp}}; totals count every
//   stored row. ?source=compose|chat|mcp&before=<entry id> returns the
//   next 200 rows of that source older than the given entry.
//
// Remote MCP settings (McpRemoteConfig.h) — all admin+CSRF, all take
// effect immediately (no restart, the whole point of storing this in
// SQLite instead of config.toml):
//   GET    /api/admin/mcp-remote-config
//     -> {enabled, writeEnabled, allowedCidrs: [...]}. These three stay
//        global, shared by every token — see the per-token endpoints
//        below for the tokens themselves.
//   PUT    /api/admin/mcp-remote-config   body: {enabled?, writeEnabled?}
//     -> flips only the field(s) present in the body; omitted fields are
//        left exactly as they were (see McpRemoteConfig::setEnabled/
//        setWriteEnabled's own "each setter only touches its own
//        column" guarantee).
//   GET    /api/admin/mcp-remote-config/tokens
//     -> {tokens: [{id, label, tokenPrefix, createdAt, lastUsedAt,
//        agentAccess}, ...]}. Never the token itself or its hash —
//        tokenPrefix (first 8 hex chars of the raw value) is purely
//        cosmetic, just enough for an admin to tell two tokens apart
//        without re-pasting the secret.
//   POST   /api/admin/mcp-remote-config/tokens   body: {label}
//     -> creates a new, independent token (agentAccess starts false) ->
//        {id, token: "..."}. The RAW token is shown ONCE, right here.
//   POST   /api/admin/mcp-remote-config/tokens/regenerate   body: {id}
//     -> same row/label, fresh secret -> {id, token: "..."}. The old raw
//        value for THIS token stops working immediately; every other
//        token is untouched.
//   POST   /api/admin/mcp-remote-config/tokens/agent-access
//          body: {id, enabled}
//     -> opts this one token into/out of POST /mcp/agent
//        (RemoteAgentRoutes.cpp) — a materially different risk from
//        ordinary create_document/update_document/attach_file (there the
//        caller names the exact tool; here the model decides for
//        itself), so it's off by default even for a token that already
//        has writeEnabled's deterministic CRUD.
//   DELETE /api/admin/mcp-remote-config/tokens?id=...
//     -> revokes exactly that one token, immediately, with no effect on
//        any other token.
//   POST   /api/admin/mcp-remote-config/allowed-cidrs   body: {cidr}
//     -> adds one allowlist entry (idempotent — adding the same one twice
//        is a no-op, not an error).
//   DELETE /api/admin/mcp-remote-config/allowed-cidrs?cidr=...
//     -> removes one (query param, not a body — a DELETE body is
//        stripped by some proxies/clients along the way). Removing the
//        last entry returns to "no IP
//        restriction configured" (allow), not "allow nothing" — see
//        McpRemoteConfig::isIpAllowed's own comment on why.
//
// GET /api/admin/backup - admin only, no CSRF (a pure GET that mutates
// nothing — same convention as /api/admin/mcp-audit-log above). Streams
// the entire vault directory as a .tar.gz (see vault/BackupService.h for
// exactly what that includes and how it's built) with a
// Content-Disposition that names the file `wiki-backup-<timestamp>.tar.gz`
// so a plain browser navigation to this URL downloads it directly — no
// client-side JS blob/fetch dance needed, same reasoning as why this route
// doesn't need CSRF: reading response bytes cross-origin is blocked by the
// browser regardless, and there's no state here to forge a change to.
//
// Embeddings admin (only registered on a WIKI_ENABLE_SQLITE_VEC build — see
// AdminRoutes.cpp; on any other build these routes simply don't exist, a
// plain 404, same as the frontend section that calls them staying hidden):
//   GET  /api/admin/embeddings-status
//     -> {configured, providerModel, dimensions, vectorSearchEnabled,
//         needingAttention: [{documentRowId, path, title, lastError}]}.
//        `configured` is false for provider="none" (providerModel=="none").
//        `needingAttention` is
//        EmbeddingIndexer::listNeedingAttention() as-is: never attempted,
//        or last attempt failed — never documents merely due for a routine
//        hash-mismatch re-embed on next save.
//   PUT  /api/admin/embeddings-status   body: {vectorSearchEnabled}
//     -> flips the runtime toggle (EmbeddingsRuntimeConfig, no restart —
//        see docs/embeddings.md), returns the same body as GET.
//   POST /api/admin/embeddings-status/reembed   body: {path}
//     -> re-derives exactly that one document's index row (via
//        IndexBuilder::reindexOneFile, the same primitive VaultWatcher
//        uses), including a fresh embed attempt — NOT a full --reindex.
//        {"ok":true} or a 404 if the path no longer exists on disk.
//        Logged to mcp_audit_log as "admin:reembed" (see McpAuditLog.h),
//        success or failure — visible via GET /api/admin/mcp-audit-log
//        same as any MCP write tool call.
//   POST /api/admin/embeddings-status/reembed-all
//     -> calls the above for every document listNeedingAttention() returns
//        right now. {"attempted":N,"stillFailing":M} — stillFailing is a
//        fresh listNeedingAttention() count taken after all attempts, so a
//        provider that's still down shows up honestly rather than as a
//        false "fixed". Logged as ONE "admin:reembed-all" summary entry
//        (not one per document), success = stillFailing == 0.
//
// Trash — soft-delete (DocumentService::softDelete) moves a document
// under .trash/ instead of actually removing it. These three routes let
// an admin see what has piled up there, undo one, or free the disk
// space. All three are admin only:
//   GET    /api/admin/trash
//     -> {items: [{path, sizeBytes, deletedAt}]} — every *.md file under
//        .trash/, newest-deleted first. `path` is what it would restore
//        TO (the ".trash/" prefix stripped). `deletedAt` is the
//        filesystem ctime of the move into .trash (VaultRepository::
//        listTrash's own comment explains why ctime, not mtime).
//   POST   /api/admin/trash/restore   body: {path}
//     -> moves ".trash/{path}" back to {path} (and its ".assets/" folder,
//        if any) and re-adds it to the index (IndexBuilder::
//        reindexOneFile, same primitive VaultWatcher uses for a file
//        that reappears on disk). 409 if a document already exists at
//        that path now (never silently overwrites), 404 if nothing's
//        there in the trash. Logged as "admin:trash-restore".
//   DELETE /api/admin/trash?path=...
//     -> permanently deletes ".trash/{path}" (and its assets folder) —
//        unrecoverable, there is no second trash. Query param, not a
//        body, same reasoning as the CIDR-removal route above. Logged as
//        "admin:trash-purge".
void registerAdminRoutes(drogon::HttpAppFramework& app, wikicore::vault::VaultRepository& vault,
                          wikicore::index::IndexBuilder& indexBuilder,
                          wikicore::index::McpAuditLog& mcpAuditLog,
                          wikicore::auth::McpRemoteConfig& mcpRemoteConfig,
                          const std::string& vaultPath, wikicore::index::Database& db,
                          wikicore::embeddings::EmbeddingProvider* embeddingProvider,
                          wikicore::index::RescanProgress& rescanProgress,
                          const wikicore::vault::SkillCatalog& skillCatalog);

}  // namespace wikicore::controllers
