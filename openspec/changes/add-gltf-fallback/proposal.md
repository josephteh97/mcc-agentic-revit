## Why

`export_rvt` is the only way to get a shareable model out of the studio, and it
**hard-fails when Revit 2023 isn't connected** — `revit_guard_error` throws
before anything is written, and `converter_request` throws if the add-in pipe is
absent. On any machine without the Windows Revit box (the Linux dev machine, a
reviewer's laptop, the user's new department), a finished model yields nothing
but an error. The app already meshes every element (`model::build_scene`) and
exports IFC4 with no Revit, but IFC is not something a non-BIM reviewer can open,
and there is **no web-viewable 3D artifact** at all (only IFC/RVT/STEP).

A glTF/`.glb` export fixes both: it is a self-contained binary 3D model any web
or desktop viewer opens, it needs no Revit, and it makes the model shareable
off-LAN. Used as the **fallback when Revit is unavailable**, it turns "export
failed" into "here is your model, minus the native RVT round-trip."

## What Changes

- A new `gltf-export` capability: `export_glb_file(doc, path)` turns the live
  model into a `.glb` (meshes from `model::build_scene`, coloured by category and
  `Status`, Y-up, deterministic), independent of Revit and of the GL window.
- `export_rvt` no longer hard-fails when Revit is absent: it writes the IFC (as
  today) **and** a sibling `.glb`, and returns a `fallback` result naming both,
  instead of throwing. When Revit *is* connected, behaviour is unchanged.
- The `--export-rvt` CLI path and the File-menu export surface the same fallback.

## Capabilities

### New Capabilities
- `gltf-export`: a Revit-independent, GL-independent exporter that writes the
  structural model to a binary glTF (`.glb`) for web/desktop viewing and sharing.

### Modified Capabilities
- `rvt-conversion`: `export_rvt` gains a render fallback — when no Revit 2023
  converter is reachable it produces IFC + glTF and reports success-with-fallback
  rather than an error.

## Impact

- New: `src/export/gltf_export.{hpp,cpp}` (auto-globbed into `mcc_core`),
  `tests/test_gltf_export.cpp` (auto-globbed into `mcc_tests`, golden `.glb`).
- Changed: `src/mcp/rvt_tools.cpp` (`export_rvt` restructured to fall back),
  and the `--export-rvt` / File-menu call sites.
- Dependencies: none new — reuses `nlohmann-json` and `glm` (already in
  `vcpkg.json`) and `model::build_scene`. No change to the IFC or RVT paths when
  Revit is present.
