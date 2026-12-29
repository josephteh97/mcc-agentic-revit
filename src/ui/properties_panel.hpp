#pragma once
// Properties panel in the manner of Revit: type selector on top, then grouped name / value rows, editable in place.
#include <functional>
#include <string>
#include <vector>

#include "model/properties.hpp"

namespace mcc::ui {

struct PropertiesState {
  model::Category category = model::Category::Column;  // which part of a mixed selection is shown
  std::string editing;                                  // field being typed in
  char buffer[128] = "";
  std::string error;                                    // why the last edit was refused
  std::vector<model::ElementId> selection;              // the selection `error` and `editing` belong to
};

struct PropertiesActions {
  bool locked = false;                                             // the agent is working: look, do not touch
  std::function<void()> changed;                                   // after an edit
  std::function<void()> draw_delete;                               // the delete button
  std::function<bool(const model::Evidence&)> has_source;          // can `show_source` open it?
  std::function<void(const model::Evidence&)> show_source;
};

// Draws into the current window.
void draw_properties_panel(model::Document& doc, const std::vector<model::ElementId>& selection, PropertiesState& state, const PropertiesActions& actions);

}  // namespace mcc::ui
