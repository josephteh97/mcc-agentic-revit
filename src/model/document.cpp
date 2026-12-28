#include "model/document.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace mcc::model {

namespace {
template <class... Ts>
struct overloaded : Ts... {
  using Ts::operator()...;
};
}  // namespace

// ---------------- types ----------------

void Document::define_type(const ElementType& t) {
  require_step("define_type");
  if (t.name.empty()) throw ModelError("type name must not be empty");
  std::optional<ElementType> before;
  if (auto it = types_.find(t.name); it != types_.end()) before = it->second;
  if (before && *before == t) return;
  open_->types.push_back({t.name, before, t});
  put_type(t.name, t);
}

const ElementType* Document::find_type(const std::string& name) const {
  auto it = types_.find(name);
  return it == types_.end() ? nullptr : &it->second;
}

// ---------------- steps ----------------

void Document::begin_step(const std::string& step_id) {
  if (open_) throw ModelError(std::format("step '{}' is still open", open_->id));
  if (step_id.empty()) throw ModelError("step_id must not be empty");
  open_ = Step{step_id, {}, {}};
}

void Document::commit_step() {
  require_step("commit_step");
  if (!open_->elements.empty() || !open_->types.empty()) {
    undo_.push_back(std::move(*open_));
    redo_.clear();
  }
  open_.reset();
}

void Document::rollback_step() {
  require_step("rollback_step");
  revert(*open_);
  open_.reset();
}

const std::string& Document::open_step_id() const {
  require_step("open_step_id");
  return open_->id;
}

void Document::require_step(const char* op) const {
  if (!open_) throw ModelError(std::format("{} requires an open step (call begin_step first)", op));
}

// ---------------- elements ----------------

void Document::validate(const ElementData& data) const {
  auto need_level = [&](const std::string& n) {
    if (!find_level(n)) throw ModelError(std::format("level '{}' does not exist", n));
  };
  auto need_type = [&](const std::string& n, Category c) {
    const auto* t = find_type(n);
    if (!t) throw ModelError(std::format("type '{}' does not exist", n));
    if (t->category != c)
      throw ModelError(std::format("type '{}' is a {} type, not {}", n, to_string(t->category), to_string(c)));
  };
  std::visit(overloaded{
                 [&](const Level& l) {
                   if (l.name.empty()) throw ModelError("level name must not be empty");
                 },
                 [&](const Grid& g) {
                   if (g.label.empty()) throw ModelError("grid label must not be empty");
                   if (g.start == g.end) throw ModelError(std::format("grid '{}' has zero length", g.label));
                 },
                 [&](const Column& c) {
                   need_type(c.type, Category::Column);
                   need_level(c.base_level);
                   need_level(c.top_level);
                   if (find_level(c.top_level)->elevation <= find_level(c.base_level)->elevation)
                     throw ModelError("column top level must be above its base level");
                 },
                 [&](const Beam& b) {
                   need_type(b.type, Category::Beam);
                   need_level(b.level);
                   if (b.start == b.end) throw ModelError("beam has zero length");
                 },
                 [&](const Slab& s) {
                   need_type(s.type, Category::Slab);
                   need_level(s.level);
                   if (s.boundary.size() < 3) throw ModelError("slab boundary needs at least 3 points");
                 },
                 [&](const Wall& w) {
                   need_type(w.type, Category::Wall);
                   need_level(w.base_level);
                   need_level(w.top_level);
                   if (find_level(w.top_level)->elevation <= find_level(w.base_level)->elevation)
                     throw ModelError("wall top level must be above its base level");
                   if (w.start == w.end) throw ModelError("wall has zero length");
                 },
             },
             data);
}

ElementId Document::upsert(const std::string& key, ElementData data, Provenance prov) {
  require_step("upsert");
  if (key.empty()) throw ModelError("element key must not be empty");
  validate(data);
  // Levels are referenced by name, so a level name must stay unique across the model.
  if (auto* lv = std::get_if<Level>(&data)) {
    if (const Level* existing = find_level(lv->name)) {
      auto id = find_by_key(open_->id, key);
      bool same = id && std::get_if<Level>(&elements_.at(*id).data) == existing;
      if (!same) throw ModelError(std::format("level '{}' already exists", lv->name));
    }
  }
  prov.step_id = open_->id;

  if (auto existing = find_by_key(open_->id, key)) {
    const Element& cur = elements_.at(*existing);
    if (cur.data.index() != data.index())
      throw ModelError(std::format("key '{}' already holds a {}", key, to_string(cur.category())));
    Element next = cur;
    next.data = std::move(data);
    next.provenance = std::move(prov);
    if (next != cur) record(*existing, cur, next);
    return *existing;
  }
  Element e{next_id_++, key, std::move(data), std::move(prov)};
  record(e.id, std::nullopt, e);
  return e.id;
}

void Document::update(ElementId id, ElementData data, Provenance prov) {
  require_step("update");
  const Element* e = find(id);
  if (!e) throw ModelError(std::format("element {} does not exist", id));
  if (e->data.index() != data.index())
    throw ModelError(std::format("element {} is a {}; its category cannot change", id, to_string(e->category())));
  // Unchanged data is not re-checked: an element left invalid by a level move must still be markable (status only).
  if (data != e->data) validate(data);
  if (const auto* old_lv = std::get_if<Level>(&e->data)) {
    const auto& new_lv = std::get<Level>(data);
    if (new_lv.name != old_lv->name) {
      if (find_level(new_lv.name)) throw ModelError(std::format("level '{}' already exists", new_lv.name));
      for (const auto& [_, other] : elements_) {
        bool uses = std::visit(overloaded{
                                   [&](const Column& c) { return c.base_level == old_lv->name || c.top_level == old_lv->name; },
                                   [&](const Beam& b) { return b.level == old_lv->name; },
                                   [&](const Slab& s) { return s.level == old_lv->name; },
                                   [&](const Wall& w) { return w.base_level == old_lv->name || w.top_level == old_lv->name; },
                                   [](const auto&) { return false; },
                               },
                               other.data);
        if (uses) throw ModelError(std::format("level '{}' is used by element {}; cannot rename it", old_lv->name, other.id));
      }
    }
  }
  Element next = *e;
  next.data = std::move(data);
  prov.step_id = e->provenance.step_id;
  next.provenance = std::move(prov);
  if (next != *e) record(id, *e, next);
}

void Document::remove(ElementId id) {
  require_step("remove");
  const Element* e = find(id);
  if (!e) throw ModelError(std::format("element {} does not exist", id));
  if (const auto* lv = std::get_if<Level>(&e->data)) {
    for (const auto& [_, other] : elements_) {
      bool uses = std::visit(overloaded{
                                 [&](const Column& c) { return c.base_level == lv->name || c.top_level == lv->name; },
                                 [&](const Beam& b) { return b.level == lv->name; },
                                 [&](const Slab& s) { return s.level == lv->name; },
                                 [&](const Wall& w) { return w.base_level == lv->name || w.top_level == lv->name; },
                                 [](const auto&) { return false; },
                             },
                             other.data);
      if (uses) throw ModelError(std::format("level '{}' is still used by element {}", lv->name, other.id));
    }
  }
  record(id, *e, std::nullopt);
}

void Document::set_provenance(ElementId id, Provenance prov) {
  require_step("set_provenance");
  const Element* e = find(id);
  if (!e) throw ModelError(std::format("element {} does not exist", id));
  Element next = *e;
  next.provenance = std::move(prov);
  if (next != *e) record(id, *e, next);
}

const Element* Document::find(ElementId id) const {
  auto it = elements_.find(id);
  return it == elements_.end() ? nullptr : &it->second;
}

std::optional<ElementId> Document::find_by_key(const std::string& step_id, const std::string& key) const {
  auto it = key_index_.find({step_id, key});
  if (it == key_index_.end()) return std::nullopt;
  return it->second;
}

const Level* Document::find_level(const std::string& name) const {
  for (const auto& [_, e] : elements_)
    if (const auto* l = std::get_if<Level>(&e.data); l && l->name == name) return l;
  return nullptr;
}

std::vector<const Element*> Document::elements(std::optional<Category> filter) const {
  std::vector<const Element*> out;
  for (const auto& [_, e] : elements_)
    if (!filter || e.category() == *filter) out.push_back(&e);
  return out;
}

// ---------------- change log ----------------

void Document::put(ElementId id, const std::optional<Element>& e) {
  ++revision_;
  if (auto it = elements_.find(id); it != elements_.end()) {
    key_index_.erase({it->second.provenance.step_id, it->second.key});
    elements_.erase(it);
  }
  if (e) {
    elements_[id] = *e;
    key_index_[{e->provenance.step_id, e->key}] = id;
    next_id_ = std::max(next_id_, id + 1);
  }
}

void Document::put_type(const std::string& name, const std::optional<ElementType>& t) {
  ++revision_;
  if (t) types_[name] = *t;
  else types_.erase(name);
}

void Document::record(ElementId id, std::optional<Element> before, std::optional<Element> after) {
  put(id, after);
  open_->elements.push_back({id, std::move(before), std::move(after)});
}

void Document::revert(const Step& s) {
  for (auto it = s.elements.rbegin(); it != s.elements.rend(); ++it) put(it->id, it->before);
  for (auto it = s.types.rbegin(); it != s.types.rend(); ++it) put_type(it->name, it->before);
}

void Document::reapply(const Step& s) {
  for (const auto& c : s.types) put_type(c.name, c.after);
  for (const auto& c : s.elements) put(c.id, c.after);
}

void Document::restore(std::map<std::string, ElementType> types, std::vector<Element> elements) {
  if (open_) throw ModelError("cannot restore while a step is open");
  types_ = std::move(types);
  ++revision_;
  elements_.clear();
  key_index_.clear();
  undo_.clear();
  redo_.clear();
  next_id_ = 1;
  for (auto& e : elements) put(e.id, e);
}

void Document::undo() {
  if (open_) throw ModelError("cannot undo while a step is open");
  if (undo_.empty()) return;
  Step s = std::move(undo_.back());
  undo_.pop_back();
  revert(s);
  redo_.push_back(std::move(s));
}

void Document::redo() {
  if (open_) throw ModelError("cannot redo while a step is open");
  if (redo_.empty()) return;
  Step s = std::move(redo_.back());
  redo_.pop_back();
  reapply(s);
  undo_.push_back(std::move(s));
}

DeleteResult delete_elements(Document& doc, const std::vector<ElementId>& ids) {
  if (doc.in_step()) throw ModelError("another change is still open");
  DeleteResult r;
  doc.begin_step("user-delete");
  for (const bool levels : {false, true})
    for (ElementId id : ids) {
      const Element* e = doc.find(id);
      if (!e || (e->category() == Category::Level) != levels) continue;
      try {
        doc.remove(id);
        ++r.deleted;
      } catch (const ModelError& ex) {
        r.errors.push_back(ex.what());
      }
    }
  if (r.deleted) doc.commit_step();
  else doc.rollback_step();
  return r;
}

namespace {

constexpr double kSamePlace = 150;  // mm; parallel walls can stand close together

bool near(Vec2 a, Vec2 b, double tolerance = kSamePlace) { return std::hypot(a.x - b.x, a.y - b.y) <= tolerance; }

bool same_line(Vec2 a0, Vec2 a1, Vec2 b0, Vec2 b1) { return (near(a0, b0) && near(a1, b1)) || (near(a0, b1) && near(a1, b0)); }

// Two real columns cannot overlap by half: closer than half the narrower side means the same column.
double half_width(const Document& doc, const Column& c) {
  const ElementType* t = doc.find_type(c.type);
  if (!t) return kSamePlace;
  return (t->profile.kind == ProfileKind::Circle ? t->profile.diameter : std::min(t->profile.width, t->profile.depth)) / 2;
}

struct Extent {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0, area = 0;
};
Extent extent(const std::vector<Vec2>& p) {
  Extent e{p[0].x, p[0].y, p[0].x, p[0].y, 0};
  for (std::size_t i = 0; i < p.size(); ++i) {
    const Vec2 a = p[i], b = p[(i + 1) % p.size()];
    e = {std::min(e.x0, a.x), std::min(e.y0, a.y), std::max(e.x1, a.x), std::max(e.y1, a.y), e.area + (a.x * b.y - b.x * a.y) / 2};
  }
  e.area = std::abs(e.area);
  return e;
}

bool same_place(const Document& doc, const ElementData& x, const ElementData& y) {
  if (x.index() != y.index()) return false;
  if (const auto* a = std::get_if<Column>(&x)) {
    const auto& b = std::get<Column>(y);
    return a->base_level == b.base_level && near(a->position, b.position, std::min(half_width(doc, *a), half_width(doc, b)));
  }
  if (const auto* a = std::get_if<Beam>(&x)) {
    const auto& b = std::get<Beam>(y);
    return a->level == b.level && std::abs(a->top_offset - b.top_offset) <= kSamePlace && same_line(a->start, a->end, b.start, b.end);
  }
  if (const auto* a = std::get_if<Wall>(&x)) {
    const auto& b = std::get<Wall>(y);
    return a->base_level == b.base_level && same_line(a->start, a->end, b.start, b.end);
  }
  if (const auto* a = std::get_if<Slab>(&x)) {
    const auto& b = std::get<Slab>(y);
    if (a->level != b.level || a->boundary.size() < 3 || b.boundary.size() < 3) return false;
    const Extent p = extent(a->boundary), q = extent(b.boundary);
    return near({p.x0, p.y0}, {q.x0, q.y0}) && near({p.x1, p.y1}, {q.x1, q.y1}) && std::abs(p.area - q.area) <= 0.05 * std::max(p.area, q.area);
  }
  return false;  // levels and grid lines have their own identity
}

bool said_by_user(const Provenance& p) {
  return std::any_of(p.evidence.begin(), p.evidence.end(), [](const Evidence& e) { return e.sheet_id == "user"; });
}

}  // namespace

const Element* find_at_same_place(const Document& doc, const ElementData& data, ElementId ignore) {
  for (const Element* e : doc.elements())
    if (e->id != ignore && same_place(doc, data, e->data)) return e;
  return nullptr;
}

bool replaces(const Provenance& now, const Provenance& old) {
  if (said_by_user(now) != said_by_user(old)) return said_by_user(now);
  const bool now_ok = now.status == Status::Verified, old_ok = old.status == Status::Verified;
  return now_ok != old_ok ? now_ok : now.confidence >= old.confidence;
}

std::vector<ElementId> duplicates(const Document& doc) {
  std::vector<ElementId> out;
  for (Category c : {Category::Column, Category::Beam, Category::Slab, Category::Wall}) {
    std::vector<const Element*> kept;
    for (const Element* e : doc.elements(c)) {
      auto twin = std::find_if(kept.begin(), kept.end(), [&](const Element* k) { return same_place(doc, k->data, e->data); });
      if (twin == kept.end()) {
        kept.push_back(e);
      } else if (replaces(e->provenance, (*twin)->provenance)) {
        out.push_back((*twin)->id);
        *twin = e;
      } else {
        out.push_back(e->id);
      }
    }
  }
  return out;
}

}  // namespace mcc::model
