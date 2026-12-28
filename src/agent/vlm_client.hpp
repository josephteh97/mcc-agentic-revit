#pragma once
// OpenAI-compatible chat-completions client (Ollama's /v1 endpoint today; a hosted SEA-LION endpoint
// later). Non-streaming. Images are sent as PNG data URLs; tools in OpenAI function format.
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace mcc::agent {

struct VlmConfig {
  std::string base_url = "http://localhost:11434/v1";
  std::string model = "qwen3.5:4b";
  std::string api_key;  // optional bearer token (hosted endpoints)
  std::chrono::seconds timeout{600};
  std::chrono::milliseconds rate_limit_wait{12000};  // pause before retrying after HTTP 429
  double temperature = 0.2;
  bool think = false;  // ask thinking models to skip long reasoning (Ollama honours "think": false)
  // Context window in tokens (0 = the server's default). Ollama's /v1 endpoint ignores per-request
  // options and loads models with a 4096-token context, too small for a build turn, so the app makes a
  // local copy of the model with this num_ctx (same weights, no download) and sends requests to it.
  int num_ctx = 0;
  std::string served_model;  // the model id requests go to (empty = model)
  const std::string& request_model() const { return served_model.empty() ? model : served_model; }

  static VlmConfig from_json(const nlohmann::json& vlm_section);
};

struct ToolCall {
  std::string id;
  std::string name;
  nlohmann::json arguments;  // parsed object (raw string kept in arguments_raw when unparsable)
  std::string arguments_raw;
  bool arguments_valid_json = true;
};

struct ChatMessage {
  std::string role;  // system | user | assistant | tool
  std::string content;
  std::vector<std::string> images_png;  // raw PNG bytes (user messages)
  std::vector<ToolCall> tool_calls;     // assistant messages
  std::string tool_call_id;             // tool messages
  std::string name;                     // tool messages: tool name

  static ChatMessage system(std::string text) { return {"system", std::move(text)}; }
  static ChatMessage user(std::string text, std::vector<std::string> images = {}) {
    ChatMessage m{"user", std::move(text)};
    m.images_png = std::move(images);
    return m;
  }
  static ChatMessage tool_result(const ToolCall& call, std::string text) {
    ChatMessage m{"tool", std::move(text)};
    m.tool_call_id = call.id;
    m.name = call.name;
    return m;
  }
};

struct ChatRequestOptions {
  nlohmann::json tools = nlohmann::json::array();  // OpenAI "tools" array (empty = none)
  bool json_mode = false;                          // response_format json_object
  std::optional<int> max_tokens;
};

struct ChatResponse {
  std::string content;  // with <think>...</think> blocks removed
  std::string reasoning;  // thinking text if the server returned it
  std::vector<ToolCall> tool_calls;
  std::string finish_reason;
  nlohmann::json usage;
  std::chrono::milliseconds latency{0};
};

class VlmError : public std::runtime_error {
 public:
  enum class Kind { Unreachable, Http, Protocol, Timeout };
  VlmError(Kind k, const std::string& msg) : std::runtime_error(msg), kind(k) {}
  Kind kind;
};

class VlmClient {
 public:
  explicit VlmClient(VlmConfig cfg);
  const VlmConfig& config() const { return cfg_; }

  // Throws VlmError.
  ChatResponse chat(const std::vector<ChatMessage>& messages, const ChatRequestOptions& opts = {}) const;
  // Model ids served by the endpoint (GET /models). Throws VlmError.
  std::vector<std::string> list_models() const;
  // Text embeddings (POST /embeddings) with the given model, e.g. "bge-m3". Throws VlmError.
  std::vector<std::vector<float>> embed(const std::vector<std::string>& texts, const std::string& model) const;
  // Ollama only: makes sure the copy of `model` with num_ctx exists (POST /api/create if missing) and
  // returns its id; returns `model` when num_ctx is 0. Throws VlmError.
  std::string ensure_context_variant() const;
  // "mcc/<model, lower case, '/' and ':' as '-'>-ctx<N/1024>k"
  static std::string context_variant_name(const std::string& model, int num_ctx);

  // Request body as sent (exposed for tests and logging).
  nlohmann::json build_request(const std::vector<ChatMessage>& messages, const ChatRequestOptions& opts) const;
  // Parses a chat-completions response body.
  static ChatResponse parse_response(const nlohmann::json& body);

 private:
  struct Endpoint {
    std::string scheme_host_port;  // e.g. http://localhost:11434
    std::string path_prefix;       // e.g. /v1
  };
  Endpoint endpoint_;
  VlmConfig cfg_;
};

// Converts MCP tools/list entries into the OpenAI "tools" array.
nlohmann::json openai_tools_from_mcp(const nlohmann::json& mcp_tools);

// Removes <think>...</think> blocks (and a dangling unterminated one).
std::string strip_thinking(const std::string& text);

}  // namespace mcc::agent
