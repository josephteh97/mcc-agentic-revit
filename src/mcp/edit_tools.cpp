#include "mcp/edit_tools.hpp"

#include <algorithm>
#include <cmath>
#include <set>

#include "mcp/step_scope.hpp"
#include "model/edit_ops.hpp"
#include "model/serialize.hpp"

namespace mcc::mcp {

using nlohmann::json;
using namespace mcc::model;

namespace {

json str() { return {{"type", "string"}, {"minLength", 1}}; }
json list(json items) { return {{"type", "array"}, {"items", std::move(items)}, {"minItems", 1}}; }
json ids_schema() { return list({{"type", "integer"}, {"minimum", 1}}); }
json by_schema() {
  return {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}, {"description", "[dx, dy] in mm: x right, y up the plan"}};
}
json schema(json props, std::vector<std::string> required = {}) {
  json s = {{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
  if (!required.empty()) s["required"] = required;
  return s;
}
Vec2 by(const json& a) { return {a["by_mm"][0].get<double>(), a["by_mm"][1].get<double>()}; }
double round1(double v) { return std::round(v * 10) / 10; }

template <class T>
json first(const std::vector<T>& all, auto&& row) {
  json rows = json::array();
  for (std::size_t i = 0; i < all.size() && i < 100; ++i) rows.push_back(row(all[i]));
  return {{"count", all.size()}, {"first", rows}};
}

}  // namespace

void register_edit_tools(McpServer& server, Document& doc, std::shared_ptr<ModelToolHooks> hooks) {
  Document* d = &doc;

  server.add_tool({"list_grids", "The grid lines in order, one list per direction, with the spacing to the next line (mm). Use it to compare the grid with the dimensions on the plan.",
                   schema(json::object()), [d](const json&) {
                     json out = json::array();
                     for (const auto& f : grid_families(*d)) {
                       json lines = json::array();
                       for (std::size_t i = 0; i < f.lines.size(); ++i) {
                         const auto& g = std::get<Grid>(f.lines[i].line->data);
                         json l = {{"label", g.label}, {"element_id", f.lines[i].line->id}, {"at", round1(f.lines[i].at)}, {"length", round1(std::hypot(g.end.x - g.start.x, g.end.y - g.start.y))}};
                         if (i + 1 < f.lines.size()) l["to_next"] = round1(f.lines[i + 1].at - f.lines[i].at);
                         lines.push_back(std::move(l));
                       }
                       const std::string name = std::abs(f.angle_deg) < 2 ? "horizontal" : std::abs(f.angle_deg - 90) < 2 ? "vertical" : "inclined";
                       out.push_back({{"direction", name}, {"angle_deg", round1(f.angle_deg)}, {"overall", round1(f.lines.back().at - f.lines.front().at)}, {"lines", lines}});
                     }
                     return ToolOutput{{{"directions", out}}};
                   }});

  server.add_tool({"check_model",
                   "Look for mistakes: elements built twice, columns off the grid (an offset can be right: compare with the drawing), beam ends that reach no "
                   "support, columns with nothing under them. Changes nothing.",
                   schema(json::object()), [d](const json&) {
                     const ModelCheck c = check_model(*d);
                     auto element = [&](ElementId id) { return json{{"element_id", id}, {"key", d->find(id)->key}}; };
                     return ToolOutput{{{"duplicates", first(c.duplicates, element)},
                                        {"columns_off_grid", first(c.columns_off_grid, [&](const OffGrid& o) {
                                           json j = element(o.id);
                                           j["grid"] = {o.a, o.b};
                                           j["offset_mm"] = {round1(o.offset.x), round1(o.offset.y)};
                                           return j;
                                         })},
                                        {"beams_unsupported", first(c.beams_unsupported, element)},
                                        {"columns_unsupported", first(c.columns_unsupported, element)}}};
                   }});

  // Edits of the finished model: a build works item by item from the drawings and must not use them.
  auto edit = [&](const char* name, const char* about, json props, std::vector<std::string> required, std::function<json(const json&)> run) {
    props["step_id"] = str();
    server.add_tool({name, about, schema(std::move(props), std::move(required)), [d, hooks, run = std::move(run)](const json& a) {
                       if (hooks->edit_scope && !hooks->edit_scope().empty()) throw ToolError("not while a build is running: pause it first");
                       StepScope step(*d, a);
                       json out = run(a);
                       step.commit();
                       if (hooks->on_change) hooks->on_change();
                       return ToolOutput{std::move(out)};
                     }});
  };

  edit("move_grids",
       "Move grid lines by [dx, dy]. with_elements true: columns, beam and wall ends and slab corners on those lines go along; false: only the lines move. "
       "To change one spacing, move every line on one side of it.",
       {{"labels", list(str())}, {"by_mm", by_schema()}, {"with_elements", {{"type", "boolean"}}}}, {"labels", "by_mm", "with_elements"}, [d](const json& a) {
         const auto labels = a["labels"].get<std::set<std::string>>();
         std::vector<ElementId> ids;
         std::set<std::string> known;
         for (const Element* e : d->elements(Category::Grid))
           if (const auto& l = std::get<Grid>(e->data).label; labels.contains(l)) ids.push_back(e->id), known.insert(l);
         for (const auto& l : labels)
           if (!known.contains(l)) throw ToolError("no grid line is called " + l + "; nothing was moved");
         const std::size_t along = move_grids(*d, ids, by(a), a["with_elements"]);
         return json{{"moved_lines", ids.size()}, {"moved_elements", along}};
       });

  edit("rename_grid", "Give a grid line another label (case-sensitive).", {{"label", str()}, {"new_label", str()}}, {"label", "new_label"}, [d](const json& a) {
    rename_grid(*d, a["label"], a["new_label"]);
    return json{{"label", a["new_label"]}};
  });

  edit("move_elements", "Move columns, beams, slabs or walls by [dx, dy].", {{"ids", ids_schema()}, {"by_mm", by_schema()}}, {"ids", "by_mm"}, [d](const json& a) {
    const auto ids = a["ids"].get<std::set<ElementId>>();
    move_elements(*d, {ids.begin(), ids.end()}, by(a));
    return json{{"moved", ids.size()}};
  });

  edit("copy_to_levels",
       "Copy elements to other levels, for typical floors. Give ids, or from_level for everything that stands on that level (category narrows it). "
       "What is already there is left as it is.",
       {{"ids", ids_schema()}, {"from_level", str()}, {"category", {{"type", "string"}, {"enum", {"Column", "Beam", "Slab", "Wall"}}}}, {"levels", list(str())}}, {"levels"},
       [d](const json& a) {
         if (a.contains("ids") == a.contains("from_level")) throw ToolError("give either ids or from_level");
         std::vector<ElementId> ids;
         if (a.contains("ids")) {
           ids = a["ids"].get<std::vector<ElementId>>();
         } else {
           const std::string from = a["from_level"];
           if (!d->find_level(from)) throw ToolError("level '" + from + "' does not exist");
           for (const Element* e : d->elements()) {
             if (a.contains("category") && a["category"] != to_string(e->category())) continue;
             if (level_of(*e) == from) ids.push_back(e->id);
           }
           if (ids.empty()) throw ToolError("nothing to copy stands on level '" + from + "'");
         }
         const CopyResult r = copy_to_levels(*d, ids, a["levels"].get<std::vector<std::string>>());
         return json{{"created", r.created.size()}, {"already_there", r.already_there}};
       });

  edit("snap_to_grid",
       "Put column centres and beam ends that are within max_mm of a grid intersection exactly on it. Only for small errors: an offset shown on the drawing must stay.",
       {{"ids", ids_schema()}, {"max_mm", {{"type", "number"}, {"minimum", 1}, {"maximum", 500}, {"description", "default 50"}}}}, {}, [d](const json& a) {
         const auto moved = snap_to_grid(*d, a.value("ids", std::vector<ElementId>{}), a.value("max_mm", 50.0));
         return json{{"moved", moved.size()}};
       });

  edit("rename_level", "Rename a level; everything on it follows.", {{"name", str()}, {"new_name", str()}}, {"name", "new_name"}, [d](const json& a) {
    rename_level(*d, a["name"], a["new_name"]);
    return json{{"name", a["new_name"]}};
  });

  for (const bool back : {true, false})
    server.add_tool({back ? "undo" : "redo", back ? "Undo the last step (the user's or the agent's)." : "Redo the step undone last.", schema(json::object()), [d, hooks, back](const json&) {
                       if (d->in_step() || (hooks->edit_scope && !hooks->edit_scope().empty())) throw ToolError("a step is open or a build is running");
                       if (back ? !d->can_undo() : !d->can_redo()) throw ToolError(back ? "nothing to undo" : "nothing to redo");
                       back ? d->undo() : d->redo();
                       if (hooks->on_change) hooks->on_change();
                       return ToolOutput{{{"can_undo", d->can_undo()}, {"can_redo", d->can_redo()}}};
                     }});
}

}  // namespace mcc::mcp
