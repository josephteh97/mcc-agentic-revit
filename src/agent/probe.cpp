#include "agent/probe.hpp"

#include <algorithm>
#include <cctype>
#include <format>

#include "drawing/image.hpp"

namespace mcc::agent {

using nlohmann::json;

const char* to_string(ToolMode m) { return m == ToolMode::ToolCalling ? "tool-calling" : "structured-json"; }

namespace {
std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}
}  // namespace

bool is_chat_model(const std::string& id) {
  const std::string s = lower(id);
  for (const char* other : {"embed", "bge-", "rerank", "guard", "specdecoder"})
    if (s.find(other) != std::string::npos) return false;
  return true;
}

std::string probe_image_png() {
  drawing::Image img{256, 256, std::vector<std::uint8_t>(256 * 256 * 4, 255)};
  for (int y = 64; y < 192; ++y)
    for (int x = 64; x < 192; ++x) {
      auto* p = &img.rgba[(std::size_t(y) * 256 + x) * 4];
      p[0] = 20;
      p[1] = 60;
      p[2] = 230;
    }
  return drawing::encode_png(img);
}

std::string CapabilityReport::summary() const {
  if (!reachable) return "Agent offline: model endpoint not reachable";
  if (!model_present) return std::format("Agent offline: model '{}' is not offered by the endpoint", model);
  if (!text_ok) return std::format("Agent offline: '{}' did not answer the text check", model);
  return std::format("Agent: {} | vision {} | tools {} ({})", model, vision_ok ? "yes" : "NO", tools_ok ? "native" : "fallback",
                     to_string(mode));
}

json CapabilityReport::to_json() const {
  return {{"model", model},       {"reachable", reachable}, {"model_present", model_present}, {"text_ok", text_ok},
          {"vision_ok", vision_ok}, {"tools_ok", tools_ok},   {"mode", to_string(mode)},          {"notes", notes},
          {"elapsed_ms", elapsed.count()}, {"summary", summary()}};
}

CapabilityReport probe_capabilities(const VlmClient& client) {
  CapabilityReport r;
  r.model = client.config().model;
  const auto t0 = std::chrono::steady_clock::now();
  auto done = [&] {
    r.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
    return r;
  };

  try {
    r.models = client.list_models();
    const auto& models = r.models;
    r.reachable = true;
    r.model_present = std::find(models.begin(), models.end(), r.model) != models.end() ||
                      std::find(models.begin(), models.end(), r.model + ":latest") != models.end();
    if (!r.model_present) {
      r.notes.push_back(std::format("model '{}' not in the endpoint's list ({} models)", r.model, models.size()));
      return done();
    }
  } catch (const VlmError& ex) {
    r.notes.push_back(ex.what());
    return done();
  }

  try {
    auto res = client.chat({ChatMessage::user("Reply with exactly one word: READY")}, {.max_tokens = 64});
    r.text_ok = lower(res.content).find("ready") != std::string::npos;
    if (!r.text_ok) r.notes.push_back("text check: unexpected reply '" + res.content.substr(0, 80) + "'");
  } catch (const VlmError& ex) {
    r.notes.push_back(std::string("text check failed: ") + ex.what());
    return done();
  }

  try {
    auto res = client.chat({ChatMessage::user("What colour is the filled square in this image? Answer with one word.", {probe_image_png()})},
                           {.max_tokens = 64});
    r.vision_ok = lower(res.content).find("blue") != std::string::npos;
    if (!r.vision_ok) r.notes.push_back("vision check: expected 'blue', got '" + res.content.substr(0, 80) + "'");
  } catch (const VlmError& ex) {
    r.notes.push_back(std::string("vision check failed: ") + ex.what());
  }

  try {
    json tools = json::array({{{"type", "function"},
                               {"function",
                                {{"name", "record_value"},
                                 {"description", "Record an integer value."},
                                 {"parameters",
                                  {{"type", "object"}, {"properties", {{"value", {{"type", "integer"}}}}}, {"required", {"value"}}}}}}}});
    auto res = client.chat({ChatMessage::user("Call the record_value tool with value 42. Do not reply with text.")},
                           {.tools = tools, .max_tokens = 256});
    for (const auto& c : res.tool_calls)
      if (c.name == "record_value" && c.arguments_valid_json && c.arguments.contains("value") && c.arguments["value"] == 42) r.tools_ok = true;
    if (!r.tools_ok)
      r.notes.push_back(res.tool_calls.empty() ? "tool check: model replied with text instead of a tool call"
                                               : "tool check: tool call had wrong name or arguments");
  } catch (const VlmError& ex) {
    r.notes.push_back(std::string("tool check failed: ") + ex.what());
  }
  r.mode = r.tools_ok ? ToolMode::ToolCalling : ToolMode::StructuredJson;
  return done();
}

void apply_tool_mode_setting(CapabilityReport& r, const std::string& setting) {
  ToolMode forced;
  if (setting == "json") forced = ToolMode::StructuredJson;
  else if (setting == "tool_calling") forced = ToolMode::ToolCalling;
  else return;  // "auto" (or anything else): the probe decides
  r.mode = forced;
  r.notes.push_back(std::format("tool mode set to {} by agent.tool_mode", to_string(forced)));
}

std::string tool_mode_for(const nlohmann::json& setting, const std::string& model) {
  if (setting.is_string()) return setting.get<std::string>();
  if (!setting.is_object()) return "auto";
  if (auto it = setting.find(model); it != setting.end() && it->is_string()) return it->get<std::string>();
  if (auto it = setting.find("*"); it != setting.end() && it->is_string()) return it->get<std::string>();
  return "auto";
}

}  // namespace mcc::agent
