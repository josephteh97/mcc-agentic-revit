#pragma once
// Binary glTF (.glb) export of the structural model, for web/desktop viewing and
// off-LAN sharing. Revit-independent and GL-independent: it meshes elements with
// the same model::build_scene the viewport uses, colours them by Category/Status
// to match the renderer, and writes a self-contained .glb (JSON + BIN chunk).
// Lengths are millimetres in the model; the exported scene is Y-up (glTF) via a
// single root-node rotation. Output is deterministic (stable order, no
// timestamps in the binary), so it can be diffed and golden-tested.
#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::exporter {

struct GltfExportOptions {
  std::string app_version = "0.1.0";
};

struct GltfExportResult {
  std::vector<std::byte> glb;          // the full .glb file bytes
  std::map<std::string, int> counts;   // category name -> meshes exported
  std::vector<std::string> warnings;   // elements that could not be meshed, and why
};

// Build the .glb in memory from the live model.
GltfExportResult export_glb(const model::Document& doc, const GltfExportOptions& opts = {});

// Build and write to `path`; throws std::runtime_error on a write failure
// (mirrors export_ifc_file).
GltfExportResult export_glb_file(const model::Document& doc, const std::filesystem::path& path,
                                 GltfExportOptions opts = {});

}  // namespace mcc::exporter
