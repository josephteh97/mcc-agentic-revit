#pragma once
// Document = model state + undoable command stack grouped into agent steps.
//
// Every mutation happens inside a step (begin_step/commit_step/rollback_step).
// Elements are keyed by (step_id, key): re-running a step updates its elements
// in place instead of duplicating them (idempotency).
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "model/types.hpp"

namespace mcc::model {

class Document {
 public:
  // ---- types ----
  void define_type(const ElementType& t);  // upsert by name; recorded in the open step
  const ElementType* find_type(const std::string& name) const;
  const std::map<std::string, ElementType>& types() const { return types_; }

  // ---- steps ----
  void begin_step(const std::string& step_id);
  void commit_step();
  void rollback_step();
  bool in_step() const { return open_.has_value(); }
  const std::string& open_step_id() const;

  // ---- elements ----
  // Creates or updates the element identified by (open step id, key). Validates references.
  ElementId upsert(const std::string& key, ElementData data, Provenance prov = {});
  // Replaces an existing element's data and provenance, keeping its key and originating step_id.
  void update(ElementId id, ElementData data, Provenance prov);
  void remove(ElementId id);
  void set_provenance(ElementId id, Provenance prov);
  const Element* find(ElementId id) const;
  std::optional<ElementId> find_by_key(const std::string& step_id, const std::string& key) const;
  const Level* find_level(const std::string& name) const;
  std::vector<const Element*> elements(std::optional<Category> filter = std::nullopt) const;
  std::size_t size() const { return elements_.size(); }
  // Increments on every change (including undo/redo/restore); lets views know when to rebuild.
  std::uint64_t revision() const { return revision_; }

  // ---- persistence support ----
  // Replaces the whole state (no undo history). Used when loading a project file.
  void restore(std::map<std::string, ElementType> types, std::vector<Element> elements);

  // ---- undo / redo (whole steps) ----
  bool can_undo() const { return !undo_.empty(); }
  bool can_redo() const { return !redo_.empty(); }
  void undo();
  void redo();

 private:
  struct ElementChange {
    ElementId id;
    std::optional<Element> before, after;
  };
  struct TypeChange {
    std::string name;
    std::optional<ElementType> before, after;
  };
  struct Step {
    std::string id;
    std::vector<ElementChange> elements;
    std::vector<TypeChange> types;
  };

  void require_step(const char* op) const;
  void validate(const ElementData& data) const;
  void put(ElementId id, const std::optional<Element>& e);
  void put_type(const std::string& name, const std::optional<ElementType>& t);
  void record(ElementId id, std::optional<Element> before, std::optional<Element> after);
  void revert(const Step& s);
  void reapply(const Step& s);

  std::map<ElementId, Element> elements_;
  std::map<std::string, ElementType> types_;
  std::map<std::pair<std::string, std::string>, ElementId> key_index_;
  ElementId next_id_ = 1;
  std::uint64_t revision_ = 0;
  std::optional<Step> open_;
  std::vector<Step> undo_, redo_;
};

struct DeleteResult {
  std::size_t deleted = 0;
  std::vector<std::string> errors;  // elements that had to stay (e.g. a level still in use), and why
};
// Deletes the elements as one undoable step; levels go last, so a level can go together with what stands on it.
// Ids that no longer exist are ignored. Throws ModelError when a step is already open.
DeleteResult delete_elements(Document& doc, const std::vector<ElementId>& ids);

// The element that already stands where `data` would go (a column, beam, slab or wall of the same category on the
// same level), or nullptr. Its type may differ: two sheets can show the same column with different detail.
const Element* find_at_same_place(const Document& doc, const ElementData& data, ElementId ignore = 0);

// The user confirmed or edited it: the agent may not overwrite or clear it.
bool said_by_user(const Provenance& p);

// Whether a new reading of an element should replace the old one: what the user said stays unless the user says
// otherwise; then the better status wins, then the higher confidence (the newer one on a tie).
bool replaces(const Provenance& now, const Provenance& old);

// Elements to delete so that no two stand at the same place; the better reading of each stays.
std::vector<ElementId> duplicates(const Document& doc);

}  // namespace mcc::model
