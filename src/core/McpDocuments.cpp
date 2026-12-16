#include "core/McpDocuments.h"

#include "core/McpAttachments.h"
#include "index/CalendarQueries.h"

#include <vector>

namespace wikicore::mcp {

namespace {

std::optional<vault::DocumentRecord> getIfExists(const vault::DocumentService& documents,
                                                 const std::string& path) {
  try {
    return documents.get(path);
  } catch (const vault::DocumentNotFoundError&) {
    return std::nullopt;
  } catch (const vault::PathTraversalError&) {
    return std::nullopt;
  }
}

std::string joinComma(const std::vector<std::string>& items) {
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i) out += ", ";
    out += items[i];
  }
  return out;
}

}  // namespace

std::optional<vault::DocumentRecord> findDocument(const vault::DocumentService& documents,
                                                  const index::IndexUpdater& indexUpdater,
                                                  const std::string& idOrPath) {
  if (auto record = getIfExists(documents, idOrPath)) return record;
  if (const auto path = indexUpdater.findPathByUuid(idOrPath)) {
    return getIfExists(documents, *path);
  }
  return std::nullopt;
}

std::string linkLines(const index::DirectLinks& links) {
  return "Links: " + joinComma(links.outgoing) + "\n" +
         "Backlinks: " + joinComma(links.incoming) + "\n";
}

std::optional<std::string> getDocumentText(const vault::DocumentService& documents,
                                           const vault::AttachmentService& attachments,
                                           const index::IndexUpdater& indexUpdater,
                                           const index::GraphQueries& graph,
                                           const std::string& idOrPath, bool includePrivate) {
  const auto record = findDocument(documents, indexUpdater, idOrPath);
  if (!record || !(includePrivate || record->frontMatter.visibility == "public")) {
    return std::nullopt;
  }
  const vault::FrontMatter& fm = record->frontMatter;
  std::string out;
  out += "Path: " + record->path + "\n";
  out += "Title: " + fm.title + "\n";
  out += "Tags: " + joinComma(fm.tags) + "\n";
  out += "Visibility: " + fm.visibility + "\n";
  out += "Type: " + fm.type + "\n";
  out += "Updated: " + fm.updated + "\n";
  out += index::scheduleSummary(fm.type, fm.due, fm.recur, fm.done, index::localTodayIso());
  // One hop in both directions: the model decides whether to follow a link
  // with another get_document call.
  if (const auto links = graph.directLinks(record->path, includePrivate)) {
    out += linkLines(*links);
  }
  out += attachmentsLine(listAttachmentsOf(attachments, record->path));
  out += "\n---\n\n";
  out += record->body;
  return out;
}

}  // namespace wikicore::mcp
