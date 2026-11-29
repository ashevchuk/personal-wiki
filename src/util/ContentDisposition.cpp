#include "util/ContentDisposition.h"

#include <cctype>

namespace wikicore::util {

std::string contentDispositionAttachment(const std::string& filename) {
  std::string asciiFallback;
  std::string encoded;
  constexpr char kHex[] = "0123456789ABCDEF";
  for (const char ch : filename) {
    const auto c = static_cast<unsigned char>(ch);
    const bool unreserved = std::isalnum(c) || c == '.' || c == '-' || c == '_';
    asciiFallback += unreserved ? ch : '_';
    if (unreserved) {
      encoded += ch;
    } else {
      encoded += '%';
      encoded += kHex[c >> 4];
      encoded += kHex[c & 0x0F];
    }
  }
  return "attachment; filename=\"" + asciiFallback + "\"; filename*=UTF-8''" + encoded;
}

}  // namespace wikicore::util
