#include "core/McpAttachments.h"

#include "core/McpSkills.h"
#include "util/Base64.h"
#include "vault/PathGuard.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>

namespace fs = std::filesystem;

namespace wikicore::mcp {

namespace {

enum class ContentKind { kText, kImage, kOther };

bool endsWith(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

ContentKind contentKindFor(std::string_view mimeType) {
  if (mimeType.rfind("text/", 0) == 0 || mimeType == "application/json" ||
      mimeType == "application/xml" || endsWith(mimeType, "+json") ||
      endsWith(mimeType, "+xml")) {
    return ContentKind::kText;
  }
  if (mimeType == "image/png" || mimeType == "image/jpeg" || mimeType == "image/gif" ||
      mimeType == "image/webp") {
    return ContentKind::kImage;
  }
  return ContentKind::kOther;
}

bool isContinuationByte(unsigned char c) { return (c & 0xC0) == 0x80; }

size_t utf8SequenceLengthForLead(unsigned char lead) {
  if (lead < 0x80) return 1;
  if ((lead >> 5) == 0x06) return 2;
  if ((lead >> 4) == 0x0E) return 3;
  if ((lead >> 3) == 0x1E) return 4;
  return 1;  // invalid lead byte; validation rejects it later
}

std::uint64_t clampTextLength(std::optional<long long> requested) {
  if (!requested || *requested <= 0) return kDefaultAttachmentTextBytes;
  return std::min<std::uint64_t>(static_cast<std::uint64_t>(*requested), kMaxAttachmentTextBytes);
}

std::string readRange(const fs::path& path, std::uint64_t offset, std::uint64_t length) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("attachment could not be read");
  in.seekg(static_cast<std::streamoff>(offset));
  std::string bytes(length, '\0');
  in.read(bytes.data(), static_cast<std::streamsize>(length));
  bytes.resize(static_cast<size_t>(in.gcount()));
  return bytes;
}

std::string metadataHeader(const ReadableAttachment& a) {
  return "Path: " + a.info.relativePath + "\nDocument: " + a.documentPath +
         "\nMIME: " + a.info.mimeType + "\nSize: " + std::to_string(a.info.size) + " bytes\n";
}

void writeAll(int fd, const char* data, size_t size) {
  while (size > 0) {
    const ssize_t n = ::write(fd, data, size);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw AttachmentToolError(std::string("writing dest_path failed: ") + std::strerror(errno));
    }
    data += n;
    size -= static_cast<size_t>(n);
  }
}

}  // namespace

std::optional<ReadableAttachment> findReadableAttachment(const vault::VaultRepository& vault,
                                                         const vault::DocumentService& documents,
                                                         const vault::AttachmentService& attachments,
                                                         const std::string& assetPath,
                                                         bool includePrivate) {
  const auto owner = vault::owningDocumentFor(assetPath);
  if (!owner) return std::nullopt;
  try {
    vault::requireVisiblePath(assetPath);
    const vault::DocumentRecord doc = documents.get(*owner);
    if (!includePrivate && doc.frontMatter.visibility != "public") return std::nullopt;
    const fs::path full = vault.pathGuard().resolve(assetPath);
    std::error_code ec;
    if (!fs::is_regular_file(full, ec)) return std::nullopt;
    const auto size = fs::file_size(full, ec);
    if (ec) return std::nullopt;

    std::string ext = full.extension().string();
    if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
    ReadableAttachment out;
    out.info.relativePath = assetPath;
    out.info.mimeType = attachments.mimeTypeForExtension(ext);
    out.info.size = static_cast<int64_t>(size);
    out.documentPath = doc.path;
    out.fullPath = full;
    return out;
  } catch (const vault::DocumentNotFoundError&) {
    return std::nullopt;
  } catch (const vault::PathTraversalError&) {
    return std::nullopt;
  } catch (const fs::filesystem_error&) {
    return std::nullopt;
  }
}

std::vector<vault::AttachmentInfo> listAttachmentsOf(const vault::AttachmentService& attachments,
                                                     const std::string& documentPath) {
  try {
    return attachments.listForDocument(documentPath);
  } catch (const vault::PathTraversalError&) {
    return {};
  } catch (const fs::filesystem_error&) {
    return {};
  }
}

AttachmentPage listAttachmentsInFolder(index::FtsSearch& search,
                                       const vault::AttachmentService& attachments,
                                       const std::string& folder, int limit, int offset,
                                       bool includePrivate) {
  index::SearchQuery q;
  q.includePrivate = includePrivate;
  q.limit = limit;
  q.offset = offset;
  if (!folder.empty()) q.folderPrefix = folder;

  AttachmentPage page;
  const auto docs = search.search(q);
  page.documentsScanned = static_cast<int>(docs.size());
  if (page.documentsScanned == limit) page.nextOffset = offset + limit;
  for (const auto& doc : docs) {
    for (auto& info : listAttachmentsOf(attachments, doc.path)) {
      page.attachments.push_back({doc.path, std::move(info)});
    }
  }
  return page;
}

std::string attachmentsLine(const std::vector<vault::AttachmentInfo>& attachments) {
  std::string out = "Attachments: ";
  for (size_t i = 0; i < attachments.size(); ++i) {
    if (i) out += ", ";
    out += attachments[i].relativePath + " (" + attachments[i].mimeType + ", " +
           std::to_string(attachments[i].size) + " bytes)";
  }
  out += "\n";
  return out;
}

AttachmentContent readAttachmentForModel(const ReadableAttachment& attachment,
                                         std::optional<long long> offset,
                                         std::optional<long long> length,
                                         std::string_view binaryHint) {
  const auto size = static_cast<std::uint64_t>(attachment.info.size);
  const ContentKind kind = contentKindFor(attachment.info.mimeType);
  const bool rangeGiven = offset.has_value() || length.has_value();
  if (rangeGiven && kind != ContentKind::kText) {
    throw AttachmentToolError("offset and length apply only to text attachments");
  }

  AttachmentContent out;
  out.text = metadataHeader(attachment);

  if (kind == ContentKind::kText) {
    const std::uint64_t begin = offset && *offset > 0 ? static_cast<std::uint64_t>(*offset) : 0;
    if (begin > size) {
      throw AttachmentToolError("offset is past the end of the file (" + std::to_string(size) +
                                " bytes)");
    }
    const std::string raw = readRange(attachment.fullPath, begin, clampTextLength(length));

    size_t start = 0;
    while (start < raw.size() && isContinuationByte(static_cast<unsigned char>(raw[start]))) {
      ++start;
    }
    size_t end = raw.size();
    if (begin + raw.size() < size) {
      // Drop a code point the slice cut in half; the next part starts with it.
      for (size_t back = 0; back < 4 && back < end - start; ++back) {
        const auto c = static_cast<unsigned char>(raw[end - 1 - back]);
        if (isContinuationByte(c)) continue;
        if (utf8SequenceLengthForLead(c) > back + 1) end -= back + 1;
        break;
      }
    }
    const std::string_view slice(raw.data() + start, end - start);
    if (isValidUtf8(slice)) {
      const std::uint64_t sliceBegin = begin + start;
      const std::uint64_t sliceEnd = begin + end;
      out.text += "Bytes: " + std::to_string(sliceBegin) + "-" + std::to_string(sliceEnd) +
                  " of " + std::to_string(size);
      if (sliceEnd < size) {
        out.text += " (pass offset " + std::to_string(sliceEnd) + " for the next part)";
      }
      out.text += "\n\n---\n\n";
      out.text += slice;
      return out;
    }
    out.text += "\nNot valid UTF-8 text. ";
    out.text += binaryHint;
    return out;
  }

  if (kind == ContentKind::kImage && size <= kMaxInlineImageBytes) {
    out.imageBase64 = util::encodeBase64(readRange(attachment.fullPath, 0, size));
    out.imageMimeType = attachment.info.mimeType;
    return out;
  }

  out.text += "\n";
  if (kind == ContentKind::kImage) out.text += "Too large to show inline (over 5 MiB). ";
  out.text += binaryHint;
  return out;
}

void copyAttachmentToNewFile(const ReadableAttachment& attachment, const std::string& destination) {
  const fs::path dest(destination);
  if (!dest.is_absolute()) throw AttachmentToolError("dest_path must be an absolute path");

  // O_EXCL fails on any existing entry, a symlink included, so nothing is
  // overwritten and no link is followed.
  const int fd = ::open(dest.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    if (errno == EEXIST) throw AttachmentToolError("dest_path already exists: " + destination);
    throw AttachmentToolError("cannot create dest_path " + destination + ": " +
                              std::strerror(errno));
  }

  try {
    std::ifstream in(attachment.fullPath, std::ios::binary);
    if (!in) throw std::runtime_error("attachment could not be read");
    std::array<char, 64 * 1024> buffer{};
    while (in) {
      in.read(buffer.data(), buffer.size());
      writeAll(fd, buffer.data(), static_cast<size_t>(in.gcount()));
    }
    if (in.bad()) throw std::runtime_error("attachment could not be read");
  } catch (...) {
    ::close(fd);
    ::unlink(dest.c_str());
    throw;
  }
  if (::close(fd) != 0) {
    const int closeErrno = errno;
    ::unlink(dest.c_str());
    throw AttachmentToolError(std::string("writing dest_path failed: ") +
                              std::strerror(closeErrno));
  }
}

}  // namespace wikicore::mcp
