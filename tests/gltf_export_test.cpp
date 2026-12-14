#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <vector>

#include <nlohmann/json.hpp>

#include "export/gltf_export.hpp"
#include "model/document.hpp"
#include "model/types.hpp"

using namespace mcc;
using namespace mcc::model;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

// A small model: a column (Verified), a beam (Verified) and a beam (Unverified),
// so the status->colour path is exercised.
Document small_model() {
  Document d;
  d.begin_step("setup");
  d.upsert("L1", Level{"L1", 0});
  d.upsert("L2", Level{"L2", 4000});
  d.define_type({"C1 800x600", Category::Column, {ProfileKind::Rectangle, 800, 600}});
  d.define_type({"B1 400x700", Category::Beam, {ProfileKind::Rectangle, 400, 700}});
  d.commit_step();
  d.begin_step("frame");
  d.upsert("col-A1", Column{"C1 800x600", "L1", "L2", {0, 0}});
  d.upsert("beam-v", Beam{"B1 400x700", "L2", {0, 0}, {8400, 0}});
  Provenance u;
  u.confidence = 0.4;
  u.status = Status::Unverified;
  d.upsert("beam-u", Beam{"B1 400x700", "L2", {0, 0}, {0, 8400}}, u);
  d.commit_step();
  return d;
}

std::uint32_t u32_at(const std::vector<std::byte>& b, std::size_t off) {
  std::uint32_t v = 0;
  std::memcpy(&v, b.data() + off, 4);
  return v;
}

// Parse the JSON chunk of a .glb.
json parse_glb_json(const std::vector<std::byte>& glb) {
  const std::uint32_t json_len = u32_at(glb, 12);
  const char* p = reinterpret_cast<const char*>(glb.data()) + 20;
  return json::parse(std::string(p, json_len));
}

}  // namespace

TEST(GltfExport, ValidGlbContainer) {
  auto r = exporter::export_glb(small_model());
  ASSERT_GE(r.glb.size(), 20u);
  EXPECT_EQ(u32_at(r.glb, 0), 0x46546C67u);           // "glTF"
  EXPECT_EQ(u32_at(r.glb, 4), 2u);                    // version
  EXPECT_EQ(u32_at(r.glb, 8), r.glb.size());          // total length
  const std::uint32_t json_len = u32_at(r.glb, 12);
  EXPECT_EQ(u32_at(r.glb, 16), 0x4E4F534Au);          // "JSON"
  EXPECT_EQ(json_len % 4, 0u);                        // chunk is 4-byte aligned
  const std::size_t bin_hdr = 12 + 8 + json_len;
  ASSERT_GE(r.glb.size(), bin_hdr + 8);
  EXPECT_EQ(u32_at(r.glb, bin_hdr + 4), 0x004E4942u); // "BIN\0"
}

TEST(GltfExport, MeshPerElementAndCounts) {
  auto r = exporter::export_glb(small_model());
  json g = parse_glb_json(r.glb);
  EXPECT_EQ(g["meshes"].size(), 3u);   // one column + two beams
  EXPECT_EQ(r.counts["column"], 1);
  EXPECT_EQ(r.counts["beam"], 2);
  // Every mesh node is parented to the single Y-up root.
  ASSERT_TRUE(g.contains("scenes"));
  const int root = g["scenes"][0]["nodes"][0].get<int>();
  EXPECT_EQ(g["nodes"][root]["children"].size(), 3u);
  EXPECT_TRUE(g["nodes"][root].contains("rotation"));
}

TEST(GltfExport, PositionAccessorsHaveMinMax) {
  auto r = exporter::export_glb(small_model());
  json g = parse_glb_json(r.glb);
  for (const auto& m : g["meshes"]) {
    const int pos = m["primitives"][0]["attributes"]["POSITION"].get<int>();
    EXPECT_TRUE(g["accessors"][pos].contains("min"));
    EXPECT_TRUE(g["accessors"][pos].contains("max"));
    EXPECT_EQ(g["accessors"][pos]["type"], "VEC3");
  }
}

TEST(GltfExport, StatusChangesMaterial) {
  auto r = exporter::export_glb(small_model());
  json g = parse_glb_json(r.glb);
  // Find the two beam meshes by name; their materials must differ (Verified vs Unverified).
  int mat_v = -1, mat_u = -1;
  for (const auto& m : g["meshes"]) {
    const std::string name = m["name"].get<std::string>();
    const int mat = m["primitives"][0]["material"].get<int>();
    if (name.rfind("beam_", 0) == 0) (mat_v < 0 ? mat_v : mat_u) = mat;
  }
  ASSERT_GE(mat_v, 0);
  ASSERT_GE(mat_u, 0);
  EXPECT_NE(mat_v, mat_u);
  // The Unverified tint pushes the base colour toward orange, raising the red channel.
  const auto& c0 = g["materials"][mat_v]["pbrMetallicRoughness"]["baseColorFactor"];
  const auto& c1 = g["materials"][mat_u]["pbrMetallicRoughness"]["baseColorFactor"];
  EXPECT_NE(c0, c1);
}

TEST(GltfExport, EmptyModelStillValid) {
  Document d;
  auto r = exporter::export_glb(d);
  EXPECT_EQ(u32_at(r.glb, 0), 0x46546C67u);
  EXPECT_TRUE(r.counts.empty());
  json g = parse_glb_json(r.glb);
  EXPECT_EQ(g["meshes"].size(), 0u);
}

TEST(GltfExport, DeterministicReexport) {
  auto a = exporter::export_glb(small_model());
  auto b = exporter::export_glb(small_model());
  EXPECT_EQ(a.glb, b.glb);   // byte-identical
}

TEST(GltfExport, WriteFileRoundTrip) {
  const fs::path out = fs::temp_directory_path() / "mcc_gltf_test" / "model.glb";
  fs::remove(out);
  auto r = exporter::export_glb_file(small_model(), out);
  ASSERT_TRUE(fs::exists(out));
  EXPECT_EQ(fs::file_size(out), r.glb.size());
  fs::remove(out);
}
