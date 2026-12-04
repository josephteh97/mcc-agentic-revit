#include "core/utf8.hpp"
#include "drawing/drawing_set.hpp"

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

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

std::string utf16_to_utf8(const unsigned short* s, int len) {
  if (len <= 0) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s), len, nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s), len, out.data(), n, nullptr, nullptr);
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
      const int rects = FPDFText_CountRects(tp, 0, -1);
      for (int i = 0; i < rects; ++i) {
        double l, t, r, b;
        if (!FPDFText_GetRect(tp, i, &l, &t, &r, &b)) continue;
        int len = FPDFText_GetBoundedText(tp, l, t, r, b, nullptr, 0);
        std::vector<unsigned short> buf(std::size_t(len) + 1);
        len = FPDFText_GetBoundedText(tp, l, t, r, b, buf.data(), len + 1);
        while (len > 0 && buf[std::size_t(len) - 1] == 0) --len;  // count may include the terminator
        std::string text = trim(utf16_to_utf8(buf.data(), len));
        if (text.empty()) continue;
        // page space (y up, unrotated) -> display space at 1 px per point
        int x0, y0, x1, y1;
        FPDF_PageToDevice(page, 0, 0, W, H, 0, l, t, &x0, &y0);
        FPDF_PageToDevice(page, 0, 0, W, H, 0, r, b, &x1, &y1);
        s.spans.push_back({text, {double(std::min(x0, x1)), double(std::min(y0, y1)), double(std::max(x0, x1)),
                                  double(std::max(y0, y1))}});
      }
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
