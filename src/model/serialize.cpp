#include "model/serialize.hpp"

#include <format>

namespace mcc::model {

using nlohmann::json;

namespace {
template <class... Ts>
struct overloaded : Ts... {
  using Ts::operator()...;
};

const char* profile_kind_str(ProfileKind k) {
  switch (k) {
    case ProfileKind::Rectangle: return "rectangle";
    case ProfileKind::Circle: return "circle";
    case ProfileKind::Thickness: return "thickness";
  }
  return "?";
}

ProfileKind profile_kind_from(const std::string& s) {
  if (s == "rectangle") return ProfileKind::Rectangle;
  if (s == "circle") return ProfileKind::Circle;
  if (s == "thickness") return ProfileKind::Thickness;
  throw ModelError(std::format("unknown profile kind '{}'", s));
}

Category category_from(const json& j) {
  auto c = category_from_string(j.get<std::string>());
  if (!c) throw ModelError(std::format("unknown category '{}'", j.get<std::string>()));
  return *c;
}
}  // namespace

void to_json(json& j, const Vec2& v) { j = json::array({v.x, v.y}); }
void from_json(const json& j, Vec2& v) { v = {j.at(0).get<double>(), j.at(1).get<double>()}; }

void to_json(json& j, const Profile& p) {
  j = {{"kind", profile_kind_str(p.kind)}};
  switch (p.kind) {
    case ProfileKind::Rectangle: j["width"] = p.width; j["depth"] = p.depth; break;
    case ProfileKind::Circle: j["diameter"] = p.diameter; break;
    case ProfileKind::Thickness: j["thickness"] = p.thickness; break;
  }
}
void from_json(const json& j, Profile& p) {
  p = {};
  p.kind = profile_kind_from(j.at("kind").get<std::string>());
  p.width = j.value("width", 0.0);
  p.depth = j.value("depth", 0.0);
  p.diameter = j.value("diameter", 0.0);
  p.thickness = j.value("thickness", 0.0);
}

void to_json(json& j, const ElementType& t) {
  j = {{"name", t.name}, {"category", to_string(t.category)}, {"profile", t.profile}, {"material", t.material}};
  if (t.by_user) j["by_user"] = true;
}
void from_json(const json& j, ElementType& t) {
  t.name = j.at("name").get<std::string>();
  t.category = category_from(j.at("category"));
  t.profile = j.at("profile").get<Profile>();
  t.material = j.value("material", std::string("Concrete"));
  t.by_user = j.value("by_user", false);
}

void to_json(json& j, const Evidence& e) {
  j = {{"sheet_id", e.sheet_id}, {"quote", e.quote}, {"memory_ids", e.memory_ids}};
  if (e.bbox) j["bbox"] = *e.bbox;
  if (e.attachment_id) j["attachment_id"] = e.attachment_id;
}
void from_json(const json& j, Evidence& e) {
  e.sheet_id = j.value("sheet_id", std::string{});
  e.quote = j.value("quote", std::string{});
  e.memory_ids = j.value("memory_ids", std::vector<std::string>{});
  e.attachment_id = j.value("attachment_id", std::int64_t{0});
  if (j.contains("bbox") && !j["bbox"].is_null()) e.bbox = j["bbox"].get<std::array<double, 4>>();
  else e.bbox.reset();
}

void to_json(json& j, const Provenance& p) {
  j = {{"step_id", p.step_id}, {"evidence", p.evidence}, {"confidence", p.confidence}, {"status", to_string(p.status)}};
}
void from_json(const json& j, Provenance& p) {
  p.step_id = j.value("step_id", std::string{});
  p.evidence = j.value("evidence", std::vector<Evidence>{});
  p.confidence = j.value("confidence", 1.0);
  p.status = status_from_string(j.value("status", std::string("Verified")));
}

void to_json(json& j, const ElementData& d) {
  std::visit(overloaded{
                 [&](const Level& l) { j = {{"name", l.name}, {"elevation", l.elevation}}; },
                 [&](const Grid& g) { j = {{"label", g.label}, {"start", g.start}, {"end", g.end}}; },
                 [&](const Column& c) {
                   j = {{"type", c.type}, {"base_level", c.base_level}, {"top_level", c.top_level},
                        {"position", c.position}, {"rotation_deg", c.rotation_deg}};
                 },
                 [&](const Beam& b) {
                   j = {{"type", b.type}, {"level", b.level}, {"start", b.start}, {"end", b.end}, {"top_offset", b.top_offset}};
                 },
                 [&](const Slab& s) { j = {{"type", s.type}, {"level", s.level}, {"boundary", s.boundary}}; },
                 [&](const Wall& w) {
                   j = {{"type", w.type}, {"base_level", w.base_level}, {"top_level", w.top_level},
                        {"start", w.start}, {"end", w.end}};
                 },
             },
             d);
}

ElementData element_data_from_json(Category c, const json& j) {
  switch (c) {
    case Category::Level: return Level{j.at("name").get<std::string>(), j.at("elevation").get<double>()};
    case Category::Grid:
      return Grid{j.at("label").get<std::string>(), j.at("start").get<Vec2>(), j.at("end").get<Vec2>()};
    case Category::Column:
      return Column{j.at("type").get<std::string>(), j.at("base_level").get<std::string>(),
                    j.at("top_level").get<std::string>(), j.at("position").get<Vec2>(), j.value("rotation_deg", 0.0)};
    case Category::Beam:
      return Beam{j.at("type").get<std::string>(), j.at("level").get<std::string>(), j.at("start").get<Vec2>(),
                  j.at("end").get<Vec2>(), j.value("top_offset", 0.0)};
    case Category::Slab:
      return Slab{j.at("type").get<std::string>(), j.at("level").get<std::string>(),
                  j.at("boundary").get<std::vector<Vec2>>()};
    case Category::Wall:
      return Wall{j.at("type").get<std::string>(), j.at("base_level").get<std::string>(),
                  j.at("top_level").get<std::string>(), j.at("start").get<Vec2>(), j.at("end").get<Vec2>()};
  }
  throw ModelError("unknown category");
}

void to_json(json& j, const Element& e) {
  j = {{"id", e.id}, {"key", e.key}, {"category", to_string(e.category())}, {"data", e.data}, {"provenance", e.provenance}};
}
void from_json(const json& j, Element& e) {
  e.id = j.at("id").get<ElementId>();
  e.key = j.at("key").get<std::string>();
  e.data = element_data_from_json(category_from(j.at("category")), j.at("data"));
  e.provenance = j.at("provenance").get<Provenance>();
}

}  // namespace mcc::model
