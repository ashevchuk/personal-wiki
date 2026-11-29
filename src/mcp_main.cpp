// wiki-mcp — MCP stdio entrypoint.
//
// Deliberately NOT linked against Drogon: Claude Desktop/Code spawn this
// process directly per-session, so it must start instantly and carry no
// HTTP-stack weight. Read-only tools (search/get/list) are always on;
// create_document/update_document/attach_file are Phase 2, gated behind
// [mcp].write_access (default off — see AppConfig.h and McpServer.cpp)
// and always recorded to mcp_audit_log regardless of outcome. See
// docs/mcp.md for the client-config example and docs/architecture.md for
// the design rationale.
//
// Unlike wiki-server, this does NOT rescan the vault at startup — a full
// walk on every spawn would defeat "starts instantly" for an MCP client
// that may launch this process often. It trusts whatever index already
// exists (kept current by wiki-server's own startup rescan / DocumentService
// writes / `wiki-server --reindex`). If the index looks stale, run
// `wiki-server --reindex` — not this binary.

#include "config/AppConfig.h"
#include "core/wikicore.h"
#include "index/CalendarQueries.h"
#include "index/Database.h"
#include "index/FtsSearch.h"
#include "index/GraphQueries.h"
#include "index/IndexUpdater.h"
#include "index/McpAuditLog.h"
#include "index/NavQueries.h"
#include "index/QueryBlocks.h"
#include "index/SnapshotStore.h"
#include "mcp/McpServer.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"
#include "vault/VaultRepository.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>

static int runWikiMcp(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--version") {
    std::printf("%s\n", wikicore::versionString());
    return 0;
  }

  // stderr only, always -- see McpServer.cpp's comment on why stdout is
  // reserved exclusively for JSON-RPC framing.
  std::fprintf(stderr, "wiki-mcp: %s\n", wikicore::versionString());

  const std::string configPath =
      std::filesystem::exists("config.toml") ? "config.toml" : "config.example.toml";
  const wikicore::config::AppConfig cfg = wikicore::config::AppConfig::load(configPath);

  wikicore::index::Database db(cfg.dbPath);
  db.migrate();

  wikicore::vault::VaultRepository vault(cfg.vaultPath);
  wikicore::index::IndexUpdater indexUpdater(db, /*provider=*/nullptr,
                                              cfg.embeddingsMinContentWords);
  // Only actually exercised (snapshots_.record called) when
  // [mcp].write_access is on and update_document/attach_file runs —
  // DocumentService itself doesn't know or care which caller (HTTP or
  // MCP) is driving it.
  wikicore::index::SnapshotStore snapshotStore(db);
  wikicore::vault::DocumentService documents(vault, indexUpdater, snapshotStore);
  wikicore::vault::AttachmentService attachments(
      vault,
      cfg.attachmentMimeTypes.empty() ? wikicore::vault::AttachmentService::defaultMimeTypes()
                                       : cfg.attachmentMimeTypes,
      cfg.attachmentInlineSafeExtensions.empty()
          ? wikicore::vault::AttachmentService::defaultInlineSafeExtensions()
          : cfg.attachmentInlineSafeExtensions);
  wikicore::index::FtsSearch search(db);
  wikicore::index::NavQueries nav(db);
  wikicore::index::McpAuditLog auditLog(db);
  const wikicore::index::McpSkillWriteSetting skillWrites(db);
  wikicore::index::QueryBlocks queryBlocks(db, search);
  wikicore::index::CalendarQueries calendarQueries(db);
  wikicore::index::GraphQueries graphQueries(db);
  const wikicore::vault::SkillCatalog skills(db, documents, attachments, vault);

  // "admin" (the AppConfig default) sees public+private; only an exact
  // "public" restricts it — this is the opposite direction from the HTTP
  // fail-safe-private rule on purpose: stdio is spawned locally by
  // whoever already has filesystem access to the vault, a different trust
  // boundary than an anonymous web visitor. See docs/architecture.md.
  const bool includePrivate = cfg.mcpScope != "public";

  wikicore::mcp::runServer("personal-wiki", wikicore::versionNumber(), search, nav,
                            indexUpdater, documents, attachments, vault, auditLog, skillWrites,
                            queryBlocks,
                            calendarQueries, graphQueries, skills, includePrivate,
                            cfg.mcpWriteAccess, cfg);

  return 0;
}

int main(int argc, char** argv) {
  // Startup opens the config, database and vault before the JSON-RPC loop
  // exists; an exception there would otherwise abort the process.
  try {
    return runWikiMcp(argc, argv);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "wiki-mcp: %s\n", e.what());
    return 1;
  }
}
