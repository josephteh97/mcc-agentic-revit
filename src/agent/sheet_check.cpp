#include "agent/sheet_check.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>

namespace mcc::agent {

using nlohmann::json;

namespace {

constexpr double kSameColumn = 400;  // mm: the same column, perhaps not quite in its drawn place
constexpr double kInPlace = 60;      // mm: about twice what a 1:400 plot can show
constexpr double kSameLine = 400;    // mm from the axis of a beam or wall

struct Pt {
  double x = 0, y = 0;
};
Pt pt(const json& j) { return {j.at(0).get<double>(), j.at(1).get<double>()}; }
double dist(Pt a, Pt b) { return std::hypot(a.x - b.x, a.y - b.y); }

struct GridMap {
  std::map<std::string, double> v, h;
  explicit GridMap(const json& grids) {
    for (const auto& g : grids) {
      const json& d = g.at("data");
      const Pt a = pt(d.at("start")), b = pt(d.at("end"));
      if (std::abs(a.x - b.x) < 1) v[d.at("label")] = a.x;
      else if (std::abs(a.y - b.y) < 1) h[d.at("label")] = a.y;
    }
  }
  std::optional<Pt> at(const json& labels, const json& holder) const {
    auto x = v.find(labels.at(0).get<std::string>());
    auto y = h.find(labels.at(1).get<std::string>());
    if (x == v.end() || y == h.end()) return std::nullopt;
    Pt p{x->second, y->second};
    if (holder.contains("offset_mm")) p.x += holder["offset_mm"][0].get<double>(), p.y += holder["offset_mm"][1].get<double>();
    return p;
  }
};

// Does the point lie beside the segment a-b, and does the segment run in direction `dir`?
bool on_line(Pt p, Pt dir, Pt a, Pt b) {
  const double len = dist(a, b), dl = std::hypot(dir.x, dir.y);
  if (len < 1 || dl < 1) return false;
  const Pt u{(b.x - a.x) / len, (b.y - a.y) / len};
  if (std::abs(u.x * dir.y - u.y * dir.x) / dl > 0.1) return false;
  const double along = (p.x - a.x) * u.x + (p.y - a.y) * u.y;
  return along > -kSameLine && along < len + kSameLine && std::abs((p.x - a.x) * u.y - (p.y - a.y) * u.x) < kSameLine;
}

std::string mark_of(const json& e) { return e.contains("mark") && e["mark"].is_string() ? e["mark"].get<std::string>() : std::string{}; }

std::string place(const json& labels, const json& holder) {
  std::string s = labels[0].get<std::string>() + "/" + labels[1].get<std::string>();
  if (holder.contains("offset_mm")) s += std::format(" {:+.0f}/{:+.0f}", holder["offset_mm"][0].get<double>(), holder["offset_mm"][1].get<double>());
  return s;
}

}  // namespace

SheetCheck check_against_model(const std::string& category, const json& located, const json& grids, const json& elements) {
  SheetCheck r;
  const GridMap grid(grids);
  for (const auto& e : located.value("elements", json::array())) {
    if (category != "Wall" && mark_of(e).empty()) continue;
    if (category == "Column") {
      const auto p = grid.at(e.at("at_grid"), e);
      if (!p) continue;
      ++r.drawn;
      const json* best = nullptr;
      double off = kSameColumn;
      for (const auto& m : elements)
        if (const double d = dist(*p, pt(m.at("data").at("position"))); d <= off) best = &m, off = d;
      if (!best) {
        r.missing.push_back(e);
        continue;
      }
      ++r.built;
      if (off > kInPlace) r.moved.push_back({e, *best});
    } else {
      const auto a = grid.at(e.at("start").at("grid"), e["start"]), b = grid.at(e.at("end").at("grid"), e["end"]);
      if (!a || !b) continue;
      ++r.drawn;
      const Pt mid{(a->x + b->x) / 2, (a->y + b->y) / 2}, dir{b->x - a->x, b->y - a->y};
      const bool found = std::any_of(elements.begin(), elements.end(), [&](const json& m) { return on_line(mid, dir, pt(m.at("data").at("start")), pt(m.at("data").at("end"))); });
      if (found) ++r.built;
      else r.missing.push_back(e);
    }
  }
  return r;
}

json columns_to_place(const SheetCheck& check, const json& types, const std::string& sheet_id, const std::string& base_level, const std::string& top_level) {
  json out = json::array();
  auto entry = [&](const json& e, const std::string& type, const std::string& top) {
    json c = {{"type", type}, {"base_level", base_level}, {"top_level", top}, {"at_grid", e["at_grid"]},
              {"evidence", {{{"sheet_id", sheet_id}, {"quote", mark_of(e)}, {"bbox", e["bbox"]}}}}};
    if (e.contains("offset_mm")) c["offset_mm"] = e["offset_mm"];
    if (e.contains("rotation_deg")) c["rotation_deg"] = e["rotation_deg"];
    return c;
  };
  for (const auto& e : check.missing) {
    const std::string mark = mark_of(e);
    const json* type = nullptr;
    int fits = 0;
    for (const auto& t : types) {
      const std::string name = t.value("name", "");
      if (t.value("category", "") == "Column" && name.starts_with(mark) && (name.size() == mark.size() || name[mark.size()] == ' ')) type = &t, ++fits;
    }
    if (fits != 1) continue;
    const json& profile = (*type)["profile"];
    const json& m = e["measured_mm"];
    constexpr double kSize = 100;
    json c = entry(e, (*type)["name"], top_level);
    if (profile.value("kind", "") == "circle") {
      if (!m.contains("diameter") || std::abs(m["diameter"].get<double>() - profile.value("diameter", 0.0)) > kSize) continue;
    } else {
      if (!m.contains("width")) continue;
      const double w = m["width"], d = m["depth"], tw = profile.value("width", 0.0), td = profile.value("depth", 0.0);
      auto same = [&](double a, double b) { return std::abs(a - b) <= kSize; };
      if (!(same(w, tw) && same(d, td))) {
        if (!(same(w, td) && same(d, tw))) continue;
        c["rotation_deg"] = e.value("rotation_deg", 0.0) + 90;  // drawn the other way round
      }
    }
    c["confidence"] = 0.9;
    out.push_back(std::move(c));
  }
  // Built, but beside its drawn place: same type, same status, moved. What the user edited stays (the tool keeps it).
  for (const auto& [e, m] : check.moved) {
    const json& d = m["data"];
    json c = entry(e, d["type"], d["top_level"]);
    c["rotation_deg"] = d.value("rotation_deg", 0.0);
    c["confidence"] = m["provenance"].value("confidence", 1.0);
    c["status"] = m["provenance"].value("status", "Unverified");
    out.push_back(std::move(c));
  }
  return out;
}

bool same_drawn(const json& a, const json& b) {
  auto same_spot = [](const json& x, const json& y, const char* labels) {
    if (x.at(labels) != y.at(labels)) return false;
    auto offset = [](const json& j, std::size_t i) { return j.contains("offset_mm") ? j["offset_mm"][i].get<double>() : 0.0; };
    return std::abs(offset(x, 0) - offset(y, 0)) <= 100 && std::abs(offset(x, 1) - offset(y, 1)) <= 100;
  };
  if (mark_of(a) != mark_of(b) || a.contains("at_grid") != b.contains("at_grid")) return false;
  if (a.contains("at_grid")) return same_spot(a, b, "at_grid");
  return same_spot(a.at("start"), b.at("start"), "grid") && same_spot(a.at("end"), b.at("end"), "grid");
}

std::string missing_text(const std::vector<json>& missing, std::size_t limit) {
  std::vector<std::string> order;
  std::map<std::string, std::string> places;
  for (std::size_t i = 0; i < std::min(limit, missing.size()); ++i) {
    const json& e = missing[i];
    const std::string name = mark_of(e).empty() ? "no mark" : mark_of(e);
    if (!places.contains(name)) order.push_back(name);
    auto& s = places[name];
    s += s.empty() ? "" : ", ";
    s += e.contains("at_grid") ? place(e["at_grid"], e) : place(e["start"]["grid"], e["start"]) + " to " + place(e["end"]["grid"], e["end"]);
  }
  std::string out;
  for (const auto& n : order) out += (out.empty() ? "" : "; ") + n + " at " + places[n];
  if (missing.size() > limit) out += std::format("; and {} more", missing.size() - limit);
  return out;
}

}  // namespace mcc::agent
