#pragma once

#include "index/FtsSearch.h"
#include "vault/AttachmentService.h"
#include "vault/DocumentService.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// Model-facing attachment reads, shared by the stdio and HTTP MCP
// transports: which attachments a caller may see, and what a tool returns
// for each kind of file.
namespace wikicore::mcp {

inline constexpr std::uint64_t kDefaultAttachmentTextBytes = 64 * 1024;
inline constexpr std::uint64_t kMaxAttachmentTextBytes = 1024 * 1024;
// Model APIs reject a larger single image, so a bigger one is not inlined.
inline constexpr std::uint64_t kMaxInlineImageBytes = 5 * 1024 * 1024;

// Tool error the model can correct (bad range, unusable dest_path).
class AttachmentToolError : public std::runtime_error {
 public:
  explicit AttachmentToolError(const std::string& message) : std::runtime_error(message) {}
};

struct ReadableAttachment {
  vault::AttachmentInfo info;
  std::string documentPath;
  std::filesystem::path fullPath;
};

// The attachment at `assetPath` when a model-facing caller may read it: a
// regular file directly inside a co-located `.assets/` folder whose owning
// document exists and is public or `includePrivate`. nullopt otherwise, so a
// private attachment and a missing one get the same answer.
std::optional<ReadableAttachment> findReadableAttachment(const vault::VaultRepository& vault,
                                                         const vault::DocumentService& documents,
                                                         const vault::AttachmentService& attachments,
                                                         const std::string& assetPath,
                                                         bool includePrivate);

// The document's attachments; empty when its `.assets/` folder cannot be
// listed (for example a symlink leading out of the vault).
std::vector<vault::AttachmentInfo> listAttachmentsOf(const vault::AttachmentService& attachments,
                                                     const std::string& documentPath);

struct DocumentAttachment {
  std::string documentPath;
  vault::AttachmentInfo info;
};

struct AttachmentPage {
  std::vector<DocumentAttachment> attachments;
  int documentsScanned = 0;
  std::optional<int> nextOffset;  // set when more documents may follow
};

// Attachments of the documents `list_documents` would return for `folder`
// ("" = whole vault), paged over documents rather than files.
AttachmentPage listAttachmentsInFolder(index::FtsSearch& search,
                                       const vault::AttachmentService& attachments,
                                       const std::string& folder, int limit, int offset,
                                       bool includePrivate);

// "Attachments: a.pdf (application/pdf, 10 bytes), ..." plus a newline; the
// same line format as get_document's Links/Backlinks.
std::string attachmentsLine(const std::vector<vault::AttachmentInfo>& attachments);

struct AttachmentContent {
  std::string text;  // metadata header, then the text slice for a text file
  std::optional<std::string> imageBase64;
  std::string imageMimeType;
};

// What get_attachment returns: a text file as a UTF-8 slice of
// [offset, offset + length) bytes (trimmed to code point boundaries), an
// image up to kMaxInlineImageBytes as image content, anything else as
// metadata plus `binaryHint` (how to fetch the bytes on this transport).
// Throws AttachmentToolError for a range on a non-text file or an offset
// past the end.
AttachmentContent readAttachmentForModel(const ReadableAttachment& attachment,
                                         std::optional<long long> offset,
                                         std::optional<long long> length,
                                         std::string_view binaryHint);

// Copies the attachment to `destination`, an absolute local path whose
// parent directory exists. Never replaces an existing file or writes
// through a symlink there. Throws AttachmentToolError when the destination
// is unusable.
void copyAttachmentToNewFile(const ReadableAttachment& attachment, const std::string& destination);

}  // namespace wikicore::mcp
