#pragma once

#include <sys/types.h>

#include <cstddef>

namespace wikicore::util {

// Fill a buffer with cryptographically secure random bytes from
// getrandom(2), not std::random_device, whose quality is
// implementation-defined. getrandom() blocks only until the kernel CSPRNG
// is first seeded. Falls back to /dev/urandom where getrandom() is missing
// (ENOSYS, kernels before 3.17) or blocked by a seccomp filter (EPERM).
void secureRandomBytes(unsigned char* buffer, std::size_t length);

namespace detail {

// The system calls secureRandomBytes makes; tests substitute fakes to
// exercise the fallback and error paths without an old kernel.
struct SystemCalls {
  ssize_t (*getrandom)(void* buffer, std::size_t length, unsigned int flags);
  int (*open)(const char* path, int flags);
  ssize_t (*read)(int fd, void* buffer, std::size_t length);
  int (*close)(int fd);
};

void secureRandomBytes(unsigned char* buffer, std::size_t length,
                       const SystemCalls& sys);

}  // namespace detail

}  // namespace wikicore::util
