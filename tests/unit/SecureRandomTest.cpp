#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <cstring>
#include <string>
#include <system_error>
#include <vector>

#include "util/SecureRandom.h"

using namespace wikicore::util;

namespace {

struct MockStep {
  ssize_t result;
  int error;
  unsigned char value;
};

// The system calls are plain function pointers, so the fakes reach the
// test's source through this pointer; it is set for one source's lifetime.
class FakeRandomSource;
FakeRandomSource* g_source = nullptr;

class FakeRandomSource {
 public:
  std::vector<MockStep> randomSteps;
  std::vector<MockStep> readSteps;
  std::vector<MockStep> openSteps;

  std::size_t randomIndex = 0;
  std::size_t readIndex = 0;
  std::size_t openIndex = 0;

  int openCalls = 0;
  int readCalls = 0;
  int closeCalls = 0;

  FakeRandomSource() { g_source = this; }
  ~FakeRandomSource() { g_source = nullptr; }
  FakeRandomSource(const FakeRandomSource&) = delete;
  FakeRandomSource& operator=(const FakeRandomSource&) = delete;

  detail::SystemCalls ops() const { return {getRandom, open, read, close}; }

 private:
  static FakeRandomSource& current() {
    REQUIRE(g_source != nullptr);
    return *g_source;
  }

  static ssize_t getRandom(void* buffer, std::size_t length,
                           unsigned int flags) {
    auto& source = current();

    REQUIRE(flags == 0);
    REQUIRE(source.randomIndex < source.randomSteps.size());

    const MockStep step = source.randomSteps[source.randomIndex++];

    if (step.result < 0) {
      errno = step.error;
      return -1;
    }

    REQUIRE(static_cast<std::size_t>(step.result) <= length);
    std::memset(buffer, step.value, static_cast<std::size_t>(step.result));
    return step.result;
  }

  static int open(const char* path, int flags) {
    auto& source = current();

    REQUIRE(std::string(path) == "/dev/urandom");
    REQUIRE(flags != 0);
    REQUIRE(source.openIndex < source.openSteps.size());

    ++source.openCalls;

    const MockStep step = source.openSteps[source.openIndex++];

    if (step.result < 0) {
      errno = step.error;
      return -1;
    }

    return static_cast<int>(step.result);
  }

  static ssize_t read(int fd, void* buffer, std::size_t length) {
    auto& source = current();

    REQUIRE(fd == 42);
    REQUIRE(source.readIndex < source.readSteps.size());

    ++source.readCalls;

    const MockStep step = source.readSteps[source.readIndex++];

    if (step.result < 0) {
      errno = step.error;
      return -1;
    }

    REQUIRE(static_cast<std::size_t>(step.result) <= length);
    std::memset(buffer, step.value, static_cast<std::size_t>(step.result));
    return step.result;
  }

  static int close(int fd) {
    auto& source = current();

    REQUIRE(fd == 42);
    ++source.closeCalls;
    return 0;
  }
};

}  // namespace

TEST_CASE(
    "SecureRandom falls back to /dev/urandom when getrandom is "
    "unavailable",
    "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.readSteps = {{8, 0, 0x42}};
  source.openSteps = {{42, 0, 0}};

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.openCalls == 1);
  REQUIRE(source.readCalls == 1);
  REQUIRE(source.closeCalls == 1);

  for (const unsigned char byte : buffer) {
    REQUIRE(byte == 0x42);
  }
}

TEST_CASE(
    "SecureRandom falls back to /dev/urandom when seccomp blocks getrandom",
    "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, EPERM, 0}};
  source.readSteps = {{8, 0, 0x44}};
  source.openSteps = {{42, 0, 0}};

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.openCalls == 1);
  REQUIRE(source.closeCalls == 1);

  for (const unsigned char byte : buffer) {
    REQUIRE(byte == 0x44);
  }
}

TEST_CASE("SecureRandom preserves bytes already read before falling back",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {
      {3, 0, 0x11},
      {-1, ENOSYS, 0},
  };
  source.readSteps = {{5, 0, 0x22}};
  source.openSteps = {{42, 0, 0}};

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.openCalls == 1);
  REQUIRE(source.closeCalls == 1);

  for (std::size_t i = 0; i < 3; ++i) {
    REQUIRE(buffer[i] == 0x11);
  }

  for (std::size_t i = 3; i < sizeof(buffer); ++i) {
    REQUIRE(buffer[i] == 0x22);
  }
}

TEST_CASE("SecureRandom retries getrandom after EINTR", "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {
      {-1, EINTR, 0},
      {8, 0, 0x33},
  };

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.randomIndex == 2);
  REQUIRE(source.openCalls == 0);

  for (const unsigned char byte : buffer) {
    REQUIRE(byte == 0x33);
  }
}

TEST_CASE("SecureRandom propagates unexpected getrandom errors",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, EIO, 0}};

  unsigned char buffer[8]{};
  std::error_code error;

  try {
    detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());
  } catch (const std::system_error& e) {
    error = e.code();
  }

  REQUIRE(error == std::error_code(EIO, std::generic_category()));
  REQUIRE(source.openCalls == 0);
  REQUIRE(source.closeCalls == 0);
}

TEST_CASE("SecureRandom propagates /dev/urandom open errors",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {{-1, EACCES, 0}};

  unsigned char buffer[8]{};
  std::error_code error;

  try {
    detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());
  } catch (const std::system_error& e) {
    error = e.code();
  }

  REQUIRE(error == std::error_code(EACCES, std::generic_category()));
  REQUIRE(source.openCalls == 1);
  REQUIRE(source.readCalls == 0);
  REQUIRE(source.closeCalls == 0);
}

TEST_CASE("SecureRandom retries opening /dev/urandom after EINTR",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {
      {-1, EINTR, 0},
      {42, 0, 0},
  };
  source.readSteps = {{8, 0, 0x55}};

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.openCalls == 2);
  REQUIRE(source.openIndex == 2);
  REQUIRE(source.readCalls == 1);
  REQUIRE(source.closeCalls == 1);

  for (const unsigned char byte : buffer) {
    REQUIRE(byte == 0x55);
  }
}

TEST_CASE("SecureRandom handles partial reads from /dev/urandom",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {{42, 0, 0}};
  source.readSteps = {
      {3, 0, 0x11},
      {5, 0, 0x22},
  };

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.readCalls == 2);
  REQUIRE(source.closeCalls == 1);

  for (std::size_t i = 0; i < 3; ++i) {
    REQUIRE(buffer[i] == 0x11);
  }

  for (std::size_t i = 3; i < sizeof(buffer); ++i) {
    REQUIRE(buffer[i] == 0x22);
  }
}

TEST_CASE("SecureRandom retries reading /dev/urandom after EINTR",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {{42, 0, 0}};
  source.readSteps = {
      {-1, EINTR, 0},
      {8, 0, 0x33},
  };

  unsigned char buffer[8]{};
  detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());

  REQUIRE(source.readCalls == 2);
  REQUIRE(source.closeCalls == 1);

  for (const unsigned char byte : buffer) {
    REQUIRE(byte == 0x33);
  }
}

TEST_CASE("SecureRandom rejects an empty /dev/urandom read result",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {{42, 0, 0}};
  source.readSteps = {{0, 0, 0}};

  unsigned char buffer[8]{};

  REQUIRE_THROWS_AS(
      detail::secureRandomBytes(buffer, sizeof(buffer), source.ops()),
      std::runtime_error);

  REQUIRE(source.readCalls == 1);
  REQUIRE(source.closeCalls == 1);
}

TEST_CASE("SecureRandom propagates /dev/urandom read errors and closes it",
          "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{-1, ENOSYS, 0}};
  source.openSteps = {{42, 0, 0}};
  source.readSteps = {{-1, EIO, 0}};

  unsigned char buffer[8]{};
  std::error_code error;

  try {
    detail::secureRandomBytes(buffer, sizeof(buffer), source.ops());
  } catch (const std::system_error& e) {
    error = e.code();
  }

  REQUIRE(error == std::error_code(EIO, std::generic_category()));
  REQUIRE(source.readCalls == 1);
  REQUIRE(source.closeCalls == 1);
}

TEST_CASE("SecureRandom rejects an empty getrandom result", "[SecureRandom]") {
  FakeRandomSource source;
  source.randomSteps = {{0, 0, 0}};

  unsigned char buffer[8]{};

  REQUIRE_THROWS_AS(
      detail::secureRandomBytes(buffer, sizeof(buffer), source.ops()),
      std::runtime_error);

  REQUIRE(source.openCalls == 0);
}
