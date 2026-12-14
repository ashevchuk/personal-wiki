#pragma once

#include <cstddef>

namespace wikicore::util {

// Fill a buffer with cryptographically secure random bytes.
void secureRandomBytes(unsigned char* buffer, std::size_t length);

}  // namespace wikicore::util
