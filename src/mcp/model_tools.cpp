#include "mcp/model_tools.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "core/named_view.hpp"
#include "core/utf8.hpp"
#include "export/ifc_export.hpp"
#include "model/geometry.hpp"
#include "model/grid_ops.hpp"
#include "model/serialize.hpp"

namespace mcc::mcp {

using nlohmann::json;
using namespace mcc::model;

namespace {

// ---------------- schema fragments ----------------

json num() { return {{"type", "number"}}; }
json str() { return {{"type", "string"}, {"minLength", 1}}; }
json point() {
  return {{"description", "Either [x, y] in mm, or {\"grid\": [\"A\", \"1\"]} for the intersection of two grid lines; "
                           "add \"offset_mm\": [dx, dy] (x right, y up) when it is not on the intersection"},
          {"type", {"array", "object"}}};
}
json evidence_schema() {
  return {{"type", "array"},
          {"items",
           {{"type", "object"},
            {"properties",
             {{"sheet_id", {{"type", "string"}}},
              {"quote", {{"type", "string"}, {"description", "figured text the value came from"}}},
              {"bbox", {{"type", "array"}, {"items", num()}, {"minItems", 4}, {"maxItems", 4}}},
              {"memory_ids", {{"type", "array"}, {"items", {{"type", "string"}}}}},
              {"attachment_id", {{"type", "integer"}, {"minimum", 0}}}}}}}};
}
// Adds key + provenance properties to an item schema.
json item(json props, std::vector<std::string> required) {
  props["key"] = {{"type", "string"}, {"description", "stable identity within the step; re-running updates instead of duplicating"}};
  props["confidence"] = {{"type", "number"}, {"minimum", 0}, {"maximum", 1}};
  props["status"] = {{"type", "string"}, {"enum", {"Verified", "Unverified", "Assumed"}}};
  props["evidence"] = evidence_schema();
  return {{"type", "object"}, {"properties", props}, {"required", required}, {"additionalProperties", false}};
}
json batch(const char* field, json item_schema) {
  return {{"type", "object"},
          {"properties",
           {{"step_id", {{"type", "string"}, {"description", "step to run in; opened and committed automatically if no step is open"}}},
            {field, {{"type", "array"}, {"items", item_schema}, {"minItems", 1}}},
            // Given once for the whole call; an element's own value wins. Saves a small model repeating them per element.
            {"confidence", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}, {"description", "for every element that gives none"}}},
            {"status", {{"type", "string"}, {"enum", {"Verified", "Unverified", "Assumed"}}, {"description", "for every element that gives none"}}},
            {"evidence", evidence_schema()}}},
          {"required", {field}},
          {"additionalProperties", false}};
}

// ---------------- helpers ----------------

// Below the confidence threshold an element is Unverified, whatever status the caller asked for.
Provenance provenance_from(const json& it, double threshold) {
  Provenance p;
  p.confidence = it.value("confidence", 1.0);
  p.status = status_from_string(it.value("status", std::string("Verified")));
  if (p.confidence < threshold && p.status == Status::Verified) p.status = Status::Unverified;  // Assumed stays Assumed
  if (it.contains("evidence")) p.evidence = it["evidence"].get<std::vector<Evidence>>();
  // Nothing to point at means it is a guess, whatever the caller claims.
  if (p.evidence.empty() && p.status == Status::Verified) p.status = Status::Unverified;
  return p;
}

std::string fmt_mm(double v) { return std::format("{:.0f}", v); }

// Opens a step if none is open; commits it on success, rolls back if the tool throws.
class StepScope {
 public:
  StepScope(Document& d, const json& args) : d_(d) {
    static std::atomic<int> counter{0};
    std::string requested = args.value("step_id", std::string{});
    if (d_.in_step()) {
      if (!requested.empty() && requested != d_.open_step_id())
        throw ToolError(std::format("step '{}' is open; commit or roll it back before using step '{}'",
                                    d_.open_step_id(), requested));
      return;
    }
    d_.begin_step(requested.empty() ? std::format("mcp-{}", ++counter) : requested);
    owned_ = true;
  }
  ~StepScope() {
    if (owned_ && d_.in_step()) d_.rollback_step();
  }
  std::string id() const { return d_.open_step_id(); }
  void commit() {
    if (owned_) d_.commit_step();
    owned_ = false;
  }

 private:
  Document& d_;
  bool owned_ = false;
};

// Sections and elevations show some grid lines at their own spacing: while building, only the grid item, which reads a
// plan, may set them.
void plan_grid_only(const ModelToolHooks& hooks) {
  const std::string scope = hooks.edit_scope ? hooks.edit_scope() : "";
  if (!scope.empty() && !scope.starts_with("grids:")) throw ToolError("the grid comes from the plan view only; this work item cannot create or change grid lines");
}

Vec2 grid_intersection(const Document& doc, const std::string& a, const std::string& b) {
  const Grid *ga = nullptr, *gb = nullptr;
  for (const Element* e : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(e->data);
    if (g.label == a) ga = &g;  // labels are case-sensitive
    if (g.label == b) gb = &g;
  }
  if (!ga) throw ModelError(std::format("grid '{}' not found", a));
  if (!gb) throw ModelError(std::format("grid '{}' not found", b));
  double x1 = ga->start.x, y1 = ga->start.y, x2 = ga->end.x, y2 = ga->end.y;
  double x3 = gb->start.x, y3 = gb->start.y, x4 = gb->end.x, y4 = gb->end.y;
  double den = (x1 - x2) * (y3 - y4) - (y1 - y2) * (x3 - x4);
  if (std::abs(den) < 1e-9) throw ModelError(std::format("grids '{}' and '{}' are parallel", a, b));
  double t = ((x1 - x3) * (y3 - y4) - (y1 - y3) * (x3 - x4)) / den;
  return {x1 + t * (x2 - x1), y1 + t * (y2 - y1)};
}

// at_grid as ["A","1"]; small models also write {"grid": ["A","1"]} or {"v": "A", "h": "1"}: take any two labels.
std::pair<std::string, std::string> grid_pair(const json& g) {
  const json* a = &g;
  if (g.is_object() && g.contains("grid")) a = &g["grid"];
  std::vector<std::string> labels;
  if (a->is_array() || a->is_object())
    for (const auto& v : *a)
      if (v.is_string()) labels.push_back(v);
  if (labels.size() != 2) throw ModelError("at_grid must name two grid lines, e.g. [\"A\", \"1\"]");
  return {labels[0], labels[1]};
}

// offset_mm as locate_elements gives it: [dx, dy], x right and y up.
Vec2 moved(Vec2 p, const json& j) {
  if (!j.contains("offset_mm") || j["offset_mm"].is_null()) return p;
  const json& o = j["offset_mm"];
  if (!o.is_array() || o.size() != 2 || !o[0].is_number() || !o[1].is_number()) throw ModelError("offset_mm must be [dx, dy] in mm");
  return {p.x + o[0].get<double>(), p.y + o[1].get<double>()};
}

Vec2 resolve_point(const Document& doc, const json& p) {
  if (p.is_array() && p.size() == 2 && p[0].is_number() && p[1].is_number()) return {p[0].get<double>(), p[1].get<double>()};
  if (p.is_object() && p.contains("grid") && p["grid"].is_array() && p["grid"].size() == 2)
    return moved(grid_intersection(doc, p["grid"][0].get<std::string>(), p["grid"][1].get<std::string>()), p);
  throw ModelError("point must be [x, y] or {\"grid\": [\"A\", \"1\"]}");
}

struct Upserted {
  ElementId id;
  std::string key;
  const char* action;  // "created" | "updated" | "kept" | "deleted"
  std::string note = {};  // told back to the caller (e.g. why the element was marked Unverified)
};

// True when the segment s-e is parallel to none of the grid lines (beyond 2 degrees): a beam across a bay
// diagonally is rare framing and usually a misread. With no grid there is nothing to compare: false.
bool off_grid_direction(const Document& doc, Vec2 s, Vec2 e) {
  double dx = e.x - s.x, dy = e.y - s.y, len = std::hypot(dx, dy);
  if (len < 1e-6) return false;
  bool any_grid = false;
  for (const Element* el : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(el->data);
    double gx = g.end.x - g.start.x, gy = g.end.y - g.start.y, glen = std::hypot(gx, gy);
    if (glen < 1e-6) continue;
    any_grid = true;
    if (std::abs(dx * gy - dy * gx) / (len * glen) < 0.035) return false;  // sin(2 deg)
  }
  return any_grid;
}

// How many other grid lines a wall drawn along a grid line crosses on its way (-1: it does not run along one).
int crossings_along_grid(const Document& doc, Vec2 s, Vec2 e) {
  const double dx = e.x - s.x, dy = e.y - s.y, len = std::hypot(dx, dy);
  if (len < 1e-6) return -1;
  constexpr double kNear = 100;  // mm
  bool along = false;
  int crossed = 0;
  for (const Element* el : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(el->data);
    // signed distance of the grid line's ends from the wall's line
    auto off = [&](Vec2 p) { return (dx * (p.y - s.y) - dy * (p.x - s.x)) / len; };
    const double a = off(g.start), b = off(g.end);
    if (std::abs(a) < kNear && std::abs(b) < kNear) {
      along = true;
    } else if ((a < 0) != (b < 0)) {
      const double t = a / (a - b);
      const Vec2 p{g.start.x + t * (g.end.x - g.start.x), g.start.y + t * (g.end.y - g.start.y)};
      const double at = (dx * (p.x - s.x) + dy * (p.y - s.y)) / len;
      if (at > kNear && at < len - kNear) ++crossed;
    }
  }
  return along ? crossed : -1;
}

// Runs fn(item) per item, collecting per-item results; one failing item does not stop the batch.
template <class Fn>
json run_batch(Document& doc, const json& args, const char* field, ModelToolHooks& hooks, Fn&& fn) {
  StepScope step(doc, args);
  json results = json::array();
  int ok = 0, failed = 0;
  const auto& items = args.at(field);
  for (std::size_t i = 0; i < items.size(); ++i) {
    try {
      json it = items[i];
      for (const char* k : {"confidence", "status", "evidence"})
        if (args.contains(k) && it.is_object() && !it.contains(k)) it[k] = args[k];
      auto r = fn(it);
      json row = {{"index", i}, {"ok", true}, {"element_id", r.id}, {"key", r.key}, {"action", r.action}};
      if (!r.note.empty()) row["note"] = r.note;
      results.push_back(std::move(row));
      ++ok;
    } catch (const std::exception& ex) {
      results.push_back({{"index", i}, {"ok", false}, {"error", ex.what()}});
      ++failed;
    }
  }
  std::string step_id = step.id();
  step.commit();
  if (ok && hooks.on_change) hooks.on_change();
  return {{"step_id", step_id}, {"ok_count", ok}, {"error_count", failed}, {"results", results}};
}



Upserted upsert(Document& doc, const std::string& key, ElementData data, Provenance prov) {
  const auto same_key = doc.find_by_key(doc.open_step_id(), key);
  const bool existed = same_key.has_value();
  if (existed && said_by_user(doc.find(*same_key)->provenance) && !said_by_user(prov))
    return {*same_key, key, "kept", "the user edited this one: left as it is"};
  // Another sheet, or a correction, showing something that is already built: edit it, never build a second one.
  if (const Element* twin = existed ? nullptr : find_at_same_place(doc, data)) {
    const ElementId id = twin->id;
    const std::string twin_key = twin->key;
    if (!replaces(prov, twin->provenance))
      return {id, twin_key, "kept", "already built here with better evidence: left as it is"};
    doc.update(id, std::move(data), std::move(prov));
    return {id, twin_key, "updated", "already built here: updated instead of building a second one"};
  }
  ElementId id = doc.upsert(key, std::move(data), std::move(prov));
  return {id, key, existed ? "updated" : "created"};
}

const char* level_of(const Element& e) {
  if (auto* c = std::get_if<Column>(&e.data)) return c->base_level.c_str();
  if (auto* b = std::get_if<Beam>(&e.data)) return b->level.c_str();
  if (auto* s = std::get_if<Slab>(&e.data)) return s->level.c_str();
  if (auto* w = std::get_if<Wall>(&e.data)) return w->base_level.c_str();
  return "";
}

}  // namespace

void register_model_tools(McpServer& server, Document& doc, ModelToolHooks hooks_in) {
  auto hooks = std::make_shared<ModelToolHooks>(std::move(hooks_in));
  Document* d = &doc;
  auto changed = [hooks] { if (hooks->on_change) hooks->on_change(); };

  // ---- steps ----
  server.add_tool({"begin_step",
                   "Open an agent step. All following changes belong to it and are undone together. "
                   "Re-running a step_id updates the elements it created (matched by item key).",
                   {{"type", "object"}, {"properties", {{"step_id", str()}}}, {"required", {"step_id"}}, {"additionalProperties", false}},
                   [d](const json& a) {
                     d->begin_step(a["step_id"]);
                     return ToolOutput{{{"step_id", a["step_id"]}, {"open", true}}};
                   }});
  server.add_tool({"commit_step", "Commit the open step.", {{"type", "object"}, {"additionalProperties", false}},
                   [d, changed](const json&) {
                     std::string id = d->open_step_id();
                     d->commit_step();
                     changed();
                     return ToolOutput{{{"step_id", id}, {"committed", true}}};
                   }});
  server.add_tool({"rollback_step", "Discard every change made in the open step.", {{"type", "object"}, {"additionalProperties", false}},
                   [d, changed](const json&) {
                     std::string id = d->open_step_id();
                     d->rollback_step();
                     changed();
                     return ToolOutput{{{"step_id", id}, {"rolled_back", true}}};
                   }});

  // ---- creation ----
  server.add_tool({"create_levels", "Create or update levels (storeys). elevation in mm.",
                   batch("levels", item({{"name", str()}, {"elevation", num()}}, {"name", "elevation"})),
                   [d, hooks](const json& a) {
                     return ToolOutput{run_batch(*d, a, "levels", *hooks, [&](const json& it) {
                       std::string name = it["name"];
                       return upsert(*d, it.value("key", "level:" + name), Level{name, it["elevation"]}, provenance_from(it, hooks->confidence_threshold));
                     })};
                   }});

  server.add_tool({"create_grids", "Create or update grid lines. Labels are case-sensitive ('A' and 'a' are different lines).",
                   batch("grids", item({{"label", str()}, {"start", point()}, {"end", point()}}, {"label", "start", "end"})),
                   [d, hooks](const json& a) {
                     plan_grid_only(*hooks);
                     return ToolOutput{run_batch(*d, a, "grids", *hooks, [&](const json& it) {
                       std::string label = it["label"];
                       Grid g{label, resolve_point(*d, it["start"]), resolve_point(*d, it["end"])};
                       return upsert(*d, it.value("key", "grid:" + label), g, provenance_from(it, hooks->confidence_threshold));
                     })};
                   }});

  server.add_tool({"extend_grids", "Lengthen grid lines so that each runs across all the lines that cross it (nothing is moved sideways or shortened).",
                   {{"type", "object"},
                    {"properties", {{"step_id", str()}, {"labels", {{"type", "array"}, {"items", str()}, {"description", "only these; default all"}}}}},
                    {"additionalProperties", false}},
                   [d, hooks, changed](const json& a) {
                     plan_grid_only(*hooks);
                     std::vector<ElementId> ids;
                     if (a.contains("labels")) {
                       const auto labels = a["labels"].get<std::vector<std::string>>();
                       for (const Element* e : d->elements(Category::Grid))
                         if (std::find(labels.begin(), labels.end(), std::get<Grid>(e->data).label) != labels.end()) ids.push_back(e->id);
                       if (ids.empty()) throw ToolError("none of these grid lines exists");
                     }
                     StepScope step(*d, a);
                     const auto done = extend_grids(*d, ids);
                     step.commit();
                     changed();
                     return ToolOutput{{{"extended", done.size()}}};
                   }});

  server.add_tool({"delete_grids", "Delete grid lines by label (case-sensitive). Columns, beams, walls and slabs stay where they are. An unknown label deletes nothing.",
                   {{"type", "object"},
                    {"properties", {{"step_id", str()}, {"labels", {{"type", "array"}, {"items", str()}, {"minItems", 1}}}}},
                    {"required", {"labels"}},
                    {"additionalProperties", false}},
                   [d, hooks, changed](const json& a) {
                     plan_grid_only(*hooks);
                     std::map<std::string, std::vector<const Element*>> by_label;
                     for (const Element* e : d->elements(Category::Grid)) by_label[std::get<Grid>(e->data).label].push_back(e);
                     const bool in_build = hooks->edit_scope && !hooks->edit_scope().empty();
                     std::set<ElementId> ids;
                     std::string unknown;
                     for (const auto& label : a["labels"].get<std::set<std::string>>()) {
                       if (!by_label.contains(label)) unknown += (unknown.empty() ? "" : ", ") + label;
                       for (const Element* e : by_label[label]) {
                         if (in_build && said_by_user(e->provenance)) throw ToolError(std::format("the user set grid line '{}': it stays", label));
                         ids.insert(e->id);
                       }
                     }
                     if (!unknown.empty()) throw ToolError("no grid line is called " + unknown + "; nothing was deleted");
                     StepScope step(*d, a);
                     for (const ElementId id : ids) d->remove(id);
                     step.commit();
                     changed();
                     return ToolOutput{{{"deleted", ids.size()}}};
                   }});

  json profile_schema = {{"type", "object"},
                         {"properties",
                          {{"kind", {{"type", "string"}, {"enum", {"rectangle", "circle", "thickness"}}}},
                           {"width", num()}, {"depth", num()}, {"diameter", num()}, {"thickness", num()}}},
                         {"required", {"kind"}},
                         {"additionalProperties", false}};
  server.add_tool(
      {"define_type",
       "Create or update element types. Keep the consultant's type name verbatim (e.g. 'C1 800x800'). "
       "Columns/beams use rectangle (width, depth) or circle (diameter); slabs/walls use thickness.",
       {{"type", "object"},
        {"properties",
         {{"step_id", {{"type", "string"}}},
          {"types",
           {{"type", "array"},
            {"minItems", 1},
            {"items",
             {{"type", "object"},
              {"properties",
               {{"name", str()},
                {"category", {{"type", "string"}, {"enum", {"Column", "Beam", "Slab", "Wall"}}}},
                {"profile", profile_schema},
                {"material", {{"type", "string"}}}}},
              {"required", {"name", "category", "profile"}},
              {"additionalProperties", false}}}}}}},
        {"required", {"types"}},
        {"additionalProperties", false}},
       [d, hooks](const json& a) {
         StepScope step(*d, a);
         json results = json::array();
         int ok = 0, failed = 0;
         for (std::size_t i = 0; i < a["types"].size(); ++i) {
           try {
             ElementType t = a["types"][i].get<ElementType>();
             const auto& p = t.profile;
             bool vertical_or_beam = t.category == Category::Column || t.category == Category::Beam;
             if (vertical_or_beam && p.kind == ProfileKind::Thickness)
               throw ModelError("columns and beams need a rectangle or circle profile");
             if (!vertical_or_beam && p.kind != ProfileKind::Thickness) throw ModelError("slabs and walls need a thickness profile");
             if (p.kind == ProfileKind::Rectangle && (p.width <= 0 || p.depth <= 0)) throw ModelError("width and depth must be > 0");
             if (p.kind == ProfileKind::Circle && p.diameter <= 0) throw ModelError("diameter must be > 0");
             if (p.kind == ProfileKind::Thickness && p.thickness <= 0) throw ModelError("thickness must be > 0");
             const ElementType* now = d->find_type(t.name);
             const bool in_build = hooks->edit_scope && !hooks->edit_scope().empty();
             if (now && now->by_user && in_build) {
               results.push_back({{"index", i}, {"ok", true}, {"name", t.name}, {"note", "the user sized this type: left as it is"}, {"profile", now->profile}});
             } else {
               d->define_type(t);
               results.push_back({{"index", i}, {"ok", true}, {"name", t.name}});
             }
             ++ok;
           } catch (const std::exception& ex) {
             results.push_back({{"index", i}, {"ok", false}, {"error", ex.what()}});
             ++failed;
           }
         }
         std::string id = step.id();
         step.commit();
         if (ok && hooks->on_change) hooks->on_change();
         return ToolOutput{{{"step_id", id}, {"ok_count", ok}, {"error_count", failed}, {"results", results}}};
       }});

  server.add_tool(
      {"place_columns",
       "Place columns. Position with x,y in mm or at_grid ['A','1'] (grid intersection), plus offset_mm [dx,dy] when the column is not centred on "
       "the intersection (locate_elements measures it). Columns span base_level to top_level.",
       batch("columns", item({{"type", str()},
                              {"base_level", str()},
                              {"top_level", str()},
                              {"x", num()},
                              {"y", num()},
                              {"at_grid", {{"type", {"array", "object"}}, {"description", "two grid labels, e.g. [\"A\", \"1\"]"}}},
                              {"offset_mm", {{"type", "array"}, {"items", num()}, {"minItems", 2}, {"maxItems", 2}, {"description", "from at_grid: [x right, y up]"}}},
                              {"rotation_deg", num()}},
                             {"type", "base_level", "top_level"})),
       [d, hooks](const json& a) {
         return ToolOutput{run_batch(*d, a, "columns", *hooks, [&](const json& it) {
           Vec2 pos;
           std::optional<std::pair<std::string, std::string>> g;
           if (it.contains("at_grid")) {
             g = grid_pair(it["at_grid"]);
             pos = moved(grid_intersection(*d, g->first, g->second), it);
           } else if (it.contains("x") && it.contains("y")) pos = {it["x"].get<double>(), it["y"].get<double>()};
           else throw ModelError("give either x and y, or at_grid");
           std::string base = it["base_level"];
           const bool on_grid = g && pos == grid_intersection(*d, g->first, g->second);
           std::string key = it.value("key", on_grid ? std::format("col:{}:{}/{}", base, g->first, g->second)
                                               : std::format("col:{}:{},{}", base, fmt_mm(pos.x), fmt_mm(pos.y)));
           return upsert(*d, key, Column{it["type"], base, it["top_level"], pos, it.value("rotation_deg", 0.0)}, provenance_from(it, hooks->confidence_threshold));
         })};
       }});

  server.add_tool({"create_beams",
                   "Create beams on a level (top of beam at level elevation + top_offset). Ends are [x,y] or {grid:['A','1']}.",
                   batch("beams", item({{"type", str()}, {"level", str()}, {"start", point()}, {"end", point()}, {"top_offset", num()}},
                                       {"type", "level", "start", "end"})),
                   [d, hooks](const json& a) {
                     return ToolOutput{run_batch(*d, a, "beams", *hooks, [&](const json& it) {
                       Vec2 s = resolve_point(*d, it["start"]), e = resolve_point(*d, it["end"]);
                       std::string lv = it["level"];
                       std::string key = it.value("key", std::format("beam:{}:{},{}-{},{}", lv, fmt_mm(s.x), fmt_mm(s.y), fmt_mm(e.x), fmt_mm(e.y)));
                       Provenance p = provenance_from(it, hooks->confidence_threshold);
                       const bool diagonal = off_grid_direction(*d, s, e);
                       if (diagonal && p.status == Status::Verified) p.status = Status::Unverified;
                       Upserted r = upsert(*d, key, Beam{it["type"], lv, s, e, it.value("top_offset", 0.0)}, std::move(p));
                       if (diagonal)
                         r.note += std::string(r.note.empty() ? "" : "; ") + "this beam is not parallel to any grid line (diagonal across a bay?): marked Unverified. "
                                  "Beams usually run along a grid line between two intersections on it, e.g. "
                                  "start {\"grid\":[\"A\",\"1\"]}, end {\"grid\":[\"A\",\"2\"]}.";
                       return r;
                     })};
                   }});

  server.add_tool({"create_slabs", "Create slabs. boundary is a closed loop of points (>= 3); slab top is at the level.",
                   batch("slabs", item({{"type", str()}, {"level", str()}, {"boundary", {{"type", "array"}, {"items", point()}, {"minItems", 3}}}},
                                       {"type", "level", "boundary"})),
                   [d, hooks](const json& a) {
                     return ToolOutput{run_batch(*d, a, "slabs", *hooks, [&](const json& it) {
                       std::vector<Vec2> pts;
                       for (const auto& p : it["boundary"]) pts.push_back(resolve_point(*d, p));
                       std::string lv = it["level"];
                       std::string key = it.value("key", std::format("slab:{}:{},{}:{}", lv, fmt_mm(pts[0].x), fmt_mm(pts[0].y), pts.size()));
                       return upsert(*d, key, Slab{it["type"], lv, pts}, provenance_from(it, hooks->confidence_threshold));
                     })};
                   }});

  server.add_tool({"create_walls", "Create structural walls along a centre line from base_level to top_level.",
                   batch("walls", item({{"type", str()}, {"base_level", str()}, {"top_level", str()}, {"start", point()}, {"end", point()}},
                                       {"type", "base_level", "top_level", "start", "end"})),
                   [d, hooks](const json& a) {
                     return ToolOutput{run_batch(*d, a, "walls", *hooks, [&](const json& it) {
                       Vec2 s = resolve_point(*d, it["start"]), e = resolve_point(*d, it["end"]);
                       std::string base = it["base_level"];
                       std::string key = it.value("key", std::format("wall:{}:{},{}-{},{}", base, fmt_mm(s.x), fmt_mm(s.y), fmt_mm(e.x), fmt_mm(e.y)));
                       Provenance p = provenance_from(it, hooks->confidence_threshold);
                       // Live run (Qwen-SEA-LION v5 397B, tender plan without wall marks): a wall on every grid line.
                       if (hooks->edit_scope && !hooks->edit_scope().empty()) {  // only for build items
                         const int crossed = crossings_along_grid(*d, s, e);
                         if (crossed >= 2)
                           throw ModelError("this wall runs along a grid line for 3 bays or more. Grid lines are not walls. If the drawing "
                                            "really shows a wall here, build only the stretch that is drawn, bay by bay");
                         if (crossed >= 0 && p.status == Status::Unverified)
                           throw ModelError("a guessed wall on a grid line is not accepted: build it only if you saw it drawn there, with "
                                            "evidence and the confidence that gives you; otherwise leave it out");
                       }
                       return upsert(*d, key, Wall{it["type"], base, it["top_level"], s, e}, std::move(p));
                     })};
                   }});

  // ---- edit / query / delete ----
  server.add_tool(
      {"set_properties",
       "Update elements: 'data' is merged into the element's data (same fields as query_elements returns); "
       "status/confidence/evidence replace the provenance fields given.",
       {{"type", "object"},
        {"properties",
         {{"step_id", {{"type", "string"}}},
          {"updates",
           {{"type", "array"},
            {"minItems", 1},
            {"items",
             {{"type", "object"},
              {"properties",
               {{"element_id", {{"type", "integer"}, {"minimum", 1}}},
                {"data", {{"type", "object"}}},
                {"status", {{"type", "string"}, {"enum", {"Verified", "Unverified", "Assumed"}}}},
                {"confidence", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"evidence", evidence_schema()}}},
              {"required", {"element_id"}},
              {"additionalProperties", false}}}}}}},
        {"required", {"updates"}},
        {"additionalProperties", false}},
       [d, hooks](const json& a) {
         return ToolOutput{run_batch(*d, a, "updates", *hooks, [&](const json& it) {
           ElementId id = it["element_id"];
           const Element* e = d->find(id);
           if (!e) throw ModelError(std::format("element {} does not exist", id));
           if (std::string scope = hooks->edit_scope ? hooks->edit_scope() : std::string{}; !scope.empty() && e->provenance.step_id != scope)
             throw ModelError(std::format("element {} was not built in this work item ('{}'); only its own elements may be changed", id, scope));
           json data = e->data;
           if (it.contains("data")) data.merge_patch(it["data"]);
           Provenance p = e->provenance;
           if (it.contains("status")) p.status = status_from_string(it["status"].get<std::string>());
           if (it.contains("confidence")) p.confidence = it["confidence"];
           if (it.contains("evidence")) p.evidence = it["evidence"].get<std::vector<Evidence>>();
           if (p.confidence < hooks->confidence_threshold && p.status == Status::Verified) p.status = Status::Unverified;
           std::string key = e->key;
           d->update(id, element_data_from_json(e->category(), data), p);
           return Upserted{id, key, "updated"};
         })};
       }});

  server.add_tool(
      {"query_elements",
       "List elements with their data, provenance and bounding box (mm). Filters combine with AND.",
       {{"type", "object"},
        {"properties",
         {{"category", {{"type", "string"}, {"enum", {"Level", "Grid", "Column", "Beam", "Slab", "Wall"}}}},
          {"level", {{"type", "string"}}},
          {"status", {{"type", "string"}, {"enum", {"Verified", "Unverified", "Assumed"}}}},
          {"ids", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
          {"step_id", {{"type", "string"}}},
          {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}}}},
        {"additionalProperties", false}},
       [d](const json& a) {
         std::optional<Category> cat;
         if (a.contains("category")) cat = category_from_string(a["category"].get<std::string>());
         std::set<ElementId> ids;
         if (a.contains("ids")) for (const auto& i : a["ids"]) ids.insert(i.get<ElementId>());
         std::size_t limit = a.value("limit", 500);
         auto scene = build_scene(*d);
         std::map<ElementId, const Aabb*> boxes;
         for (const auto& m : scene.meshes) boxes[m.id] = &m.bounds;
         json out = json::array();
         std::size_t matched = 0;
         for (const Element* e : d->elements(cat)) {
           if (!ids.empty() && !ids.contains(e->id)) continue;
           if (a.contains("level") && a["level"].get<std::string>() != level_of(*e)) continue;
           if (a.contains("status") && a["status"].get<std::string>() != to_string(e->provenance.status)) continue;
           if (a.contains("step_id") && a["step_id"].get<std::string>() != e->provenance.step_id) continue;
           ++matched;
           if (out.size() >= limit) continue;
           json j = *e;
           if (auto it = boxes.find(e->id); it != boxes.end())
             j["bbox"] = {{"min", {it->second->min.x, it->second->min.y, it->second->min.z}},
                          {"max", {it->second->max.x, it->second->max.y, it->second->max.z}}};
           out.push_back(std::move(j));
         }
         return ToolOutput{{{"count", matched}, {"returned", out.size()}, {"truncated", matched > out.size()}, {"elements", out}}};
       }});

  server.add_tool({"delete_elements", "Delete elements by id (levels still used by other elements cannot be deleted).",
                   {{"type", "object"},
                    {"properties", {{"step_id", {{"type", "string"}}}, {"ids", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"minItems", 1}}}}},
                    {"required", {"ids"}},
                    {"additionalProperties", false}},
                   [d, hooks](const json& a) {
                     return ToolOutput{run_batch(*d, a, "ids", *hooks, [&](const json& it) {
                       ElementId id = it.get<ElementId>();
                       const Element* e = d->find(id);
                       if (std::string scope = hooks->edit_scope ? hooks->edit_scope() : std::string{};
                           e && !scope.empty() && e->provenance.step_id != scope)
                         throw ModelError(std::format("element {} was not built in this work item ('{}'); only its own elements may be deleted", id, scope));
                       std::string key = e ? e->key : "";
                       d->remove(id);
                       return Upserted{id, key, "deleted"};
                     })};
                   }});

  server.add_tool({"get_model_summary", "Levels, types and element counts per category and level.",
                   {{"type", "object"}, {"additionalProperties", false}},
                   [d](const json&) {
                     json levels = json::array();
                     for (const Element* e : d->elements(Category::Level)) {
                       const auto& l = std::get<Level>(e->data);
                       levels.push_back({{"name", l.name}, {"elevation", l.elevation}, {"element_id", e->id}});
                     }
                     json types = json::array();
                     for (const auto& [_, t] : d->types()) types.push_back(t);
                     std::map<std::string, std::map<std::string, int>> counts;
                     int unverified = 0, assumed = 0;
                     for (const Element* e : d->elements()) {
                       counts[to_string(e->category())][level_of(*e)]++;
                       if (e->provenance.status == Status::Unverified) ++unverified;
                       if (e->provenance.status == Status::Assumed) ++assumed;
                     }
                     return ToolOutput{{{"levels", levels},
                                        {"types", types},
                                        {"counts", counts},
                                        {"total", d->size()},
                                        {"unverified", unverified},
                                        {"assumed", assumed},
                                        {"open_step", d->in_step() ? json(d->open_step_id()) : json(nullptr)}}};
                   }});

  server.add_tool({"export_ifc",
                   "Export the model to an IFC4 file (storeys, grid, columns, beams, slabs, walls, types, materials and "
                   "Pset_MCC_Agent provenance). Lengths in mm. Fails while a step is open.",
                   {{"type", "object"},
                    {"properties", {{"path", {{"type", "string"}, {"minLength", 1}}}, {"project_name", {{"type", "string"}}}}},
                    {"additionalProperties", false}},
                   [d, hooks](const json& a) {
                     if (d->in_step()) throw ToolError("commit or roll back the open step before exporting");
                     std::filesystem::path path;
                     if (a.contains("path")) path = core::from_utf8(a["path"].get<std::string>());
                     else if (hooks->default_ifc_path) path = hooks->default_ifc_path();
                     else throw ToolError("give a path for the IFC file");
                     exporter::IfcExportOptions o;
                     o.project_name = a.value("project_name", hooks->project_name ? hooks->project_name() : o.project_name);
                     auto r = exporter::export_ifc_file(*d, path, o);
                     return ToolOutput{{{"path", core::to_utf8(std::filesystem::absolute(path))},
                                        {"bytes", r.text.size()},
                                        {"counts", r.counts},
                                        {"warnings", r.warnings}}};
                   }});

  server.add_tool({"snapshot_view",
                   "Render the model to a PNG (returned as an image) to compare against a drawing crop. "
                   "plan=true gives a top-down orthographic view; level filters to one level; view turns the 3D view "
                   "like the view cube (front, back, left, right, top, bottom, or combinations such as top-front-left; home).",
                   {{"type", "object"},
                    {"properties",
                     {{"level", {{"type", "string"}}},
                      {"plan", {{"type", "boolean"}}},
                      {"view", {{"type", "string"}, {"enum", [] {
                                  json names = json::array({"home"});
                                  for (const auto& n : core::all_view_names()) names.push_back(n);
                                  return names;
                                }()}}},
                      {"width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 4096}}},
                      {"height", {{"type", "integer"}, {"minimum", 64}, {"maximum", 4096}}}}},
                    {"additionalProperties", false}},
                   [hooks](const json& a) {
                     if (!hooks->snapshot_png) throw ToolError("snapshot_view needs the MCC BIM Studio window (not available headless)");
                     SnapshotParams p{a.value("level", std::string{}), a.value("plan", false), a.value("width", 1280), a.value("height", 800),
                                     a.value("view", std::string{})};
                     if (!p.view.empty() && p.plan) throw ToolError("give either plan or view, not both");
                     std::string err;
                     auto png = hooks->snapshot_png(p, &err);
                     if (!png) throw ToolError("snapshot failed: " + err);
                     return ToolOutput{{{"width", p.width}, {"height", p.height}, {"level", p.level}, {"plan", p.plan}, {"view", p.view}, {"bytes", png->size()}}, png};
                   }});
}

}  // namespace mcc::mcp
