#pragma once
#include "model/document.hpp"

namespace mcc::model {
// Builds a small 2-storey structural frame (grids A-D x 1-4 at 8400 mm, columns, beams, slabs,
// one core wall). Used by the UI "Demo" menu and by tests. Steps are prefixed "demo-".
void build_demo_storey(Document& doc);
}  // namespace mcc::model
