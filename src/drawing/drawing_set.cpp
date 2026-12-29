#include "core/utf8.hpp"
#include "drawing/drawing_set.hpp"
#include "drawing/vectors.hpp"

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>
#include <utility>

namespace mcc::drawing {

namespace fs = std::filesystem;

namespace {

struct PdfiumLibrary {
  PdfiumLibrary() {
    FPDF_LIBRARY_CONFIG cfg{};
    cfg.version = 2;
    FPDF_InitLibraryWithConfig(&cfg);
  }
  ~PdfiumLibrary() { FPDF_DestroyLibrary(); }
};

void ensure_library() { static PdfiumLibrary lib; }

std::string to_utf8(const std::u32string& text) {
  std::string out;
  for (char32_t c : text) {
    if (c < 0x80) {
      out += char(c);
    } else if (c < 0x800) {
      out += {char(0xC0 | (c >> 6)), char(0x80 | (c & 0x3F))};
    } else if (c >= 0xD800 && c < 0xE000) {
      out += '?';  // half of a character
    } else if (c < 0x10000) {
      out += {char(0xE0 | (c >> 12)), char(0x80 | ((c >> 6) & 0x3F)), char(0x80 | (c & 0x3F))};
    } else if (c < 0x110000) {
      out += {char(0xF0 | (c >> 18)), char(0x80 | ((c >> 12) & 0x3F)), char(0x80 | ((c >> 6) & 0x3F)), char(0x80 | (c & 0x3F))};
    }
  }
  return out;
}

std::string trim(std::string s) {
  auto b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return {};
  auto e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

std::string pdfium_error() {
  switch (FPDF_GetLastError()) {
    case FPDF_ERR_FILE: return "file not found or could not be opened";
    case FPDF_ERR_FORMAT: return "not a PDF or corrupted";
    case FPDF_ERR_PASSWORD: return "password protected";
    case FPDF_ERR_SECURITY: return "unsupported security scheme";
    default: return "unknown PDFium error";
  }
}

// Joins characters into words and lines along their own direction, so text at any angle (column marks are often
// written at 45 degrees) comes out whole.
template <class ToSheet>
void read_text(FPDF_TEXTPAGE tp, ToSheet&& to_sheet, std::vector<TextSpan>& out) {
  struct Run {
    std::u32string text;
    double angle = 0, size = 0;
    double x = 0, y = 0;        // baseline start of the last character
    double end = 0;             // where the last character ends, along the baseline from (x, y)
    Rect box{1e18, 1e18, -1e18, -1e18};
  } run;
  auto flush = [&] {
    std::string text = trim(to_utf8(run.text));
    if (!text.empty()) out.push_back({text, run.box});
    run = {};
  };
  const int n = FPDFText_CountChars(tp);
  for (int i = 0; i < n; ++i) {
    const unsigned code = FPDFText_GetUnicode(tp, i);
    if (code == 0 || code == '\r' || code == '\n' || FPDFText_IsGenerated(tp, i) == 1) continue;  // breaks and gaps come from the geometry
    double x = 0, y = 0, l = 0, r = 0, b = 0, t = 0;
    if (!FPDFText_GetCharOrigin(tp, i, &x, &y) || !FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) continue;
    const double angle = -FPDFText_GetCharAngle(tp, i);  // PDFium counts clockwise
    const double size = std::max(1.0, FPDFText_GetFontSize(tp, i) > 1.5 ? FPDFText_GetFontSize(tp, i) : std::max(r - l, t - b));
    // The character's extent along the baseline: its box seen in the text's own direction.
    const double c = std::cos(angle), s = std::sin(angle);
    double reach = 0;
    for (auto [px, py] : {std::pair{l, b}, {l, t}, {r, b}, {r, t}}) reach = std::max(reach, (px - x) * c + (py - y) * s);
    reach = std::min(reach, size * 1.1);
    if (!run.text.empty()) {
      const double along = (x - run.x) * c + (y - run.y) * s, across = -(x - run.x) * s + (y - run.y) * c;
      const double turn = std::abs(std::remainder(angle - run.angle, 2 * 3.14159265358979));
      const double space = along - run.end;
      if (turn > 0.05 || std::abs(across) > 0.3 * size || along < -0.3 * size || space > 1.2 * size) flush();
      else if (space > 0.18 * size && code != ' ' && run.text.back() != U' ') run.text.push_back(U' ');
    }
    if (run.text.empty()) run.angle = angle, run.size = size;
    run.text.push_back(char32_t(code));
    run.x = x;
    run.y = y;
    run.end = reach;
    if (code == ' ') continue;
    for (auto [px, py] : {std::pair{l, b}, {r, t}}) {
      const auto [sx, sy] = to_sheet(px, py);
      run.box = {std::min(run.box[0], sx), std::min(run.box[1], sy), std::max(run.box[2], sx), std::max(run.box[3], sy)};
    }
  }
  flush();
}

}  // namespace

struct DrawingSet::Doc {
  fs::path file;
  FPDF_DOCUMENT doc = nullptr;
  std::string bytes;  // PDFium reads from memory, so paths with any characters work
  ~Doc() {
    if (doc) FPDF_CloseDocument(doc);
  }
};

DrawingSet::DrawingSet() { ensure_library(); }
DrawingSet::~DrawingSet() = default;

void DrawingSet::clear() {
  sheets_.clear();
  vectors_.clear();
  docs_.clear();
  ++revision_;
}

std::vector<fs::path> DrawingSet::files() const {
  std::vector<fs::path> out;
  for (const auto& d : docs_) out.push_back(d->file);
  return out;
}

const Sheet* DrawingSet::find(const std::string& id) const {
  for (const auto& s : sheets_)
    if (s.id == id) return &s;
  return nullptr;
}

const Sheet& DrawingSet::at(const std::string& id) const {
  if (const Sheet* s = find(id)) return *s;
  throw std::runtime_error(std::format("sheet '{}' is not loaded (see list_sheets)", id));
}

std::vector<std::string> DrawingSet::add_file(const fs::path& pdf_in) {
  fs::path pdf = fs::absolute(pdf_in).lexically_normal();
  std::vector<std::string> ids;
  for (const auto& s : sheets_)
    if (s.file == pdf) ids.push_back(s.id);
  if (!ids.empty()) return ids;

  auto d = std::make_unique<Doc>();
  d->file = pdf;
  {
    FILE* f = _wfopen(pdf.c_str(), L"rb");
    if (!f) throw std::runtime_error(std::format("cannot open {}", pdf.string()));
    char buf[1 << 16];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d->bytes.append(buf, n);
    std::fclose(f);
  }
  d->doc = FPDF_LoadMemDocument64(d->bytes.data(), d->bytes.size(), nullptr);
  if (!d->doc) throw std::runtime_error(std::format("cannot load {}: {}", pdf.string(), pdfium_error()));

  const int pages = FPDF_GetPageCount(d->doc);
  for (int p = 0; p < pages; ++p) {
    FPDF_PAGE page = FPDF_LoadPage(d->doc, p);
    if (!page) continue;
    Sheet s;
    s.file = pdf;
    s.page = p;
    s.id = core::to_utf8(pdf.stem()) + (pages > 1 ? std::format("#p{}", p + 1) : "");
    s.width_pt = FPDF_GetPageWidthF(page);   // display orientation (rotation applied)
    s.height_pt = FPDF_GetPageHeightF(page);
    s.rotation = FPDFPage_GetRotation(page) * 90;
    const int W = int(std::lround(s.width_pt)), H = int(std::lround(s.height_pt));

    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    if (tp) {
      read_text(tp, [&](double x, double y) {
        // page space (y up, unrotated) -> display space, at 1000 px per point
        int px = 0, py = 0;
        FPDF_PageToDevice(page, 0, 0, W * 1000, H * 1000, 0, x, y, &px, &py);
        return std::pair{px / 1000.0, py / 1000.0};
      }, s.spans);
      FPDFText_ClosePage(tp);
    }
    s.raster = s.spans.empty();
    FPDF_ClosePage(page);
    // keep ids unique if two files share a stem
    std::string base = s.id;
    for (int k = 2; find(s.id); ++k) s.id = std::format("{}~{}", base, k);
    ids.push_back(s.id);
    sheets_.push_back(std::move(s));
  }
  docs_.push_back(std::move(d));
  ++revision_;
  return ids;
}

RenderResult DrawingSet::render(const std::string& sheet_id, double dpi, std::optional<Rect> region_in,
                                long long max_pixels) const {
  const Sheet& s = at(sheet_id);
  Rect region = region_in.value_or(Rect{0, 0, s.width_pt, s.height_pt});
  region = {std::clamp(std::min(region[0], region[2]), 0.0, s.width_pt), std::clamp(std::min(region[1], region[3]), 0.0, s.height_pt),
            std::clamp(std::max(region[0], region[2]), 0.0, s.width_pt), std::clamp(std::max(region[1], region[3]), 0.0, s.height_pt)};
  const double rw = region[2] - region[0], rh = region[3] - region[1];
  if (rw < 1 || rh < 1) throw std::runtime_error("region is empty or outside the sheet");

  double scale = std::max(dpi, 1.0) / 72.0;
  const double pixels = rw * scale * rh * scale;
  if (pixels > double(max_pixels)) scale *= std::sqrt(double(max_pixels) / pixels);
  const int w = std::max(1, int(std::lround(rw * scale))), h = std::max(1, int(std::lround(rh * scale)));

  const Doc* doc = nullptr;
  for (const auto& d : docs_)
    if (d->file == s.file) doc = d.get();
  FPDF_PAGE page = FPDF_LoadPage(doc->doc, s.page);
  if (!page) throw std::runtime_error("PDFium could not load page " + sheet_id);
  FPDF_BITMAP bmp = FPDFBitmap_Create(w, h, 0);
  if (!bmp) {
    FPDF_ClosePage(page);
    throw std::runtime_error("out of memory rendering " + sheet_id);
  }
  FPDFBitmap_FillRect(bmp, 0, 0, w, h, 0xFFFFFFFF);
  // Draw the whole page at `scale`, offset so the region's top-left lands on (0,0).
  FPDF_RenderPageBitmap(bmp, page, -int(std::lround(region[0] * scale)), -int(std::lround(region[1] * scale)),
                        int(std::lround(s.width_pt * scale)), int(std::lround(s.height_pt * scale)), 0, FPDF_ANNOT);
  RenderResult r;
  r.region = region;
  r.px_per_pt = scale;
  r.image.width = w;
  r.image.height = h;
  r.image.rgba.resize(std::size_t(w) * h * 4);
  const auto* src = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(bmp));
  const int stride = FPDFBitmap_GetStride(bmp);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const std::uint8_t* p = src + std::size_t(y) * stride + std::size_t(x) * 4;  // BGRA
      std::uint8_t* q = &r.image.rgba[(std::size_t(y) * w + x) * 4];
      q[0] = p[2];
      q[1] = p[1];
      q[2] = p[0];
      q[3] = 255;
    }
  FPDFBitmap_Destroy(bmp);
  FPDF_ClosePage(page);
  return r;
}

const SheetVectors& DrawingSet::vectors(const std::string& sheet_id) const {
  const Sheet& s = at(sheet_id);
  auto& cached = vectors_[sheet_id];
  if (!cached) {
    const auto d = std::find_if(docs_.begin(), docs_.end(), [&](const auto& x) { return x->file == s.file; });
    FPDF_PAGE page = d == docs_.end() ? nullptr : FPDF_LoadPage((*d)->doc, s.page);
    if (!page) throw std::runtime_error("PDFium could not load page " + sheet_id);
    cached = std::make_unique<SheetVectors>(read_page_vectors(page, s.width_pt, s.height_pt));
    FPDF_ClosePage(page);
  }
  return *cached;
}

std::vector<TextHit> DrawingSet::search(const std::string& pattern, bool regex, bool case_sensitive,
                                        const std::string& sheet_id, std::size_t limit) const {
  if (!sheet_id.empty()) at(sheet_id);  // validate
  std::optional<std::regex> re;
  if (regex) {
    auto flags = std::regex::ECMAScript | (case_sensitive ? std::regex::flag_type{} : std::regex::icase);
    try {
      re.emplace(pattern, flags);
    } catch (const std::regex_error& ex) {
      throw std::runtime_error(std::format("invalid regex: {}", ex.what()));
    }
  }
  const std::string needle = case_sensitive ? pattern : lower(pattern);
  std::vector<TextHit> hits;
  for (const auto& s : sheets_) {
    if (!sheet_id.empty() && s.id != sheet_id) continue;
    for (const auto& span : s.spans) {
      bool m = re ? std::regex_search(span.text, *re)
                  : (case_sensitive ? span.text : lower(span.text)).find(needle) != std::string::npos;
      if (!m) continue;
      hits.push_back({s.id, span});
      if (hits.size() >= limit) return hits;
    }
  }
  return hits;
}

}  // namespace mcc::drawing
