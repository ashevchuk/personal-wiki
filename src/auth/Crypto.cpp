#include "auth/Crypto.h"
#include "util/SecureRandom.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <array>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace wikicore::auth {

namespace {

std::string toHex(const unsigned char* data, size_t len) {
  std::ostringstream oss;
  oss << std::hex << std::setfill('0');
  for (size_t i = 0; i < len; ++i) {
    oss << std::setw(2) << static_cast<int>(data[i]);
  }
  return oss.str();
}

}  // namespace

std::string randomHexToken() {
  std::array<unsigned char, 32> bytes{};
  wikicore::util::secureRandomBytes(bytes.data(), bytes.size());
  return toHex(bytes.data(), bytes.size());
}

std::string sha256Hex(const std::string& input) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  size_t digestLen = 0;
  if (EVP_Q_digest(nullptr, "SHA256", nullptr, input.data(), input.size(),
                    digest, &digestLen) != 1) {
    throw std::runtime_error("EVP_Q_digest(SHA256) failed");
  }
  return toHex(digest, digestLen);
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  if (a.empty()) return true;  // CRYPTO_memcmp(_, _, 0) is well-defined but
                                // nothing to compare either way
  return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

}  // namespace wikicore::auth
