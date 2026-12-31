#include "agent/draft_edits.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "mcp/model_tools.hpp"
#include "model/serialize.hpp"

namespace mcc::agent {

using model::Document;
using model::Element;
using model::ElementId;
using nlohmann::json;

namespace {

// 8999.999999 -> 9000 on the card.
json rounded(json j) {
  if (j.is_number_float()) {
    const double v = std::round(j.get<double>() * 10) / 10;
    return v == std::round(v) && std::abs(v) < 1e15 ? json(std::int64_t(v)) : json(v);
  }
  if (j.is_structured())
    for (auto& v : j) v = rounded(v);
  return j;
}

std::string free_step_id(const Document& doc) {
  std::set<std::string> used;
  for (const Element* e : doc.elements()) used.insert(e->provenance.step_id);
  for (int n = 1;; ++n)
    if (std::string id = std::format("chat-{}", n); !used.contains(id)) return id;
}

}  // namespace

const std::set<std::string>& DraftEdits::change_tools() {
  static const std::set<std::string> names = {"create_levels", "create_grids", "extend_grids",  "delete_grids",    "define_type",  "place_columns", "create_beams",   "create_slabs", "create_walls",
                                              "set_properties", "delete_elements", "move_grids", "rename_grid", "move_elements", "copy_to_levels", "snap_to_grid", "rename_level"};
  return names;
}

DraftEdits::DraftEdits(const Document& doc, double confidence_threshold) : base_(doc), copy_(doc), step_id_(free_step_id(doc)) {
  mcp::ModelToolHooks hooks;
  hooks.confidence_threshold = confidence_threshold;
  mcp::register_model_tools(server_, copy_, hooks);
}

std::optional<json> DraftEdits::call(const ToolCall& c) {
  static const std::set<std::string> reads = {"query_elements", "get_model_summary", "list_grids", "check_model"};
  if (reads.contains(c.name)) return changed() ? std::optional(server_.call_tool(c.name, c.arguments)) : std::nullopt;
  if (!change_tools().contains(c.name)) return std::nullopt;

  json args = c.arguments.is_object() ? c.arguments : json::object();
  args["step_id"] = step_id_;
  std::map<ElementId, model::ElementData> before;
  for (const Element* e : copy_.elements()) before.emplace(e->id, e->data);
  const auto revision = copy_.revision();
  json r = server_.call_tool(c.name, args);
  if (r.value("isError", false) || copy_.revision() == revision) return r;
  calls_.push_back({{"tool", c.name}, {"arguments", args}});
  if (c.name != "rename_level")
    for (const Element* e : copy_.elements())
      if (const auto it = before.find(e->id); it == before.end() || it->second != e->data) direct_.insert(e->id);
  r["content"].push_back({{"type", "text"}, {"text", "Prepared only. The app shows the user a card with this change when you finish; the model changes when they press Apply."}});
  return r;
}

EditProposal DraftEdits::proposal(const std::string& user_text) const {
  EditProposal p;
  p.user_text = user_text;
  p.source = "model";
  int added = 0, edited = 0, deleted = 0;
  for (const auto& [name, t] : copy_.types())
    if (const auto* old = base_.find_type(name); !old || *old != t) {
      const auto& f = t.profile;
      const std::string size = f.kind == model::ProfileKind::Circle      ? std::format("dia {:.0f}", f.diameter)
                               : f.kind == model::ProfileKind::Thickness ? std::format("{:.0f} thick", f.thickness)
                                                                         : std::format("{:.0f}x{:.0f}", f.width, f.depth);
      p.ops.push_back({"define_type", 0, json(t), json(), std::format("{} ({}{})", name, size, old ? ", changes every element of this type" : "")});
    }
  for (const Element* e : copy_.elements()) {
    const Element* old = base_.find(e->id);
    if (!old) {
      p.ops.push_back({"add", e->id, json(), json(), describe_element(copy_, e->id)});
      ++added;
      continue;
    }
    if (old->data == e->data) continue;
    const json was = rounded(json(old->data)), now = rounded(json(e->data));
    json data = json::object(), before = json::object();
    for (const auto& [k, v] : now.items())
      if (!was.contains(k) || was[k] != v) data[k] = v, before[k] = was.value(k, json());
    p.ops.push_back({"set", e->id, data, before, describe_element(base_, e->id)});
    p.elements.push_back(e->id);
    ++edited;
  }
  for (const Element* e : base_.elements())
    if (!copy_.find(e->id)) {
      p.ops.push_back({"delete", e->id, json(), json(), describe_element(base_, e->id)});
      p.elements.push_back(e->id);
      ++deleted;
    }
  p.summary = std::format("{} added, {} changed, {} deleted:", added, edited, deleted);
  if (p.ops.empty()) return p;
  p.calls = calls_;
  p.step_id = step_id_;
  p.revision = base_.revision();
  p.confirmed = direct_;
  return p;
}

}  // namespace mcc::agent
