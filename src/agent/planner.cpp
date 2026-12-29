#include "agent/planner.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <set>

namespace mcc::agent {

using nlohmann::json;

namespace {

std::pair<int, int> storey_rank(const std::string& s) {
  auto num = [&](std::size_t from) {
    try {
      return std::stoi(s.substr(from));
    } catch (...) {
      return 0;
    }
  };
  if (s.size() > 1 && s[0] == 'B' && std::isdigit(static_cast<unsigned char>(s[1]))) return {0, -num(1)};
  if (s.size() > 1 && s[0] == 'L' && std::isdigit(static_cast<unsigned char>(s[1]))) return {1, num(1)};
  if (s == "RF") return {2, 0};
  return {3, 0};
}


}  // namespace

std::string plural(const std::string& c) {
  return c == "Beam" ? "beams" : c == "Slab" ? "slabs" : c == "Wall" ? "walls" : c == "Grid" ? "grid lines" : c == "Level" ? "levels" : "columns";
}

bool storey_less(const std::string& a, const std::string& b) {
  auto ra = storey_rank(a), rb = storey_rank(b);
  return ra != rb ? ra < rb : a < b;
}

PlanResult plan_job(const json& sheet_infos, const json& summary, const PlanOptions& opts) {
  PlanResult r;
  // plan sheets by storey
  std::map<std::string, std::vector<std::string>> plans;
  std::vector<std::string> sections;
  for (const auto& [id, info] : sheet_infos.items()) {
    const std::string kind = info.value("kind", "other");
    const std::string storey = info.contains("storey") && info["storey"].is_string() ? info["storey"].get<std::string>() : "";
    if (kind == "plan") {
      if (storey.empty()) r.questions.push_back(std::format("Which storey does plan sheet '{}' show? (it was not built)", id));
      else plans[storey].push_back(id);
    } else if (kind == "section" || kind == "elevation") {
      sections.push_back(id);
    }
  }
  std::vector<std::string> storeys;
  for (const auto& [s, _] : plans)
    if (opts.storeys.empty() || std::find(opts.storeys.begin(), opts.storeys.end(), s) != opts.storeys.end()) storeys.push_back(s);
  std::sort(storeys.begin(), storeys.end(), storey_less);
  for (const auto& want : opts.storeys)
    if (!plans.contains(want)) r.questions.push_back(std::format("No plan sheet found for storey '{}'", want));
  if (storeys.empty()) {
    r.questions.push_back("No plan sheet with a known storey: nothing to build. Attach plans or set sheet info.");
    return r;
  }

  // 1. levels: every storey being built, plus the one above the top (columns and walls need a top level)
  std::set<std::string> existing;
  for (const auto& l : summary.value("levels", json::array())) existing.insert(l.value("name", ""));
  bool need_levels = std::any_of(storeys.begin(), storeys.end(), [&](const std::string& s) { return !existing.contains(s); });
  if (need_levels) {
    WorkItem w;
    w.kind = "levels";
    w.key = "levels";
    w.category = "Level";
    w.title = "Create levels " + [&] {
      std::string s;
      for (const auto& st : storeys) s += (s.empty() ? "" : ", ") + st;
      return s;
    }() + " and the level above the top one";
    json ev = json::array();
    for (const auto& s : sections) ev.push_back({{"sheet_id", s}});
    w.evidence = ev;
    r.items.push_back(w);
  }

  // 2. grid, once, from the lowest storey's first plan sheet
  bool have_grids = summary.value("counts", json::object()).contains("Grid");
  if (!have_grids) {
    WorkItem w;
    w.kind = "grids";
    w.category = "Grid";
    w.sheet_id = plans[storeys.front()].front();
    w.key = "grids:" + w.sheet_id;
    w.title = "Detect and create the structural grid from " + w.sheet_id;
    w.evidence = json::array({{{"sheet_id", w.sheet_id}}});
    r.items.push_back(w);
  }

  // 3. elements per storey, sheet and category; 4. a check per storey and category
  for (const auto& storey : storeys) {
    for (const auto& category : element_categories()) {
      for (const auto& sheet : plans[storey]) {
        WorkItem w;
        w.kind = "elements";
        w.storey = storey;
        w.category = category;
        w.sheet_id = sheet;
        w.key = std::format("{}:{}:{}", storey, category, sheet);
        w.title = std::format("Build {} {} from {}", storey, plural(category), sheet);
        w.evidence = json::array({{{"sheet_id", sheet}}});
        r.items.push_back(w);
      }
      if (opts.self_check) {
        WorkItem c;
        c.kind = "check";
        c.storey = storey;
        c.category = category;
        c.sheet_id = plans[storey].front();
        c.key = std::format("check:{}:{}", storey, category);
        c.title = std::format("Check {} {} against {}", storey, plural(category), c.sheet_id);
        r.items.push_back(c);
      }
    }
  }
  return r;
}

}  // namespace mcc::agent
