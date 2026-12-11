#pragma once

#include "llm/ChatApi.h"
#include "llm/ChatClient.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace wikicore::llm {

enum class ChatLogLevel { Info, Warning };
using ChatLogFn = std::function<void(ChatLogLevel, const std::string&)>;

struct CloudChatOptions {
  std::string apiKeyEnv;
  std::string apiBase;
  std::string model;
  // "auto" | "chat_completions" | "responses"; empty means "auto".
  std::string api;
  std::string reasoningEffort;
  std::string userAgent;  // empty: no User-Agent header
  ChatLogFn log;
};

// OpenAI-style chat over HTTP: POST {api_base}/chat/completions or
// POST {api_base}/responses. Claude works when api_base is
// https://api.anthropic.com/v1 and the key is Anthropic's — that host's
// compatibility layer speaks Chat Completions. The wiki never attaches
// MCP; tools are function schemas in the request.
//
// With api = "auto", the first request goes to Chat Completions. Only an
// answer saying that endpoint is missing or turned off
// (endpointUnsupported) makes it try Responses; whichever works is kept
// until restart. Every failure except a cancel is passed to `log`.
class CloudChatClient : public ChatClient {
 public:
  explicit CloudChatClient(CloudChatOptions options);

  ChatCompletion complete(const std::vector<ChatMessage>& messages,
                          const nlohmann::json& tools,
                          const ChatDeltaFn& onDelta) override;
  void cancel() override;

 private:
  ChatCompletion completeAuto(const std::vector<ChatMessage>& messages,
                              const nlohmann::json& tools, const ChatDeltaFn& onDelta);
  ChatCompletion attempt(ChatApi api, const std::vector<ChatMessage>& messages,
                         const nlohmann::json& tools, const ChatDeltaFn& onDelta);
  ChatCompletion send(ChatApi api, bool stream, const std::vector<ChatMessage>& messages,
                      const nlohmann::json& tools, const ChatDeltaFn& onDelta);
  void remember(ChatApi api, const std::string& reason);
  void log(ChatLogLevel level, const std::string& message) const;
  std::string requestLine(ChatApi api) const;

  std::string origin_;
  std::string pathPrefix_;
  std::string model_;
  std::string apiKey_;
  std::string reasoningEffort_;
  std::string userAgent_;
  std::optional<ChatApi> fixedApi_;  // unset: auto
  ChatLogFn log_;

  std::mutex detectMu_;
  std::optional<ChatApi> detectedApi_;

  std::mutex requestMu_;
  std::atomic<bool> stopRequested_{false};
  void* activeClient_ = nullptr;  // httplib::Client*, only while a request is in flight
};

}  // namespace wikicore::llm
