#include "util/ApiBase.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <stdexcept>

using Catch::Matchers::Equals;
using wikicore::util::parseApiBase;

namespace {
constexpr const char* kDefault = "https://api.example.com/v1";
constexpr const char* kLabel = "Test: x.api_base";
}  // namespace

TEST_CASE("parseApiBase splits origin and path prefix", "[ApiBase]") {
  const auto base = parseApiBase("http://127.0.0.1:8080/proxy/v1", kDefault, kLabel);
  REQUIRE(base.origin == "http://127.0.0.1:8080");
  REQUIRE(base.pathPrefix == "/proxy/v1");
  REQUIRE(base.normalized == "http://127.0.0.1:8080/proxy/v1");
}

TEST_CASE("parseApiBase drops trailing slashes and accepts a bare origin", "[ApiBase]") {
  const auto base = parseApiBase("https://example.com//", kDefault, kLabel);
  REQUIRE(base.origin == "https://example.com");
  REQUIRE(base.pathPrefix.empty());
  REQUIRE(base.normalized == "https://example.com");
}

TEST_CASE("parseApiBase uses the default for an empty base", "[ApiBase]") {
  for (const char* empty : {"", "/", "//"}) {
    const auto base = parseApiBase(empty, kDefault, kLabel);
    REQUIRE(base.origin == "https://api.example.com");
    REQUIRE(base.pathPrefix == "/v1");
    REQUIRE(base.normalized == kDefault);
  }
}

TEST_CASE("parseApiBase refuses a base that is not an absolute http(s) URL with a host",
          "[ApiBase]") {
  REQUIRE_THROWS_WITH(parseApiBase("example.com", kDefault, kLabel),
                      Equals("Test: x.api_base must be an absolute http(s) URL "
                             "(got \"example.com\")"));
  REQUIRE_THROWS_WITH(parseApiBase("file:///etc/passwd", kDefault, kLabel),
                      Equals("Test: x.api_base must use http or https (got scheme \"file\")"));
  REQUIRE_THROWS_WITH(parseApiBase("http:///v1", kDefault, kLabel),
                      Equals("Test: x.api_base has no host (got \"http:///v1\")"));
}
