#pragma once
// Construction drawings loaded with PDFium. A "sheet" is one PDF page.
// Sheet coordinates: PDF points in the page's DISPLAY orientation (rotation applied), origin top-left, y down.
// Not thread-safe (PDFium is not); call from the model thread.
#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <vector>

#include "drawing/image.hpp"

namespace mcc::drawing {

using Rect = std::array<double, 4>;  // x0, y0, x1, y1 (sheet points)

struct TextSpan {
  std::string text;  // UTF-8
  Rect bbox;
};

struct Sheet {
  std::string id;  // file stem, plus "#p<N>" for multi-page files
  std::filesystem::path file;
  int page = 0;
  double width_pt = 0, height_pt = 0;
  int rotation = 0;  // degrees, as stored in the PDF
  bool raster = false;  // no usable text layer
  std::vector<TextSpan> spans;
};

struct RenderResult {
  Image image;
  Rect region;          // sheet region rendered
  double px_per_pt = 1;  // pixel = (sheet - region.origin) * px_per_pt
};

struct SheetVectors;  // drawing/vectors.hpp

struct TextHit {
  std::string sheet_id;
  TextSpan span;
};

class DrawingSet {
 public:
  DrawingSet();
  ~DrawingSet();
  DrawingSet(const DrawingSet&) = delete;
  DrawingSet& operator=(const DrawingSet&) = delete;

  // Loads every page of a PDF; returns the new sheet ids. Re-adding a file is a no-op returning its ids.
  std::vector<std::string> add_file(const std::filesystem::path& pdf);
  void clear();

  const std::vector<Sheet>& sheets() const { return sheets_; }
  const Sheet* find(const std::string& id) const;
  const Sheet& at(const std::string& id) const;  // throws if unknown
  std::vector<std::filesystem::path> files() const;

  // Renders a region (default: whole sheet) at `dpi`. Output is capped at max_pixels by lowering the DPI.
  RenderResult render(const std::string& sheet_id, double dpi, std::optional<Rect> region = std::nullopt,
                      long long max_pixels = 40'000'000) const;

  // Substring (optionally case-insensitive) or ECMAScript regex search over text spans.
  std::vector<TextHit> search(const std::string& pattern, bool regex, bool case_sensitive,
                              const std::string& sheet_id = {}, std::size_t limit = 200) const;

  // The sheet's line work, read on first use and kept (a dense plan has tens of thousands of lines).
  const SheetVectors& vectors(const std::string& sheet_id) const;

  // Increments whenever the sheet list changes.
  std::uint64_t revision() const { return revision_; }

 private:
  struct Doc;
  std::vector<std::unique_ptr<Doc>> docs_;
  std::vector<Sheet> sheets_;
  mutable std::map<std::string, std::unique_ptr<SheetVectors>> vectors_;
  std::uint64_t revision_ = 0;
};

}  // namespace mcc::drawing
