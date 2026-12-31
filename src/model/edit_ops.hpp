#pragma once
// Edits that touch several elements at once, and checks on the finished model. The edits need an open step and throw
// ModelError when they cannot be done; the caller then rolls the step back.
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::model {

struct GridLineAt {
  const Element* line;
  double at;  // mm, square to the lines (x for vertical lines, y for horizontal ones)
};
struct GridFamily {
  double angle_deg;               // 0 = horizontal lines, 90 = vertical lines
  std::vector<GridLineAt> lines;  // in order
};
// The grid lines, parallel ones together (within 2 degrees).
std::vector<GridFamily> grid_families(const Document& doc);

// Moves columns, beams, slabs and walls. Levels and grid lines are refused.
void move_elements(Document& doc, const std::vector<ElementId>& ids, Vec2 by);

// Moves grid lines. with_elements: what stands on them goes along (column centres, beam and wall ends, slab corners), so a
// beam that reaches a moved line gets longer or shorter. Returns how many elements went along.
std::size_t move_grids(Document& doc, const std::vector<ElementId>& grids, Vec2 by, bool with_elements);

void rename_grid(Document& doc, const std::string& label, const std::string& new_label);

// Everything on the level follows to the new name.
void rename_level(Document& doc, const std::string& name, const std::string& new_name);

struct CopyResult {
  std::vector<ElementId> created;
  std::size_t already_there = 0;  // something of the same kind stands there: left as it is
};
// Copies elements to other levels, for typical floors. A column that spans one storey spans one storey there too.
CopyResult copy_to_levels(Document& doc, const std::vector<ElementId>& ids, const std::vector<std::string>& levels);

// Puts column centres and beam ends that are within max_mm of a grid intersection exactly on it.
// ids: which elements, empty = all. Returns the elements moved.
std::vector<ElementId> snap_to_grid(Document& doc, const std::vector<ElementId>& ids, double max_mm);

struct OffGrid {
  ElementId id;
  std::string a, b;  // the nearest intersection
  Vec2 offset;       // from it, mm
};
struct ModelCheck {
  std::vector<ElementId> duplicates;           // as duplicates()
  std::vector<OffGrid> columns_off_grid;       // may be right: a drawing can show an offset
  std::vector<ElementId> beams_unsupported;    // an end that reaches no column, wall or other beam
  std::vector<ElementId> columns_unsupported;  // above the lowest level with no column, wall or beam under it
};
ModelCheck check_model(const Document& doc);

}  // namespace mcc::model
