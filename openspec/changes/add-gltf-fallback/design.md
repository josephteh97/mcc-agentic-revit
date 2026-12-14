# Design — add-gltf-fallback

## D1. Reuse `model::build_scene`, don't re-mesh
The exporter calls `model::build_scene(doc)` (the same one the viewport and
snapshots use) and walks `SceneGeometry.meshes`. Each `ElementMesh` already has
`vertices` (`pos`,`normal`), `indices` (`uint32`), `category`, `status`, `level`,
`bounds`. No geometry code is duplicated; the `.glb` is exactly what the app
renders. Grids (`SceneGeometry.grids`, line segments) are **not** exported in v1
(glTF lines add complexity for little review value); noted as a possible follow-up.

## D2. `.glb` container (hand-rolled, no new dependency)
A `.glb` is a 12-byte header (`magic 0x46546C67`, `version 2`, total length) then
chunks, each `[u32 length][u32 type][bytes]`, 4-byte aligned:
- **JSON chunk** (`0x4E4F534A`), padded with `0x20` (space) to a 4-byte boundary.
- **BIN chunk** (`0x004E4942`), padded with `0x00`.

The glTF JSON is built with `nlohmann::json` (already a dep). The BIN buffer is
assembled as a `std::vector<std::byte>`. This avoids adding `tinygltf`/`cgltf`.

## D3. Buffer layout and accessors
One `buffer` (the BIN chunk). For each mesh, in `build_scene` order, append three
blocks (each 4-byte aligned):
1. **POSITION** — `vec3<f32>`, from `Vertex.pos`. Accessor carries `min`/`max`
   (from `ElementMesh.bounds`, required by the spec for POSITION).
2. **NORMAL** — `vec3<f32>`, from `Vertex.normal`.
3. **indices** — `u32` scalar (`componentType 5125`).
One `bufferView` + `accessor` per block; one `mesh` with a single `primitive`
(mode 4 = triangles) referencing them; one `node` per mesh named `{category}_{id}`.

## D4. Y-up via a single root node
Model space is Z-up mm; glTF is Y-up. All element nodes are children of one root
node whose `rotation` quaternion is −90° about X: `[-0.70710678, 0, 0, 0.70710678]`
(maps +Z→+Y). This matches how the old mcc-amplify-v5 glTF exporter handled it
(rotate the scene, don't bake per-vertex). Millimetres are kept as-is (viewers
scale fine); no unit conversion.

## D5. Materials from the viewport palette
One material per `(Category, Status)` actually present. `baseColorFactor` is
computed exactly as `src/ui/renderer.cpp`:
- base: Column `{0.55,0.62,0.72}`, Beam `{0.78,0.70,0.55}`, Slab `{0.80,0.80,0.78}`,
  Wall `{0.72,0.66,0.60}`.
- `Unverified`: `mix(base, {1.0,0.55,0.1}, 0.7)` (orange).
- `Assumed`: `mix(base, {0.6,0.35,1.0}, 0.75)` (purple).
`pbrMetallicRoughness` with `metallicFactor 0`, `roughnessFactor 0.9`. A tiny
palette helper is shared with the renderer if trivial, else duplicated with a
comment pointing at the renderer (single source noted in the cross-ref).

## D6. API surface (mirror `ifc_export`)
```
namespace mcc::exporter {
  struct GltfExportOptions { std::string app_version = "0.1.0"; };
  struct GltfExportResult  { std::map<std::string,int> counts; std::vector<std::string> warnings; };
  GltfExportResult export_glb(const model::Document&, const GltfExportOptions& = {});          // returns bytes via out-param or member
  GltfExportResult export_glb_file(const model::Document&, const std::filesystem::path&, GltfExportOptions = {});  // throws std::runtime_error
}
```
`export_glb` returns the result plus the `.glb` bytes (a `std::vector<std::byte> glb` field on the result) so the test can inspect bytes without touching disk; `export_glb_file` writes them.

## D7. Determinism
`build_scene` ordering is stable and nothing in the BIN carries a timestamp, so
two exports of the same document are byte-identical (spec requirement). The
`app_version` and any metadata go only in the `asset` JSON, not the BIN; the test
that asserts byte-identity compares two exports from the same build.

## D8. Fallback wiring in `export_rvt` (`src/mcp/rvt_tools.cpp`)
Today the order is: guard → IFC → health → convert, every step throwing. Restructure:
1. Resolve `ifc` and `rvt` paths (unchanged); derive `glb = ifc` with `.glb`.
2. **Write IFC first** (on the model thread, as now).
3. `if (revit_guard_error(...))` → **fallback**: write `.glb` (model thread) and
   return `{ifc, gltf, fallback:true, summary:"Revit 2023 not connected — wrote IFC + glTF; skipped the native RVT conversion."}`.
4. Else health/convert as today, but a `ConverterUnavailable` (or failed health)
   is **caught** and turns into the same fallback result instead of a `ToolError`.
   A genuine Revit *conversion* error (Revit present, convert failed) still throws
   — that is a real failure, not an absence.
5. On success, `fallback:false`, no `.glb` written (unchanged behaviour).

`RvtToolContext` gains an optional `default_glb_path` (parallel to
`default_ifc_path`) and the `export_glb_file` call goes through the dispatcher
like the IFC write. The `--export-rvt` CLI and File-menu paths print the
fallback message when `fallback` is true.

## D9. Build & test
- CMake `GLOB_RECURSE … CONFIGURE_DEPENDS` already covers `src/export/*.cpp` and
  `tests/*.cpp`; a reconfigure picks up the new files — no CMakeLists edit.
- `tests/test_gltf_export.cpp` (GoogleTest): build a small `Document`
  (a level + a column + an `Unverified` beam), export, assert: valid `.glb` magic
  and chunk framing, mesh/node count == meshed elements, POSITION accessor has
  min/max, the two beams/materials differ for status, and two exports are
  byte-identical. Runs in the existing `mcc_tests` on Windows.

## D10. Constraint
This is a Windows MSVC/OpenGL project; it cannot be compiled on the Linux dev
box. Code mirrors existing patterns (`ifc_export`, `build_scene`, renderer
palette) and ships with the golden test; the user builds and runs `mcc_tests` on
Windows to verify.
