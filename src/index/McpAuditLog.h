#pragma once

#include "index/Database.h"

#include <map>
#include <string>
#include <vector>

namespace wikicore::index {

struct McpAuditEntry {
  int64_t id;
  std::string at;
  std::string toolName;
  std::string path;
  bool success;
  std::string detail;      // error message on failure; a short summary on success
  std::string tokenLabel;  // which remote-MCP token made the call; "" if not applicable
  std::string source;      // "compose", "chat" or "mcp"; see McpAuditLog::kMaxRows
};

// Records every call to an MCP write tool (create_document/
// update_document/attach_file — see McpServer.cpp), success or failure alike. This
// is the accountability half of [mcp].write_access: the flag lets an
// LLM write to the vault unsupervised, this table is what lets the
// human admin find out what it actually did, after the fact, via
// GET /api/admin/mcp-audit-log (AdminRoutes.cpp).
//
// Also reused (with an "admin:"-prefixed toolName, same convention as
// RemoteMcpRoutes.cpp's "remote:" prefix for the HTTP MCP transport) for
// admin-triggered actions that aren't MCP tool calls at all but are the
// same category of question — "what happened to this vault, and when":
// POST /api/admin/embeddings-status/reembed[-all] (AdminRoutes.cpp).
// One shared log/view for that question beats a second, parallel one.
class McpAuditLog {
 public:
  explicit McpAuditLog(Database& db) : db_(db) {}

  // Rows kept per source: "compose" (Draft), "chat" and "mcp" (everything
  // else: MCP, remote agent, admin actions). Per source, not in
  // total, so a burst of calls from one can't delete another's history.
  // record() prunes its own source down to this on every call.
  static constexpr int64_t kMaxRows = 2000;

  // `tokenLabel` identifies which remote-MCP token authorized the call
  // (McpRemoteConfig::TokenMatch::label) -- left at its default "" for
  // every caller that isn't the remote HTTP transport (local stdio MCP,
  // Draft/Chat's own "compose:"/"chat:"-prefixed entries, the "admin:"
  // re-embed actions), none of which have a bearer token to attribute.
  void record(const std::string& toolName, const std::string& path, bool success,
              const std::string& detail, const std::string& tokenLabel = "");

  // Up to `limitPerSource` newest rows of each source (see kMaxRows),
  // merged newest first.
  std::vector<McpAuditEntry> listRecent(int limitPerSource) const;

  // Up to `limit` rows of `source` older than row `beforeId`, newest first.
  std::vector<McpAuditEntry> listBefore(const std::string& source, int64_t beforeId,
                                        int limit) const;

  // Stored rows per source; a source with none is absent.
  std::map<std::string, int64_t> countBySource() const;

 private:
  Database& db_;
};

}  // namespace wikicore::index
