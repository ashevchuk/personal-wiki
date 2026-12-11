#include "llm/ChatRequests.h"

namespace wikicore::llm {

namespace {

constexpr double kChatTemperature = 0.3;

nlohmann::json chatMessageJson(const ChatMessage& msg) {
  nlohmann::json j;
  j["role"] = msg.role;
  if (msg.role == "tool") {
    j["tool_call_id"] = msg.toolCallId;
    j["content"] = msg.content;
    return j;
  }
  if (!msg.toolCalls.empty()) {
    nlohmann::json calls = nlohmann::json::array();
    for (const auto& call : msg.toolCalls) {
      calls.push_back({{"id", call.id},
                       {"type", "function"},
                       {"function", {{"name", call.name}, {"arguments", call.arguments}}}});
    }
    j["tool_calls"] = calls;
    if (!msg.content.empty()) j["content"] = msg.content;
    else j["content"] = nullptr;
    return j;
  }
  j["content"] = msg.content;
  return j;
}

nlohmann::json responsesTool(const nlohmann::json& chatTool) {
  if (!chatTool.contains("function") || !chatTool["function"].is_object()) return chatTool;
  const auto& fn = chatTool["function"];
  nlohmann::json out = {{"type", "function"}, {"name", fn.value("name", "")}};
  if (fn.contains("description")) out["description"] = fn["description"];
  out["parameters"] =
      fn.contains("parameters") ? fn["parameters"] : nlohmann::json{{"type", "object"}};
  out["strict"] = false;
  return out;
}

}  // namespace

nlohmann::json chatCompletionsRequestBody(const std::vector<ChatMessage>& messages,
                                          const nlohmann::json& tools,
                                          const ChatRequestOptions& options) {
  nlohmann::json msgs = nlohmann::json::array();
  for (const auto& msg : messages) msgs.push_back(chatMessageJson(msg));

  nlohmann::json body;
  body["model"] = options.model;
  body["max_tokens"] = options.maxOutputTokens;
  if (options.reasoningEffort.empty()) {
    body["temperature"] = kChatTemperature;
  } else {
    body["reasoning_effort"] = options.reasoningEffort;
  }
  body["messages"] = msgs;
  if (!tools.is_null() && !tools.empty()) body["tools"] = tools;
  if (options.stream) body["stream"] = true;
  return body;
}

nlohmann::json responsesRequestBody(const std::vector<ChatMessage>& messages,
                                    const nlohmann::json& tools,
                                    const ChatRequestOptions& options) {
  std::string instructions;
  nlohmann::json input = nlohmann::json::array();
  for (const auto& msg : messages) {
    if (msg.role == "system") {
      if (msg.content.empty()) continue;
      if (!instructions.empty()) instructions += "\n\n";
      instructions += msg.content;
    } else if (msg.role == "tool") {
      input.push_back({{"type", "function_call_output"},
                       {"call_id", msg.toolCallId},
                       {"output", msg.content}});
    } else if (msg.role == "assistant") {
      if (!msg.content.empty()) {
        input.push_back({{"role", "assistant"}, {"content", msg.content}});
      }
      for (const auto& call : msg.toolCalls) {
        input.push_back({{"type", "function_call"},
                         {"call_id", call.id},
                         {"name", call.name},
                         {"arguments", call.arguments}});
      }
    } else {
      input.push_back({{"role", msg.role}, {"content", msg.content}});
    }
  }

  nlohmann::json body;
  body["model"] = options.model;
  if (!instructions.empty()) body["instructions"] = instructions;
  body["input"] = input;
  if (!tools.is_null() && !tools.empty()) {
    nlohmann::json flat = nlohmann::json::array();
    for (const auto& tool : tools) flat.push_back(responsesTool(tool));
    body["tools"] = flat;
  }
  body["max_output_tokens"] = options.maxOutputTokens;
  body["store"] = false;
  if (!options.reasoningEffort.empty()) {
    body["reasoning"] = {{"effort", options.reasoningEffort}};
  }
  if (options.stream) body["stream"] = true;
  return body;
}

}  // namespace wikicore::llm
