#pragma once
// What the Properties panel shows and edits, UI-independent: named rows in groups, as in Revit.
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::model {

struct PropertyRow {
  enum class Edit { None, Number, Choice };
  std::string group;  // "Constraints", "Location", "Dimensions", "Identity Data"
  std::string label;
  std::string value;  // formatted; empty with `varies`
  std::string unit;   // "mm", "m3", ...
  std::string field;  // what set_property takes; empty = read-only
  Edit edit = Edit::None;
  std::vector<std::string> choices;
  bool varies = false;  // the selected elements differ
};

// Rows for elements of one category. A value that differs between them is marked `varies`.
std::vector<PropertyRow> property_rows(const Document& doc, const std::vector<ElementId>& ids);

// Applies one edit to every element as one undoable step and records it as the user's (Verified, evidence "user").
// Throws ModelError on a value that cannot be used; nothing is changed then.
void set_property(Document& doc, const std::vector<ElementId>& ids, const std::string& field, const std::string& value);

// The sizes and material of a type; editing one changes every element of the type.
std::vector<PropertyRow> type_rows(const Document& doc, const std::string& type);
void set_type_property(Document& doc, const std::string& type, const std::string& field, const std::string& value);

std::string type_of(const Element& e);             // "" for levels and grids
std::string family_name(const Document& doc, const Element& e);  // "Concrete Rectangular Column"
const char* category_title(Category c);            // "Structural Columns"
std::vector<std::string> types_of(const Document& doc, Category c);
std::size_t count_of_type(const Document& doc, const std::string& type);

}  // namespace mcc::model
