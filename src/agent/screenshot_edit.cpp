#include "agent/screenshot_edit.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <regex>

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <spdlog/spdlog.h>

#include "drawing/image.hpp"
#include "model/serialize.hpp"

namespace mcc::agent {

using nlohmann::json;
using model::Category;
using model::ElementId;

// ---------------- marks ----------------

std::array<float, 4> Mark::bounds() const {
  if (points.empty()) return {0, 0, 0, 0};
  std::array<float, 4> b{points[0][0], points[0][1], points[0][0], points[0][1]};
  for (const auto& p : points) {
    b[0] = std::min(b[0], p[0]);
    b[1] = std::min(b[1], p[1]);
    b[2] = std::max(b[2], p[0]);
    b[3] = std::max(b[3], p[1]);
  }
  return b;
}

bool Mark::contains(float x, float y) const {
  if (kind == "rect") {
    if (points.size() < 2) return false;
    auto b = bounds();
    return x >= b[0] && x <= b[2] && y >= b[1] && y <= b[3];
  }
  if (points.size() < 3) return false;
  bool inside = false;  // even-odd rule; the ring is closed implicitly
  for (std::size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
    const auto& a = points[i];
    const auto& b = points[j];
    if ((a[1] > y) != (b[1] > y) && x < (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]) + a[0]) inside = !inside;
  }
  return inside;
}

json Attachment::meta() const {
  json marks_j = json::array();
  for (const auto& m : marks) marks_j.push_back({{"kind", m.kind}, {"points", m.points}});
  json j = {{"id", id}, {"width", width}, {"height", height}, {"source", source}, {"marks", marks_j}, {"user_text", user_text}, {"created", created}};
  if (!camera.is_null()) j["camera"] = camera;
  if (!sheet_id.empty()) j["sheet_id"] = sheet_id;
  if (sheet_region) j["sheet_region"] = *sheet_region;
  return j;
}

Attachment Attachment::from_meta(const json& j, std::string png) {
  Attachment a;
  a.id = j.value("id", std::int64_t{0});
  a.width = j.value("width", 0);
  a.height = j.value("height", 0);
  a.source = j.value("source", std::string("external"));
  for (const auto& m : j.value("marks", json::array()))
    a.marks.push_back({m.value("kind", std::string("rect")), m.value("points", std::vector<std::array<float, 2>>{})});
  a.user_text = j.value("user_text", std::string{});
  a.created = j.value("created", std::string{});
  a.camera = j.value("camera", json());
  a.sheet_id = j.value("sheet_id", std::string{});
  if (j.contains("sheet_region") && j["sheet_region"].is_array()) a.sheet_region = j["sheet_region"].get<std::array<double, 4>>();
  a.png = std::move(png);
  return a;
}

std::vector<ElementId> ids_under_marks(const Attachment& a, int min_pixels) {
  if (a.source != "capture_3d" || a.width <= 0 || a.height <= 0 || a.id_buffer.size() != std::size_t(a.width) * a.height) return {};
  std::map<ElementId, int> hits;
  for (const auto& m : a.marks) {
    auto b = m.bounds();
    const int x0 = std::max(0, int(std::floor(b[0]))), y0 = std::max(0, int(std::floor(b[1])));
    const int x1 = std::min(a.width - 1, int(std::ceil(b[2]))), y1 = std::min(a.height - 1, int(std::ceil(b[3])));
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
        const std::uint32_t id = a.id_buffer[std::size_t(y) * a.width + x];
        if (id && m.contains(x + 0.5f, y + 0.5f)) ++hits[id];
      }
  }
  std::vector<ElementId> out;
  for (const auto& [id, n] : hits)
    if (n >= min_pixels) out.push_back(id);
  return out;
}

std::optional<std::array<double, 4>> marked_sheet_region(const Attachment& a) {
  if (a.source != "capture_drawing" || !a.sheet_region || a.width <= 0 || a.height <= 0) return std::nullopt;
  const auto& r = *a.sheet_region;
  if (a.marks.empty()) return r;
  std::array<float, 4> u{1e30f, 1e30f, -1e30f, -1e30f};
  for (const auto& m : a.marks) {
    auto b = m.bounds();
    u = {std::min(u[0], b[0]), std::min(u[1], b[1]), std::max(u[2], b[2]), std::max(u[3], b[3])};
  }
  auto sx = [&](double px) { return r[0] + std::clamp(px, 0.0, double(a.width)) / a.width * (r[2] - r[0]); };
  auto sy = [&](double py) { return r[1] + std::clamp(py, 0.0, double(a.height)) / a.height * (r[3] - r[1]); };
  return std::array<double, 4>{sx(u[0]), sy(u[1]), sx(u[2]), sy(u[3])};
}

std::string burn_marks(const std::string& png, const std::vector<Mark>& marks) {
  if (marks.empty()) return png;
  auto img = drawing::decode_png(png);
  if (!img) return png;
  const int t = std::max(2, std::min(img->width, img->height) / 300);  // line half-width
  auto dot = [&](int cx, int cy) {
    for (int y = cy - t; y <= cy + t; ++y)
      for (int x = cx - t; x <= cx + t; ++x) {
        if (x < 0 || y < 0 || x >= img->width || y >= img->height) continue;
        auto* p = &img->rgba[(std::size_t(y) * img->width + x) * 4];
        p[0] = 255, p[1] = 0, p[2] = 0, p[3] = 255;
      }
  };
  auto line = [&](std::array<float, 2> a, std::array<float, 2> b) {
    const float len = std::hypot(b[0] - a[0], b[1] - a[1]);
    const int steps = std::max(1, int(len));
    for (int i = 0; i <= steps; ++i) {
      float f = float(i) / steps;
      dot(int(a[0] + f * (b[0] - a[0])), int(a[1] + f * (b[1] - a[1])));
    }
  };
  for (const auto& m : marks) {
    if (m.kind == "rect" && m.points.size() >= 2) {
      auto b = m.bounds();
      line({b[0], b[1]}, {b[2], b[1]});
      line({b[2], b[1]}, {b[2], b[3]});
      line({b[2], b[3]}, {b[0], b[3]});
      line({b[0], b[3]}, {b[0], b[1]});
    } else if (m.points.size() >= 2) {
      for (std::size_t i = 0; i < m.points.size(); ++i) line(m.points[i], m.points[(i + 1) % m.points.size()]);
    }
  }
  return drawing::encode_png(*img);
}

std::optional<Attachment> attachment_from_file_bytes(const std::string& bytes) {
  auto img = drawing::decode_image(bytes);
  if (!img || img->width <= 0 || img->height <= 0) return std::nullopt;
  Attachment a;
  a.width = img->width;
  a.height = img->height;
  a.png = drawing::encode_png(*img);
  a.source = "external";
  return a;
}

// ---------------- element descriptions ----------------

namespace {

json data_of(const model::Element& e) {
  json j;
  model::to_json(j, e.data);
  return j;
}

std::string level_of(const json& d) {
  for (const char* k : {"base_level", "level", "name"})
    if (d.contains(k) && d[k].is_string()) return d[k];
  return "";
}

std::string profile_text(const model::Profile& p) {
  switch (p.kind) {
    case model::ProfileKind::Circle: return std::format("dia {:.0f}", p.diameter);
    case model::ProfileKind::Rectangle: return std::format("{:.0f}x{:.0f}", p.width, p.depth);
    default: return std::format("{:.0f} thick", p.thickness);
  }
}

std::string short_text(std::string s, std::size_t n) {
  if (s.size() > n) s = s.substr(0, n) + "...";
  return s;
}

const std::set<std::string> kAddTools = {"place_columns", "create_beams", "create_slabs", "create_walls"};

std::string add_field(const std::string& tool) {
  if (tool == "place_columns") return "columns";
  if (tool == "create_beams") return "beams";
  if (tool == "create_slabs") return "slabs";
  return "walls";
}

}  // namespace

std::string describe_element(const model::Document& doc, ElementId id) {
  const model::Element* e = doc.find(id);
  if (!e) return std::format("#{} (deleted)", id);
  json d = data_of(*e);
  std::string type = d.value("type", std::string{});
  std::string lv = level_of(d);
  std::string extra;
  if (!type.empty()) extra = type;
  if (!lv.empty() && e->category() != Category::Level) extra += (extra.empty() ? "" : ", ") + lv;
  return std::format("{} {}{} #{}", model::to_string(e->category()), e->key, extra.empty() ? "" : " (" + extra + ")", id);
}

json element_table(const model::Document& doc, const std::vector<ElementId>& ids) {
  json out = json::array();
  for (ElementId id : ids) {
    const model::Element* e = doc.find(id);
    if (!e) continue;
    out.push_back({{"id", id},
                   {"category", model::to_string(e->category())},
                   {"key", e->key},
                   {"data", data_of(*e)},
                   {"status", model::to_string(e->provenance.status)}});
  }
  return out;
}

// ---------------- proposals ----------------

std::string EditProposal::render() const {
  std::string s = summary.empty() ? "Proposed edit:" : summary;
  constexpr std::size_t kShown = 20;
  for (std::size_t i = 0; i < ops.size() && i < kShown; ++i) {
    const auto& op = ops[i];
    if (op.op == "set") {
      for (const auto& [k, v] : op.data.items())
        s += std::format("\n- {}: {} {} -> {}", op.label, k, op.before.contains(k) ? op.before[k].dump() : "?", v.dump());
    } else if (op.op == "define_type") {
      s += std::format("\n- new type {}", op.label);
    } else if (op.op == "add") {
      s += std::format("\n- add {}", op.label);
    } else if (op.op == "delete") {
      s += std::format("\n- delete {}", op.label);
    }
  }
  if (ops.size() > kShown) s += std::format("\n- and {} more", ops.size() - kShown);
  s += "\nNothing changes until you press Apply; one Undo reverts all of it.";
  return s;
}

EditProposal rule_based_edit(const model::Document& doc, const std::string& text, const std::vector<ElementId>& targets) {
  EditProposal p;
  p.user_text = text;
  p.elements = targets;
  p.source = "rule";
  if (targets.empty()) return p;
  std::string lower = text;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });

  static const std::regex size_re(R"((\d{2,4})\s*(?:x|by|\*)\s*(\d{2,4}))");
  static const std::regex del_re(R"(\b(delete|remove|get rid of)\b)");
  std::smatch m;
  const bool has_size = std::regex_search(lower, m, size_re);
  if (!has_size && std::regex_search(lower, del_re)) {
    for (ElementId id : targets) {
      const model::Element* e = doc.find(id);
      if (!e || e->category() == Category::Level) continue;
      p.ops.push_back({"delete", id, json(), json(), describe_element(doc, id)});
    }
    p.summary = std::format("Delete {} element{}.", p.ops.size(), p.ops.size() == 1 ? "" : "s");
    return p;
  }
  if (!has_size) return p;

  const double w = std::stod(m[1].str()), dpt = std::stod(m[2].str());
  const std::string dims = std::format("{:.0f}x{:.0f}", w, dpt);
  // A mark in a 3D view also catches the slab or wall behind the columns: a section size only applies to
  // columns and beams, so those others are left out. Both columns and beams marked = ambiguous: ask the model.
  std::optional<Category> cat;
  std::vector<ElementId> sized;
  for (ElementId id : targets) {
    const model::Element* e = doc.find(id);
    if (!e) return p;
    Category c = e->category();
    if (c != Category::Column && c != Category::Beam) continue;
    if (cat && *cat != c) return EditProposal{text, "", targets, {}, "rule"};
    cat = c;
    sized.push_back(id);
  }
  if (sized.empty()) return EditProposal{text, "", targets, {}, "rule"};  // sizes of other kinds: ask the model
  p.elements = sized;
  static const std::regex dims_in_name(R"(\d{2,4}\s*[xX]\s*\d{2,4})");
  std::map<std::string, std::string> renamed;  // old type -> new type
  for (ElementId id : sized) {
    json d = data_of(*doc.find(id));
    const std::string old = d.value("type", std::string{});
    const model::ElementType* t = doc.find_type(old);
    if (t && t->profile.kind == model::ProfileKind::Rectangle && t->profile.width == w && t->profile.depth == dpt) continue;  // already that size
    if (!renamed.contains(old)) {
      std::string name = std::regex_search(old, dims_in_name) ? std::regex_replace(old, dims_in_name, dims, std::regex_constants::format_first_only)
                                                               : (old.empty() ? dims : old + " " + dims);
      const model::ElementType* existing = doc.find_type(name);
      if (existing && !(existing->profile.kind == model::ProfileKind::Rectangle && existing->profile.width == w && existing->profile.depth == dpt))
        name += " (edited)";
      renamed[old] = name;
      if (!existing || name.ends_with(" (edited)")) {
        json type = {{"name", name},
                     {"category", model::to_string(*cat)},
                     {"profile", {{"kind", "rectangle"}, {"width", w}, {"depth", dpt}}},
                     {"material", t ? t->material : std::string("Concrete")}};
        p.ops.push_back({"define_type", 0, type, json(), name + " (" + dims + ")"});
      }
    }
    p.ops.push_back({"set", id, {{"type", renamed[old]}}, {{"type", old}}, describe_element(doc, id)});
  }
  int n = 0;
  for (const auto& op : p.ops) n += op.op == "set";
  p.summary = n ? std::format("Change {} {}{} to {}.", n, *cat == Category::Column ? "column" : "beam", n == 1 ? "" : "s", dims)
                : std::format("The marked {}s are already {}.", *cat == Category::Column ? "column" : "beam", dims);
  if (!n) p.ops.clear();
  return p;
}

EditProposal parse_edit(const json& j, const std::string& text, const model::Document& doc, const std::vector<ElementId>& targets) {
  EditProposal p;
  p.user_text = text;
  p.elements = targets;
  p.source = "model";
  p.summary = j.value("summary", std::string{});
  const std::set<ElementId> allowed(targets.begin(), targets.end());
  std::set<std::string> new_types;
  std::vector<EditOp> defs, sets, adds, dels;
  std::vector<std::string> ignored;
  const json edits = j.value("edits", json::array());
  for (const auto& e : edits) {
    if (!e.is_object()) continue;
    const std::string op = e.value("op", std::string{});
    try {
      if (op == "define_type") {
        json t = e.value("type", json::object());
        model::ElementType parsed = t.get<model::ElementType>();
        if (parsed.name.empty()) throw std::runtime_error("type without a name");
        new_types.insert(parsed.name);
        defs.push_back({"define_type", 0, t, json(), parsed.name + " (" + profile_text(parsed.profile) + ")"});
      }
    } catch (const std::exception& ex) {
      ignored.push_back(std::string("define_type: ") + ex.what());
    }
  }
  for (const auto& e : edits) {
    if (!e.is_object()) continue;
    const std::string op = e.value("op", std::string{});
    if (op == "define_type") continue;
    if (op == "set" || op == "delete") {
      ElementId id = e.value("element_id", ElementId{0});
      const model::Element* el = doc.find(id);
      if (!el || !allowed.contains(id)) {
        ignored.push_back(std::format("{} on element {} (not one of the marked elements)", op, id));
        continue;
      }
      if (op == "delete") {
        dels.push_back({"delete", id, json(), json(), describe_element(doc, id)});
        continue;
      }
      json patch = e.value("data", json::object());
      json cur = data_of(*el), before = json::object(), keep = json::object();
      for (const auto& [k, v] : patch.items()) {
        if (!cur.contains(k)) {
          ignored.push_back(std::format("unknown field '{}' on {}", k, describe_element(doc, id)));
          continue;
        }
        if (k == "type" && v.is_string() && !doc.find_type(v.get<std::string>()) && !new_types.contains(v.get<std::string>())) {
          ignored.push_back(std::format("type '{}' does not exist", v.get<std::string>()));
          continue;
        }
        if (cur[k] == v) continue;
        before[k] = cur[k];
        keep[k] = v;
      }
      if (!keep.empty()) sets.push_back({"set", id, keep, before, describe_element(doc, id)});
    } else if (op == "add") {
      const std::string tool = e.value("tool", std::string{});
      json item = e.value("item", json::object());
      if (!kAddTools.contains(tool) || !item.is_object()) {
        ignored.push_back("add with tool '" + tool + "'");
        continue;
      }
      adds.push_back({"add", 0, {{"tool", tool}, {"item", item}}, json(), std::format("{} {}", tool.substr(tool.find('_') + 1), short_text(item.dump(), 120))});
    } else if (!op.empty()) {
      ignored.push_back("op '" + op + "'");
    }
  }
  for (auto* v : {&defs, &sets, &adds, &dels}) p.ops.insert(p.ops.end(), v->begin(), v->end());
  // a type nobody uses is noise
  std::erase_if(p.ops, [&](const EditOp& o) {
    if (o.op != "define_type") return false;
    const std::string name = o.data.value("name", std::string{});
    for (const auto& s : p.ops)
      if ((s.op == "set" && s.data.value("type", std::string{}) == name) || (s.op == "add" && s.data["item"].value("type", std::string{}) == name)) return false;
    return true;
  });
  if (!ignored.empty()) {
    spdlog::info("edit proposal: ignored {}", json(ignored).dump());
    p.summary += std::format(" (I left out {} edit{} I could not apply: {})", ignored.size(), ignored.size() == 1 ? "" : "s", short_text(json(ignored).dump(), 300));
  }
  return p;
}

EditProposal propose_edit(const VlmClient& client, const Attachment& a, const std::string& text, const model::Document& doc,
                          const std::vector<ElementId>& targets) {
  json types = json::array();
  for (const auto& [_, t] : doc.types()) types.push_back(t);
  std::string prompt = std::format(
      "You are the modelling agent of MCC BIM Studio. The user attached a screenshot of the structural model (marked areas are "
      "outlined in red) and asked for a change. The elements they mean are listed below; change ONLY these.\n\n"
      "User's request: \"{}\"\n\nElements meant (mm):\n{}\n\nExisting element types:\n{}\n\n"
      "Reply with ONE JSON object:\n"
      "{{\"summary\": \"one sentence: what you will change\",\n"
      " \"edits\": [\n"
      "  {{\"op\": \"set\", \"element_id\": <id>, \"data\": {{<field>: <new value>}}}}   (fields as in the element's data),\n"
      "  {{\"op\": \"define_type\", \"type\": {{\"name\": \"C1 900x900\", \"category\": \"Column\", \"profile\": {{\"kind\": \"rectangle\", \"width\": 900, \"depth\": 900}}}}}}"
      "   (a new size needs a new type; then set the elements' \"type\" to it),\n"
      "  {{\"op\": \"add\", \"tool\": \"place_columns|create_beams|create_slabs|create_walls\", \"item\": {{...one item for that tool...}}}},\n"
      "  {{\"op\": \"delete\", \"element_id\": <id>}}\n"
      " ]}}\n"
      "Keep sizes and numbers exactly as the user gave them. If the request is unclear, return no edits and say what you need in summary.",
      text, element_table(doc, targets).dump(), types.dump());
  auto res = client.chat({ChatMessage::user(prompt, {burn_marks(a.png, a.marks)})}, {.json_mode = true, .max_tokens = 1500});
  spdlog::info("edit proposal (raw model reply): {}", res.content.substr(0, 2000));
  auto b = res.content.find('{');
  json j = json::parse(b == std::string::npos ? res.content : res.content.substr(b), nullptr, false);
  if (j.is_discarded() || !j.is_object()) j = json::object();
  return parse_edit(j, text, doc, targets);
}

Candidates parse_candidates(const json& j, const model::Document& doc) {
  Candidates c;
  c.reason = j.value("reason", std::string{});
  for (const auto& v : j.value("element_ids", json::array()))
    if (v.is_number_integer() && doc.find(v.get<ElementId>()) &&
        std::find(c.ids.begin(), c.ids.end(), v.get<ElementId>()) == c.ids.end())
      c.ids.push_back(v.get<ElementId>());
  return c;
}

Candidates identify_elements(const VlmClient& client, const Attachment& a, const std::string& text, const model::Document& doc,
                             const std::optional<std::string>& model_render_png) {
  std::vector<ElementId> all;
  for (const model::Element* e : doc.elements())
    if (e->category() != Category::Level) all.push_back(e->id);
  if (all.size() > 400) all.resize(400);
  json table = json::array();
  for (const auto& row : element_table(doc, all)) table.push_back({{"id", row["id"]}, {"category", row["category"]}, {"key", row["key"]}, {"data", row["data"]}});
  std::string prompt = std::format(
      "You are the modelling agent of MCC BIM Studio. The user attached a screenshot taken OUTSIDE this app (e.g. in Revit) and "
      "marked part of it in red. Work out which elements of OUR model they mean.{}\n\n"
      "User's message: \"{}\"\n\nOur model's elements (mm; grid keys like col:L1:A/1 give the grid position):\n{}\n\n"
      "Reply with ONE JSON object: {{\"element_ids\": [ids you are confident about], \"reason\": \"how you matched them\"}}. "
      "If nothing in the screenshot can be matched to the model, return an empty list and say why.",
      model_render_png ? " The second image is a plan render of our model for comparison." : "", text, table.dump());
  std::vector<std::string> images = {burn_marks(a.png, a.marks)};
  if (model_render_png) images.push_back(*model_render_png);
  auto res = client.chat({ChatMessage::user(prompt, images)}, {.json_mode = true, .max_tokens = 800});
  spdlog::info("identify elements (raw model reply): {}", res.content.substr(0, 1500));
  auto b = res.content.find('{');
  json j = json::parse(b == std::string::npos ? res.content : res.content.substr(b), nullptr, false);
  if (j.is_discarded() || !j.is_object()) j = json::object();
  return parse_candidates(j, doc);
}

// ---------------- apply ----------------

std::string ApplyResult::text() const {
  return std::format("Applied as step {}: {} element{} changed or added{}. One Undo reverts it.", step_id, touched.size(),
                     touched.size() == 1 ? "" : "s", deleted ? std::format(", {} deleted", deleted) : "");
}

namespace {

// Repeats the calls that were tried on a copy. The model must still be the one they were tried on: element ids and "what
// is already there" would differ.
ApplyResult apply_calls(mcp::McpServer& server, model::Document& doc, const EditProposal& p) {
  if (doc.revision() != p.revision) throw std::runtime_error("the model has changed since this was prepared; ask again");
  ApplyResult out;
  out.step_id = p.step_id;
  doc.begin_step(p.step_id);
  try {
    for (const auto& c : p.calls) {
      const json r = server.call_tool(c["tool"], c["arguments"]);
      if (r.value("isError", false)) throw std::runtime_error(r["content"][0].value("text", std::string{}));
    }
    const model::Evidence said{.sheet_id = "user", .bbox = {}, .quote = short_text(p.user_text, 300), .memory_ids = {}};
    for (const auto& op : p.ops) {
      if (op.op == "delete") ++out.deleted;
      if (op.op == "add" || op.op == "set") out.touched.push_back(op.element);
      if (op.op == "define_type")
        if (const model::ElementType* t = doc.find_type(op.data.value("name", std::string{}))) {
          model::ElementType mine = *t;
          mine.by_user = true;
          doc.define_type(mine);
        }
    }
    for (const ElementId id : p.confirmed)
      if (const model::Element* e = doc.find(id)) {
        model::Provenance now = e->provenance;
        now.evidence.push_back(said);
        now.status = model::Status::Verified;
        now.confidence = 1;
        doc.set_provenance(id, now);
      }
    doc.commit_step();
  } catch (const std::exception& ex) {
    if (doc.in_step()) doc.rollback_step();
    throw std::runtime_error(std::string("the edit was not applied (nothing changed): ") + ex.what());
  }
  return out;
}

}  // namespace

ApplyResult apply_edit(mcp::McpServer& server, model::Document& doc, const EditProposal& p, const std::string& step_id,
                       std::int64_t attachment_id) {
  if (p.ops.empty()) throw std::runtime_error("the proposal has no edits");
  if (doc.in_step()) throw std::runtime_error("a step is open (the agent is working); try again when it has finished");
  if (!p.calls.empty()) return apply_calls(server, doc, p);
  json evidence = {{"sheet_id", "user-screenshot"}, {"quote", short_text(p.user_text, 300)}};
  if (attachment_id) evidence["attachment_id"] = attachment_id;

  auto call = [&](const std::string& tool, const json& args) {
    json r = server.call_tool(tool, args);
    const json sc = r.value("structuredContent", json::object());
    if (r.value("isError", false) || sc.value("error_count", 0) > 0) {
      std::string why = r.value("isError", false) ? r["content"][0].value("text", std::string{}) : std::string{};
      for (const auto& it : sc.value("results", json::array()))
        if (!it.value("ok", true)) why += (why.empty() ? "" : "; ") + it.value("error", std::string{});
      throw std::runtime_error(tool + ": " + why);
    }
    return sc;
  };

  ApplyResult out;
  out.step_id = step_id;
  call("begin_step", {{"step_id", step_id}});
  try {
    json types = json::array(), updates = json::array(), deletes = json::array();
    std::map<std::string, json> adds;
    for (const auto& op : p.ops) {
      if (op.op == "define_type") types.push_back(op.data);
      else if (op.op == "set") {
        json ev = json::array();
        if (const model::Element* e = doc.find(op.element)) ev = e->provenance.evidence;
        ev.push_back(evidence);
        updates.push_back({{"element_id", op.element}, {"data", op.data}, {"status", "Verified"}, {"confidence", 1.0}, {"evidence", ev}});
      } else if (op.op == "add") {
        json item = op.data["item"];
        item["status"] = "Verified";
        item["confidence"] = 1.0;
        item["evidence"] = json::array({evidence});
        adds[op.data["tool"].get<std::string>()].push_back(item);
      } else if (op.op == "delete") {
        deletes.push_back(op.element);
      }
    }
    if (!types.empty()) call("define_type", {{"types", types}});
    if (!updates.empty()) {
      json sc = call("set_properties", {{"updates", updates}});
      for (const auto& r : sc.value("results", json::array())) out.touched.push_back(r.value("element_id", ElementId{0}));
    }
    for (const auto& [tool, items] : adds) {
      json sc = call(tool, {{add_field(tool), items}});
      for (const auto& r : sc.value("results", json::array())) out.touched.push_back(r.value("element_id", ElementId{0}));
    }
    if (!deletes.empty()) {
      call("delete_elements", {{"ids", deletes}});
      out.deleted = int(deletes.size());
    }
    call("commit_step", json::object());
  } catch (const std::exception& ex) {
    server.call_tool("rollback_step", json::object());
    throw std::runtime_error(std::string("the edit was not applied (nothing changed): ") + ex.what());
  }
  return out;
}

std::optional<TeachingProposal> lesson_from_edit(const model::Document& doc, const EditProposal& p) {
  // old type -> (new type, elements edited)
  std::map<std::string, std::pair<std::string, std::set<ElementId>>> changes;
  for (const auto& op : p.ops) {
    if (op.op != "set" || !op.data.contains("type") || !op.before.contains("type")) continue;
    auto& c = changes[op.before["type"].get<std::string>()];
    c.first = op.data["type"].get<std::string>();
    c.second.insert(op.element);
  }
  for (const auto& [old, change] : changes) {
    const auto& [nu, edited] = change;
    std::set<ElementId> all_of_type;
    Category cat = Category::Column;
    for (const model::Element* e : doc.elements()) {
      json d = data_of(*e);
      if (d.value("type", std::string{}) == old) {
        all_of_type.insert(e->id);
        cat = e->category();
      }
    }
    if (all_of_type.size() < 2 || all_of_type != edited) continue;  // one-off fix, not a systematic mistake
    std::string new_profile;
    for (const auto& op : p.ops)
      if (op.op == "define_type" && op.data.value("name", std::string{}) == nu) new_profile = profile_text(op.data.get<model::ElementType>().profile);
    if (new_profile.empty())
      if (const model::ElementType* t = doc.find_type(nu)) new_profile = profile_text(t->profile);
    std::string old_profile;
    if (const model::ElementType* t = doc.find_type(old)) old_profile = profile_text(t->profile);
    std::string mark = old.substr(0, old.find(' '));
    const std::string what = cat == Category::Column ? "columns" : cat == Category::Beam ? "beams" : "elements";
    TeachingProposal t;
    t.teaching = true;
    t.user_text = p.user_text;
    t.scope = "project";
    t.summary = std::format("You changed every one of the {} {} of type '{}'{} to '{}'{}. Should I remember that type {} is {} on this project?",
                            all_of_type.size(), what, old, old_profile.empty() ? "" : " (" + old_profile + ")", nu,
                            new_profile.empty() ? "" : " (" + new_profile + ")", mark, new_profile.empty() ? "'" + nu + "'" : new_profile);
    LessonDraft l;
    l.rule = std::format("Type {} {} are {}{} (the user corrected '{}' from a screenshot).", mark, what,
                         new_profile.empty() ? "'" + nu + "'" : new_profile, old_profile.empty() ? "" : ", not " + old_profile, old);
    l.trigger = mark;
    l.scope = "project";
    l.example = p.user_text;
    t.lessons.push_back(l);
    return t;
  }
  return std::nullopt;
}

// ---------------- storage ----------------

void ensure_attachment_table(SQLite::Database& db) {
  db.exec("CREATE TABLE IF NOT EXISTS attachments (id INTEGER PRIMARY KEY, created TEXT NOT NULL DEFAULT (datetime('now')), "
          "source TEXT NOT NULL, user_text TEXT NOT NULL DEFAULT '', png BLOB NOT NULL, meta TEXT NOT NULL)");
}

void save_attachment(SQLite::Database& db, const Attachment& a) {
  ensure_attachment_table(db);
  SQLite::Statement q(db, "INSERT INTO attachments(id, source, user_text, png, meta) VALUES(?, ?, ?, ?, ?) "
                          "ON CONFLICT(id) DO UPDATE SET source = excluded.source, user_text = excluded.user_text, "
                          "png = excluded.png, meta = excluded.meta");
  q.bind(1, a.id);
  q.bind(2, a.source);
  q.bind(3, a.user_text);
  q.bind(4, a.png.data(), int(a.png.size()));
  q.bind(5, a.meta().dump());
  q.exec();
}

std::optional<Attachment> load_attachment(SQLite::Database& db, std::int64_t id) {
  ensure_attachment_table(db);
  SQLite::Statement q(db, "SELECT png, meta, created FROM attachments WHERE id = ?");
  q.bind(1, id);
  if (!q.executeStep()) return std::nullopt;
  auto blob = q.getColumn(0);
  std::string png(static_cast<const char*>(blob.getBlob()), std::size_t(blob.getBytes()));
  json meta = json::parse(q.getColumn(1).getString(), nullptr, false);
  if (meta.is_discarded()) meta = json::object();
  Attachment a = Attachment::from_meta(meta, std::move(png));
  a.id = id;
  if (a.created.empty()) a.created = q.getColumn(2).getString();
  return a;
}

std::int64_t max_attachment_id(SQLite::Database& db) {
  ensure_attachment_table(db);
  SQLite::Statement q(db, "SELECT COALESCE(MAX(id), 0) FROM attachments");
  q.executeStep();
  return q.getColumn(0).getInt64();
}

}  // namespace mcc::agent
