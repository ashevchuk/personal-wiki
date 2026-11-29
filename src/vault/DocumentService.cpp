#include "vault/DocumentService.h"
#include "index/CalendarQueries.h"

#include "util/Excerpt.h"
#include "util/MarkdownProse.h"
#include "util/Time.h"
#include "util/Uuid.h"
#include "util/WikiLinks.h"
#include "vault/PathGuard.h"
#include "vault/SkillCatalog.h"
#include "vault/SkillDocuments.h"

#include <filesystem>

namespace wikicore::vault {

namespace fs = std::filesystem;

namespace {

constexpr int kUpsertAttempts = 2;

std::string normalizeVisibility(const std::string& v) {
  return v == "public" ? "public" : "private";  // fail-safe, same rule as parsing
}

// Trailing slashes stripped, then a missing ".md" (any case) is made
// into lowercase ".md". Empty after stripping stays empty — the caller
// rejects that rather than producing a document named ".md".
std::string ensureMarkdownExtension(std::string path) {
  while (!path.empty() && path.back() == '/') path.pop_back();
  if (path.empty()) return path;
  if (path.size() >= 3) {
    const unsigned char dot = static_cast<unsigned char>(path[path.size() - 3]);
    const unsigned char m = static_cast<unsigned char>(path[path.size() - 2]);
    const unsigned char d = static_cast<unsigned char>(path[path.size() - 1]);
    if (dot == '.' && (m == 'm' || m == 'M') && (d == 'd' || d == 'D')) {
      path.replace(path.size() - 3, 3, ".md");
      return path;
    }
  }
  return path + ".md";
}

std::string assetsDirFor(const std::string& docPath) {
  const fs::path p(docPath);
  return (p.parent_path() / (p.stem().string() + ".assets")).generic_string();
}

std::optional<std::string> replacePrefix(const std::string& s, const std::string& from,
                                         const std::string& to) {
  if (s.compare(0, from.size(), from) != 0) return std::nullopt;
  return to + s.substr(from.size());
}

// The new form of one link destination path that points at the moved
// document or into its .assets/ folder: app-inserted `assets/<doc>.assets/…`,
// vault-relative `<doc>.assets/…`, the `d/<doc>` route (".md" kept as
// written) and a vault-relative `<doc>.md`, each with or without a leading
// '/'. In the moved document itself, a same-directory `<stem>.assets/…`
// follows a stem change; elsewhere it means that folder's own document.
std::optional<std::string> movedDocumentHref(const std::string& href, const std::string& oldPath,
                                             const std::string& newPath, bool isRenamedDoc) {
  const size_t slashes = href.find_first_not_of('/');
  if (slashes == std::string::npos) return std::nullopt;
  const std::string lead = href.substr(0, slashes);
  const std::string rest = href.substr(slashes);
  const std::string oldAssets = assetsDirFor(oldPath) + "/";
  const std::string newAssets = assetsDirFor(newPath) + "/";

  if (auto r = replacePrefix(rest, "assets/" + oldAssets, "assets/" + newAssets)) return lead + *r;
  if (auto r = replacePrefix(rest, oldAssets, newAssets)) return lead + *r;
  if (rest.rfind("d/", 0) == 0 && util::normalizeWikiLinkTarget(rest.substr(2)) == oldPath) {
    return lead + "d/" + util::wikiLinkTargetForRename(rest.substr(2), newPath);
  }
  if (rest == oldPath) return lead + newPath;
  if (isRenamedDoc && lead.empty()) {
    const std::string oldStemAssets = fs::path(oldPath).stem().string() + ".assets/";
    const std::string newStemAssets = fs::path(newPath).stem().string() + ".assets/";
    if (auto r = replacePrefix(rest, oldStemAssets, newStemAssets)) return *r;
  }
  return std::nullopt;
}

std::string rewriteBodyForRename(const std::string& body, const std::string& oldPath,
                                 const std::string& newPath, bool isRenamedDoc) {
  return util::rewriteLinkDestinations(
      util::rewriteWikiLinkTargets(body, oldPath, newPath), [&](const std::string& href) {
        return movedDocumentHref(href, oldPath, newPath, isRenamedDoc);
      });
}

}  // namespace

DocumentRecord DocumentService::get(const std::string& relativePath) const {
  requireDocumentPath(relativePath);
  std::string raw;
  try {
    raw = vault_.readRaw(relativePath);
  } catch (const std::filesystem::filesystem_error&) {
    throw DocumentNotFoundError(relativePath);
  }
  const ParsedDocument parsed = parseFrontMatter(raw);
  return DocumentRecord{relativePath, parsed.frontMatter, parsed.body};
}

DocumentRecord DocumentService::create(const std::string& relativePathIn,
                                        const DocumentInput& input) {
  const std::string relativePath = ensureMarkdownExtension(relativePathIn);
  if (relativePath.empty()) {
    throw PathTraversalError(relativePathIn);
  }
  requireDocumentPath(relativePath);
  if (vault_.exists(relativePath)) {
    throw DocumentAlreadyExistsError(relativePath);
  }
  requireNewSkillServed(relativePath, input.type, "");

  const std::string now = util::nowIso8601();
  FrontMatter fm;
  fm.id = util::newUuidV4();
  fm.title = input.title;
  fm.tags = input.tags;
  fm.visibility = normalizeVisibility(input.visibility);
  fm.type = input.type;
  fm.description = input.description.value_or("");
  fm.due = input.due;
  fm.recur = input.recur;
  fm.done = input.done.value_or("");
  fm.created = now;
  fm.updated = now;

  return writeAndIndex(relativePath, input, std::move(fm));
}

DocumentRecord DocumentService::update(const std::string& relativePath,
                                        const DocumentInput& input) {
  requireDocumentPath(relativePath);
  if (!vault_.exists(relativePath)) {
    throw DocumentNotFoundError(relativePath);
  }

  const std::string existingRaw = vault_.readRaw(relativePath);
  const ParsedDocument existing = parseFrontMatter(existingRaw);
  requireNewSkillServed(relativePath, input.type, existing.frontMatter.type);
  const std::string now = util::nowIso8601();

  // Snapshot the PRE-edit state before it gets overwritten below — see
  // SnapshotStore's own doc comment for the exact semantics (a snapshot
  // per past state, current content never duplicated into the table).
  // Looked up by path rather than threaded through as a parameter: this
  // document is guaranteed already indexed (vault_.exists just returned
  // true for it, and every write goes through writeAndIndex, which
  // always calls indexUpdater_.upsertOne) — a missing rowid here would
  // mean the file and the index have already drifted apart, a
  // pre-existing inconsistency this call isn't responsible for masking.
  // Only when the body actually changed — history.js's diff view only
  // ever compares body text, so a front-matter-only edit (e.g. flipping
  // visibility) would otherwise leave a snapshot row nothing can show
  // a difference for.
  if (existing.body != input.body) {
    if (const auto rowId = indexUpdater_.rowIdForPath(relativePath)) {
      snapshots_.record(*rowId, existingRaw);
    }
  }

  FrontMatter fm;
  fm.id = idToWrite(existing.frontMatter.id, relativePath);
  fm.title = input.title;
  fm.tags = input.tags;
  fm.visibility = normalizeVisibility(input.visibility);
  fm.type = input.type;
  fm.description = input.description.value_or(existing.frontMatter.description);
  fm.due = input.due;
  fm.recur = input.recur;
  fm.done = input.done.value_or(existing.frontMatter.done);
  fm.created = existing.frontMatter.created.empty() ? now : existing.frontMatter.created;
  fm.updated = now;

  return writeAndIndex(relativePath, input, std::move(fm), existingRaw);
}

DocumentRecord DocumentService::rename(const std::string& oldRelativePathIn,
                                       const std::string& newRelativePathIn) {
  const std::string oldPath = ensureMarkdownExtension(oldRelativePathIn);
  const std::string newPath = ensureMarkdownExtension(newRelativePathIn);
  if (oldPath.empty() || newPath.empty()) {
    throw InvalidDocumentMoveError("document path must not be empty");
  }
  requireDocumentPath(oldPath);
  requireDocumentPath(newPath);
  if (oldPath == newPath) {
    return get(oldPath);
  }
  if (!vault_.exists(oldPath)) {
    throw DocumentNotFoundError(oldPath);
  }
  if (vault_.exists(newPath)) {
    throw DocumentAlreadyExistsError(newPath);
  }
  requireSkillStaysServed(oldPath, newPath);

  // PathGuard both sides before touching the filesystem — renameDocument
  // does too, but a traversal in `newPath` must fail before the source
  // file is moved.
  (void)vault_.pathGuard().resolve(oldPath);
  (void)vault_.pathGuard().resolve(newPath);

  vault_.renameDocument(oldPath, newPath);
  indexUpdater_.repathOne(oldPath, newPath);

  // Best-effort body rewrite + reindex of every currently-indexed
  // document (including the renamed one, now at newPath). The filesystem
  // move already succeeded; a parse failure on one inbound linker is
  // left for the next `--reindex`, same fallback as FolderService::move.
  const auto indexed = indexUpdater_.allIndexedPaths();
  for (const auto& path : indexed) {
    DocumentRecord rec;
    std::string existingRaw;
    try {
      rec = get(path);
      existingRaw = vault_.readRaw(path);
    } catch (const DocumentNotFoundError&) {
      continue;
    } catch (const std::filesystem::filesystem_error&) {
      continue;
    } catch (const PathTraversalError&) {
      continue;
    }

    const bool self = (path == newPath);
    const std::string rewritten = rewriteBodyForRename(rec.body, oldPath, newPath, self);
    if (rewritten == rec.body) {
      if (self) {
        // Path column already updated by repathOne; FTS/links don't
        // store this document's own path. Nothing else to write.
      }
      continue;
    }

    // Only the body is rewritten: this document was not the one renamed, and
    // its front matter may hold keys and comments FrontMatter does not model.
    std::string raw = replaceBody(existingRaw, rewritten);
    const std::string id = idToWrite(rec.frontMatter.id, path);
    if (id != rec.frontMatter.id) {
      // Without a rewritable block the new id is a non-persisted stand-in.
      if (auto withId = withFrontMatterId(raw, id)) raw = std::move(*withId);
      rec.frontMatter.id = id;
    }
    vault_.writeRawAtomic(path, raw);

    index::DocumentIndexEntry entry;
    entry.uuid = rec.frontMatter.id;
    entry.path = path;
    entry.title = rec.frontMatter.title;
    entry.docType = rec.frontMatter.type;
    entry.visibility = rec.frontMatter.visibility;
    entry.createdAt = rec.frontMatter.created;
    entry.updatedAt = rec.frontMatter.updated;
    entry.dueAt = rec.frontMatter.due;
    entry.recur = rec.frontMatter.recur;
    entry.doneAt = rec.frontMatter.done;
    entry.tags = rec.frontMatter.tags;
    entry.body = rewritten;
    entry.excerpt = util::plainTextExcerpt(rewritten);
    try {
      const auto stat = vault_.statFile(path);
      entry.fileMtime = stat.mtimeUnix;
      entry.fileSize = stat.size;
    } catch (const std::exception&) {
    }
    try {
      indexUpdater_.upsertOne(entry);
    } catch (const index::UuidTakenError&) {
      // Same race as in writeAndIndex: take a fresh id and retry once.
      entry.uuid = util::newUuidV4();
      if (auto withId = withFrontMatterId(raw, entry.uuid)) {
        vault_.writeRawAtomic(path, *withId);
      }
      indexUpdater_.upsertOne(entry);
    }
  }

  return get(newPath);
}

void DocumentService::requireSkillStaysServed(const std::string& oldPath,
                                              const std::string& newPath) const {
  const auto change = skillNameChange(get(oldPath).frontMatter.type, oldPath, newPath);
  if (!change) return;
  if (change->to.empty()) {
    throw InvalidDocumentMoveError(
        "the new file name does not give a valid skill name (a-z, 0-9 and '-', at most 64), "
        "so skill '" + change->from + "' would no longer be served");
  }
  if (skillNamedOtherThan(change->to, oldPath)) {
    throw InvalidDocumentMoveError("skill name '" + change->to +
                                   "' is already used by another skill document; both would "
                                   "stop being served, so pick another file name");
  }
}

std::optional<std::string> DocumentService::skillNamedOtherThan(
    const std::string& name, const std::string& relativePath) const {
  for (const auto& path : indexUpdater_.allIndexedPaths()) {
    if (path == relativePath || skillNameForPath(path) != name) continue;
    try {
      if (isSkillType(get(path).frontMatter.type)) return path;
    } catch (const DocumentNotFoundError&) {
    }
  }
  return std::nullopt;
}

void DocumentService::requireNewSkillServed(const std::string& relativePath,
                                            const std::string& newType,
                                            const std::string& previousType) const {
  if (!isSkillType(newType) || isSkillType(previousType)) return;
  const auto name = skillNameForPath(relativePath);
  if (!name) {
    throw SkillNameUnavailableError(
        "the file name does not give a valid skill name (a-z, 0-9 and '-', at most 64), so "
        "this skill would never be served; rename the document first");
  }
  if (skillNamedOtherThan(*name, relativePath)) {
    throw SkillNameUnavailableError("skill name '" + *name +
                                    "' is already used by another skill document; both would "
                                    "stop being served, so pick another file name");
  }
}

std::vector<std::string> DocumentService::documentsRewrittenByRename(
    const std::string& oldRelativePathIn, const std::string& newRelativePathIn) const {
  const std::string oldPath = ensureMarkdownExtension(oldRelativePathIn);
  const std::string newPath = ensureMarkdownExtension(newRelativePathIn);
  std::vector<std::string> out;
  if (oldPath.empty() || newPath.empty() || oldPath == newPath) return out;
  for (const auto& path : indexUpdater_.allIndexedPaths()) {
    DocumentRecord rec;
    try {
      rec = get(path);
    } catch (const DocumentNotFoundError&) {
      continue;
    } catch (const std::filesystem::filesystem_error&) {
      continue;
    } catch (const PathTraversalError&) {
      continue;
    }
    if (rewriteBodyForRename(rec.body, oldPath, newPath, path == oldPath) != rec.body) {
      out.push_back(path);
    }
  }
  return out;
}

std::string DocumentService::idToWrite(const std::string& existingId,
                                       const std::string& relativePath) const {
  if (existingId.empty()) return util::newUuidV4();
  const auto holder = indexUpdater_.findPathByUuid(existingId);
  return holder && *holder != relativePath ? util::newUuidV4() : existingId;
}

DocumentRecord DocumentService::completeTask(const std::string& relativePath,
                                             const std::optional<std::string>& occurrence,
                                             const std::string& todayIn) {
  const DocumentRecord existing = get(relativePath);
  const FrontMatter& fm = existing.frontMatter;
  if (fm.type != index::kTaskType) throw NotATaskError(relativePath);
  if (occurrence && !index::isIsoDate(*occurrence)) {
    throw InvalidTaskCompletionError("occurrence must be a YYYY-MM-DD date");
  }

  const std::string today = todayIn.empty() ? index::localTodayIso() : todayIn;
  const index::TaskState state = index::taskState(fm.due, fm.recur, fm.done, today);
  std::string newDone;
  if (state.recurring) {
    newDone = occurrence.value_or(state.nextOpenDate);
    // Compares date parts; both are validated YYYY-MM-DD at this point
    // whenever the current value counts as done at all.
    const std::string currentDone = fm.done.substr(0, 10);
    if (newDone.empty() || (index::isIsoDate(currentDone) && newDone <= currentDone)) {
      return existing;
    }
  } else {
    if (state.status == index::TaskStatus::kDone) return existing;
    newDone = occurrence.value_or(today);
  }

  DocumentInput input;
  input.title = fm.title;
  input.tags = fm.tags;
  input.visibility = fm.visibility;
  input.type = fm.type;
  input.description = fm.description;
  input.body = existing.body;
  input.due = fm.due;
  input.recur = fm.recur;
  input.done = newDone;
  return update(relativePath, input);
}

void DocumentService::softDelete(const std::string& relativePath) {
  requireDocumentPath(relativePath);
  if (!vault_.exists(relativePath)) {
    throw DocumentNotFoundError(relativePath);
  }
  vault_.moveToTrash(relativePath);
  indexUpdater_.removeOne(relativePath);
}

DocumentRecord DocumentService::writeAndIndex(const std::string& relativePath,
                                               const DocumentInput& input,
                                               FrontMatter fm,
                                               std::string_view existingRaw) {
  index::DocumentIndexEntry entry;
  entry.path = relativePath;
  entry.title = fm.title;
  entry.docType = fm.type;
  entry.visibility = fm.visibility;
  entry.createdAt = fm.created;
  entry.updatedAt = fm.updated;
  entry.dueAt = fm.due;
  entry.recur = fm.recur;
  entry.doneAt = fm.done;
  entry.excerpt = util::plainTextExcerpt(input.body);
  entry.tags = fm.tags;
  entry.body = input.body;

  // A second attempt covers another connection (VaultWatcher) indexing this
  // id for another path after idToWrite's check.
  for (int attempt = 1;; ++attempt) {
    vault_.writeRawAtomic(relativePath, serializeFrontMatter(fm, input.body, existingRaw));
    const VaultRepository::FileStat stat = vault_.statFile(relativePath);
    entry.uuid = fm.id;
    entry.fileMtime = stat.mtimeUnix;
    entry.fileSize = stat.size;
    try {
      indexUpdater_.upsertOne(entry);
      break;
    } catch (const index::UuidTakenError&) {
      if (attempt == kUpsertAttempts) throw;
      fm.id = util::newUuidV4();
    }
  }

  return DocumentRecord{relativePath, std::move(fm), input.body};
}

}  // namespace wikicore::vault
