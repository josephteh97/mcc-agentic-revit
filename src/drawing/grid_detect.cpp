#include "drawing/grid_detect.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <format>
#include <map>
#include <stdexcept>

#include "core/process.hpp"

namespace mcc::drawing {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

// Piecewise-linear pixel -> mm map along one axis, built from stations and their mm positions.
struct AxisMap {
  std::vector<double> px, mm;
  double mm_per_px = 0;  // for extrapolation when only one station is known
  double operator()(double p) const {
    if (px.size() == 1) return mm[0] + (p - px[0]) * mm_per_px;
    std::size_t i = 1;
    while (i + 1 < px.size() && p > px[i]) ++i;
    double t = (p - px[i - 1]) / (px[i] - px[i - 1]);
    return mm[i - 1] + t * (mm[i] - mm[i - 1]);
  }
};

struct AxisStations {
  std::vector<double> px;       // unique sorted station positions (image px)
  std::vector<double> mm;       // cumulative mm from the first station
  std::vector<bool> estimated;  // station position depends on an estimated/unread bay
  bool complete = true;
};

bool has_length(const json& bays, std::size_t i) { return i < bays.size() && bays[i].is_object() && bays[i].contains("mm") && bays[i]["mm"].is_number(); }
bool figured(const json& bays, std::size_t i) { return has_length(bays, i) && !bays[i].value("estimated", false); }

// The scale most figured bays of an axis are drawn at.
struct AxisScale {
  double mm_per_px = 0;
  int figured = 0, agree = 0;  // figured bays, and those within 5% of the scale
};
AxisScale axis_scale(const std::vector<double>& px, const json& bays) {
  std::vector<double> ratios;
  for (std::size_t i = 0; i + 1 < px.size(); ++i)
    if (figured(bays, i)) ratios.push_back(bays[i]["mm"].get<double>() / (px[i + 1] - px[i]));
  if (ratios.empty()) return {};
  std::sort(ratios.begin(), ratios.end());
  AxisScale s{ratios[ratios.size() / 2], int(ratios.size()), 0};
  for (double r : ratios) s.agree += std::abs(r - s.mm_per_px) < 0.05 * s.mm_per_px;
  return s;
}

// A figured dimension can run over two or more bays ("16800" over 2 x 8400). The detector then gives all of it to one
// bay and leaves the others unread. Where the drawn spacing shows that, share it out over the bays it covers.
json share_long_dimensions(const std::vector<double>& px, json bays, const char* axis, std::vector<std::string>& notes) {
  const AxisScale scale = axis_scale(px, bays);
  if (scale.figured < 3) return bays;
  const double mm_per_px = scale.mm_per_px;
  for (std::size_t i = 0; i + 1 < px.size(); ++i) {
    if (!figured(bays, i)) continue;
    const double mm = bays[i]["mm"].get<double>();
    if (mm < 1.3 * mm_per_px * (px[i + 1] - px[i])) continue;
    std::size_t lo = i, hi = i;  // the unread bays on either side that make the drawn length fit
    auto drawn = [&] { return mm_per_px * (px[hi + 1] - px[lo]); };
    while (drawn() < 0.95 * mm) {
      if (hi + 2 < px.size() && !figured(bays, hi + 1)) ++hi;
      else if (lo > 0 && !figured(bays, lo - 1)) --lo;
      else break;
    }
    if (std::abs(drawn() - mm) > 0.05 * mm) continue;  // not its dimension: see replace_misread_dimensions
    double left = mm;
    for (std::size_t k = lo; k <= hi; ++k) {
      const double part = k == hi ? left : std::round(mm * (px[k + 1] - px[k]) / (px[hi + 1] - px[lo]) / 50) * 50;
      left -= part;
      bays[k] = {{"mm", part}, {"raw", bays[k].is_object() ? bays[k].value("raw", json(nullptr)) : json(nullptr)}, {"estimated", false}};
    }
    notes.push_back(std::format("{} bays {} to {}: one figured dimension of {:.0f} covers them; shared out as drawn", axis, lo + 1, hi + 1, mm));
  }
  return bays;
}

// A dimension that cannot belong to the bay it was read for: an overall length ("352800") or a number from a detail
// beside the plan. On a sheet drawn to scale it would stretch or squeeze that one bay, so the drawn length is used
// instead, as the bay the rest of the axis has where that fits, and flagged as estimated. The same goes for bays that
// were not read: the other bays give a better scale than the detector's own.
json replace_misread_dimensions(const std::vector<double>& px, json bays, const char* axis, std::vector<std::string>& notes) {
  const AxisScale scale = axis_scale(px, bays);
  if (scale.figured < 3 || scale.agree * 10 < scale.figured * 6) return bays;  // not drawn to scale: the figures are all there is
  const double mm_per_px = scale.mm_per_px;
  std::map<double, int> common;
  for (std::size_t i = 0; i + 1 < px.size(); ++i)
    if (figured(bays, i)) ++common[bays[i]["mm"].get<double>()];
  for (std::size_t i = 0; i + 1 < px.size(); ++i) {
    while (bays.size() <= i) bays.push_back(nullptr);
    const bool was_figured = figured(bays, i);
    const bool has_mm = has_length(bays, i);
    const double mm = has_mm ? bays[i]["mm"].get<double>() : 0, drawn = mm_per_px * (px[i + 1] - px[i]);
    if (has_mm && std::abs(mm - drawn) <= 0.15 * drawn + 2 * mm_per_px) continue;  // the lines are known to a pixel each
    double use = std::round(drawn / 50) * 50;
    int most = 1;
    for (const auto& [value, count] : common)
      if (count > most && std::abs(value - drawn) <= 0.03 * drawn) use = value, most = count;
    if (was_figured) notes.push_back(std::format("{} bay {}: the dimension read is {:.0f} but the bay is drawn as {:.0f}, which is used; please check it", axis, i + 1, mm, use));
    else notes.push_back(std::format("{} bay {}: not figured on the sheet; {:.0f} as drawn (estimate)", axis, i + 1, use));
    bays[i] = {{"mm", use}, {"raw", bays[i].is_object() ? bays[i].value("raw", json(nullptr)) : json(nullptr)}, {"estimated", true}};
    if (was_figured) bays[i]["misread"] = mm;
  }
  return bays;
}

AxisStations chain(const std::vector<double>& line_px, const json& bays, std::optional<double> px_per_mm,
                   const char* axis, std::vector<std::string>& notes) {
  AxisStations st;
  st.px = line_px;
  std::sort(st.px.begin(), st.px.end());
  st.px.erase(std::unique(st.px.begin(), st.px.end()), st.px.end());
  if (st.px.empty()) return st;
  st.mm = {0};
  st.estimated = {false};
  for (std::size_t i = 0; i + 1 < st.px.size(); ++i) {
    const json b = i < bays.size() ? bays[i] : json(nullptr);
    double step;
    bool est = st.estimated.back();
    if (b.is_object() && b.contains("mm") && b["mm"].is_number()) {
      step = b["mm"].get<double>();
      est = est || b.value("estimated", false);
    } else if (px_per_mm) {
      step = (st.px[i + 1] - st.px[i]) / *px_per_mm;
      est = true;
      notes.push_back(std::format("{} bay {}: not figured on the sheet; scaled from the drawing (estimate)", axis, i + 1));
    } else {
      st.complete = false;
      notes.push_back(std::format("{} bay {}: not figured and no scale available; model positions stop here", axis, i + 1));
      break;
    }
    st.mm.push_back(st.mm.back() + step);
    st.estimated.push_back(est);
  }
  return st;
}

}  // namespace

GridResult convert_grid_result(const json& out, double sheet_w_pt, double sheet_h_pt) {
  GridResult r;
  if (!out.value("ok", false)) {
    r.refused = out.value("refused", false);
    r.reason = out.value("reason", std::string("grid-detector returned no result"));
    if (!r.refused) throw std::runtime_error(r.reason);
    return r;
  }
  const json& g = out.at("result");
  const double img_w = g.at("image_size")[0].get<double>(), img_h = g.at("image_size")[1].get<double>();
  const double sx = sheet_w_pt / img_w, sy = sheet_h_pt / img_h;  // pt per px (display orientation)
  if (g.contains("px_per_mm") && g["px_per_mm"].is_number()) r.px_per_mm = g["px_per_mm"].get<double>();
  if (g.contains("scale_ratio") && g["scale_ratio"].is_number()) r.scale_ratio = g["scale_ratio"].get<int>();
  r.v_bays = g.value("v_bays", json::array());
  r.h_bays = g.value("h_bays", json::array());

  auto read_axis = [&](const char* lines_k, const char* labels_k, const char* ext_k, const char* twins_k, char axis) {
    std::vector<double> px;
    const json& lines = g.at(lines_k);
    for (std::size_t i = 0; i < lines.size(); ++i) {
      DetectedLine l;
      l.axis = axis;
      l.label = g.at(labels_k)[i].get<std::string>();
      const double p = lines[i].get<double>();
      const json& e = g.at(ext_k)[i];
      l.pos_pt = p * (axis == 'V' ? sx : sy);
      l.ext0_pt = e[0].get<double>() * (axis == 'V' ? sy : sx);
      l.ext1_pt = e[1].get<double>() * (axis == 'V' ? sy : sx);
      if (g.contains(twins_k) && i < g[twins_k].size()) l.twin = g[twins_k][i];
      r.lines.push_back(l);
      px.push_back(p);
    }
    return px;
  };
  std::vector<double> v_px = read_axis("v_lines", "v_labels", "v_extents", "v_twins", 'V');
  std::vector<double> h_px = read_axis("h_lines", "h_labels", "h_extents", "h_twins", 'H');

  auto stations = [](std::vector<double> px) {
    std::sort(px.begin(), px.end());
    px.erase(std::unique(px.begin(), px.end()), px.end());
    return px;
  };
  r.v_bays = share_long_dimensions(stations(v_px), r.v_bays, "V", r.notes);
  r.h_bays = share_long_dimensions(stations(h_px), r.h_bays, "H", r.notes);
  r.v_bays = replace_misread_dimensions(stations(v_px), r.v_bays, "V", r.notes);
  r.h_bays = replace_misread_dimensions(stations(h_px), r.h_bays, "H", r.notes);
  AxisStations vs = chain(v_px, r.v_bays, r.px_per_mm, "V", r.notes);
  AxisStations hs = chain(h_px, r.h_bays, r.px_per_mm, "H", r.notes);
  if (vs.px.empty() || hs.px.empty() || !vs.complete || !hs.complete) {
    r.notes.push_back("model coordinates not produced: grid positions cannot all be established from the sheet");
    return r;
  }
  const double mm_per_px = r.px_per_mm ? 1.0 / *r.px_per_mm : 0.0;
  // X grows left->right like the image. Image y grows downward; model Y grows upward with the
  // bottom-most H station at y = 0.
  AxisMap xmap{vs.px, vs.mm, mm_per_px};
  const double h_total = hs.mm.back();
  std::vector<double> hy;
  for (double m : hs.mm) hy.push_back(h_total - m);
  AxisMap ymap{hs.px, hy, -mm_per_px};
  if ((vs.px.size() == 1 || hs.px.size() == 1) && !r.px_per_mm) {
    r.notes.push_back("model coordinates not produced: an axis has a single line and no scale to place extents");
    return r;
  }

  auto station_index = [](const AxisStations& s, double p) {
    return std::size_t(std::lower_bound(s.px.begin(), s.px.end(), p) - s.px.begin());
  };
  for (std::size_t i = 0; i < r.lines.size(); ++i) {
    const DetectedLine& l = r.lines[i];
    ModelGridLine m;
    m.label = l.label;
    m.axis = l.axis;
    if (l.axis == 'V') {
      const double p = v_px[i];
      const double x = vs.mm[station_index(vs, p)];
      m.position_estimated = vs.estimated[station_index(vs, p)];
      const double e0 = l.ext0_pt / sy, e1 = l.ext1_pt / sy;  // back to image px
      m.start[0] = x; m.start[1] = ymap(std::max(e0, e1));      // bottom
      m.end[0] = x;   m.end[1] = ymap(std::min(e0, e1));        // top
    } else {
      const double p = h_px[i - v_px.size()];
      const std::size_t k = station_index(hs, p);
      m.position_estimated = hs.estimated[k];
      const double e0 = l.ext0_pt / sx, e1 = l.ext1_pt / sx;
      m.start[0] = xmap(std::min(e0, e1)); m.start[1] = hy[k];
      m.end[0] = xmap(std::max(e0, e1));   m.end[1] = hy[k];
    }
    r.model.push_back(m);
  }
  r.notes.push_back("grid line ends follow the drawn extents (scaled); positions follow the figured bays");
  return r;
}

GridResult detect_grids(const GridDetectorConfig& cfg, const fs::path& pdf, double w_pt, double h_pt, std::optional<int> scale) {
  if (!fs::exists(cfg.python))
    throw std::runtime_error(std::format("grid-detector Python not found at {}; run scripts/setup-grid-venv.ps1",
                                         cfg.python.string()));
  if (!fs::exists(cfg.script))
    throw std::runtime_error(std::format("grid-detector wrapper not found at {}", cfg.script.string()));
  if (!fs::exists(cfg.script.parent_path().parent_path() / "vendor" / "grid-detector" / "grid_detector.py"))
    throw std::runtime_error("grid-detector scripts missing in vendor/grid-detector; run scripts/fetch-grid-detector.ps1");

  std::vector<std::wstring> args{L"-I", cfg.script.wstring(), pdf.wstring()};
  if (scale) {
    args.push_back(L"--scale");
    args.push_back(std::to_wstring(*scale));
  }
  auto pr = core::run_process(cfg.python, args, cfg.timeout);
  if (!pr.started) throw std::runtime_error("grid-detector: " + pr.error);
  if (pr.timed_out) throw std::runtime_error(std::format("grid-detector timed out after {} s", cfg.timeout.count() / 1000));
  if (pr.exit_code != 0) {
    std::string tail = pr.err.size() > 1500 ? pr.err.substr(pr.err.size() - 1500) : pr.err;
    if (tail.find("ModuleNotFoundError") != std::string::npos)
      throw std::runtime_error("grid-detector Python packages missing (run scripts/setup-grid-venv.ps1): " + tail);
    throw std::runtime_error(std::format("grid-detector failed (exit {}): {}", pr.exit_code, tail));
  }
  json out = json::parse(pr.out, nullptr, false);
  if (out.is_discarded()) throw std::runtime_error("grid-detector produced invalid JSON");
  return convert_grid_result(out, w_pt, h_pt);
}

json to_json(const GridResult& r) {
  json lines = json::array(), model = json::array();
  for (const auto& l : r.lines)
    lines.push_back({{"label", l.label}, {"axis", std::string(1, l.axis)}, {"position_pt", l.pos_pt},
                     {"extent_pt", {l.ext0_pt, l.ext1_pt}}, {"twin", l.twin}});
  for (const auto& m : r.model)
    model.push_back({{"label", m.label}, {"axis", std::string(1, m.axis)}, {"start", {m.start[0], m.start[1]}},
                     {"end", {m.end[0], m.end[1]}}, {"position_estimated", m.position_estimated}});
  int v = 0, h = 0;
  for (const auto& l : r.lines) (l.axis == 'V' ? v : h)++;

  // Plain bay table per axis: consecutive stations (lines at one position share a station) and the
  // figured distance between them. Small models read this far more reliably than per-station pixels.
  auto bay_table = [&](char axis, const json& bays) {
    std::vector<std::pair<double, std::string>> stations;  // position, label(s)
    for (const auto& l : r.lines) {
      if (l.axis != axis) continue;
      auto it = std::find_if(stations.begin(), stations.end(), [&](auto& s) { return std::abs(s.first - l.pos_pt) < 0.01; });
      if (it == stations.end()) stations.push_back({l.pos_pt, l.label});
      else it->second += "/" + l.label;
    }
    std::sort(stations.begin(), stations.end());
    json out = json::array();
    for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
      const json b = i < bays.size() ? bays[i] : json(nullptr);
      const bool has_mm = b.is_object() && b.contains("mm") && b["mm"].is_number();
      out.push_back({{"from", stations[i].second},
                     {"to", stations[i + 1].second},
                     {"mm", has_mm ? b["mm"] : json(nullptr)},
                     {"figured", has_mm && !b.value("estimated", false)}});
      if (b.is_object() && b.contains("misread")) out.back()["misread"] = b["misread"];
    }
    return out;
  };
  // Positions and span per axis, stated outright. Line ENDS in model_grids follow the drawn lines out to
  // the label bubbles, well past the outer grid lines; a model asked for "the span" will otherwise pick
  // the largest end coordinate (on the MRS sheet: 37,259 mm instead of 34,500 mm).
  auto axis_summary = [&](char axis) {
    json positions = json::array();
    double lo = 0, hi = 0;
    bool any = false, all_figured = true;
    for (const auto& m : r.model) {
      if (m.axis != axis) continue;
      double p = axis == 'V' ? m.start[0] : m.start[1];
      positions.push_back({{"label", m.label}, {"position_mm", p}});
      lo = any ? std::min(lo, p) : p;
      hi = any ? std::max(hi, p) : p;
      any = true;
      all_figured = all_figured && !m.position_estimated;
    }
    std::sort(positions.begin(), positions.end(), [](const json& a, const json& b) { return a["position_mm"] < b["position_mm"]; });
    // Bays in the same order as the lines (left to right / bottom to top), so the two lists agree.
    json bays = json::array();
    for (std::size_t i = 0; i + 1 < positions.size(); ++i) {
      double d = positions[i + 1]["position_mm"].get<double>() - positions[i]["position_mm"].get<double>();
      if (d < 0.5) continue;  // two lines at one station (case twins): no bay between them
      bays.push_back({{"from", positions[i]["label"]}, {"to", positions[i + 1]["label"]}, {"mm", std::round(d)}});
    }
    return json{{"lines", positions}, {"bays", bays}, {"span_mm", any ? json(hi - lo) : json(nullptr)}, {"span_figured", any && all_figured}};
  };
  json v_axis = axis_summary('V'), h_axis = axis_summary('H');

  std::string summary;
  if (r.refused) {
    summary = "No grid: grid-detector refused this sheet (" + r.reason + ").";
  } else if (r.model.empty()) {
    summary = std::format("{} vertical and {} horizontal grid lines found, but their spacing could not be established from figured dimensions.", v, h);
  } else {
    auto names = [](const json& a) {
      const auto& l = a["lines"];
      return l.empty() ? std::string("-") : l.front()["label"].get<std::string>() + " to " + l.back()["label"].get<std::string>();
    };
    auto span = [](const json& a) {
      return std::format("{:.0f} mm{}", a["span_mm"].get<double>(), a["span_figured"].get<bool>() ? "" : " (partly estimated)");
    };
    auto bay_list = [](const json& a) {
      std::string s;
      for (const auto& b : a["bays"]) s += std::format("{}{}-{} {:.0f}", s.empty() ? "" : ", ", b["from"].get<std::string>(), b["to"].get<std::string>(), b["mm"].get<double>());
      return s.empty() ? std::string("none") : s;
    };
    summary = std::format(
        "{} vertical grid lines ({}, left to right) span {} between the outermost lines; bays (mm): {}. "
        "{} horizontal grid lines ({}, bottom to top) span {}; bays (mm): {}. "
        "The start/end points in model_grids are the drawn line ends, which run past the outer grid lines to the label "
        "bubbles: they are not the grid span.",
        v, names(v_axis), span(v_axis), bay_list(v_axis), h, names(h_axis), span(h_axis), bay_list(h_axis));
  }

  return {{"refused", r.refused},
          {"reason", r.reason},
          {"summary", summary},
          {"v_count", v},
          {"h_count", h},
          {"v_axis", v_axis},
          {"h_axis", h_axis},
          // Raw per-station bays from the detector (figured flags, unread bays) — needed when positions
          // could not be established; otherwise v_axis / h_axis already carry the bays.
          {"detector_bays", {{"v", bay_table('V', r.v_bays)}, {"h", bay_table('H', r.h_bays)}}},
          {"model_grids", model},
          {"lines", lines},
          {"scale_ratio", r.scale_ratio ? json(*r.scale_ratio) : json(nullptr)},
          {"notes", r.notes}};
}

}  // namespace mcc::drawing
