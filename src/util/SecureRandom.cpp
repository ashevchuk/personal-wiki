#include "util/SecureRandom.h"

#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <system_error>

#include "util/SecureRandomInternal.h"

namespace wikicore::util {
namespace {

class FileDescriptor {
 public:
  FileDescriptor(int fd, int (*closeFn)(void*, int), void* context)
      : fd_(fd), closeFn_(closeFn), context_(context) {}

  ~FileDescriptor() {
    if (fd_ >= 0) {
      closeFn_(context_, fd_);
    }
  }

  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;

  int get() const { return fd_; }

 private:
  int fd_;
  int (*closeFn_)(void*, int);
  void* context_;
};

ssize_t systemGetRandom(void*, void* buffer, std::size_t length,
                        unsigned int flags) {
  return ::getrandom(buffer, length, flags);
}

int systemOpen(void*, const char* path, int flags) {
  return ::open(path, flags);
}

ssize_t systemRead(void*, int fd, void* buffer, std::size_t length) {
  return ::read(fd, buffer, length);
}

int systemClose(void*, int fd) { return ::close(fd); }

void readFromUrandom(unsigned char* buffer, std::size_t length,
                     const detail::SecureRandomOps& ops) {
  int fd;
  do {
    fd = ops.open(ops.context, "/dev/urandom", O_RDONLY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);

  if (fd < 0) {
    throw std::system_error(errno, std::generic_category(),
                            "Failed to open /dev/urandom");
  }

  const FileDescriptor file(fd, ops.close, ops.context);
  std::size_t got = 0;

  while (got < length) {
    const ssize_t n =
        ops.read(ops.context, file.get(), buffer + got, length - got);

    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      throw std::system_error(errno, std::generic_category(),
                              "Failed to read /dev/urandom");
    }

    if (n == 0) {
      throw std::runtime_error("Unexpected end of /dev/urandom");
    }

    got += static_cast<std::size_t>(n);
  }
}

}  // namespace

namespace detail {

void secureRandomBytesWithOps(unsigned char* buffer, std::size_t length,
                              const SecureRandomOps& ops) {
  if (length == 0) {
    return;
  }

  if (buffer == nullptr) {
    throw std::invalid_argument("Random buffer must not be null");
  }

  if (ops.getrandom == nullptr || ops.open == nullptr || ops.read == nullptr ||
      ops.close == nullptr) {
    throw std::invalid_argument("Secure random operations must not be null");
  }

  std::size_t got = 0;

  while (got < length) {
    const ssize_t n = ops.getrandom(ops.context, buffer + got, length - got, 0);

    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }

      if (errno == ENOSYS) {
        readFromUrandom(buffer + got, length - got, ops);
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
  static const detail::SecureRandomOps systemOps{
      nullptr, systemGetRandom, systemOpen, systemRead, systemClose,
  };

  detail::secureRandomBytesWithOps(buffer, length, systemOps);
}

}  // namespace wikicore::util
