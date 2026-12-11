#include "llm/ChatApi.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using wikicore::llm::ChatApi;
using wikicore::llm::ChatApiError;
using wikicore::llm::describeApiError;
using wikicore::llm::endpointUnsupported;
using wikicore::llm::streamingUnsupported;

namespace {

constexpr ChatApi kChat = ChatApi::ChatCompletions;
constexpr ChatApi kResponses = ChatApi::Responses;

}  // namespace

TEST_CASE("endpointUnsupported: Chat Completions turned off in favour of Responses",
          "[ChatApi]") {
  REQUIRE(endpointUnsupported(
      kChat, 400,
      R"({"error":{"message":"Chat Completions is disabled for this API, use /v1/responses",)"
      R"("type":"invalid_request_error","code":"chat_completions_disabled"}})"));
  REQUIRE(endpointUnsupported(
      kChat, 400,
      R"({"error":{"message":"This model is only supported in v1/responses and not in )"
      R"(v1/chat/completions.","type":"invalid_request_error"}})"));
  REQUIRE(endpointUnsupported(
      kChat, 403, R"({"error":"chat completions are not allowed for this key"})"));
}

TEST_CASE("endpointUnsupported: a missing path", "[ChatApi]") {
  REQUIRE(endpointUnsupported(kChat, 404, "<html><body>404 Not Found</body></html>"));
  REQUIRE(endpointUnsupported(
      kResponses, 404,
      R"j({"error":{"message":"Invalid URL (POST /v1/responses)","type":"invalid_request_error"}})j"));
  REQUIRE(endpointUnsupported(kResponses, 405, ""));
  REQUIRE(endpointUnsupported(kChat, 501, "Not Implemented"));
}

TEST_CASE("endpointUnsupported: a problem that switching APIs would not fix", "[ChatApi]") {
  // Unknown model: also a 404 on many servers.
  REQUIRE_FALSE(endpointUnsupported(
      kChat, 404,
      R"({"error":{"message":"The model `x` does not exist","code":"model_not_found"}})"));
  REQUIRE_FALSE(endpointUnsupported(kResponses, 404,
                                    R"({"error":"model \"x\" not found, try pulling it first"})"));
  REQUIRE_FALSE(endpointUnsupported(
      kChat, 400,
      R"({"error":{"message":"Unsupported parameter: 'max_tokens' is not supported with this )"
      R"(model. Use 'max_completion_tokens' instead.","code":"unsupported_parameter"}})"));
  REQUIRE_FALSE(endpointUnsupported(kChat, 401, R"({"error":{"code":"invalid_api_key"}})"));
  REQUIRE_FALSE(endpointUnsupported(
      kChat, 403, R"({"error":{"message":"client not allowed","code":"client_not_allowed"}})"));
  REQUIRE_FALSE(endpointUnsupported(kChat, 429, "chat completions not available right now"));
  REQUIRE_FALSE(endpointUnsupported(kChat, 500, "chat/completions not supported"));
  REQUIRE_FALSE(endpointUnsupported(kChat, 502, ""));
  REQUIRE_FALSE(endpointUnsupported(kChat, 200, ""));
}

TEST_CASE("endpointUnsupported: the text must name the endpoint it was sent to",
          "[ChatApi]") {
  const std::string body =
      R"({"error":{"message":"Chat Completions is disabled, use /v1/responses"}})";
  REQUIRE(endpointUnsupported(kChat, 400, body));
  // Sent to /responses, a message about Chat Completions being off says
  // nothing about /responses itself.
  REQUIRE_FALSE(endpointUnsupported(
      kResponses, 400, R"({"error":{"message":"chat completions disabled"}})"));
  REQUIRE(endpointUnsupported(kResponses, 400,
                              R"({"error":{"message":"The Responses API is not enabled"}})"));
}

TEST_CASE("streamingUnsupported", "[ChatApi]") {
  REQUIRE(streamingUnsupported(400, R"({"error":{"message":"stream is not supported"}})"));
  REQUIRE(streamingUnsupported(422, "Streaming disabled for this model"));
  REQUIRE_FALSE(streamingUnsupported(400, R"({"error":{"message":"bad tools"}})"));
  REQUIRE_FALSE(streamingUnsupported(500, "stream not supported"));
}

TEST_CASE("describeApiError: OpenAI-style error bodies", "[ChatApi]") {
  REQUIRE(describeApiError(400, R"({"error":{"message":"Bad thing","type":"invalid_request_error",)"
                                R"("code":"chat_completions_disabled"}})") ==
          "HTTP 400 (chat_completions_disabled): Bad thing");
  REQUIRE(describeApiError(401, R"({"error":{"message":"No key","type":"auth_error","code":null}})") ==
          "HTTP 401 (auth_error): No key");
  REQUIRE(describeApiError(429, R"({"error":{"code":429,"message":"Slow"}})") ==
          "HTTP 429 (429): Slow");
  REQUIRE(describeApiError(404, R"({"error":"model not found"})") == "HTTP 404: model not found");
}

TEST_CASE("describeApiError: raw bodies are shortened", "[ChatApi]") {
  REQUIRE(describeApiError(502, "") == "HTTP 502");
  REQUIRE(describeApiError(404, "<html>\n  <body>Not   Found</body>\n</html>\n") ==
          "HTTP 404: <html> <body>Not Found</body> </html>");
  const std::string longBody(2000, 'x');
  const std::string described = describeApiError(500, longBody);
  REQUIRE(described.size() < 320);
  REQUIRE(described.substr(described.size() - 3) == "...");
}

TEST_CASE("ChatApiError: what() names the request and keeps the raw body", "[ChatApi]") {
  const ChatApiError e("POST /v1/responses", 401, R"({"error":{"code":"invalid_api_key"}})");
  REQUIRE(std::string(e.what()) == "POST /v1/responses: HTTP 401 (invalid_api_key)");
  REQUIRE(e.status() == 401);
  REQUIRE(e.body() == R"({"error":{"code":"invalid_api_key"}})");
}
