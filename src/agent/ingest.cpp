#include "agent/ingest.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <regex>

#include "agent/agent_loop.hpp"
#include "agent/tool_caller.hpp"

namespace mcc::agent {

using nlohmann::json;

namespace {

std::string upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  return s;
}

bool contains_word(const std::string& hay, const char* word) {
  return std::regex_search(hay, std::regex(std::string("\\b") + word + "\\b"));
}

}  // namespace

json SheetInfo::to_json() const {
  return {{"kind", kind},
          {"storey", storey.empty() ? json(nullptr) : json(storey)},
          {"drawing_number", drawing_number.empty() ? json(nullptr) : json(drawing_number)},
          {"title", title.empty() ? json(nullptr) : json(title)},
          {"source", source}};
}

std::string normalise_storey(const std::string& text) {
  const std::string t = upper(text);
  std::smatch m;
  if (std::regex_search(t, m, std::regex(R"(\b(?:LEVEL|LVL)\s*0*(\d{1,3})\b)"))) return "L" + m[1].str();
  if (std::regex_search(t, m, std::regex(R"(\b0*(\d{1,3})\s*(?:ST|ND|RD|TH)\s+(?:STOREY|STORY|FLOOR)\b)"))) return "L" + m[1].str();
  if (std::regex_search(t, m, std::regex(R"(\bL0*(\d{1,3})\b)"))) return "L" + m[1].str();
  if (std::regex_search(t, m, std::regex(R"(\bBASEMENT\s*0*(\d{0,2})\b)"))) return "B" + (m[1].str().empty() ? std::string("1") : m[1].str());
  if (std::regex_search(t, m, std::regex(R"(\bB0*(\d{1,2})\b)"))) return "B" + m[1].str();
  if (std::regex_search(t, std::regex(R"(\bROOF\b|^\s*RF\s*$|\bRF\b)"))) return "RF";
  if (std::regex_search(t, std::regex(R"(\bGROUND\s+(?:FLOOR|LEVEL|STOREY)\b)"))) return "L1";
  return "";
}

SheetInfo classify_from_text(const std::vector<std::string>& lines, const std::string& sheet_id) {
  SheetInfo info;
  std::string all;
  for (const auto& l : lines) all += upper(l) + "\n";

  // Kind: the most specific word wins (a "SECTION" sheet often also says "PLAN" in a key plan).
  if (contains_word(all, "SCHEDULE")) info.kind = "schedule";
  else if (contains_word(all, "SECTION") || contains_word(all, "SECTIONS")) info.kind = "section";
  else if (contains_word(all, "ELEVATION") || contains_word(all, "ELEVATIONS")) info.kind = "elevation";
  else if (contains_word(all, "DETAIL") || contains_word(all, "DETAILS")) info.kind = "detail";
  else if (contains_word(all, "PLAN") || contains_word(all, "LAYOUT")) info.kind = "plan";
  else if (contains_word(all, "NOTES") || contains_word(all, "GENERAL")) info.kind = "general";

  // Storey: from the line that names the drawing, else anywhere in the title block.
  for (const auto& l : lines) {
    std::string u = upper(l);
    if (u.find("PLAN") != std::string::npos || u.find("STOREY") != std::string::npos || u.find("LEVEL") != std::string::npos) {
      if (auto s = normalise_storey(u); !s.empty()) {
        info.storey = s;
        if (info.title.empty()) info.title = l;
        break;
      }
    }
  }
  if (info.storey.empty()) info.storey = normalise_storey(all);
  if (info.title.empty())
    for (const auto& l : lines)
      if (upper(l).find("PLAN") != std::string::npos || upper(l).find("SECTION") != std::string::npos) {
        info.title = l;
        break;
      }

  // Drawing number: the longest dash-separated code in the title block, else the sheet id.
  std::regex code(R"(\b[A-Z0-9]{1,8}(?:-[A-Z0-9]{1,8}){1,8}\b)");
  for (auto it = std::sregex_iterator(all.begin(), all.end(), code); it != std::sregex_iterator(); ++it) {
    std::string c = it->str();
    bool has_digit = std::any_of(c.begin(), c.end(), [](unsigned char ch) { return std::isdigit(ch); });
    if (has_digit && c.size() > info.drawing_number.size()) info.drawing_number = c;
  }
  if (info.drawing_number.empty()) info.drawing_number = sheet_id;
  return info;
}

json ingest_sheets(mcp::McpServer& server, const VlmClient* client, const CapabilityReport* caps, bool force,
                   const std::function<void(const std::string&)>& log) {
  json out = json::object();
  json sheets = server.call_tool("list_sheets", json::object()).value("structuredContent", json::object()).value("sheets", json::array());
  for (const auto& s : sheets) {
    const std::string id = s.value("sheet_id", "");
    if (!force && s.contains("info") && !s["info"].is_null()) {
      out[id] = s["info"];
      continue;
    }
    const double w = s.value("width_pt", 0.0), h = s.value("height_pt", 0.0);
    // Title blocks sit along the right edge or the bottom: read both strips.
    std::vector<std::string> lines;
    for (json box : {json{w * 0.72, 0.0, w, h}, json{0.0, h * 0.78, w, h}}) {
      json r = server.call_tool("read_text", {{"sheet_id", id}, {"bbox", box}, {"limit", 300}});
      for (const auto& sp : r.value("structuredContent", json::object()).value("spans", json::array())) lines.push_back(sp.value("text", ""));
    }
    SheetInfo info = classify_from_text(lines, id);

    if (client && caps && caps->online() && caps->vision_ok) {
      try {
        json img = server.call_tool("render_sheet", {{"sheet_id", id}, {"dpi", 30}});
        auto images = AgentLoop::result_images(img);
        std::string text;
        for (std::size_t i = 0; i < lines.size() && i < 120; ++i) text += lines[i] + "\n";
        std::string prompt = std::format(
            "This is a construction drawing sheet (overview image) and the text from its title block below.\n"
            "Classify it. Reply with one JSON object only:\n"
            "{{\"kind\": \"plan|section|elevation|schedule|detail|general|other\", \"storey\": \"L1|L2|...|B1|RF or null\", "
            "\"drawing_number\": \"...\", \"title\": \"...\"}}\n"
            "Use storey codes L<n> for levels/storeys (\"LEVEL 2\" or \"2ND STOREY\" -> \"L2\"), B<n> for basements, RF for roof.\n"
            "A text heuristic suggested: {}\n\nTitle block text:\n{}",
            info.to_json().dump(), text);
        auto res = client->chat({ChatMessage::user(prompt, images)}, {.json_mode = true, .max_tokens = 300});
        json j = json::parse(res.content.substr(res.content.find('{') == std::string::npos ? 0 : res.content.find('{')), nullptr, false);
        if (j.is_object()) {
          static const std::vector<std::string> kinds = {"plan", "section", "elevation", "schedule", "detail", "general", "other"};
          std::string k = j.value("kind", "");
          if (std::find(kinds.begin(), kinds.end(), k) != kinds.end()) info.kind = k;
          if (j.contains("storey") && j["storey"].is_string()) {
            std::string st = normalise_storey(j["storey"].get<std::string>());
            if (st.empty()) st = j["storey"].get<std::string>();
            if (!st.empty()) info.storey = st;
          }
          if (j.contains("drawing_number") && j["drawing_number"].is_string() && !j["drawing_number"].get<std::string>().empty())
            info.drawing_number = j["drawing_number"];
          if (j.contains("title") && j["title"].is_string() && !j["title"].get<std::string>().empty()) info.title = j["title"];
          info.source = "vlm";
        }
      } catch (const std::exception& ex) {
        if (log) log("classification by the model failed for " + id + " (kept the text heuristic): " + ex.what());
      }
    }
    json args = info.to_json();
    args["sheet_id"] = id;
    for (auto it = args.begin(); it != args.end();)
      it = it.value().is_null() ? args.erase(it) : std::next(it);
    server.call_tool("set_sheet_info", args);
    out[id] = info.to_json();
    if (log) log(std::format("Sheet {}: {}{} [{}]", id, info.kind, info.storey.empty() ? "" : " " + info.storey, info.source));
  }
  return out;
}

}  // namespace mcc::agent
