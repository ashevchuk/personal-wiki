#pragma once

#include "llm/ChatClient.h"

#include <map>
#include <string>
#include <string_view>

namespace wikicore::llm {

// Assembles an OpenAI Responses API SSE stream into one ChatCompletion.
// Each event's `data:` is a JSON object whose `type` names the event
// (`event:` lines are not needed and are ignored). The stream ends with
// response.completed / response.incomplete; response.failed and `error`
// throw. A provider that ignores `stream: true` and returns one response
// object is accepted in finish(), like ChatStreamParser.
//
// Function calls are keyed by output_index. ToolCall::id is the item's
// call_id, because function_call_output items must refer to it. Reasoning
// items are not kept.
class ResponsesStreamParser {
 public:
  void feed(std::string_view bytes, const ChatDeltaFn& onDelta);
  ChatCompletion finish(const ChatDeltaFn& onDelta);

  // Parses a whole response object (a non-streaming body, or the
  // `response` of a terminal event). Throws on a failed response.
  static ChatCompletion parseResponse(const nlohmann::json& response);

 private:
  void consumeEvent(std::string_view event, const ChatDeltaFn& onDelta);
  void applyEvent(const nlohmann::json& event, const ChatDeltaFn& onDelta);
  void applyFunctionCallItem(int outputIndex, const nlohmann::json& item, bool final);
  void applyTerminalResponse(const nlohmann::json& response, const ChatDeltaFn& onDelta);
  void appendText(const std::string& piece, const ChatDeltaFn& onDelta);

  std::string buffer_;
  std::string text_;
  std::map<int, ToolCall> calls_;
  std::string finishReason_;
  bool sawSse_ = false;
  bool sawTextDelta_ = false;
};

}  // namespace wikicore::llm
