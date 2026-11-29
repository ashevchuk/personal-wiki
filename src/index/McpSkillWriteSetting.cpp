#include "index/McpSkillWriteSetting.h"

#include "index/Statement.h"

namespace wikicore::index {

bool McpSkillWriteSetting::enabled() const {
  Statement stmt(db_.handle(), "SELECT skill_write_enabled FROM mcp_remote_config WHERE id = 1;");
  return stmt.step() && stmt.columnInt64(0) != 0;
}

}  // namespace wikicore::index
