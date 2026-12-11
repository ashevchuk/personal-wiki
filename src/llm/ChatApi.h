#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace wikicore::llm {

// The two OpenAI-style wire formats CloudChatClient can speak.
enum class ChatApi { ChatCompletions, Responses };

// Path below api_base: "/chat/completions" or "/responses".
const char* chatApiPath(ChatApi api);
// Config spelling: "chat_completions" or "responses".
const char* chatApiConfigName(ChatApi api);

// A non-200 HTTP answer from the provider. what() is a short, readable
// summary (status, error code, message); body() keeps the raw text for
// classification.
class ChatApiError : public std::runtime_error {
 public:
  ChatApiError(std::string requestLine, int status, std::string body);
  int status() const { return status_; }
  const std::string& body() const { return body_; }

 private:
  int status_;
  std::string body_;
};

// "HTTP 400 (some_code): message", taken from an OpenAI-style
// {"error": {...}} body when there is one, otherwise from the start of the
// raw body with whitespace collapsed.
std::string describeApiError(int status, std::string_view body);

// True when the answer says this endpoint does not exist or is turned off
// for this server, as opposed to a problem with the key, model, quota or
// request. Only such an answer may switch `api = "auto"` to the other API.
bool endpointUnsupported(ChatApi api, int status, std::string_view body);

// True when a 4xx says streaming is not available, so the same request
// without `stream` may still work.
bool streamingUnsupported(int status, std::string_view body);

}  // namespace wikicore::llm
