#pragma once

#include "llm/ChatClient.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace wikicore::llm {

struct ChatRequestOptions {
  std::string model;
  std::string reasoningEffort;  // empty: not sent
  int maxOutputTokens = 8192;
  bool stream = false;
};

// POST {api_base}/chat/completions body. `tools` is in Chat Completions
// shape ({type:"function", function:{name, description, parameters}}),
// the shape AgentRuntime and RemoteAgentRuntime build. temperature is
// sent only without a reasoning effort: reasoning models reject it.
nlohmann::json chatCompletionsRequestBody(const std::vector<ChatMessage>& messages,
                                          const nlohmann::json& tools,
                                          const ChatRequestOptions& options);

// POST {api_base}/responses body for the same conversation. System
// messages become `instructions`; assistant tool calls and tool results
// become function_call / function_call_output items; tools are flattened
// and sent with strict = false, because Responses makes function tools
// strict by default and the wiki's schemas have optional parameters.
// store = false: the full history is sent every time and nothing is kept
// on the provider's side.
nlohmann::json responsesRequestBody(const std::vector<ChatMessage>& messages,
                                    const nlohmann::json& tools,
                                    const ChatRequestOptions& options);

}  // namespace wikicore::llm
