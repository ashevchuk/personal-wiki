#include "auth/PasswordHasher.h"

#include "util/SecureRandom.h"

#include <argon2.h>

#include <array>
#include <stdexcept>
#include <vector>

namespace wikicore::auth {

namespace {

constexpr uint32_t kTimeCost = 2;         // iterations
constexpr uint32_t kMemoryCostKiB = 19456;  // ~19 MiB
constexpr uint32_t kParallelism = 1;
constexpr size_t kSaltLen = 16;
constexpr size_t kHashLen = 32;

std::array<uint8_t, kSaltLen> randomSalt() {
  std::array<uint8_t, kSaltLen> salt{};
  wikicore::util::secureRandomBytes(salt.data(), salt.size());
  return salt;
}

}  // namespace

std::string newPasswordProblem(const std::string& password) {
  if (password.size() > kMaxPasswordBytes) {
    return "password must be at most " + std::to_string(kMaxPasswordBytes) + " bytes";
  }
  size_t characters = 0;
  for (unsigned char c : password) {
    if ((c & 0xC0) != 0x80) ++characters;
  }
  if (characters < kMinPasswordLength) {
    return "password must be at least " + std::to_string(kMinPasswordLength) + " characters";
  }
  return {};
}

std::string PasswordHasher::hash(const std::string& plaintextPassword) {
  const auto salt = randomSalt();

  const size_t encodedLen = argon2_encodedlen(
      kTimeCost, kMemoryCostKiB, kParallelism, static_cast<uint32_t>(kSaltLen),
      static_cast<uint32_t>(kHashLen), Argon2_id);
  std::vector<char> encoded(encodedLen);

  const int rc = argon2id_hash_encoded(
      kTimeCost, kMemoryCostKiB, kParallelism, plaintextPassword.data(),
      plaintextPassword.size(), salt.data(), salt.size(), kHashLen,
      encoded.data(), encoded.size());
  if (rc != ARGON2_OK) {
    throw std::runtime_error(std::string("argon2id_hash_encoded failed: ") +
                              argon2_error_message(rc));
  }

  return std::string(encoded.data());  // encoded is NUL-terminated
}

bool PasswordHasher::verify(const std::string& encodedHash,
                             const std::string& plaintextPassword) {
  const int rc = argon2id_verify(encodedHash.c_str(), plaintextPassword.data(),
                                  plaintextPassword.size());
  return rc == ARGON2_OK;
}

}  // namespace wikicore::auth
