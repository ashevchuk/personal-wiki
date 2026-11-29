#pragma once

#include "vault/VaultRepository.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wikicore::vault {

class AttachmentRejectedError : public std::runtime_error {
 public:
  explicit AttachmentRejectedError(const std::string& reason)
      : std::runtime_error(reason) {}
};

struct AttachmentInfo {
  // Vault-relative path, e.g. "notes/foo.assets/diagram.png" — also a
  // valid relative markdown link target from "notes/foo.md".
  std::string relativePath;
  std::string mimeType;
  int64_t size = 0;
};

// "notes/foo.assets/diagram.png" -> "notes/foo.md" (the owning document),
// or nullopt if `assetPath` isn't shaped like a co-located attachment path
// at all.
std::optional<std::string> owningDocumentFor(const std::string& assetPath);

// Stores uploaded files in a co-located "<doc-stem>.assets/" folder next
// to their owning document, per the plan's storage layout. Filenames are
// sanitized (never trusted verbatim from the client) before ever reaching
// PathGuard, which still gets the final say.
//
// Any file extension is accepted on upload — there is no type allowlist
// or blocklist here. The actual safety concern an extension policy was
// standing in for — a browser executing an uploaded file's content
// in-origin when navigated to directly (worst case: an uploaded .html or
// .svg with an embedded <script>) — is handled on the SERVING side
// instead (isSafeToRenderInline(), used by GET /assets/{path...} to force
// Content-Disposition: attachment for anything not on the curated "known
// safe to render inline" list), which restricts nothing about what can
// be uploaded or downloaded, only whether it's allowed to execute
// same-origin when opened directly in a browser tab.
//
// Both the MIME-type table and the inline-safe list are DATA, not
// business logic — configurable from config.toml's [attachments] section
// (see config.example.toml and AppConfig::attachmentMimeTypes /
// attachmentInlineSafeExtensions) rather than hardcoded here. The
// default*() static methods below back AppConfig's own defaults (used
// when config.toml doesn't override them) and double as this class's own
// defaults for callers (tests, mainly) that don't need to customize
// anything.
class AttachmentService {
 public:
  static const std::unordered_map<std::string, std::string>& defaultMimeTypes();
  static const std::unordered_set<std::string>& defaultInlineSafeExtensions();

  explicit AttachmentService(
      VaultRepository& vault,
      std::unordered_map<std::string, std::string> mimeTypes = defaultMimeTypes(),
      std::unordered_set<std::string> inlineSafeExtensions = defaultInlineSafeExtensions())
      : vault_(vault),
        mimeTypes_(std::move(mimeTypes)),
        inlineSafeExtensions_(std::move(inlineSafeExtensions)) {}

  // Throws PathTraversalError if `documentRelativePath` itself escapes
  // the vault. There is no size cap here — a 120 MiB PDF is a legitimate
  // personal-wiki attachment, and the previous 25 MiB limit made that
  // impossible. Disk space is the real bound. Callers that ingest bytes
  // over JSON (MCP `content_base64`) still gate the encoded string
  // themselves so a huge tool-call doesn't become a multi-hundred-MB
  // std::string; this method just writes whatever it's given.
  AttachmentInfo store(const std::string& documentRelativePath,
                        const std::string& originalFilename,
                        std::string_view content);

  // Streamed copy of an already-on-disk file into the owning document's
  // assets folder (same sanitization / de-dupe as store()). `sourcePath`
  // is a host filesystem path, not a vault-relative one — PathGuard
  // only constrains the destination. Throws AttachmentRejectedError if
  // the source is missing or not a regular file (directories, devices,
  // FIFOs — copying /dev/zero until the disk fills is not an upload).
  AttachmentInfo storeFromPath(const std::string& documentRelativePath,
                                const std::string& originalFilename,
                                const std::filesystem::path& sourcePath);

  // Best-effort MIME type from a file's extension (lowercase, without the
  // dot) — falls back to "application/octet-stream" for anything not
  // recognized. Used both by store() (for the response) and by
  // DocumentRoutes.cpp's /assets/ handler (to set Content-Type
  // consistently for files that predate this being computed at upload
  // time, or were dropped into the vault directly rather than through
  // this service).
  std::string mimeTypeForExtension(const std::string& extensionNoDot) const;

  // True for the configured set of types (images, PDF, audio, video,
  // plain text/markdown/CSV/JSON by default) that are safe to let a
  // browser render inline when navigating directly to
  // GET /assets/{path...}. Everything else gets served with
  // Content-Disposition: attachment instead — this is what neutralizes
  // the "uploaded .html/.svg executes same-origin JS" risk without
  // restricting what can be uploaded or downloaded at all.
  bool isSafeToRenderInline(const std::string& extensionNoDot) const;

  // Regular files in the owning document's co-located `.assets/` folder.
  // Missing folder → empty. Does not require the `.md` itself to exist
  // (the HTTP list route checks that separately). Sorted by filename.
  std::vector<AttachmentInfo> listForDocument(const std::string& documentRelativePath) const;

  // Deletes one file under a `.assets/` folder. False if the path is
  // well-shaped but the file is missing. Throws AttachmentRejectedError
  // if `assetRelativePath` isn't a co-located attachment path (so a
  // caller can't point this at an arbitrary vault file). PathGuard still
  // has the final say. Does not rewrite the owning document's markdown.
  bool remove(const std::string& assetRelativePath);

 private:
  VaultRepository& vault_;
  std::unordered_map<std::string, std::string> mimeTypes_;
  std::unordered_set<std::string> inlineSafeExtensions_;
};

}  // namespace wikicore::vault
