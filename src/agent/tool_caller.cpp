#include "agent/tool_caller.hpp"

#include "agent/context.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <stdexcept>

#include "mcp/json_schema.hpp"

#include <spdlog/spdlog.h>

namespace mcc::agent {

using nlohmann::json;

namespace {

const json* find_tool(const json& mcp_tools, const std::string& name) {
  for (const auto& t : mcp_tools)
    if (t.value("name", "") == name) return &t;
  return nullptr;
}

// Pulls the first {...} object out of text that may carry prose or ``` fences around it.
std::string extract_json_object(const std::string& s) {
  auto b = s.find('{');
  auto e = s.rfind('}');
  if (b == std::string::npos || e == std::string::npos || e < b) return s;
  return s.substr(b, e - b + 1);
}

// End of the {...} starting at s[b] (braces inside JSON strings ignored), or npos if it never closes.
std::size_t object_end(const std::string& s, std::size_t b) {
  int depth = 0;
  bool in_str = false, esc = false;
  for (std::size_t i = b; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (esc) esc = false;
      else if (c == '\\') esc = true;
      else if (c == '"') in_str = false;
      continue;
    }
    if (c == '"') in_str = true;
    else if (c == '{') ++depth;
    else if (c == '}' && --depth == 0) return i;
  }
  return std::string::npos;
}

}  // namespace

// {a, b?: [ {c, d?} ]} — names, optional marks and nesting; types only for leaves that need them.
std::string ToolCaller::schema_signature(const json& s, int depth) {
  if (!s.is_object()) return "any";
  if (s.contains("enum")) {
    std::string out;
    for (const auto& v : s["enum"]) out += (out.empty() ? "" : "|") + (v.is_string() ? v.get<std::string>() : v.dump());
    return out;
  }
  const json t = s.value("type", json{});
  auto is = [&](const char* n) { return t == n || (t.is_array() && std::find(t.begin(), t.end(), n) != t.end()); };
  if (s.contains("properties") && depth < 4) {
    std::set<std::string> req;
    for (const auto& r : s.value("required", json::array())) req.insert(r.get<std::string>());
    std::string out = "{";
    bool first = true;
    for (const auto& [k, v] : s["properties"].items()) {
      out += (first ? "" : ", ") + k + (req.contains(k) ? "" : "?");
      first = false;
      if (k == "evidence") continue;  // spelled out once, below the tool list
      out += ": " + schema_signature(v, depth + 1);
    }
    return out + "}";
  }
  if (is("array") && s.contains("items")) {
    if (is("object")) return s.value("description", "array|object");
    return "[" + schema_signature(s["items"], depth + 1) + ", ...]";
  }
  if (is("array") && is("object")) return s.value("description", "array|object");
  if (t.is_string()) return t.get<std::string>();
  return "any";
}

std::vector<ToolCall> ToolCaller::tool_calls_in_text(const std::string& content, const json& mcp_tools) {
  std::vector<ToolCall> out;
  std::size_t b = content.find('{');
  while (b != std::string::npos) {
    const std::size_t e = object_end(content, b);
    if (e == std::string::npos) {  // never closes (a reply cut off mid-way): the calls inside it may still be complete
      b = content.find('{', b + 1);
      continue;
    }
    json j = json::parse(content.substr(b, e - b + 1), nullptr, false);
    bool matched = false;
    if (j.is_object()) {
      const json* f = &j;
      if (j.contains("function") && j["function"].is_object()) f = &j["function"];  // OpenAI shape
      std::string name;
      for (const char* k : {"name", "tool", "tool_name"})
        if (f->contains(k) && (*f)[k].is_string()) {
          name = (*f)[k];
          break;
        }
      if (!name.empty() && find_tool(mcp_tools, name)) {
        json args = json::object();
        for (const char* k : {"arguments", "parameters", "args", "input"})
          if (f->contains(k)) {
            args = (*f)[k];
            if (args.is_string()) args = json::parse(args.get<std::string>(), nullptr, false);  // arguments as a JSON string
            break;
          }
        ToolCall tc;
        tc.id = std::format("text_call_{}", out.size());
        tc.name = name;
        tc.arguments_valid_json = !args.is_discarded();
        tc.arguments = tc.arguments_valid_json ? args : json::object();
        tc.arguments_raw = tc.arguments_valid_json ? args.dump() : std::string{};
        out.push_back(std::move(tc));
        matched = true;
      }
    }
    b = content.find('{', matched ? e + 1 : b + 1);  // after a call skip its arguments; else look inside
  }
  return out;
}

std::string ToolCaller::validate_call(const ToolCall& call, const json& mcp_tools) {
  const json* tool = find_tool(mcp_tools, call.name);
  if (!tool) return std::format("unknown tool '{}'", call.name);
  if (!call.arguments_valid_json) return std::format("arguments for '{}' are not valid JSON: {}", call.name, call.arguments_raw.substr(0, 200));
  if (!call.arguments.is_object()) return std::format("arguments for '{}' must be a JSON object", call.name);
  if (auto err = mcp::validate_schema(tool->value("inputSchema", json::object()), call.arguments))
    return std::format("invalid arguments for '{}': {}", call.name, *err);
  return {};
}

std::string ToolCaller::json_mode_instructions(const json& mcp_tools) {
  std::string out =
      "\n\n## How to reply\n"
      "Reply with ONE JSON object and nothing else. Either call tools:\n"
      "{\"action\": \"call_tools\", \"calls\": [{\"tool\": \"<name>\", \"arguments\": {...}}], \"note\": \"<why>\"}\n"
      "or give your final answer:\n"
      "{\"action\": \"final\", \"answer\": \"<text for the user>\"}\n"
      "Arguments must match the tool's arguments exactly: use only the names listed (? = optional), no others. "
      "Keep replies short: one or two calls each.\n\n## Tools\n";
  for (const auto& t : mcp_tools)
    out += std::format("- {}: {}\n  arguments: {}\n", t.value("name", ""), t.value("description", ""),
                       schema_signature(t.value("inputSchema", json::object())));
  out += "\nevidence (where a tool takes it) is [{\"sheet_id\": \"<sheet>\", \"quote\": \"<text on the sheet>\"}]; "
         "give it once per call, at the top level, not per element.\n";
  return out;
}

AgentAction ToolCaller::parse_json_reply(const std::string& content) {
  json j = json::parse(extract_json_object(content), nullptr, false);
  if (j.is_discarded() || !j.is_object()) throw std::runtime_error("your reply was not a JSON object");
  AgentAction a;
  std::string action = j.value("action", "");
  if (action == "final" || (action.empty() && j.contains("answer"))) {
    if (!j.contains("answer") || !j["answer"].is_string()) throw std::runtime_error("a final reply needs a string 'answer'");
    a.kind = AgentAction::Kind::Final;
    a.text = j["answer"];
    return a;
  }
  json calls = json::array();
  if (j.contains("calls") && j["calls"].is_array()) calls = j["calls"];
  else if (j.contains("tool")) calls.push_back(j);  // single-call shorthand {"tool":..., "arguments":...}
  if (calls.empty()) throw std::runtime_error("reply must have action 'call_tools' with a 'calls' list, or action 'final' with an 'answer'");
  a.kind = AgentAction::Kind::ToolCalls;
  a.text = j.value("note", "");
  int n = 0;
  for (const auto& c : calls) {
    if (!c.is_object() || !c.contains("tool") || !c["tool"].is_string()) throw std::runtime_error("each call needs a 'tool' name");
    ToolCall tc;
    tc.id = std::format("json_call_{}", n++);
    tc.name = c["tool"];
    tc.arguments = c.value("arguments", json::object());
    tc.arguments_raw = tc.arguments.dump();
    a.calls.push_back(std::move(tc));
  }
  return a;
}

AgentAction ToolCaller::attempt(std::vector<ChatMessage>& history, const json& mcp_tools, ChatResponse& raw) const {
  ChatRequestOptions opts;
  if (mode_ == ToolMode::ToolCalling) opts.tools = openai_tools_from_mcp(mcp_tools);
  else opts.json_mode = true;
  if (max_tokens_ > 0) opts.max_tokens = max_tokens_;
  raw = client_.chat(history, opts);
  if (max_tokens_ > 0 && raw.finish_reason == "length") {
    const std::string& c = raw.content;
    spdlog::info("model reply cut off at {} tokens ({} chars): {} ... {}", max_tokens_, c.size(), c.substr(0, 400),
                 c.size() > 400 ? c.substr(c.size() - std::min<std::size_t>(c.size() - 400, 300)) : std::string{});
    // Small models pack many calls into one turn. The calls finished before the cut are good: run those, drop
    // the one cut mid-way, and tell the model where it stopped.
    std::vector<ToolCall> done = (mode_ == ToolMode::ToolCalling && !raw.tool_calls.empty()) ? raw.tool_calls
                                                                                              : tool_calls_in_text(c, mcp_tools);
    std::erase_if(done, [&](const ToolCall& call) { return !validate_call(call, mcp_tools).empty(); });
    raw.tool_calls.clear();  // a call cut off mid-way is not a call
    if (done.empty())
      throw std::runtime_error(std::format(
          "your reply was cut off at {} tokens. Keep each reply short: at most 5 elements per tool call, with evidence and confidence given once for the whole call, and make several calls",
          max_tokens_));
    raw.tool_calls = done;
    AgentAction a;
    a.kind = AgentAction::Kind::ToolCalls;
    a.calls = std::move(done);
    a.notice = std::format(
        "Your reply was cut off at {} tokens: only the {} complete tool call(s) before the cut ran (results above). "
        "Continue with what is left, in shorter replies (one or two calls each).",
        max_tokens_, a.calls.size());
    return a;
  }

  AgentAction a;
  if (mode_ == ToolMode::ToolCalling) {
    if (raw.tool_calls.empty()) {
      // Small models sometimes write the call into the reply ("Here's the corrected call: ```{...}```")
      // instead of making it: run it as if it had been made.
      if (auto calls = tool_calls_in_text(raw.content, mcp_tools); !calls.empty()) {
        raw.tool_calls = calls;
        a.kind = AgentAction::Kind::ToolCalls;
        a.calls = std::move(calls);
        for (const auto& c : a.calls)
          if (auto err = validate_call(c, mcp_tools); !err.empty()) throw std::runtime_error(err);
        return a;  // the calls are the reply: no text alongside
      }
      a.kind = AgentAction::Kind::Final;
      a.text = raw.content;
      return a;
    }
    a.kind = AgentAction::Kind::ToolCalls;
    a.calls = raw.tool_calls;
    a.text = raw.content;
  } else {
    a = parse_json_reply(raw.content);  // throws with a message for the model
  }
  for (const auto& c : a.calls)
    if (auto err = validate_call(c, mcp_tools); !err.empty()) throw std::runtime_error(err);
  return a;
}

AgentAction ToolCaller::next(std::vector<ChatMessage>& history, const json& mcp_tools) const {
  std::string last_error;
  for (int attempt_no = 1; attempt_no <= 2; ++attempt_no) {
    ChatResponse raw;
    try {
      AgentAction a = attempt(history, mcp_tools, raw);
      a.attempts = attempt_no;
      a.context_tokens = context_tokens(raw.usage);
      return a;
    } catch (const VlmError&) {
      throw;  // transport problems are the caller's to handle (offline, timeout)
    } catch (const std::exception& ex) {
      last_error = ex.what();
      // Show the model what it said and why it was rejected, then let it try once more.
      ChatMessage said{"assistant", raw.content};
      if (mode_ == ToolMode::ToolCalling && !raw.tool_calls.empty()) {
        said.tool_calls = raw.tool_calls;
        history.push_back(said);
        for (const auto& c : raw.tool_calls) {
          std::string err = validate_call(c, mcp_tools);
          history.push_back(ChatMessage::tool_result(c, err.empty() ? "not executed: another call in this turn was invalid" : "error: " + err));
        }
        history.push_back(ChatMessage::user("Your tool call was invalid (" + last_error + "). Fix it and call again."));
      } else {
        history.push_back(said);
        history.push_back(ChatMessage::user("Your reply was invalid (" + last_error + "). Reply again with one valid JSON object only."));
      }
    }
  }
  AgentAction failed;
  failed.kind = AgentAction::Kind::Failed;
  failed.error = last_error;
  failed.attempts = 2;
  return failed;
}

void ToolCaller::record_results(std::vector<ChatMessage>& history, const AgentAction& action,
                                const std::vector<std::string>& results) const {
  if (action.kind != AgentAction::Kind::ToolCalls) {
    if (action.kind == AgentAction::Kind::Final) history.push_back({"assistant", action.text});
    return;
  }
  if (mode_ == ToolMode::ToolCalling) {
    ChatMessage said{"assistant", action.text};
    said.tool_calls = action.calls;
    history.push_back(said);
    for (std::size_t i = 0; i < action.calls.size(); ++i)
      history.push_back(ChatMessage::tool_result(action.calls[i], i < results.size() ? results[i] : ""));
    if (!action.notice.empty()) history.push_back(ChatMessage::user(action.notice));
  } else {
    json calls = json::array();
    for (const auto& c : action.calls) calls.push_back({{"tool", c.name}, {"arguments", c.arguments}});
    history.push_back({"assistant", json{{"action", "call_tools"}, {"calls", calls}, {"note", action.text}}.dump()});
    std::string text = "Tool results:\n";
    for (std::size_t i = 0; i < action.calls.size(); ++i)
      text += std::format("- {}: {}\n", action.calls[i].name, i < results.size() ? results[i] : "");
    if (!action.notice.empty()) text += "\n" + action.notice;
    history.push_back(ChatMessage::user(text));
  }
}

}  // namespace mcc::agent
