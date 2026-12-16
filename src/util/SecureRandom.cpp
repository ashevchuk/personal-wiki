#include "util/SecureRandom.h"

#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <system_error>

namespace wikicore::util {
namespace {

bool getrandomUnavailable(int error) {
  return error == ENOSYS || error == EPERM;
}

void readFromUrandom(unsigned char* buffer, std::size_t length,
                     const detail::SystemCalls& sys) {
  int fd;
  do {
    fd = sys.open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);

  if (fd < 0) {
    throw std::system_error(errno, std::generic_category(),
                            "Failed to open /dev/urandom");
  }

  std::size_t got = 0;
  while (got < length) {
    const ssize_t n = sys.read(fd, buffer + got, length - got);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      const int readError = errno;
      sys.close(fd);
      if (n == 0) {
        throw std::runtime_error("Unexpected end of /dev/urandom");
      }
      throw std::system_error(readError, std::generic_category(),
                              "Failed to read /dev/urandom");
    }
    got += static_cast<std::size_t>(n);
  }
  sys.close(fd);
}

}  // namespace

namespace detail {

void secureRandomBytes(unsigned char* buffer, std::size_t length,
                       const SystemCalls& sys) {
  if (length == 0) {
    return;
  }

  if (buffer == nullptr) {
    throw std::invalid_argument("Random buffer must not be null");
  }

  std::size_t got = 0;
  while (got < length) {
    const ssize_t n = sys.getrandom(buffer + got, length - got, 0);

    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (getrandomUnavailable(errno)) {
        readFromUrandom(buffer + got, length - got, sys);
        return;
      }
      throw std::system_error(errno, std::generic_category(),
                              "getrandom() failed");
    }

    if (n == 0) {
      throw std::runtime_error("getrandom() returned no data");
    }

    got += static_cast<std::size_t>(n);
  }
}

}  // namespace detail

void secureRandomBytes(unsigned char* buffer, std::size_t length) {
  static constexpr detail::SystemCalls kSystem{
      ::getrandom,
      // open() is variadic, so it needs a fixed-arity wrapper.
      [](const char* path, int flags) { return ::open(path, flags); },
      ::read,
      ::close,
  };

  detail::secureRandomBytes(buffer, length, kSystem);
}

}  // namespace wikicore::util
