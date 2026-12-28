#pragma once
// How full the model's context window is, and compaction: replacing a long conversation by a summary.
#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/vlm_client.hpp"

namespace mcc::agent {

// Tokens in the context after a reply (prompt + reply), from the server's usage report; 0 if it sent none.
int context_tokens(const nlohmann::json& usage);

// The model's context window: num_ctx when set (Ollama), else agent.context_window, which is one number or a
// map from model id to tokens with "*" for the rest. 0 = unknown.
int context_window_for(const nlohmann::json& setting, const std::string& model, int num_ctx = 0);

// Asks the model to summarise the conversation and replaces it by: the system prompt, the message at index
// `keep` word for word (0 = none), and the summary. Images are dropped (the agent can render them again).
// Throws VlmError, or std::runtime_error on an empty summary; `history` is then unchanged.
void compact_history(const VlmClient& client, std::vector<ChatMessage>& history, std::size_t keep = 0);

}  // namespace mcc::agent
