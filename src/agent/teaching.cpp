#include "agent/teaching.hpp"

#include <algorithm>
#include <set>
#include <cmath>
#include <map>
#include <cctype>
#include <format>
#include <regex>

#include <spdlog/spdlog.h>

#include "agent/agent_loop.hpp"
#include "agent/ingest.hpp"
#include "agent/memory_tools.hpp"
#include "agent/prompts.hpp"

namespace mcc::agent {

using nlohmann::json;

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

std::string scope_or(const json& j, const char* key, const std::string& fallback) {
  std::string s = j.value(key, fallback);
  return (s == "project" || s == "drawing_family" || s == "global") ? s : fallback;
}

}  // namespace

// ---------------- regions ----------------

std::string region_tag(const std::string& sheet_id, const std::array<double, 4>& b) {
  return std::format("[region {} {:.0f},{:.0f},{:.0f},{:.0f}]", sheet_id, b[0], b[1], b[2], b[3]);
}

std::vector<RegionRef> parse_regions(const std::string& text) {
  std::vector<RegionRef> out;
  static const std::regex re(R"(\[region (.+?) (-?[\d.]+),(-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\])");
  for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
    const auto& m = *it;
    out.push_back({m[1].str(), {std::stod(m[2].str()), std::stod(m[3].str()), std::stod(m[4].str()), std::stod(m[5].str())}});
  }
  return out;
}

// ---------------- detection ----------------

bool asks_for_change(const std::string& text) {
  std::string t = lower(text);
  for (const char* rule : {"[region ", "answer to question #", "always", "never", "remember", "next time", "from now on", " means ", "stands for"})
    if (t.find(rule) != std::string::npos) return false;
  static const std::set<std::string> verbs = {"delete", "remove", "erase", "move", "shift", "copy", "add", "create", "recreate", "place", "draw", "rename", "change",
                                              "make", "set", "resize", "rotate", "replace", "extend", "snap", "fix", "undo"};
  static const std::set<std::string> lead = {"please", "pls", "can", "could", "you", "help", "me", "to", "just", "now", "ok", "and", "then", "so"};
  // An order opens the message or a part of it.
  bool opening = true;
  std::string word;
  for (const char c : t + " ") {
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '\'') {
      word += c;
      continue;
    }
    if (!word.empty()) {
      if (opening && verbs.contains(word)) return true;
      opening = lead.contains(word) && (opening || word == "please" || word == "pls" || word == "and" || word == "then" || word == "so");
      word.clear();
    } else if (std::isdigit(static_cast<unsigned char>(c))) {
      opening = false;
    }
    if (c == '.' || c == ',' || c == ';' || c == '!' || c == '\n' || c == ':') opening = true;
  }
  return false;
}

bool looks_like_teaching(const std::string& text, bool has_open_questions) {
  if (asks_for_change(text)) return false;
  const std::string t = " " + lower(text) + " ";
  if (t.find("[region ") != std::string::npos) return true;
  if (t.find("answer to question #") != std::string::npos) return true;
  static const char* cues[] = {" means ",   " is actually ", " should be ", " should use ", "wrong", " not correct", " incorrect",
                               " always ",  " never ",       " remember ",  " instead ",    " use ",         " treat ",
                               " stands for ", " elevation ", " mm ",        " is the ",     " are the ",     "next time",
                               " correct ", " fix "};
  int hits = 0;
  for (const char* c : cues) hits += t.find(c) != std::string::npos;
  if (hits >= 1 && has_open_questions) return true;
  return hits >= 2;
}

// ---------------- proposal ----------------

std::string TeachingProposal::render() const {
  std::string s = "Here is what I learned — please confirm before I save it:\n\n" + summary + "\n";
  if (!lessons.empty()) {
    s += "\nRules I will follow (" + scope + "):\n";
    for (const auto& l : lessons) s += "  - " + l.rule + (l.trigger.empty() ? "" : "  [when: " + l.trigger + "]") + (l.scope != scope ? "  (" + l.scope + ")" : "") + "\n";
  }
  if (!entries.empty()) {
    s += "\nMemory dictionary:\n";
    for (const auto& e : entries)
      s += std::format("  - '{}' = {}{}\n", e.term, e.meaning, e.bbox ? std::format("  (example crop from {})", e.sheet_id) : "");
  }
  if (!resolves.empty()) {
    s += "\nAnswers question(s):";
    for (auto id : resolves) s += std::format(" #{}", id);
    s += "\n";
  }
  s += apply.empty() ? "\nNo change to the model is needed now." : "\nChange to the model now: " + apply + "\n";
  return s;
}

json TeachingProposal::to_json() const {
  json ls = json::array(), es = json::array();
  for (const auto& l : lessons) ls.push_back({{"rule", l.rule}, {"trigger", l.trigger}, {"scope", l.scope}, {"example", l.example}});
  for (const auto& e : entries) {
    json j = {{"term", e.term}, {"meaning", e.meaning}, {"rule", e.rule}, {"scope", e.scope}, {"sheet_id", e.sheet_id}};
    if (e.bbox) j["bbox"] = *e.bbox;
    es.push_back(j);
  }
  return {{"teaching", teaching}, {"summary", summary}, {"scope", scope}, {"lessons", ls}, {"dictionary", es}, {"resolves", resolves}, {"apply", apply}};
}

TeachingProposal parse_proposal(const json& j, const std::string& user_text) {
  TeachingProposal p;
  p.user_text = user_text;
  p.teaching = j.value("teaching", false);
  p.summary = j.value("summary", "");
  p.scope = scope_or(j, "scope", "project");
  p.apply = j.value("apply", "");
  for (const auto& l : j.value("lessons", json::array())) {
    if (!l.is_object() || !l.contains("rule") || !l["rule"].is_string() || l["rule"].get<std::string>().empty()) continue;
    p.lessons.push_back({l["rule"], l.value("trigger", ""), scope_or(l, "scope", p.scope), l.value("example", "")});
  }
  // regions the user pointed at, so the model cannot invent coordinates
  auto regions = parse_regions(user_text);
  std::size_t next_region = 0;
  for (const auto& e : j.value("dictionary", json::array())) {
    if (!e.is_object() || !e.contains("term") || !e.contains("meaning")) continue;
    EntryDraft d{e["term"], e["meaning"], e.value("rule", ""), scope_or(e, "scope", p.scope), e.value("sheet_id", "")};
    if (next_region < regions.size()) {
      d.sheet_id = regions[next_region].sheet_id;
      d.bbox = regions[next_region].bbox;
      ++next_region;
    }
    p.entries.push_back(std::move(d));
  }
  for (const auto& id : j.value("resolves", json::array()))
    if (id.is_number_integer()) p.resolves.push_back(id.get<std::int64_t>());
  if (p.summary.empty() && p.teaching) p.summary = "You taught me: " + user_text;
  if (!p.teaching) {
    p.lessons.clear();
    p.entries.clear();
  }
  return p;
}

TeachingProposal propose_teaching(const VlmClient& client, const std::string& user_text, const std::vector<Uncertainty>& open,
                                  const std::string& recent_chat, const TeachingProposal* previous) {
  std::string questions;
  for (const auto& u : open) {
    questions += std::format("#{} {}", u.id, u.question);
    if (!u.best_guess.empty()) questions += " (best guess: " + u.best_guess + ")";
    questions += "\n";
  }
  std::string prompt = std::format(
      "You are the modelling agent of MCC BIM Studio. The user is teaching you about their structural drawings. Decide whether "
      "their latest message teaches you something (a correction, a rule, the meaning of a symbol or mark, or an answer to one "
      "of your open questions). If it does, summarise what you learned IN YOUR OWN WORDS so the user can check you understood.\n\n"
      "Open questions you asked:\n{}\n"
      "Recent conversation:\n{}\n"
      "The user's message:\n\"{}\"\n\n"
      "{}"
      "Reply with ONE JSON object:\n"
      "{{\"teaching\": true|false,\n"
      " \"summary\": \"1-3 sentences: what you learned\",\n"
      " \"scope\": \"project\" (this project only) | \"drawing_family\" (drawings of this consultant/type) | \"global\" (always),\n"
      " \"lessons\": [{{\"rule\": \"what you will do from now on\", \"trigger\": \"keywords for when it applies, or empty\", "
      "\"scope\": \"...\", \"example\": \"...\"}}],\n"
      " \"dictionary\": [{{\"term\": \"symbol or mark name\", \"meaning\": \"what it means\", \"rule\": \"how to model it\"}}] "
      "(only for a symbol the user pointed at with [region ...], one entry per region, in order),\n"
      " \"resolves\": [ids of the open questions this answers],\n"
      " \"apply\": \"what to change in the model now (e.g. 'create level L2 at 4500 mm and L3 at 9000 mm'), or empty\"}}\n"
      "Keep sizes and numbers exactly as the user gave them.",
      questions.empty() ? "(none)\n" : questions, recent_chat.empty() ? "(none)\n" : recent_chat, user_text,
      previous ? "Your previous summary, which the user is correcting:\n" + previous->to_json().dump() + "\n\n" : std::string{});
  auto res = client.chat({ChatMessage::user(prompt)}, {.json_mode = true, .max_tokens = 1200});
  spdlog::info("teaching proposal (raw model reply): {}", res.content.substr(0, 2000));
  auto b = res.content.find('{');
  json j = json::parse(b == std::string::npos ? res.content : res.content.substr(b), nullptr, false);
  if (j.is_discarded() || !j.is_object()) j = json::object();

  const std::string full_text = previous ? previous->user_text + "\n" + user_text : user_text;
  TeachingProposal p = parse_proposal(j, full_text);
  if (previous && p.resolves.empty()) p.resolves = previous->resolves;  // a revision keeps answering the same questions

  // An explicit answer to a numbered question, or a region the user pointed at, IS teaching: the model
  // may summarise it but cannot veto it (live run, qwen3.5:4b: it called a plain answer "not teaching").
  std::vector<std::int64_t> named;
  static const std::regex qref(R"(question #(\d+))", std::regex::icase);
  for (auto it = std::sregex_iterator(user_text.begin(), user_text.end(), qref); it != std::sregex_iterator(); ++it) {
    std::int64_t id = std::stoll((*it)[1].str());
    if (std::any_of(open.begin(), open.end(), [&](const Uncertainty& u) { return u.id == id; })) named.push_back(id);
  }
  const bool explicit_teaching = !named.empty() || !parse_regions(user_text).empty();
  if (explicit_teaching && !p.teaching) {
    p.teaching = true;
    p.lessons.clear();
    p.entries.clear();
    p.summary.clear();  // the model's text explained why it was NOT teaching: not a summary of the lesson
    spdlog::info("teaching: explicit answer/region; the model did not recognise it, so the user's words become the lesson");
  }
  for (auto id : named)
    if (std::find(p.resolves.begin(), p.resolves.end(), id) == p.resolves.end()) p.resolves.push_back(id);
  if (p.teaching) {
    // whatever the model returned, the user's own words are kept as a rule
    std::string answer = user_text;
    if (auto colon = answer.find("):"); answer.rfind("Answer to question #", 0) == 0 && colon != std::string::npos) answer = answer.substr(colon + 2);
    else if (auto c2 = answer.find(':'); answer.rfind("Answer to question #", 0) == 0 && c2 != std::string::npos) answer = answer.substr(c2 + 1);
    answer = std::regex_replace(answer, std::regex(R"(^\s+|\s+$)"), "");
    if (p.summary.empty() || p.summary == "You taught me: " + full_text) p.summary = "You told me: " + answer;
    if (p.lessons.empty() && p.entries.empty()) p.lessons.push_back({answer, "", p.scope, ""});
    if (p.apply.empty() && !named.empty()) p.apply = "Apply the user's answer to the open question(s): " + answer;
  }
  return p;
}

// ---------------- level facts ----------------

std::vector<LevelFact> extract_levels(const std::string& text) {
  std::vector<LevelFact> out;
  // <level name> [is] [at] [elevation|level|ffl|ssl|tos] [of] [=|:] <number> [mm|m]
  static const std::regex re(
      R"((\b(?:L|LEVEL|LVL)\s*0*\d{1,3}\b|\bB\s*0*\d{1,2}\b|\bBASEMENT\s*\d{0,2}\b|\bROOF\b|\bRF\b|\b\d{1,3}(?:ST|ND|RD|TH)\s+(?:STOREY|STORY|FLOOR)\b))"
      R"(\s*(?:IS\s+)?(?:AT\s+)?(?:(?:THE\s+)?(?:ELEVATION|LEVEL|FFL|SSL|TOS|RL)\s+)?(?:OF\s+)?[=:]?\s*([+-]?\d[\d,]*(?:\.\d+)?)\s*(MM|M)?\b)",
      std::regex::icase);
  for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
    const auto& m = *it;
    std::string name = normalise_storey(m[1].str());
    if (name.empty()) continue;
    std::string num = m[2].str();
    num.erase(std::remove(num.begin(), num.end(), ','), num.end());
    double v = std::stod(num);
    std::string unit = lower(m[3].str());
    // "m", or a bare small number with a decimal point (e.g. "+4.500"), is metres
    if (unit == "m" || (unit.empty() && num.find('.') != std::string::npos && std::abs(v) < 500)) v *= 1000;
    bool seen = false;
    for (auto& f : out)
      if (f.name == name) {
        f.elevation_mm = v;  // the last statement wins
        seen = true;
      }
    if (!seen) out.push_back({name, v});
  }
  return out;
}

std::vector<std::int64_t> elements_not_above_base(mcp::McpServer& server) {
  std::map<std::string, double> elev;
  json lq = server.call_tool("query_elements", {{"category", "Level"}, {"limit", 2000}});
  for (const auto& e : lq.value("structuredContent", json::object()).value("elements", json::array()))
    elev[e["data"].value("name", "")] = e["data"].value("elevation", 0.0);
  std::vector<std::int64_t> bad;
  for (const char* cat : {"Column", "Wall"}) {
    json q = server.call_tool("query_elements", {{"category", cat}, {"limit", 2000}});
    for (const auto& e : q.value("structuredContent", json::object()).value("elements", json::array())) {
      const json d = e.value("data", json::object());
      auto b = elev.find(d.value("base_level", "")), t = elev.find(d.value("top_level", ""));
      if (b != elev.end() && t != elev.end() && t->second <= b->second) bad.push_back(e.value("id", std::int64_t(0)));
    }
  }
  return bad;
}

std::string create_stated_levels(mcp::McpServer& server, const std::vector<LevelFact>& facts, const std::string& step, const std::string& quote) {
  if (facts.empty()) return {};
  // Levels that already exist (e.g. built on an assumed elevation because the drawings did not give it)
  // are corrected in place: elements refer to levels by name, so they follow the new elevation.
  struct Existing {
    std::int64_t id;
    double elevation;
    std::string status;
  };
  std::map<std::string, Existing> existing;
  json q = server.call_tool("query_elements", {{"category", "Level"}, {"limit", 2000}});
  for (const auto& e : q.value("structuredContent", json::object()).value("elements", json::array())) {
    const json d = e.value("data", json::object());
    existing[d.value("name", "")] = {e.value("id", std::int64_t(0)), d.value("elevation", 0.0),
                                     e.value("provenance", json::object()).value("status", "Verified")};
  }
  const json evidence = json::array({{{"sheet_id", "user"}, {"quote", quote.substr(0, 300)}}});
  json create = json::array(), updates = json::array();
  std::string created, moved;
  for (const auto& f : facts) {
    auto it = existing.find(f.name);
    if (it == existing.end()) {
      create.push_back({{"name", f.name}, {"elevation", f.elevation_mm}, {"key", "level:" + f.name}, {"confidence", 0.95}, {"status", "Verified"},
                        {"evidence", evidence}});
      created += std::format("{}{} at {:.0f} mm", created.empty() ? "" : ", ", f.name, f.elevation_mm);
    } else if (std::abs(it->second.elevation - f.elevation_mm) > 0.5 || it->second.status != "Verified") {
      updates.push_back({{"element_id", it->second.id}, {"data", {{"elevation", f.elevation_mm}}}, {"status", "Verified"}, {"confidence", 0.95},
                         {"evidence", evidence}});
      moved += std::abs(it->second.elevation - f.elevation_mm) > 0.5
                   ? std::format("{}{} {:.0f} -> {:.0f} mm", moved.empty() ? "" : ", ", f.name, it->second.elevation, f.elevation_mm)
                   : std::format("{}{} at {:.0f} mm confirmed", moved.empty() ? "" : ", ", f.name, f.elevation_mm);
    }
  }
  std::string s, errors;
  auto run = [&](const char* tool_name, const char* field, const json& items) {
    if (items.empty()) return;
    json r = server.call_tool(tool_name, {{"step_id", step}, {field, items}});
    if (r.value("isError", false)) errors += std::string(tool_name) + ": " + AgentLoop::result_text(r) + "; ";
    else if (int failed = r["structuredContent"].value("error_count", 0))
      errors += std::format("{}: {} failed {}; ", tool_name, failed, r["structuredContent"]["results"].dump().substr(0, 300));
  };
  run("create_levels", "levels", create);
  run("set_properties", "updates", updates);
  if (!created.empty()) s += "created levels " + created;
  if (!moved.empty()) s += (s.empty() ? "" : "; ") + std::string("corrected levels ") + moved;
  if (s.empty()) s = "the levels you gave already exist";
  if (!updates.empty()) {
    // A moved level can leave a column or wall reaching down to its "top" (built on an old guess): flag them.
    std::vector<std::int64_t> bad = elements_not_above_base(server);
    if (!bad.empty()) {
      json marks = json::array();
      for (auto id : bad) marks.push_back({{"element_id", id}, {"status", "Unverified"}});
      run("set_properties", "updates", marks);
      s += std::format("; {} element(s) now have a top level at or below their base level (ids {}): marked Unverified, "
                       "please give their top level",
                       bad.size(), json(bad).dump());
    }
  }
  if (!errors.empty()) s += " (" + errors + ")";
  return s;
}

bool is_cannot_answer(const std::string& answer) {
  std::string a;
  for (char c : answer) a += char(std::tolower(static_cast<unsigned char>(c)));
  for (std::size_t at; (at = a.find("\xE2\x80\x99")) != std::string::npos;) a.replace(at, 3, "'");  // typographic apostrophe
  if (a.size() > 120) return false;  // a long reply carries information: treat it as an answer
  if (std::any_of(a.begin(), a.end(), [](unsigned char c) { return std::isdigit(c); })) return false;  // "not sure, about 4500"
  static const std::regex re(
      R"(\b(i\s*)?(don'?t|do not|dont)\s+know\b|\bno idea\b|\bnot sure\b|\b(can'?t|cannot|can not)\s+(answer|tell|say|confirm|find)\b|)"
      R"(\bnot (available|given|shown|known|stated)\b|\bunknown\b|\bno (info|information|data)\b|^\s*(n/?a|idk|-)\s*$)");
  return std::regex_search(a, re);
}

int mark_assumed(mcp::McpServer& server, const json& element_ids, const std::string& step) {
  json updates = json::array();
  for (const auto& id : element_ids)
    if (id.is_number_integer()) updates.push_back({{"element_id", id}, {"status", "Assumed"}});
  if (updates.empty()) return 0;
  json r = server.call_tool("set_properties", {{"step_id", step}, {"updates", updates}});
  if (r.value("isError", false)) throw std::runtime_error(AgentLoop::result_text(r));
  return r["structuredContent"].value("ok_count", 0);
}

// ---------------- confirm ----------------

std::string ConfirmResult::text() const {
  std::string s = std::format("Saved teaching summary #{}", summary_id);
  if (!lesson_ids.empty()) s += std::format(", {} rule(s)", lesson_ids.size());
  if (!entry_ids.empty()) s += std::format(", {} memory entr{}", entry_ids.size(), entry_ids.size() == 1 ? "y" : "ies");
  s += ".";
  if (resolved) s += std::format(" Resolved {} question(s).", resolved);
  if (!applied.empty()) s += "\nApplied to the model: " + applied;
  if (requeued) s += std::format("\n{} work item(s) are ready again: press Resume in the Progress panel.", requeued);
  return s;
}

MemoryContext memory_context(const MemoryStore& store, const std::string& project, const std::string& query, const std::string& context,
                             const EmbedFn& embed) {
  MemoryContext mc;
  for (const auto& h : store.search(project, query, context, embed)) {
    mc.lines.push_back(h.text);
    if (h.kind == 'L') mc.lesson_ids.push_back(h.id);
    else if (h.kind == 'M') mc.entry_ids.push_back(h.id);
  }
  return mc;
}

ConfirmResult confirm_teaching(const TeachingProposal& p, ConfirmContext& ctx) {
  ConfirmResult r;
  if (!ctx.memory) throw std::runtime_error("memory is not available");
  auto log = [&](const std::string& m) {
    if (ctx.log) ctx.log(m);
  };

  // 1. save: summary, lessons, dictionary entries (with their crops)
  TeachingSummary s;
  s.text = p.summary;
  s.scope = p.scope;
  s.project = ctx.project;
  r.summary_id = ctx.memory->add_summary(s);
  for (const auto& d : p.lessons) {
    Lesson l;
    l.scope = d.scope;
    l.project = ctx.project;
    l.trigger = d.trigger;
    l.rule = d.rule;
    l.example = d.example;
    l.summary_id = r.summary_id;
    r.lesson_ids.push_back(ctx.memory->add_lesson(l));
  }
  for (const auto& d : p.entries) {
    DictEntry e;
    e.term = d.term;
    e.meaning = d.meaning;
    e.rule = d.rule;
    e.scope = d.scope;
    e.project = ctx.project;
    e.summary_id = r.summary_id;
    std::string png;
    if (d.bbox && ctx.drawings && !d.sheet_id.empty()) {
      e.source = {{"sheet_id", d.sheet_id}, {"bbox", *d.bbox}};
      try {
        png = crop_png(*ctx.drawings, d.sheet_id, *d.bbox);
      } catch (const std::exception& ex) {
        log(std::string("could not crop the example for '") + d.term + "': " + ex.what());
      }
    }
    if (ctx.embed) e.embedding = ctx.embed(e.term + ": " + e.meaning);
    r.entry_ids.push_back(ctx.memory->add_entry(e, png));
  }
  ctx.memory->link_summary(r.summary_id, r.lesson_ids, r.entry_ids);

  // 2. resolve the questions it answers; collect the elements they were about
  json affected = json::array();
  if (ctx.jobs) {
    for (auto id : p.resolves) {
      for (const auto& u : ctx.jobs->uncertainties(std::nullopt, "open"))
        if (u.id == id) {
          for (const auto& e : u.element_ids) affected.push_back(e);
          ctx.jobs->resolve_uncertainty(id, "resolved", p.user_text);
          ++r.resolved;
        }
    }
  }

  // 3. apply to the model now, as its own undoable step. Level elevations the user stated are created
  //    directly (live run: qwen3.5:4b never created them and edited a grid line instead).
  const std::vector<LevelFact> levels = extract_levels(p.user_text);
  if (!levels.empty() && ctx.server) {
    r.applied = create_stated_levels(*ctx.server, levels, std::format("lesson-{}", r.summary_id), p.user_text);
    log("lesson applied: " + r.applied);
  } else if (!p.apply.empty() && ctx.client && ctx.caps.online() && ctx.server) {
    AgentLoop loop(*ctx.server, *ctx.client, ctx.caps.mode);
    PromptContext pc;
    pc.purpose = Purpose::Build;
    pc.mode = ctx.caps.mode;
    pc.project_name = ctx.project;
    pc.confidence_threshold = ctx.confidence_threshold;
    for (const auto& l : p.lessons) pc.lessons.push_back(l.rule);
    json tools = loop.tools_for(Purpose::Build);
    pc.mcp_tools = tools;
    const std::string step = std::format("lesson-{}", r.summary_id);
    std::string task = std::format(
        "The user just taught you: {}\n\nApply it to the model now: {}\n{}"
        "Use step_id \"{}\" on every change. Where the user's answer settles an element, set its status to Verified with "
        "confidence 0.95 and add evidence {{\"sheet_id\": \"user\", \"quote\": <the user's words>}}. Change nothing else. "
        "Reply with one line saying what you changed.",
        p.summary, p.apply, affected.empty() ? "" : "Elements concerned (ids): " + affected.dump() + "\n", step);
    std::vector<ChatMessage> history{ChatMessage::system(system_prompt(pc)), ChatMessage::user(task)};
    LoopResult lr = loop.run(history, tools, 10);
    r.applied = lr.status == LoopResult::Status::Answered ? lr.text : std::format("not completed ({}): {}", to_string(lr.status), lr.text);
    log("lesson applied: " + r.applied);
  } else if (!p.apply.empty()) {
    r.applied = "not applied: the model is offline (the lesson is saved and will be used in the next build)";
  }

  // 4. requeue work items that no longer have an open question. Blockers (preconditions the runner
  //    checked, like a missing level) are cleared first: if one still holds, the rerun asks again.
  if (ctx.jobs && ctx.job_id) {
    if (int n = ctx.jobs->clear_blockers(ctx.job_id, "rechecked after the user's teaching")) log(std::format("cleared {} blocker(s) to recheck", n));
    auto open = ctx.jobs->uncertainties(ctx.job_id, "open");
    for (const auto& w : ctx.jobs->items(ctx.job_id)) {
      if (w.status != item_status::kUncertain) continue;
      bool still_open = std::any_of(open.begin(), open.end(), [&](const Uncertainty& u) { 
        return u.item_id == w.id ||  // or it waits for a drawing that was asked for
               std::any_of(u.evidence.begin(), u.evidence.end(), [&](const json& e) { return e.is_object() && e.value("item_id", std::int64_t{0}) == w.id; });
      });
      if (!still_open) {
        ctx.jobs->set_item_status(w.id, item_status::kPending, json{{"summary", "requeued after the user's answer"}});
        ++r.requeued;
      }
    }
    if (r.requeued) ctx.jobs->set_job_status(ctx.job_id, "paused");
  }
  return r;
}

}  // namespace mcc::agent
