#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace wikicore::vault {

class DocumentService;

// Documents with front-matter `type: skill` are served to MCP clients as
// skills: instructions that steer later model sessions. No model-facing write
// path (MCP tools over stdio or HTTP, the remote agent) may create one, edit
// one, turn a document into one, or attach files to one; skills are authored
// through the web UI, or over MCP (stdio or HTTP) when the admin enables skill
// writes (mcp_remote_config.skill_write_enabled). The web routes do not use
// this check.
inline constexpr std::string_view kSkillDocumentType = "skill";

// Case-insensitive, surrounding ASCII whitespace ignored, so a hand-edited
// `type: Skill ` is still recognized as a skill everywhere.
bool isSkillType(std::string_view type);

class SkillDocumentReadOnlyError : public std::runtime_error {
 public:
  SkillDocumentReadOnlyError() : std::runtime_error("skill documents are read-only over MCP") {}
  explicit SkillDocumentReadOnlyError(const std::string& message) : std::runtime_error(message) {}
};

// Throws SkillDocumentReadOnlyError when `type` is a skill type. Called with
// the new type of a create/update and the existing type of an update/attach
// target.
void rejectSkillType(std::string_view type);

// For a model-facing move of `oldPath` to `newPath`: the documents the move
// would rewrite (DocumentService::documentsRewrittenByRename). Throws
// SkillDocumentReadOnlyError when the moved document is a skill or any
// rewritten one is: a move writes the new path into every inbound link, so
// a crafted path would otherwise put model-chosen text into a skill.
// Throws DocumentNotFoundError when `oldPath` does not exist.
std::vector<std::string> rewritesForModelFacingMove(const DocumentService& documents,
                                                    const std::string& oldPath,
                                                    const std::string& newPath);

}  // namespace wikicore::vault
