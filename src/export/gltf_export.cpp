#include "export/gltf_export.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>

#include <nlohmann/json.hpp>

#include "core/utf8.hpp"
#include "model/geometry.hpp"
#include "model/types.hpp"

namespace mcc::exporter {

using json = nlohmann::json;
using model::Category;
using model::Status;

namespace {

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// --- palette: identical to src/ui/renderer.cpp base_color() + status tints ----
std::array<double, 4> base_color(Category c) {
  switch (c) {
    case Category::Column: return {0.55, 0.62, 0.72, 1};
    case Category::Beam:   return {0.78, 0.70, 0.55, 1};
    case Category::Slab:   return {0.80, 0.80, 0.78, 1};
    case Category::Wall:   return {0.72, 0.66, 0.60, 1};
    default:               return {0.70, 0.70, 0.70, 1};
  }
}

std::array<double, 4> mix(const std::array<double, 4>& a, const std::array<double, 4>& b, double t) {
  return {a[0] * (1 - t) + b[0] * t, a[1] * (1 - t) + b[1] * t, a[2] * (1 - t) + b[2] * t, 1};
}

std::array<double, 4> element_color(Category c, Status s) {
  auto col = base_color(c);
  if (s == Status::Unverified) col = mix(col, {1.0, 0.55, 0.1, 1}, 0.7);   // orange: waiting
  if (s == Status::Assumed)    col = mix(col, {0.6, 0.35, 1.0, 1}, 0.75);  // purple: unconfirmed
  return col;
}

// Append little-endian bytes; Windows (MSVC, x64) is little-endian, which glTF requires.
void put_f32(std::vector<std::byte>& buf, float v) {
  std::byte b[4];
  std::memcpy(b, &v, 4);
  buf.insert(buf.end(), b, b + 4);
}
void put_u32(std::vector<std::byte>& buf, std::uint32_t v) {
  std::byte b[4];
  std::memcpy(b, &v, 4);
  buf.insert(buf.end(), b, b + 4);
}
void pad4(std::vector<std::byte>& buf, std::byte fill) {
  while (buf.size() % 4 != 0) buf.push_back(fill);
}

void put_chunk(std::vector<std::byte>& out, std::uint32_t type, const std::vector<std::byte>& payload) {
  put_u32(out, static_cast<std::uint32_t>(payload.size()));
  put_u32(out, type);
  out.insert(out.end(), payload.begin(), payload.end());
}

}  // namespace

GltfExportResult export_glb(const model::Document& doc, const GltfExportOptions& opts) {
  GltfExportResult result;
  const model::SceneGeometry scene = model::build_scene(doc);
  for (const auto& w : scene.warnings) result.warnings.push_back(w);

  std::vector<std::byte> bin;
  json accessors = json::array();
  json bufferViews = json::array();
  json meshes = json::array();
  json nodes = json::array();
  json materials = json::array();
  std::map<std::pair<int, int>, int> material_index;  // (category, status) -> material

  json child_nodes = json::array();  // indices of the per-element nodes (children of the root)

  for (const auto& m : scene.meshes) {
    if (m.vertices.empty() || m.indices.empty()) {
      result.warnings.push_back("empty mesh for element " + std::to_string(m.id) + " — skipped");
      continue;
    }
    const auto cat_key = static_cast<int>(m.category);
    const auto st_key = static_cast<int>(m.status);
    auto mit = material_index.find({cat_key, st_key});
    if (mit == material_index.end()) {
      auto col = element_color(m.category, m.status);
      materials.push_back({{"name", lower(model::to_string(m.category)) + "_" + model::to_string(m.status)},
                           {"pbrMetallicRoughness",
                            {{"baseColorFactor", {col[0], col[1], col[2], col[3]}},
                             {"metallicFactor", 0.0},
                             {"roughnessFactor", 0.9}}}});
      mit = material_index.emplace(std::pair{cat_key, st_key}, static_cast<int>(materials.size()) - 1).first;
    }

    // --- POSITION ---
    const std::size_t pos_off = bin.size();
    for (const auto& v : m.vertices) { put_f32(bin, v.pos.x); put_f32(bin, v.pos.y); put_f32(bin, v.pos.z); }
    const int pos_bv = static_cast<int>(bufferViews.size());
    bufferViews.push_back({{"buffer", 0}, {"byteOffset", pos_off},
                           {"byteLength", bin.size() - pos_off}, {"target", 34962}});
    const int pos_acc = static_cast<int>(accessors.size());
    accessors.push_back({{"bufferView", pos_bv}, {"componentType", 5126}, {"count", m.vertices.size()},
                         {"type", "VEC3"},
                         {"min", {m.bounds.min.x, m.bounds.min.y, m.bounds.min.z}},
                         {"max", {m.bounds.max.x, m.bounds.max.y, m.bounds.max.z}}});

    // --- NORMAL ---
    const std::size_t nrm_off = bin.size();
    for (const auto& v : m.vertices) { put_f32(bin, v.normal.x); put_f32(bin, v.normal.y); put_f32(bin, v.normal.z); }
    const int nrm_bv = static_cast<int>(bufferViews.size());
    bufferViews.push_back({{"buffer", 0}, {"byteOffset", nrm_off},
                           {"byteLength", bin.size() - nrm_off}, {"target", 34962}});
    const int nrm_acc = static_cast<int>(accessors.size());
    accessors.push_back({{"bufferView", nrm_bv}, {"componentType", 5126}, {"count", m.vertices.size()},
                         {"type", "VEC3"}});

    // --- indices (u32) ---
    const std::size_t idx_off = bin.size();
    for (std::uint32_t i : m.indices) put_u32(bin, i);
    const int idx_bv = static_cast<int>(bufferViews.size());
    bufferViews.push_back({{"buffer", 0}, {"byteOffset", idx_off},
                           {"byteLength", bin.size() - idx_off}, {"target", 34963}});
    const int idx_acc = static_cast<int>(accessors.size());
    accessors.push_back({{"bufferView", idx_bv}, {"componentType", 5125},
                         {"count", m.indices.size()}, {"type", "SCALAR"}});

    const std::string name = lower(model::to_string(m.category)) + "_" + std::to_string(m.id);
    meshes.push_back({{"name", name},
                      {"primitives", json::array({{{"attributes", {{"POSITION", pos_acc}, {"NORMAL", nrm_acc}}},
                                                   {"indices", idx_acc}, {"material", mit->second}, {"mode", 4}}})}});
    const int mesh_idx = static_cast<int>(meshes.size()) - 1;
    nodes.push_back({{"name", name}, {"mesh", mesh_idx}});
    child_nodes.push_back(static_cast<int>(nodes.size()) - 1);
    result.counts[lower(model::to_string(m.category))]++;
  }

  // Root node: rotate -90 deg about X so model Z-up becomes glTF Y-up (+Z -> +Y).
  nodes.push_back({{"name", "model"},
                   {"rotation", {-0.70710678, 0.0, 0.0, 0.70710678}},
                   {"children", child_nodes}});
  const int root = static_cast<int>(nodes.size()) - 1;

  json gltf = {
      {"asset", {{"version", "2.0"}, {"generator", "MCC BIM Studio " + opts.app_version}}},
      {"scene", 0},
      {"scenes", json::array({{{"nodes", json::array({root})}}})},
      {"nodes", nodes},
      {"meshes", meshes},
      {"accessors", accessors},
      {"bufferViews", bufferViews},
      {"materials", materials},
      {"buffers", json::array({{{"byteLength", bin.size()}}})},
  };

  // --- pack the .glb container ---
  std::string json_text = gltf.dump();
  std::vector<std::byte> json_bytes(reinterpret_cast<const std::byte*>(json_text.data()),
                                    reinterpret_cast<const std::byte*>(json_text.data()) + json_text.size());
  pad4(json_bytes, std::byte{0x20});  // pad JSON chunk with spaces
  pad4(bin, std::byte{0x00});         // pad BIN chunk with zeros

  const std::uint32_t total = 12 + 8 + static_cast<std::uint32_t>(json_bytes.size()) + 8 +
                              static_cast<std::uint32_t>(bin.size());
  std::vector<std::byte>& glb = result.glb;
  glb.reserve(total);
  put_u32(glb, 0x46546C67);  // "glTF"
  put_u32(glb, 2);           // version
  put_u32(glb, total);
  put_chunk(glb, 0x4E4F534A, json_bytes);  // "JSON"
  put_chunk(glb, 0x004E4942, bin);         // "BIN\0"
  return result;
}

GltfExportResult export_glb_file(const model::Document& doc, const std::filesystem::path& path,
                                 GltfExportOptions opts) {
  GltfExportResult r = export_glb(doc, opts);
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
  std::ofstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot write " + core::to_utf8(path));
  f.write(reinterpret_cast<const char*>(r.glb.data()), static_cast<std::streamsize>(r.glb.size()));
  if (!f) throw std::runtime_error("write failed: " + core::to_utf8(path));
  return r;
}

}  // namespace mcc::exporter
