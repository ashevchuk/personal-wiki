#include "llm/ChatApi.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <initializer_list>

namespace wikicore::llm {

namespace {

constexpr std::size_t kMaxRawExcerpt = 300;

std::string lowercase(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool containsAny(const std::string& haystack, std::initializer_list<std::string_view> needles) {
  return std::any_of(needles.begin(), needles.end(), [&](std::string_view n) {
    return haystack.find(n) != std::string::npos;
  });
}

bool saysUnavailable(const std::string& lower) {
  return containsAny(lower, {"disabled", "not supported", "unsupported", "not allowed",
                             "not available", "not enabled", "only supported",
                             "does not support", "doesn't support"});
}

bool mentionsEndpoint(ChatApi api, const std::string& lower) {
  if (api == ChatApi::ChatCompletions) {
    return containsAny(lower, {"chat/completions", "chat_completions", "chat completions",
                               "chat.completions", "chatcompletions"});
  }
  return containsAny(lower, {"/responses", "responses api", "responses endpoint",
                             "responses_api"});
}

std::string collapseWhitespace(std::string_view s) {
  std::string out;
  bool pendingSpace = false;
  for (const char c : s) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      pendingSpace = !out.empty();
      continue;
    }
    if (pendingSpace) out.push_back(' ');
    pendingSpace = false;
    out.push_back(c);
  }
  return out;
}

std::string excerpt(std::string_view raw) {
  std::string text = collapseWhitespace(raw);
  if (text.size() > kMaxRawExcerpt) {
    text.resize(kMaxRawExcerpt);
    text += "...";
  }
  return text;
}

std::string jsonScalar(const nlohmann::json& v) {
  if (v.is_string()) return v.get<std::string>();
  if (v.is_number() || v.is_boolean()) return v.dump();
  return {};
}

}  // namespace

const char* chatApiPath(ChatApi api) {
  return api == ChatApi::ChatCompletions ? "/chat/completions" : "/responses";
}

const char* chatApiConfigName(ChatApi api) {
  return api == ChatApi::ChatCompletions ? "chat_completions" : "responses";
}

ChatApiError::ChatApiError(std::string requestLine, int status, std::string body)
    : std::runtime_error(requestLine + ": " + describeApiError(status, body)),
      status_(status),
      body_(std::move(body)) {}

std::string describeApiError(int status, std::string_view body) {
  std::string out = "HTTP " + std::to_string(status);
  const auto parsed = nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false);
  if (parsed.is_object() && parsed.contains("error")) {
    const auto& err = parsed["error"];
    std::string code;
    std::string message;
    if (err.is_object()) {
      if (err.contains("code")) code = jsonScalar(err["code"]);
      if (code.empty() && err.contains("type")) code = jsonScalar(err["type"]);
      if (err.contains("message")) message = jsonScalar(err["message"]);
    } else {
      message = jsonScalar(err);
    }
    if (!code.empty()) out += " (" + code + ")";
    if (!message.empty()) out += ": " + excerpt(message);
    return out;
  }
  const std::string text = excerpt(body);
  if (!text.empty()) out += ": " + text;
  return out;
}

bool endpointUnsupported(ChatApi api, int status, std::string_view body) {
  const std::string lower = lowercase(body);
  if (status == 405 || status == 501) return true;
  // A 404 is also how many servers report an unknown model; only a 404
  // that doesn't talk about a model means the path itself is missing.
  if (status == 404) return lower.find("model") == std::string::npos;
  // A bad key or a rate limit is never about the endpoint, whatever the
  // text says.
  if (status < 400 || status >= 500 || status == 401 || status == 429) return false;
  return mentionsEndpoint(api, lower) && saysUnavailable(lower);
}

bool streamingUnsupported(int status, std::string_view body) {
  if (status < 400 || status >= 500) return false;
  const std::string lower = lowercase(body);
  return lower.find("stream") != std::string::npos && saysUnavailable(lower);
}

}  // namespace wikicore::llm
