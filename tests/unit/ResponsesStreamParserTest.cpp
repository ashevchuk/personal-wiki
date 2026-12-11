#include "llm/ResponsesStreamParser.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

using wikicore::llm::ResponsesStreamParser;

namespace {

std::string sse(const std::string& type, const std::string& fields) {
  return "event: " + type + "\ndata: {\"type\":\"" + type + "\"" +
         (fields.empty() ? "" : "," + fields) + "}\n\n";
}

const std::string kCompleted =
    sse("response.completed", R"("response":{"status":"completed","output":[]})");

}  // namespace

TEST_CASE("ResponsesStreamParser: concatenates output_text deltas", "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  std::string seen;
  auto onDelta = [&](std::string_view chunk) { seen.append(chunk); };
  parser.feed(sse("response.created", R"("response":{"status":"in_progress"})"), onDelta);
  parser.feed(sse("response.output_text.delta", R"("output_index":0,"delta":"Hel")") +
                  sse("response.output_text.delta", R"("output_index":0,"delta":"lo")"),
              onDelta);
  parser.feed(kCompleted, onDelta);
  const auto out = parser.finish(onDelta);
  REQUIRE(out.content == "Hello");
  REQUIRE(seen == "Hello");
  REQUIRE(out.toolCalls.empty());
  REQUIRE(out.finishReason == "stop");
}

TEST_CASE("ResponsesStreamParser: works without event: lines", "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed("data: {\"type\":\"response.output_text.delta\",\"delta\":\"ok\"}\n\n", {});
  REQUIRE(parser.finish({}).content == "ok");
}

TEST_CASE("ResponsesStreamParser: assembles two function calls from argument deltas",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.output_item.added",
                  R"("output_index":1,"item":{"type":"function_call","id":"fc_1",)"
                  R"("call_id":"call_a","name":"search_documents","arguments":""})"),
              {});
  parser.feed(sse("response.output_item.added",
                  R"("output_index":2,"item":{"type":"function_call","id":"fc_2",)"
                  R"("call_id":"call_b","name":"get_document","arguments":""})"),
              {});
  // An argument delta split across two feed() calls, mid-event.
  const std::string delta = sse("response.function_call_arguments.delta",
                                R"("output_index":1,"delta":"{\"query\":")");
  parser.feed(delta.substr(0, 25), {});
  parser.feed(delta.substr(25), {});
  parser.feed(sse("response.function_call_arguments.delta",
                  R"("output_index":2,"delta":"{\"path\":\"a.md\"}")"),
              {});
  parser.feed(sse("response.function_call_arguments.delta",
                  R"("output_index":1,"delta":"\"cpp\"}")"),
              {});
  parser.feed(kCompleted, {});
  const auto out = parser.finish({});
  REQUIRE(out.toolCalls.size() == 2);
  REQUIRE(out.toolCalls[0].id == "call_a");
  REQUIRE(out.toolCalls[0].name == "search_documents");
  REQUIRE(out.toolCalls[0].arguments == R"({"query":"cpp"})");
  REQUIRE(out.toolCalls[1].id == "call_b");
  REQUIRE(out.toolCalls[1].name == "get_document");
  REQUIRE(out.toolCalls[1].arguments == R"({"path":"a.md"})");
  REQUIRE(out.finishReason == "tool_calls");
}

TEST_CASE("ResponsesStreamParser: output_item.done overrides partial arguments",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.output_item.added",
                  R"("output_index":0,"item":{"type":"function_call","call_id":"c1",)"
                  R"("name":"list_tags","arguments":""})"),
              {});
  parser.feed(sse("response.function_call_arguments.delta",
                  R"("output_index":0,"delta":"{\"bro")"),
              {});
  parser.feed(sse("response.output_item.done",
                  R"("output_index":0,"item":{"type":"function_call","call_id":"c1",)"
                  R"("name":"list_tags","arguments":"{}"})"),
              {});
  const auto out = parser.finish({});
  REQUIRE(out.toolCalls.size() == 1);
  REQUIRE(out.toolCalls[0].arguments == "{}");
}

TEST_CASE("ResponsesStreamParser: function_call_arguments.done replaces the deltas",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.output_item.added",
                  R"("output_index":0,"item":{"type":"function_call","call_id":"c1",)"
                  R"("name":"list_tags"})"),
              {});
  parser.feed(sse("response.function_call_arguments.delta", R"("output_index":0,"delta":"{x")"),
              {});
  parser.feed(sse("response.function_call_arguments.done",
                  R"("output_index":0,"arguments":"{\"a\":1}")"),
              {});
  REQUIRE(parser.finish({}).toolCalls.at(0).arguments == R"({"a":1})");
}

TEST_CASE("ResponsesStreamParser: ignores reasoning and unknown events",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.output_item.added",
                  R"("output_index":0,"item":{"type":"reasoning","id":"rs_1"})"),
              {});
  parser.feed(sse("response.reasoning_summary_text.delta", R"("delta":"thinking")"), {});
  parser.feed(sse("response.something_new", R"("x":1)"), {});
  parser.feed(": keep-alive comment\n\n", {});
  parser.feed(sse("response.output_text.delta", R"("output_index":1,"delta":"answer")"), {});
  parser.feed(kCompleted, {});
  const auto out = parser.finish({});
  REQUIRE(out.content == "answer");
  REQUIRE(out.toolCalls.empty());
}

TEST_CASE("ResponsesStreamParser: accepts CRLF separators", "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed("event: response.output_text.delta\r\n"
              "data: {\"type\":\"response.output_text.delta\",\"delta\":\"x\"}\r\n\r\n",
              {});
  REQUIRE(parser.finish({}).content == "x");
}

TEST_CASE("ResponsesStreamParser: text from the final item when no deltas came",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  std::string seen;
  auto onDelta = [&](std::string_view chunk) { seen.append(chunk); };
  parser.feed(sse("response.output_item.done",
                  R"("output_index":0,"item":{"type":"message","role":"assistant",)"
                  R"("content":[{"type":"output_text","text":"whole"}]})"),
              onDelta);
  parser.feed(sse("response.completed",
                  R"("response":{"status":"completed","output":[{"type":"message",)"
                  R"("content":[{"type":"output_text","text":"whole"}]}]})"),
              onDelta);
  const auto out = parser.finish(onDelta);
  REQUIRE(out.content == "whole");
  REQUIRE(seen == "whole");
}

TEST_CASE("ResponsesStreamParser: result only in response.completed",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.completed",
                  R"("response":{"status":"completed","output":[)"
                  R"({"type":"function_call","call_id":"c9","name":"list_types","arguments":"{}"}]})"),
              {});
  const auto out = parser.finish({});
  REQUIRE(out.toolCalls.size() == 1);
  REQUIRE(out.toolCalls[0].id == "c9");
  REQUIRE(out.finishReason == "tool_calls");
}

TEST_CASE("ResponsesStreamParser: incomplete at the token limit is \"length\"",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  parser.feed(sse("response.output_text.delta", R"("delta":"cut")"), {});
  parser.feed(sse("response.incomplete",
                  R"("response":{"status":"incomplete",)"
                  R"("incomplete_details":{"reason":"max_output_tokens"},"output":[]})"),
              {});
  const auto out = parser.finish({});
  REQUIRE(out.content == "cut");
  REQUIRE(out.finishReason == "length");
}

TEST_CASE("ResponsesStreamParser: response.failed throws with the provider message",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  REQUIRE_THROWS_WITH(
      parser.feed(sse("response.failed",
                      R"("response":{"status":"failed","error":{"code":"server_error",)"
                      R"("message":"The model crashed"}})"),
                  {}),
      Catch::Matchers::ContainsSubstring("server_error") &&
          Catch::Matchers::ContainsSubstring("The model crashed"));
}

TEST_CASE("ResponsesStreamParser: error event throws", "[ResponsesStreamParser]") {
  ResponsesStreamParser top;
  REQUIRE_THROWS_WITH(
      top.feed(sse("error", R"("code":"rate_limit_exceeded","message":"Slow down")"), {}),
      Catch::Matchers::ContainsSubstring("rate_limit_exceeded: Slow down"));
  ResponsesStreamParser nested;
  REQUIRE_THROWS_WITH(
      nested.feed(sse("error", R"("error":{"type":"invalid_request_error","message":"Bad"})"),
                  {}),
      Catch::Matchers::ContainsSubstring("invalid_request_error: Bad"));
}

TEST_CASE("ResponsesStreamParser: accepts one JSON response instead of a stream",
          "[ResponsesStreamParser]") {
  ResponsesStreamParser parser;
  std::string seen;
  auto onDelta = [&](std::string_view chunk) { seen.append(chunk); };
  parser.feed(R"({"id":"resp_1","object":"response","status":"completed","output":[)"
              R"({"type":"reasoning","id":"rs_1","summary":[]},)"
              R"({"type":"message","role":"assistant","content":[)"
              R"({"type":"output_text","text":"Hi ","annotations":[]},)"
              R"({"type":"output_text","text":"there"}]}]})",
              onDelta);
  const auto out = parser.finish(onDelta);
  REQUIRE(out.content == "Hi there");
  REQUIRE(seen == "Hi there");
  REQUIRE(out.finishReason == "stop");
}

TEST_CASE("ResponsesStreamParser::parseResponse: function calls use call_id",
          "[ResponsesStreamParser]") {
  const auto out = ResponsesStreamParser::parseResponse(nlohmann::json::parse(
      R"({"status":"completed","output":[{"type":"function_call","id":"fc_1",)"
      R"("call_id":"call_1","name":"get_document","arguments":"{\"path\":\"x.md\"}"}]})"));
  REQUIRE(out.toolCalls.size() == 1);
  REQUIRE(out.toolCalls[0].id == "call_1");
  REQUIRE(out.toolCalls[0].arguments == R"({"path":"x.md"})");
}

TEST_CASE("ResponsesStreamParser::parseResponse: error object or missing output throws",
          "[ResponsesStreamParser]") {
  REQUIRE_THROWS_WITH(ResponsesStreamParser::parseResponse(nlohmann::json::parse(
                          R"({"error":{"code":"model_not_found","message":"No such model"}})")),
                      Catch::Matchers::ContainsSubstring("model_not_found: No such model"));
  REQUIRE_THROWS_WITH(
      ResponsesStreamParser::parseResponse(nlohmann::json::parse(R"({"choices":[]})")),
      Catch::Matchers::ContainsSubstring("no output"));
}
