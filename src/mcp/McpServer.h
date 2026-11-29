#pragma once

#include "config/AppConfig.h"
#include "index/CalendarQueries.h"
#include "index/FtsSearch.h"
#include "index/GraphQueries.h"
#include "index/IndexUpdater.h"
#include "index/McpAuditLog.h"
#include "index/McpSkillWriteSetting.h"
#include "index/NavQueries.h"
#include "index/QueryBlocks.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"
#include "vault/SkillCatalog.h"

#include <string>

namespace wikicore::mcp {

// Builds and runs the MCP stdio server exposing the read-only tools
// (search_documents, get_document, list_tags, list_documents, run_query,
// get_calendar_events, list_attachments, get_attachment), plus, when
// `writeAccess` is true, create_document/update_document/complete_task/
// move_document/attach_file and get_attachment's dest_path (a write to the
// local disk). On the 2026-07-28 path it
// also serves `skills` (type: skill documents) through the MCP skills
// extension, at the same `includePrivate` scope as the tools.
// Blocks until stdin closes.
//
// `includePrivate` is fixed for the whole process lifetime, from
// config.toml's [mcp].scope ("admin" -> true, "public" -> false — see
// AppConfig). There is no per-request auth in stdio mode: the transport
// itself is the trust boundary (whoever can spawn this process already
// has filesystem access to the vault) — but every tool still re-checks a
// document's own visibility before returning it, the same fail-safe-
// private rule as everywhere else, rather than trusting includePrivate
// alone to have been threaded correctly through every code path.
//
// `writeAccess` is [mcp].write_access, default false — see AppConfig's
// own comment on why this is an explicit opt-in. When false, the write
// tools aren't registered at all and get_attachment's schema has no
// dest_path (absent from tools/list, not merely present-and-erroring) —
// exactly what "behind a flag" means here.
// `skillWrites` is the admin's skill-write switch, read on every write
// call: while it is on, the write tools may create, edit, attach to and
// move `type: skill` documents (vault::rejectSkillType otherwise).
// `auditLog` records every write attempt, success or failure, regardless
// of this flag's current value (a write made while the flag was on stays
// in the log even after it's turned back off).
//
// `cfg` is used ONLY to lazily construct a real EmbeddingProvider (see
// EmbeddingProviderFactory) on the FIRST create_document/update_document/
// attach_file/move_document call, via `indexUpdater.setProvider()` —
// never at startup, and never at all for a session that only ever uses
// the read-only tools. A failed lazy-init (bad model path, missing API
// key) is logged to stderr once and the write proceeds FTS5-only, same
// best-effort philosophy as wiki-server's own embedding step — an
// embedding problem must never fail the document save itself.
void runServer(const std::string& serverName, const std::string& serverVersion,
               index::FtsSearch& search, index::NavQueries& nav,
               index::IndexUpdater& indexUpdater, vault::DocumentService& documents,
               vault::AttachmentService& attachments, const vault::VaultRepository& vault,
               index::McpAuditLog& auditLog, const index::McpSkillWriteSetting& skillWrites,
               index::QueryBlocks& queryBlocks, index::CalendarQueries& calendarQueries,
               index::GraphQueries& graph, const vault::SkillCatalog& skills,
               bool includePrivate, bool writeAccess, const config::AppConfig& cfg);

}  // namespace wikicore::mcp
