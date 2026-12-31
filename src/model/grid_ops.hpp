#pragma once
#include <vector>

#include "model/document.hpp"

namespace mcc::model {

// Lengthens grid lines so that each runs across all the lines square to it, with the usual overhang for the bubbles.
// Nothing is shortened or moved sideways.
// ids: the grid lines to lengthen, empty = all. Needs an open step. Returns the lines that changed.
std::vector<ElementId> extend_grids(Document& doc, const std::vector<ElementId>& ids = {});

}  // namespace mcc::model
