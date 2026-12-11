#include "config/AppConfig.h"

#include <toml++/toml.h>

#include <filesystem>
#include <stdexcept>

namespace wikicore::config {

AppConfig AppConfig::load(const std::string& path) {
  AppConfig cfg;

  if (!std::filesystem::exists(path)) {
    return cfg;  // defaults are a valid config (fresh checkout, tests, ...)
  }

  toml::table root;
  try {
    root = toml::parse_file(path);
  } catch (const toml::parse_error& err) {
    throw std::runtime_error("failed to parse config '" + path +
                              "': " + std::string(err.description()));
  }

  if (auto* server = root["server"].as_table()) {
    cfg.listenAddr = (*server)["listen_addr"].value_or(cfg.listenAddr);
    cfg.port = static_cast<uint16_t>(
        (*server)["port"].value_or(static_cast<int64_t>(cfg.port)));
    cfg.threads = static_cast<size_t>(
        (*server)["threads"].value_or(static_cast<int64_t>(cfg.threads)));
    cfg.basePath = (*server)["base_path"].value_or(cfg.basePath);
    // Normalize away a trailing slash ("/wiki/" -> "/wiki") — PageRoutes.cpp
    // always appends its own "/" when building the <base href>, so a
    // trailing one here would double up. A bare "/" collapses to "" (same
    // meaning: no prefix), since shell.html's own logic already treats an
    // empty prefix as "not mounted under a subpath".
    while (cfg.basePath.size() > 1 && cfg.basePath.back() == '/') {
      cfg.basePath.pop_back();
    }
    if (cfg.basePath == "/") {
      cfg.basePath.clear();
    }
    // No allowlist check here — see AppConfig.h's own comment on why
    // (same "pass the string through" treatment as mcpScope below;
    // shell.html's bootstrap script is what actually validates this
    // against its THEMES array before ever using it).
    cfg.defaultTheme = (*server)["theme"].value_or(cfg.defaultTheme);
  }
  if (auto* vault = root["vault"].as_table()) {
    cfg.vaultPath = (*vault)["path"].value_or(cfg.vaultPath);
  }
  if (auto* index = root["index"].as_table()) {
    cfg.dbPath = (*index)["db_path"].value_or(cfg.dbPath);
  }
  if (auto* mcp = root["mcp"].as_table()) {
    cfg.mcpScope = (*mcp)["scope"].value_or(cfg.mcpScope);
    cfg.mcpWriteAccess = (*mcp)["write_access"].value_or(cfg.mcpWriteAccess);
  }
  if (auto* attachments = root["attachments"].as_table()) {
    if (auto* mimeTypes = (*attachments)["mime_types"].as_table()) {
      for (const auto& [extKey, node] : *mimeTypes) {
        if (const auto mime = node.value<std::string>()) {
          cfg.attachmentMimeTypes[std::string(extKey.str())] = *mime;
        }
      }
    }
    if (auto* inlineSafe = (*attachments)["inline_safe_extensions"].as_array()) {
      for (const auto& node : *inlineSafe) {
        if (const auto ext = node.value<std::string>()) {
          cfg.attachmentInlineSafeExtensions.insert(*ext);
        }
      }
    }
  }
  if (auto* embeddings = root["embeddings"].as_table()) {
    cfg.embeddingsProvider =
        (*embeddings)["provider"].value_or(cfg.embeddingsProvider);
    cfg.embeddingsModelPath =
        (*embeddings)["model_path"].value_or(cfg.embeddingsModelPath);
    cfg.embeddingsApiKeyEnv =
        (*embeddings)["api_key_env"].value_or(cfg.embeddingsApiKeyEnv);
    cfg.embeddingsApiBase =
        (*embeddings)["api_base"].value_or(cfg.embeddingsApiBase);
    cfg.embeddingsCloudModel =
        (*embeddings)["model"].value_or(cfg.embeddingsCloudModel);
    {
      const auto dims = (*embeddings)["dimensions"].value_or(
          static_cast<int64_t>(cfg.embeddingsCloudDimensions));
      if (dims < 0) {
        throw std::runtime_error(
            "embeddings.dimensions must be >= 0 (0 means the OpenAI default of 1536)");
      }
      cfg.embeddingsCloudDimensions = static_cast<std::size_t>(dims);
    }
    cfg.embeddingsQueryPrefix =
        (*embeddings)["query_prefix"].value_or(cfg.embeddingsQueryPrefix);
    cfg.embeddingsThreads = (*embeddings)["threads"].value_or(cfg.embeddingsThreads);
    cfg.embeddingsQueryThreads =
        (*embeddings)["query_threads"].value_or(cfg.embeddingsQueryThreads);
    if (cfg.embeddingsThreads < 0 || cfg.embeddingsQueryThreads < 0) {
      throw std::runtime_error(
          "embeddings.threads and embeddings.query_threads must be >= 0 "
          "(0 means the llama.cpp default)");
    }
    cfg.embeddingsMaxDistance =
        (*embeddings)["max_distance"].value_or(cfg.embeddingsMaxDistance);
    cfg.embeddingsMinContentWords =
        (*embeddings)["min_content_words"].value_or(cfg.embeddingsMinContentWords);
    cfg.embeddingsSemanticTopK =
        (*embeddings)["semantic_top_k"].value_or(cfg.embeddingsSemanticTopK);
  }
  if (auto* llm = root["llm"].as_table()) {
    cfg.llmProvider = (*llm)["provider"].value_or(cfg.llmProvider);
    cfg.llmApiKeyEnv = (*llm)["api_key_env"].value_or(cfg.llmApiKeyEnv);
    cfg.llmApiBase = (*llm)["api_base"].value_or(cfg.llmApiBase);
    cfg.llmModel = (*llm)["model"].value_or(cfg.llmModel);
    cfg.llmApi = (*llm)["api"].value_or(cfg.llmApi);
    if (cfg.llmApi != "auto" && cfg.llmApi != "chat_completions" && cfg.llmApi != "responses") {
      throw std::runtime_error("llm.api must be \"auto\", \"chat_completions\" or "
                               "\"responses\" (got \"" + cfg.llmApi + "\")");
    }
    cfg.llmReasoningEffort = (*llm)["reasoning_effort"].value_or(cfg.llmReasoningEffort);
    cfg.llmUserAgent = (*llm)["user_agent"].value_or(cfg.llmUserAgent);
    if (cfg.llmUserAgent.find_first_of("\r\n") != std::string::npos) {
      throw std::runtime_error("llm.user_agent must be a single line");
    }
    cfg.llmSystemPrompt = (*llm)["system_prompt"].value_or(cfg.llmSystemPrompt);
    cfg.llmChatSystemPrompt =
        (*llm)["chat_system_prompt"].value_or(cfg.llmChatSystemPrompt);
    cfg.llmRemoteAgentSystemPrompt =
        (*llm)["remote_agent_system_prompt"].value_or(cfg.llmRemoteAgentSystemPrompt);
  }
  if (auto* log = root["log"].as_table()) {
    cfg.logLevel = (*log)["level"].value_or(cfg.logLevel);
  }

  if (auto* tls = root["tls"].as_table()) {
    cfg.tls.enabled = (*tls)["enabled"].value_or(cfg.tls.enabled);
    cfg.tls.certFile = (*tls)["cert_file"].value_or(cfg.tls.certFile);
    cfg.tls.keyFile = (*tls)["key_file"].value_or(cfg.tls.keyFile);
  }

  if (cfg.tls.enabled && (cfg.tls.certFile.empty() || cfg.tls.keyFile.empty())) {
    throw std::runtime_error(
        "tls.enabled = true requires both tls.cert_file and tls.key_file to be set");
  }

  // Deliberately NOT validated here: whether listen_addr being
  // non-loopback is actually safe without tls.enabled. A Docker
  // deployment's own docker/config.docker.toml sets listen_addr =
  // "0.0.0.0" with no [tls] table at all — correctly, since the
  // container's network namespace (not this app) is what actually
  // controls real exposure there, the same way a reverse-proxied
  // bare-metal deployment's own exposure is controlled by nginx, not by
  // this value. There is no way for this function to distinguish
  // "non-loopback because it's safely sandboxed behind something else"
  // from "non-loopback because of an unprotected typo" — that judgment
  // stays the deploying admin's, per docs/sbc-deployment.md's own
  // comment-only guidance on this field.
  return cfg;
}

}  // namespace wikicore::config
