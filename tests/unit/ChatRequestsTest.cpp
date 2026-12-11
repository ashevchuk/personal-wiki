#include "llm/ChatRequests.h"

#include <catch2/catch_test_macros.hpp>

using wikicore::llm::ChatMessage;
using wikicore::llm::ChatRequestOptions;
using wikicore::llm::ToolCall;
using wikicore::llm::chatCompletionsRequestBody;
using wikicore::llm::responsesRequestBody;

namespace {

std::vector<ChatMessage> sampleHistory() {
  return {
      ChatMessage{"system", "You are a wiki assistant.", "", {}},
      ChatMessage{"system", "Current page: notes/a.md", "", {}},
      ChatMessage{"user", "Find cpp notes", "", {}},
      ChatMessage{"assistant", "Searching.", "",
                  {ToolCall{"call_1", "search_documents", R"({"query":"cpp"})"},
                   ToolCall{"call_2", "list_tags", "{}"}}},
      ChatMessage{"tool", "[{\"path\":\"cpp.md\"}]", "call_1", {}},
      ChatMessage{"tool", "[]", "call_2", {}},
      ChatMessage{"assistant", "", "", {ToolCall{"call_3", "get_document", R"({"path":"cpp.md"})"}}},
      ChatMessage{"tool", "# C++", "call_3", {}},
      ChatMessage{"assistant", "Here it is.", "", {}},
      ChatMessage{"user", "Thanks", "", {}},
  };
}

nlohmann::json sampleTools() {
  return nlohmann::json::parse(R"([
    {"type":"function","function":{"name":"search_documents","description":"Search",
      "parameters":{"type":"object","properties":{"query":{"type":"string"},
                                                  "limit":{"type":"integer"}},
                    "required":["query"]}}},
    {"type":"function","function":{"name":"list_tags","description":"Tags",
      "parameters":{"type":"object","properties":{}}}}
  ])");
}

ChatRequestOptions options(bool stream, std::string effort = "") {
  ChatRequestOptions o;
  o.model = "test-model";
  o.stream = stream;
  o.reasoningEffort = std::move(effort);
  return o;
}

}  // namespace

TEST_CASE("responsesRequestBody: maps a tool-calling history to instructions and items",
          "[ChatRequests]") {
  const auto body = responsesRequestBody(sampleHistory(), sampleTools(), options(true));

  REQUIRE(body["model"] == "test-model");
  REQUIRE(body["instructions"] == "You are a wiki assistant.\n\nCurrent page: notes/a.md");
  REQUIRE(body["store"] == false);
  REQUIRE(body["stream"] == true);
  REQUIRE(body["max_output_tokens"] == 8192);
  REQUIRE_FALSE(body.contains("temperature"));
  REQUIRE_FALSE(body.contains("messages"));
  REQUIRE_FALSE(body.contains("previous_response_id"));
  REQUIRE_FALSE(body.contains("reasoning"));

  const auto expectedInput = nlohmann::json::parse(R"([
    {"role":"user","content":"Find cpp notes"},
    {"role":"assistant","content":"Searching."},
    {"type":"function_call","call_id":"call_1","name":"search_documents",
     "arguments":"{\"query\":\"cpp\"}"},
    {"type":"function_call","call_id":"call_2","name":"list_tags","arguments":"{}"},
    {"type":"function_call_output","call_id":"call_1","output":"[{\"path\":\"cpp.md\"}]"},
    {"type":"function_call_output","call_id":"call_2","output":"[]"},
    {"type":"function_call","call_id":"call_3","name":"get_document",
     "arguments":"{\"path\":\"cpp.md\"}"},
    {"type":"function_call_output","call_id":"call_3","output":"# C++"},
    {"role":"assistant","content":"Here it is."},
    {"role":"user","content":"Thanks"}
  ])");
  REQUIRE(body["input"] == expectedInput);
}

TEST_CASE("responsesRequestBody: flattens tools and turns strict off", "[ChatRequests]") {
  const auto body = responsesRequestBody(sampleHistory(), sampleTools(), options(false));
  REQUIRE_FALSE(body.contains("stream"));
  REQUIRE(body["tools"].size() == 2);
  const auto& tool = body["tools"][0];
  REQUIRE(tool["type"] == "function");
  REQUIRE(tool["name"] == "search_documents");
  REQUIRE(tool["description"] == "Search");
  REQUIRE(tool["strict"] == false);
  REQUIRE(tool["parameters"]["required"] == nlohmann::json::array({"query"}));
  REQUIRE_FALSE(tool.contains("function"));
}

TEST_CASE("responsesRequestBody: reasoning effort and no tools", "[ChatRequests]") {
  const auto body = responsesRequestBody({ChatMessage{"user", "hi", "", {}}},
                                         nlohmann::json::array(), options(true, "low"));
  REQUIRE(body["reasoning"] == nlohmann::json{{"effort", "low"}});
  REQUIRE_FALSE(body.contains("tools"));
  REQUIRE_FALSE(body.contains("instructions"));
}

TEST_CASE("chatCompletionsRequestBody: keeps the Chat Completions shape", "[ChatRequests]") {
  const auto body = chatCompletionsRequestBody(sampleHistory(), sampleTools(), options(true));
  REQUIRE(body["model"] == "test-model");
  REQUIRE(body["max_tokens"] == 8192);
  REQUIRE(body["temperature"] == 0.3);
  REQUIRE(body["stream"] == true);
  REQUIRE_FALSE(body.contains("reasoning_effort"));
  REQUIRE(body["tools"] == sampleTools());
  REQUIRE(body["messages"].size() == 10);
  REQUIRE(body["messages"][0] ==
          nlohmann::json{{"role", "system"}, {"content", "You are a wiki assistant."}});
  const auto& assistant = body["messages"][3];
  REQUIRE(assistant["content"] == "Searching.");
  REQUIRE(assistant["tool_calls"][1] ==
          nlohmann::json::parse(
              R"({"id":"call_2","type":"function","function":{"name":"list_tags","arguments":"{}"}})"));
  REQUIRE(body["messages"][4] == nlohmann::json::parse(
                                     R"({"role":"tool","tool_call_id":"call_1",
                                         "content":"[{\"path\":\"cpp.md\"}]"})"));
  REQUIRE(body["messages"][6]["content"].is_null());
}

TEST_CASE("chatCompletionsRequestBody: a reasoning effort replaces temperature",
          "[ChatRequests]") {
  const auto body = chatCompletionsRequestBody({ChatMessage{"user", "hi", "", {}}},
                                               nlohmann::json(), options(false, "high"));
  REQUIRE(body["reasoning_effort"] == "high");
  REQUIRE_FALSE(body.contains("temperature"));
  REQUIRE_FALSE(body.contains("stream"));
  REQUIRE_FALSE(body.contains("tools"));
}
