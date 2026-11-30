#include "index/McpAuditLog.h"

#include "index/Statement.h"
#include "util/Time.h"

namespace wikicore::index {

namespace {

std::string sourceOf(const std::string& toolNameSql) {
  return "(CASE WHEN " + toolNameSql + " GLOB 'compose:*' THEN 'compose' WHEN " + toolNameSql +
         " GLOB 'chat:*' THEN 'chat' ELSE 'mcp' END)";
}

void pruneSourceOf(Database& db, const std::string& toolName) {
  const std::string sameSource = sourceOf("tool_name") + " = " + sourceOf("?2");
  Statement prune(db.handle(),
                   "DELETE FROM mcp_audit_log WHERE " + sameSource +
                       " AND id <= ("
                       "  SELECT id FROM mcp_audit_log WHERE " + sameSource +
                       "  ORDER BY id DESC LIMIT 1 OFFSET ?1"
                       ");");
  prune.bind(1, McpAuditLog::kMaxRows).bind(2, toolName);
  prune.run();
}

std::vector<McpAuditEntry> readEntries(Statement& stmt) {
  std::vector<McpAuditEntry> results;
  while (stmt.step()) {
    results.push_back(McpAuditEntry{
        stmt.columnInt64(0),
        stmt.columnText(1),
        stmt.columnText(2),
        stmt.columnText(3),
        stmt.columnInt64(4) != 0,
        stmt.columnText(5),
        stmt.columnText(6),
        stmt.columnText(7),
    });
  }
  return results;
}

}  // namespace

void McpAuditLog::record(const std::string& toolName, const std::string& path, bool success,
                          const std::string& detail, const std::string& tokenLabel) {
  Statement insert(db_.handle(),
                    "INSERT INTO mcp_audit_log(at, tool_name, path, success, detail, token_label) "
                    "VALUES (?1, ?2, ?3, ?4, ?5, ?6);");
  insert.bind(1, util::nowIso8601())
      .bind(2, toolName)
      .bind(3, path)
      .bind(4, static_cast<int64_t>(success ? 1 : 0))
      .bind(5, detail)
      .bind(6, tokenLabel);
  insert.run();
  pruneSourceOf(db_, toolName);
}

std::vector<McpAuditEntry> McpAuditLog::listRecent(int limitPerSource) const {
  const std::string source = sourceOf("tool_name");
  Statement stmt(db_.handle(),
                  "SELECT id, at, tool_name, path, success, detail, token_label, source FROM ("
                  "  SELECT *, " + source + " AS source,"
                  "    ROW_NUMBER() OVER (PARTITION BY " + source +
                      "  ORDER BY id DESC) AS source_rank FROM mcp_audit_log"
                      ") WHERE source_rank <= ?1 ORDER BY id DESC;");
  stmt.bind(1, static_cast<int64_t>(limitPerSource));
  return readEntries(stmt);
}

std::vector<McpAuditEntry> McpAuditLog::listBefore(const std::string& source, int64_t beforeId,
                                                   int limit) const {
  const std::string rowSource = sourceOf("tool_name");
  Statement stmt(db_.handle(),
                  "SELECT id, at, tool_name, path, success, detail, token_label, " + rowSource +
                      " FROM mcp_audit_log WHERE id < ?1 AND " + rowSource +
                      " = ?2 ORDER BY id DESC LIMIT ?3;");
  stmt.bind(1, beforeId).bind(2, source).bind(3, static_cast<int64_t>(limit));
  return readEntries(stmt);
}

std::map<std::string, int64_t> McpAuditLog::countBySource() const {
  Statement stmt(db_.handle(), "SELECT " + sourceOf("tool_name") +
                                   " AS source, COUNT(*) FROM mcp_audit_log GROUP BY source;");
  std::map<std::string, int64_t> counts;
  while (stmt.step()) counts[stmt.columnText(0)] = stmt.columnInt64(1);
  return counts;
}

}  // namespace wikicore::index
