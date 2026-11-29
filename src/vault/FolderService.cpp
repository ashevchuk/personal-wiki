#include "vault/FolderService.h"

#include "util/MarkdownProse.h"
#include "util/WikiLinks.h"
#include "vault/FrontMatter.h"
#include "vault/PathGuard.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace wikicore::vault {

namespace {

std::string trimTrailingSlash(std::string p) {
  while (!p.empty() && p.back() == '/') p.pop_back();
  return p;
}

std::optional<std::string> replacePrefix(const std::string& s, const std::string& from,
                                         const std::string& to) {
  if (s.compare(0, from.size(), from) != 0) return std::nullopt;
  return to + s.substr(from.size());
}

// The new form of one link destination path into the moved folder:
// app-inserted `assets/{folder}/…`, the `d/{folder}/…` route (".md" kept as
// written) and vault-relative `{folder}/…`, each with or without a leading
// '/'. A same-directory `foo.assets/…` needs nothing: only the parent moved.
std::optional<std::string> movedFolderHref(const std::string& href, const std::string& oldPrefix,
                                           const std::string& newPrefix) {
  const size_t slashes = href.find_first_not_of('/');
  if (slashes == std::string::npos) return std::nullopt;
  const std::string lead = href.substr(0, slashes);
  const std::string rest = href.substr(slashes);
  if (auto r = replacePrefix(rest, "assets/" + oldPrefix, "assets/" + newPrefix)) return lead + *r;
  if (rest.rfind("d/", 0) == 0) {
    const std::string target = rest.substr(2);
    const std::string normalized = util::normalizeWikiLinkTarget(target);
    if (normalized.rfind(oldPrefix, 0) == 0) {
      return lead + "d/" +
             util::wikiLinkTargetForRename(target,
                                           newPrefix + normalized.substr(oldPrefix.size()));
    }
    return std::nullopt;
  }
  if (auto r = replacePrefix(rest, oldPrefix, newPrefix)) return lead + *r;
  return std::nullopt;
}

std::string lowerAscii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// `folder:` lines of ```query blocks (QueryBlocks: key case-insensitive,
// value trimmed, a raw path prefix) that select the moved folder or
// something inside it.
std::string rewriteQueryFolders(std::string_view markdown, const std::string& oldPrefix,
                                const std::string& newPrefix) {
  const std::string oldFolder = oldPrefix.substr(0, oldPrefix.size() - 1);
  const std::string newFolder = newPrefix.substr(0, newPrefix.size() - 1);
  std::string out;
  for (const auto& seg : util::splitMarkdownSegments(markdown)) {
    if (seg.kind != util::MarkdownSegment::Kind::kFence || seg.fenceInfo != "query") {
      out.append(seg.text);
      continue;
    }
    size_t pos = 0;
    while (pos < seg.text.size()) {
      const size_t lineEnd = seg.text.find('\n', pos);
      const size_t next = lineEnd == std::string_view::npos ? seg.text.size() : lineEnd + 1;
      std::string line(seg.text.substr(pos, next - pos));
      const size_t colon = line.find(':');
      if (colon != std::string::npos) {
        const size_t keyStart = line.find_first_not_of(" \t");
        const size_t keyEnd = line.find_last_not_of(" \t", colon - 1);
        const size_t valueStart = line.find_first_not_of(" \t", colon + 1);
        const size_t valueEnd = line.find_last_not_of(" \t\r\n");
        if (keyStart < colon && keyEnd != std::string::npos &&
            lowerAscii(line.substr(keyStart, keyEnd - keyStart + 1)) == "folder" &&
            valueStart != std::string::npos && valueEnd != std::string::npos &&
            valueStart <= valueEnd) {
          const std::string value = line.substr(valueStart, valueEnd - valueStart + 1);
          std::optional<std::string> moved = replacePrefix(value, oldPrefix, newPrefix);
          if (!moved && value == oldFolder) moved = newFolder;
          if (moved) line.replace(valueStart, value.size(), *moved);
        }
      }
      out += line;
      pos = next;
    }
  }
  return out;
}

std::string rewriteBodyForFolderMove(const std::string& body, const std::string& oldPrefix,
                                     const std::string& newPrefix) {
  if (oldPrefix == newPrefix) return body;
  const std::string withLinks = util::rewriteLinkDestinations(
      util::rewriteWikiLinkTargetPrefix(body, oldPrefix, newPrefix),
      [&](const std::string& href) { return movedFolderHref(href, oldPrefix, newPrefix); });
  return rewriteQueryFolders(withLinks, oldPrefix, newPrefix);
}

bool isDotEntry(const fs::path& p) {
  const std::string name = p.filename().string();
  return !name.empty() && name[0] == '.';
}

// Wiki folders are implicit in document paths — the browse UI only lists
// .md files (via /api/nav/tree). Loose leftovers (MCP upload probes,
// orphaned .tap/.bin) are invisible there, so "empty" for delete means
// "no markdown documents", not "no directory entries at all". Found
// live: mcp_upload_probe showed "(none)" documents and still 409'd
// because of leftover probe files.
bool containsMarkdownDocument(const fs::path& dir) {
  std::error_code ec;
  auto it = fs::recursive_directory_iterator(
      dir, fs::directory_options::skip_permission_denied, ec);
  const auto end = fs::recursive_directory_iterator();
  for (; !ec && it != end; ++it) {
    if (it->is_directory()) {
      if (isDotEntry(it->path())) it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file() && it->path().extension() == ".md" &&
        !isDotEntry(it->path())) {
      return true;
    }
  }
  return false;
}

}  // namespace

int64_t FolderService::move(const std::string& oldRelativePathIn,
                             const std::string& newRelativePathIn) {
  const std::string oldRelativePath = trimTrailingSlash(oldRelativePathIn);
  const std::string newRelativePath = trimTrailingSlash(newRelativePathIn);

  if (oldRelativePath.empty() || newRelativePath.empty()) {
    throw InvalidFolderMoveError(
        "folder path must not be empty (refusing to move the vault root itself)");
  }
  if (newRelativePath == oldRelativePath) {
    throw InvalidFolderMoveError("source and destination are the same path");
  }
  if (newRelativePath.rfind(oldRelativePath + "/", 0) == 0) {
    throw InvalidFolderMoveError("can't move a folder into itself");
  }
  requireVisiblePath(oldRelativePath);
  requireVisiblePath(newRelativePath);

  const fs::path oldAbs = vault_.pathGuard().resolve(oldRelativePath);
  if (!fs::exists(oldAbs) || !fs::is_directory(oldAbs)) {
    throw FolderNotFoundError(oldRelativePath);
  }

  const fs::path newAbs = vault_.pathGuard().resolve(newRelativePath);
  if (fs::exists(newAbs)) {
    throw FolderAlreadyExistsError(newRelativePath);
  }

  // Snapshot every currently-indexed document under the OLD prefix
  // BEFORE the move — this is what gets re-pathed afterward.
  const std::string oldPrefix = oldRelativePath + "/";
  const std::string newPrefix = newRelativePath + "/";
  std::vector<std::string> affected;
  const auto indexedBefore = indexUpdater_.allIndexedPaths();
  for (const auto& path : indexedBefore) {
    if (path.rfind(oldPrefix, 0) == 0) affected.push_back(path);
  }

  fs::create_directories(newAbs.parent_path());
  std::error_code ec;
  fs::rename(oldAbs, newAbs, ec);
  if (ec) {
    throw fs::filesystem_error("failed to move folder", oldAbs, newAbs, ec);
  }

  // Rewrite bodies on disk at their POST-move paths, before the index
  // catches up. get()/readRaw of an affected document's OLD path would
  // 404 — the file already lives under newPrefix.
  std::unordered_set<std::string> rewrittenDiskPaths;
  for (const auto& path : indexedBefore) {
    const bool moved = path.rfind(oldPrefix, 0) == 0;
    const std::string diskPath =
        moved ? newPrefix + path.substr(oldPrefix.size()) : path;
    std::string raw;
    try {
      raw = vault_.readRaw(diskPath);
    } catch (const PathTraversalError&) {
      continue;
    } catch (const std::filesystem::filesystem_error&) {
      continue;
    }

    const ParsedDocument parsed = parseFrontMatter(raw);
    const std::string rewritten = rewriteBodyForFolderMove(parsed.body, oldPrefix, newPrefix);
    if (rewritten == parsed.body) continue;

    vault_.writeRawAtomic(diskPath, replaceBody(raw, rewritten));
    rewrittenDiskPaths.insert(diskPath);
  }

  int64_t reindexed = 0;
  for (const auto& oldPath : affected) {
    const std::string newPath = newPrefix + oldPath.substr(oldPrefix.size());
    indexUpdater_.repathOne(oldPath, newPath);
    if (indexBuilder_.reindexOneFile(newPath)) ++reindexed;
  }

  // Outsiders whose bodies changed still sit at the same index path —
  // reindex from the rewritten file so document_links / FTS catch up.
  // Moved docs were already reindexOneFile'd above.
  for (const auto& diskPath : rewrittenDiskPaths) {
    if (diskPath.rfind(newPrefix, 0) == 0) continue;
    indexBuilder_.reindexOneFile(diskPath);
  }

  return reindexed;
}

bool FolderService::isEmpty(const std::string& relativePath) const {
  requireVisiblePath(relativePath);
  const fs::path abs = vault_.pathGuard().resolve(trimTrailingSlash(relativePath));
  if (!fs::exists(abs) || !fs::is_directory(abs)) {
    return false;
  }
  return !containsMarkdownDocument(abs);
}

void FolderService::remove(const std::string& relativePathIn) {
  const std::string relativePath = trimTrailingSlash(relativePathIn);
  requireVisiblePath(relativePath);
  const fs::path abs = vault_.pathGuard().resolve(relativePath);
  if (!fs::exists(abs) || !fs::is_directory(abs)) {
    throw FolderNotFoundError(relativePath);
  }
  if (containsMarkdownDocument(abs)) {
    throw FolderNotEmptyError(relativePath);
  }
  std::error_code ec;
  fs::remove_all(abs, ec);
  if (ec) {
    throw fs::filesystem_error("failed to remove folder", abs, ec);
  }
}

}  // namespace wikicore::vault
