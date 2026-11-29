#pragma once

#include "index/Database.h"

namespace wikicore::index {

// The admin's "Allow creating and editing skills" switch
// (mcp_remote_config.skill_write_enabled, Account page), for the stdio
// server, which does not link the web-only McpRemoteConfig. Read on every
// call, so a change applies to a running wiki-mcp without a restart.
class McpSkillWriteSetting {
 public:
  explicit McpSkillWriteSetting(const Database& db) : db_(db) {}

  bool enabled() const;

 private:
  const Database& db_;
};

}  // namespace wikicore::index
