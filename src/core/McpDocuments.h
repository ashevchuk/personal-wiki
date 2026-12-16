#pragma once

#include "index/GraphQueries.h"
#include "index/IndexUpdater.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"

#include <optional>
#include <string>

// Model-facing document reads, shared by the stdio and HTTP MCP transports
// and the agents.
namespace wikicore::mcp {

// The document `idOrPath` names, first as a vault path, then as a document
// uuid. nullopt when it names none, including a path outside the vault.
std::optional<vault::DocumentRecord> findDocument(const vault::DocumentService& documents,
                                                  const index::IndexUpdater& indexUpdater,
                                                  const std::string& idOrPath);

// A document's one-hop wiki-link neighbors: "Links: a, b\nBacklinks: c\n".
std::string linkLines(const index::DirectLinks& links);

// get_document's text on both MCP transports. nullopt when `idOrPath`
// names no document, or a private one and `includePrivate` is false, so the
// two read the same.
std::optional<std::string> getDocumentText(const vault::DocumentService& documents,
                                           const vault::AttachmentService& attachments,
                                           const index::IndexUpdater& indexUpdater,
                                           const index::GraphQueries& graph,
                                           const std::string& idOrPath, bool includePrivate);

}  // namespace wikicore::mcp
