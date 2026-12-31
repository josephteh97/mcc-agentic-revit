#pragma once
// "delete grid line RDG", "remove grid lines RDD to RDM", "delete all grid lines": read from the words alone, so it needs
// no model. The result goes on a card; nothing is deleted until the user presses Apply.
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::agent {

struct GridDeleteRequest {
  bool asked = false;                 // the message asks to delete grid lines (and nothing else)
  std::vector<model::ElementId> ids;  // the grid lines meant
  std::vector<std::string> unknown;   // labels that do not exist
};

// selected: used for "delete these grid lines". "X to Y" takes the parallel lines from X to Y as they stand in the model.
GridDeleteRequest grid_delete_request(const model::Document& doc, const std::string& text, const std::vector<model::ElementId>& selected = {});

}  // namespace mcc::agent
