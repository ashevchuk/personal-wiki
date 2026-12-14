#pragma once

#include <sys/types.h>

#include <cstddef>

namespace wikicore::util::detail {

struct SecureRandomOps {
  void* context;
  ssize_t (*getrandom)(void* context, void* buffer, std::size_t length,
                       unsigned int flags);
  int (*open)(void* context, const char* path, int flags);
  ssize_t (*read)(void* context, int fd, void* buffer, std::size_t length);
  int (*close)(void* context, int fd);
};

// Internal entry point used to test secureRandomBytes with simulated system
// calls.
void secureRandomBytesWithOps(unsigned char* buffer, std::size_t length,
                              const SecureRandomOps& ops);

}  // namespace wikicore::util::detail
