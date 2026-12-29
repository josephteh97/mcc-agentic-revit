#pragma once
// The PDF's own line work: segments, rectangles and circles in sheet points, exact to the plot's coordinates.
// Unlike a rendered picture this says where a column really is, also when it does not sit on the grid.
#include <optional>
#include <string>
#include <vector>

#include "drawing/drawing_set.hpp"
#include "drawing/grid_detect.hpp"

namespace mcc::drawing {

struct Point {
  double x = 0, y = 0;
};

struct Segment {
  Point a, b;
  bool light = false;  // drawn in a light grey, like many grid lines
};

struct VectorShape {
  enum class Kind { Rectangle, Circle } kind = Kind::Rectangle;
  Point centre;
  double width = 0, height = 0;  // points; along the shape's own axes (a circle's diameter in both)
  double angle_deg = 0;          // of `width` against the sheet's x axis, in (-45, 45], y down
  bool filled = false;
  Rect bbox() const;
};

struct SheetVectors {
  std::vector<Segment> segments;
  std::vector<VectorShape> shapes;  // drawn as one path, or as four separate lines
};

// Rectangles drawn as separate lines (CAD exports often write every line on its own).
std::vector<VectorShape> rectangles_from_segments(const std::vector<Segment>& segments, double min_side = 1, double max_side = 60);

std::vector<VectorShape> circles_from_segments(const std::vector<Segment>& segments, double min_diameter = 1.5, double max_diameter = 30);

// Reads a loaded PDFium page (FPDF_PAGE); DrawingSet::vectors calls this.
SheetVectors read_page_vectors(void* pdfium_page, double width_pt, double height_pt);

// ---- positions against the grid ----

struct FrameLine {
  std::string label;
  double pt = 0;  // sheet x (V) or y (H)
};

// The detected grid, with each line moved onto the line actually drawn there (the detector works on pixels).
struct SheetFrame {
  std::vector<FrameLine> v, h;
  double mm_per_pt = 0;
  double precision_mm = 25;  // smaller differences than this cannot be told apart on this plot
  bool ok() const { return !v.empty() && !h.empty() && mm_per_pt > 0; }
};
SheetFrame sheet_frame(const GridResult& grid, const SheetVectors& vectors);

// A place as the nearest grid intersection plus an offset in mm (x right, y up). An offset within the precision is 0.
struct GridSpot {
  std::string v, h;
  double dx = 0, dy = 0;
};
GridSpot spot(const SheetFrame& frame, Point p);

struct LocatedElement {
  std::string mark;              // type mark written beside it ("" = none found)
  std::string size;              // figured size beside it, verbatim
  GridSpot at;                   // columns: the centre; beams and walls: the start of the centre line
  std::optional<GridSpot> end;   // beams and walls
  double width_mm = 0, depth_mm = 0;  // measured; walls and beams: depth_mm = thickness (0 = drawn as a single line)
  double rotation_deg = 0;       // counter-clockwise on the plan
  bool round = false;
  Rect bbox{};                   // sheet points
};

struct LocateResult {
  std::vector<LocatedElement> elements;
  std::vector<TextSpan> marks_without_shape;
};

// category: "Column", "Beam" or "Wall". Unmarked columns are returned only when drawn filled.
LocateResult locate_elements(const std::string& category, const std::vector<TextSpan>& text, const SheetVectors& vectors, const SheetFrame& frame,
                             std::optional<Rect> region = std::nullopt);

// The drawn point nearest to p within `reach` points: a corner, line end or centre first, else a point on a line.
struct Snap {
  Point p;
  std::string to;  // "corner", "centre", "line end", "line"; "" = nothing near, p unchanged
};
Snap snap(const SheetVectors& vectors, Point p, double reach = 4);

}  // namespace mcc::drawing
