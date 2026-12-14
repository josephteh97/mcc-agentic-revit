# Tasks — add-gltf-fallback

## 1. glTF exporter
- [x] 1.1 Add `src/export/gltf_export.hpp` — `GltfExportOptions`, `GltfExportResult`
      (`counts`, `warnings`, `std::vector<std::byte> glb`), `export_glb(doc, opts)`
      and `export_glb_file(doc, path, opts)` (mirrors `ifc_export.hpp`).
- [x] 1.2 Add `src/export/gltf_export.cpp`:
  - [x] 1.2.1 Call `model::build_scene(doc)`; iterate `meshes` in order.
  - [x] 1.2.2 Assemble the BIN buffer: POSITION (vec3 f32, +min/max), NORMAL
        (vec3 f32), indices (u32), each block 4-byte aligned (D3).
  - [x] 1.2.3 Build the glTF JSON with `nlohmann::json`: buffers, bufferViews,
        accessors, meshes (one triangle primitive each), nodes `{category}_{id}`,
        one root node with the −90°-X Y-up rotation parenting them (D4).
  - [x] 1.2.4 Materials per `(Category, Status)` from the renderer palette (D5).
  - [x] 1.2.5 Pack the `.glb` container (header + JSON chunk + BIN chunk, padding) (D2).
  - [x] 1.2.6 `export_glb_file` writes bytes; throws `std::runtime_error` with the
        path on failure (create parent dirs, like `export_ifc_file`).
- [ ] **Verify (Windows):** reconfigure builds `mcc_core` with the new source (CMake auto-glob).

## 2. Fallback in export_rvt
- [x] 2.1 `RvtToolContext`: add optional `default_glb_path` (parallel to `default_ifc_path`).
- [x] 2.2 Restructure `export_rvt` (D8): write IFC first; on `revit_guard_error`
      or a caught `ConverterUnavailable`/failed health, write `.glb` and return a
      `fallback:true` result naming `ifc` + `gltf`; a real conversion error still throws.
- [x] 2.3 Keep the Revit-connected path unchanged (no `.glb`, `fallback:false`).
- [x] 2.4 Surface the fallback message in the `--export-rvt` CLI path and the File-menu export
      (`StudioApp::export_rvt_async` now branches on `fallback`).
- [ ] **Verify (Windows):** `export_rvt` with no Revit returns IFC + `.glb` and does not throw.

## 3. Test (golden, runs on Windows)
- [x] 3.1 `tests/gltf_export_test.cpp`: builds a small `Document` (level + column +
      Verified/Unverified beams); asserts valid `.glb` framing, mesh count == meshed
      elements + counts, POSITION min/max present, status changes the material, empty
      model still valid, byte-identical re-export, and file round-trip (D7, D9).
- [ ] 3.2 (Deferred) a test that `export_rvt` with no converter returns a `fallback`
      result and writes both files (needs `FakeRevitHost` wiring; do on Windows).
- [ ] **Verify (Windows):** `mcc_tests.exe` passes (146+ tests).

## 4. Docs
- [x] 4.1 Note the fallback + `.glb` output in `docs/PROGRESS.md` (new row + section).
- [x] 4.2 `openspec validate add-gltf-fallback --strict` clean (archive after the
      Windows build + tests pass).

## Scope / non-goals
- No grid-line export in v1 (meshes only).
- No new vcpkg dependency (nlohmann-json + glm reused).
- No change to IFC/RVT behaviour when Revit is connected.
- Cannot be compiled on the Linux dev box; code mirrors existing patterns and is
  verified by the Windows build + `mcc_tests` (D10).
