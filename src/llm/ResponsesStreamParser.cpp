#include "llm/ResponsesStreamParser.h"

#include <stdexcept>

namespace wikicore::llm {

namespace {

std::string_view trimLeft(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  return s;
}

std::string stringField(const nlohmann::json& obj, const char* key) {
  if (!obj.is_object() || !obj.contains(key) || !obj[key].is_string()) return {};
  return obj[key].get<std::string>();
}

// "code: message" from an OpenAI-style error object (or a plain string).
std::string errorText(const nlohmann::json& err) {
  if (err.is_string()) return err.get<std::string>();
  if (!err.is_object()) return err.dump();
  std::string code = stringField(err, "code");
  if (code.empty()) code = stringField(err, "type");
  const std::string message = stringField(err, "message");
  if (code.empty()) return message.empty() ? err.dump() : message;
  return message.empty() ? code : code + ": " + message;
}

[[noreturn]] void throwApiError(const std::string& detail) {
  throw std::runtime_error("LLM API error: " + (detail.empty() ? "request failed" : detail));
}

std::string argumentsOf(const nlohmann::json& item) {
  if (!item.contains("arguments")) return {};
  const auto& args = item["arguments"];
  if (args.is_string()) return args.get<std::string>();
  if (args.is_null()) return {};
  return args.dump();
}

ToolCall functionCall(const nlohmann::json& item) {
  ToolCall tc;
  tc.id = stringField(item, "call_id");
  if (tc.id.empty()) tc.id = stringField(item, "id");
  tc.name = stringField(item, "name");
  tc.arguments = argumentsOf(item);
  return tc;
}

std::string messageText(const nlohmann::json& item) {
  if (!item.contains("content")) return {};
  const auto& content = item["content"];
  if (content.is_string()) return content.get<std::string>();
  if (!content.is_array()) return {};
  std::string text;
  for (const auto& part : content) {
    const std::string type = stringField(part, "type");
    if (type == "output_text" || type == "text") text += stringField(part, "text");
    else if (type == "refusal") text += stringField(part, "refusal");
  }
  return text;
}

std::string finishReasonOf(const nlohmann::json& response) {
  const std::string status = stringField(response, "status");
  if (status != "incomplete") return "stop";
  const std::string reason =
      response.contains("incomplete_details") ? stringField(response["incomplete_details"], "reason")
                                              : std::string();
  if (reason == "max_output_tokens") return "length";
  return reason.empty() ? "incomplete" : reason;
}

bool looksLikeResponse(const nlohmann::json& j) {
  return j.is_object() &&
         (j.contains("output") || j.contains("error") || stringField(j, "object") == "response");
}

}  // namespace

ChatCompletion ResponsesStreamParser::parseResponse(const nlohmann::json& response) {
  if (!response.is_object()) throwApiError("response is not a JSON object");
  const bool hasError = response.contains("error") && !response["error"].is_null();
  if (hasError) throwApiError(errorText(response["error"]));
  if (stringField(response, "status") == "failed") throwApiError("response failed");
  if (!response.contains("output") || !response["output"].is_array()) {
    throwApiError("response has no output");
  }

  ChatCompletion out;
  for (const auto& item : response["output"]) {
    const std::string type = stringField(item, "type");
    if (type == "message") {
      out.content += messageText(item);
    } else if (type == "function_call") {
      out.toolCalls.push_back(functionCall(item));
    }
  }
  out.finishReason = out.toolCalls.empty() ? finishReasonOf(response) : "tool_calls";
  return out;
}

void ResponsesStreamParser::appendText(const std::string& piece, const ChatDeltaFn& onDelta) {
  if (piece.empty()) return;
  text_ += piece;
  if (onDelta) onDelta(piece);
}

void ResponsesStreamParser::applyFunctionCallItem(int outputIndex, const nlohmann::json& item,
                                                  bool final) {
  ToolCall incoming = functionCall(item);
  ToolCall& tc = calls_[outputIndex];
  if (!incoming.id.empty()) tc.id = incoming.id;
  if (!incoming.name.empty()) tc.name = incoming.name;
  if (final || !incoming.arguments.empty()) tc.arguments = incoming.arguments;
}

void ResponsesStreamParser::applyTerminalResponse(const nlohmann::json& response,
                                                  const ChatDeltaFn& onDelta) {
  if (!response.is_object()) return;
  finishReason_ = finishReasonOf(response);
  if (!text_.empty() || !calls_.empty()) return;
  if (!response.contains("output") || !response["output"].is_array()) return;
  // A provider that sent no deltas still lists the result here.
  const ChatCompletion parsed = parseResponse(response);
  appendText(parsed.content, onDelta);
  int i = 0;
  for (const auto& tc : parsed.toolCalls) calls_[i++] = tc;
}

void ResponsesStreamParser::applyEvent(const nlohmann::json& event, const ChatDeltaFn& onDelta) {
  const std::string type = stringField(event, "type");
  const int outputIndex = event.contains("output_index") && event["output_index"].is_number_integer()
                              ? event["output_index"].get<int>()
                              : static_cast<int>(calls_.size());

  if (type == "response.output_text.delta" || type == "response.refusal.delta") {
    sawTextDelta_ = true;
    appendText(stringField(event, "delta"), onDelta);
  } else if (type == "response.output_item.added" || type == "response.output_item.done") {
    if (!event.contains("item") || !event["item"].is_object()) return;
    const auto& item = event["item"];
    const std::string itemType = stringField(item, "type");
    const bool final = type == "response.output_item.done";
    if (itemType == "function_call") {
      applyFunctionCallItem(outputIndex, item, final);
    } else if (itemType == "message" && final && !sawTextDelta_) {
      appendText(messageText(item), onDelta);
    }
  } else if (type == "response.function_call_arguments.delta") {
    calls_[outputIndex].arguments += stringField(event, "delta");
  } else if (type == "response.function_call_arguments.done") {
    if (event.contains("arguments")) calls_[outputIndex].arguments = argumentsOf(event);
  } else if (type == "response.completed" || type == "response.incomplete") {
    if (event.contains("response")) applyTerminalResponse(event["response"], onDelta);
  } else if (type == "response.failed") {
    const auto& response = event.contains("response") ? event["response"] : event;
    if (response.contains("error") && !response["error"].is_null()) {
      throwApiError(errorText(response["error"]));
    }
    throwApiError("response failed");
  } else if (type == "error") {
    throwApiError(event.contains("error") ? errorText(event["error"]) : errorText(event));
  } else if (type.empty() && looksLikeResponse(event)) {
    applyTerminalResponse(event, onDelta);
  }
}

void ResponsesStreamParser::consumeEvent(std::string_view event, const ChatDeltaFn& onDelta) {
  std::string data;
  std::size_t lineStart = 0;
  while (lineStart <= event.size()) {
    const auto nl = event.find('\n', lineStart);
    std::string_view line = event.substr(
        lineStart, (nl == std::string_view::npos ? event.size() : nl) - lineStart);
    lineStart = nl == std::string_view::npos ? event.size() + 1 : nl + 1;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty() || line.front() == ':') continue;
    constexpr std::string_view kData = "data:";
    if (line.size() < kData.size() || line.substr(0, kData.size()) != kData) continue;
    if (!data.empty()) data.push_back('\n');
    data.append(trimLeft(line.substr(kData.size())));
  }
  if (data.empty() || data == "[DONE]") return;
  nlohmann::json parsed;
  try {
    parsed = nlohmann::json::parse(data);
  } catch (const nlohmann::json::parse_error&) {
    return;
  }
  sawSse_ = true;
  applyEvent(parsed, onDelta);
}

void ResponsesStreamParser::feed(std::string_view bytes, const ChatDeltaFn& onDelta) {
  buffer_.append(bytes.data(), bytes.size());
  while (true) {
    auto pos = buffer_.find("\n\n");
    std::size_t sep = 2;
    const auto cr = buffer_.find("\r\n\r\n");
    if (cr != std::string::npos && (pos == std::string::npos || cr < pos)) {
      pos = cr;
      sep = 4;
    }
    if (pos == std::string::npos) break;
    const std::string event = buffer_.substr(0, pos);
    buffer_.erase(0, pos + sep);
    consumeEvent(event, onDelta);
  }
}

ChatCompletion ResponsesStreamParser::finish(const ChatDeltaFn& onDelta) {
  if (!buffer_.empty()) {
    const bool leftoverLooksSse = sawSse_ || buffer_.find("data:") != std::string::npos;
    if (leftoverLooksSse) {
      consumeEvent(buffer_, onDelta);
    } else {
      const auto start = buffer_.find_first_not_of(" \t\r\n");
      if (start != std::string::npos && buffer_[start] == '{') {
        const auto parsed = nlohmann::json::parse(buffer_.substr(start));
        const ChatCompletion whole = parseResponse(parsed);
        if (text_.empty()) appendText(whole.content, onDelta);
        if (calls_.empty()) {
          int i = 0;
          for (const auto& tc : whole.toolCalls) calls_[i++] = tc;
        }
        finishReason_ = whole.finishReason;
      }
    }
    buffer_.clear();
  }

  ChatCompletion out;
  out.content = text_;
  for (const auto& [index, call] : calls_) {
    (void)index;
    out.toolCalls.push_back(call);
  }
  if (!out.toolCalls.empty()) out.finishReason = "tool_calls";
  else out.finishReason = finishReason_.empty() ? "stop" : finishReason_;
  return out;
}

}  // namespace wikicore::llm
