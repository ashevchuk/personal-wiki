#pragma once

#include <string>

namespace wikicore::util {

// `Content-Disposition: attachment` value for `filename`. Drogon's own
// attachment-name parameter writes the name raw and unquoted, which is
// undefined for non-ASCII bytes. RFC 6266: a quoted ASCII fallback plus the
// RFC 5987 UTF-8 form, which every current browser prefers.
std::string contentDispositionAttachment(const std::string& filename);

}  // namespace wikicore::util
