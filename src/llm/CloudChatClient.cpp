#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

#include "llm/CloudChatClient.h"
#include "llm/ChatRequests.h"
#include "llm/ChatStreamParser.h"
#include "llm/ResponsesStreamParser.h"

#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>

namespace wikicore::llm {

namespace {

constexpr const char* kDefaultApiBase = "https://api.openai.com/v1";
constexpr const char* kDefaultModel = "gpt-4.1-mini";
constexpr const char* kCancelled = "cancelled";

constexpr int kConnectTimeoutSeconds = 15;
constexpr int kChatStreamReadTimeoutSeconds = 120;
constexpr int kChatReadTimeoutSeconds = 90;
// Reasoning models on Responses can think for minutes before the first
// output event, and the stream is silent meanwhile.
constexpr int kResponsesReadTimeoutSeconds = 300;

struct ParsedBase {
  std::string origin;
  std::string pathPrefix;
};

ParsedBase parseApiBase(std::string base) {
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  if (base.empty()) {
    base = kDefaultApiBase;
  }

  const auto schemeEnd = base.find("://");
  if (schemeEnd == std::string::npos) {
    throw std::runtime_error(
        "CloudChatClient: llm.api_base must be an absolute http(s) URL (got \"" +
        base + "\")");
  }
  const std::string scheme = base.substr(0, schemeEnd);
  if (scheme != "http" && scheme != "https") {
    throw std::runtime_error(
        "CloudChatClient: llm.api_base must use http or https (got scheme \"" +
        scheme + "\")");
  }
  const std::string rest = base.substr(schemeEnd + 3);
  if (rest.empty()) {
    throw std::runtime_error("CloudChatClient: llm.api_base has no host (got \"" +
                              base + "\")");
  }
  const auto slash = rest.find('/');
  const std::string hostport =
      slash == std::string::npos ? rest : rest.substr(0, slash);
  const std::string pathPrefix =
      slash == std::string::npos ? std::string() : rest.substr(slash);
  if (hostport.empty()) {
    throw std::runtime_error("CloudChatClient: llm.api_base has no host (got \"" +
                              base + "\")");
  }
  return ParsedBase{scheme + "://" + hostport, pathPrefix};
}

std::optional<ChatApi> parseApiSetting(const std::string& api) {
  if (api.empty() || api == "auto") return std::nullopt;
  if (api == "chat_completions") return ChatApi::ChatCompletions;
  if (api == "responses") return ChatApi::Responses;
  throw std::runtime_error("CloudChatClient: llm.api must be \"auto\", \"chat_completions\" or "
                           "\"responses\" (got \"" + api + "\")");
}

ChatApi otherApi(ChatApi api) {
  return api == ChatApi::ChatCompletions ? ChatApi::Responses : ChatApi::ChatCompletions;
}

const char* apiTitle(ChatApi api) {
  return api == ChatApi::ChatCompletions ? "Chat Completions" : "Responses";
}

bool isClientError(int status) { return status >= 400 && status < 500; }

}  // namespace

CloudChatClient::CloudChatClient(CloudChatOptions options)
    : reasoningEffort_(std::move(options.reasoningEffort)),
      userAgent_(std::move(options.userAgent)),
      fixedApi_(parseApiSetting(options.api)),
      log_(std::move(options.log)) {
  if (!options.apiKeyEnv.empty()) {
    const char* key = std::getenv(options.apiKeyEnv.c_str());
    if (key == nullptr || key[0] == '\0') {
      throw std::runtime_error(
          "CloudChatClient: environment variable '" + options.apiKeyEnv +
          "' (named by llm.api_key_env) is not set");
    }
    apiKey_ = key;
  }

  auto parsed = parseApiBase(std::move(options.apiBase));
  origin_ = std::move(parsed.origin);
  pathPrefix_ = std::move(parsed.pathPrefix);
  model_ = options.model.empty() ? kDefaultModel : std::move(options.model);
}

void CloudChatClient::cancel() {
  stopRequested_.store(true);
  std::lock_guard<std::mutex> lock(requestMu_);
  if (auto* client = static_cast<httplib::Client*>(activeClient_)) {
    client->stop();
  }
}

void CloudChatClient::log(ChatLogLevel level, const std::string& message) const {
  if (log_) log_(level, message);
}

std::string CloudChatClient::requestLine(ChatApi api) const {
  return "POST " + pathPrefix_ + chatApiPath(api);
}

void CloudChatClient::remember(ChatApi api, const std::string& reason) {
  std::lock_guard<std::mutex> lock(detectMu_);
  if (detectedApi_ == api) return;
  detectedApi_ = api;
  std::string message = std::string("llm: using the ") + apiTitle(api) + " API (" +
                        requestLine(api) + ")";
  if (!reason.empty()) message += " because " + reason;
  log(ChatLogLevel::Info, message);
}

ChatCompletion CloudChatClient::complete(const std::vector<ChatMessage>& messages,
                                         const nlohmann::json& tools,
                                         const ChatDeltaFn& onDelta) {
  // Reset once per call, not per HTTP attempt, so a Stop between a failed
  // attempt and its retry is not lost.
  stopRequested_.store(false);
  try {
    if (fixedApi_) return attempt(*fixedApi_, messages, tools, onDelta);
    return completeAuto(messages, tools, onDelta);
  } catch (const std::exception& e) {
    if (!stopRequested_.load()) {
      log(ChatLogLevel::Warning, std::string("llm request failed: ") + e.what());
    }
    throw;
  }
}

ChatCompletion CloudChatClient::completeAuto(const std::vector<ChatMessage>& messages,
                                             const nlohmann::json& tools,
                                             const ChatDeltaFn& onDelta) {
  ChatApi first = ChatApi::ChatCompletions;
  {
    std::lock_guard<std::mutex> lock(detectMu_);
    if (detectedApi_) first = *detectedApi_;
  }

  std::string firstFailure;
  try {
    ChatCompletion out = attempt(first, messages, tools, onDelta);
    remember(first, "");
    return out;
  } catch (const ChatApiError& e) {
    if (!endpointUnsupported(first, e.status(), e.body())) throw;
    firstFailure = e.what();
  }

  const ChatApi second = otherApi(first);
  try {
    ChatCompletion out = attempt(second, messages, tools, onDelta);
    remember(second, firstFailure);
    return out;
  } catch (const ChatApiError& e) {
    // The first endpoint said it isn't there; if the second one at least
    // exists, keep using it, so the next request shows its own error
    // without another round trip to the first.
    if (endpointUnsupported(second, e.status(), e.body())) {
      throw std::runtime_error(
          "neither Chat Completions nor Responses is available at llm.api_base: " +
          firstFailure + "; " + e.what());
    }
    remember(second, firstFailure);
    throw std::runtime_error(firstFailure + "; then " + e.what());
  } catch (const std::exception& e) {
    if (stopRequested_.load()) throw;
    throw std::runtime_error(firstFailure + "; then " + e.what());
  }
}

ChatCompletion CloudChatClient::attempt(ChatApi api, const std::vector<ChatMessage>& messages,
                                        const nlohmann::json& tools,
                                        const ChatDeltaFn& onDelta) {
  try {
    return send(api, /*stream=*/true, messages, tools, onDelta);
  } catch (const ChatApiError& e) {
    if (!isClientError(e.status())) throw;
    if (endpointUnsupported(api, e.status(), e.body())) throw;
    // Chat Completions: some OpenAI-compatible servers reject `stream`
    // with a 4xx that doesn't say so, so any 4xx gets one plain retry.
    // Responses: only when the error says streaming is the problem.
    if (api == ChatApi::Responses && !streamingUnsupported(e.status(), e.body())) throw;
    return send(api, /*stream=*/false, messages, tools, onDelta);
  }
}

ChatCompletion CloudChatClient::send(ChatApi api, bool stream,
                                     const std::vector<ChatMessage>& messages,
                                     const nlohmann::json& tools,
                                     const ChatDeltaFn& onDelta) {
  if (stopRequested_.load()) throw std::runtime_error(kCancelled);

  ChatRequestOptions options;
  options.model = model_;
  options.reasoningEffort = reasoningEffort_;
  options.stream = stream;
  const nlohmann::json body = api == ChatApi::ChatCompletions
                                  ? chatCompletionsRequestBody(messages, tools, options)
                                  : responsesRequestBody(messages, tools, options);

  httplib::Client client(origin_);
  if (!apiKey_.empty()) {
    client.set_bearer_token_auth(apiKey_);
  }
  client.set_connection_timeout(kConnectTimeoutSeconds);
  if (api == ChatApi::Responses) {
    client.set_read_timeout(kResponsesReadTimeoutSeconds);
  } else {
    client.set_read_timeout(stream ? kChatStreamReadTimeoutSeconds : kChatReadTimeoutSeconds);
  }

  ChatStreamParser chatParser;
  ResponsesStreamParser responsesParser;
  const ChatDeltaFn streamDelta = stream ? onDelta : ChatDeltaFn{};
  std::string errorBody;
  int status = 0;
  std::exception_ptr eptr;

  httplib::Request req;
  req.method = "POST";
  req.path = pathPrefix_ + chatApiPath(api);
  req.body = body.dump();
  req.set_header("Content-Type", "application/json");
  if (!userAgent_.empty()) req.set_header("User-Agent", userAgent_);
  if (stream) req.set_header("Accept", "text/event-stream");
  req.response_handler = [&](const httplib::Response& res) {
    status = res.status;
    return true;
  };
  req.content_receiver = [&](const char* data, size_t len, uint64_t, uint64_t) {
    if (stopRequested_.load()) return false;
    if (status != 0 && status != 200) {
      errorBody.append(data, len);
      return true;
    }
    try {
      const std::string_view bytes(data, len);
      if (api == ChatApi::ChatCompletions) chatParser.feed(bytes, streamDelta);
      else responsesParser.feed(bytes, streamDelta);
    } catch (...) {
      eptr = std::current_exception();
      return false;
    }
    return true;
  };

  {
    std::lock_guard<std::mutex> lock(requestMu_);
    if (stopRequested_.load()) {
      throw std::runtime_error(kCancelled);
    }
    activeClient_ = &client;
  }
  const auto res = client.send(req);
  {
    std::lock_guard<std::mutex> lock(requestMu_);
    activeClient_ = nullptr;
  }
  if (eptr) std::rethrow_exception(eptr);
  if (stopRequested_.load() || res.error() == httplib::Error::Canceled) {
    throw std::runtime_error(kCancelled);
  }
  if (res.error() != httplib::Error::Success) {
    throw std::runtime_error(requestLine(api) + ": HTTP request failed (" +
                             httplib::to_string(res.error()) + ")");
  }
  const int httpStatus = status != 0 ? status : (res ? res->status : 0);
  if (httpStatus != 200) {
    if (errorBody.empty() && res) errorBody = res->body;
    throw ChatApiError(requestLine(api), httpStatus, std::move(errorBody));
  }
  ChatCompletion out;
  try {
    out = api == ChatApi::ChatCompletions ? chatParser.finish(streamDelta)
                                          : responsesParser.finish(streamDelta);
  } catch (const nlohmann::json::exception& e) {
    throw std::runtime_error(requestLine(api) + ": failed to parse response: " + e.what());
  }
  if (!stream && onDelta && !out.content.empty() && out.toolCalls.empty()) {
    onDelta(out.content);
  }
  return out;
}

}  // namespace wikicore::llm
