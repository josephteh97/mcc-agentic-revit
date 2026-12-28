#pragma once
// Startup capability probe: is the endpoint reachable, is the model pulled, does it answer text,
// read an image, and emit a valid native tool call? Decides tool-calling vs structured-JSON mode.
#include <chrono>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/vlm_client.hpp"

namespace mcc::agent {

enum class ToolMode { ToolCalling, StructuredJson };
const char* to_string(ToolMode m);

struct CapabilityReport {
  std::string model;
  std::vector<std::string> models;  // ids the endpoint offers
  bool reachable = false;
  bool model_present = false;
  bool text_ok = false;
  bool vision_ok = false;
  bool tools_ok = false;
  ToolMode mode = ToolMode::StructuredJson;
  std::vector<std::string> notes;
  std::chrono::milliseconds elapsed{0};

  bool online() const { return reachable && model_present && text_ok; }
  std::string summary() const;  // one line for the UI
  nlohmann::json to_json() const;
};

// Runs the checks in order; a failure is recorded, never thrown.
CapabilityReport probe_capabilities(const VlmClient& client);

// The agent.tool_mode setting: "auto" keeps the probe's choice; "json" / "tool_calling" force a mode (a note says so).
// Forcing "json" suits small models that cut native calls off at the turn cap: a cut-off native call comes back
// empty, while the complete calls of a cut-off JSON reply can still run.
void apply_tool_mode_setting(CapabilityReport& r, const std::string& setting);

// agent.tool_mode is either one mode for every model ("json") or a map from model id to mode with "*" for the
// rest ({"aisingapore/Gemma...": "json", "*": "auto"}). Returns the mode for `model` ("auto" if none applies).
std::string tool_mode_for(const nlohmann::json& setting, const std::string& model);

// False for ids that cannot run the agent (embedding, reranking, safety-filter and draft models), judged by name.
bool is_chat_model(const std::string& id);

// The image used by the vision check: a solid blue square on white (PNG bytes).
std::string probe_image_png();

}  // namespace mcc::agent
