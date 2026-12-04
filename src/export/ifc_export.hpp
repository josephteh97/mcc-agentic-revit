#pragma once
// IFC4 export of the structural model (ReferenceView-style swept solids).
//
//   IfcProject > IfcSite > IfcBuilding > IfcBuildingStorey (one per Level)
//   IfcGrid (axes from Grid elements), IfcColumn / IfcBeam / IfcSlab / IfcWall with
//   IfcExtrudedAreaSolid bodies, type objects named after the model types, IfcMaterial,
//   Pset_<Element>Common.LoadBearing, and Pset_MCC_Agent provenance on every element.
// Lengths are millimetres. GlobalIds are derived from the element keys, so re-exports are stable.
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::exporter {

struct IfcExportOptions {
  std::string project_name = "MCC BIM Studio project";
  std::string file_name = "model.ifc";
  std::string timestamp;  // ISO 8601; empty = now (UTC)
  std::string app_version = "0.1.0";
};

struct IfcExportResult {
  std::string text;                       // full STEP file
  std::map<std::string, int> counts;      // IFC class -> instances of interest
  std::vector<std::string> warnings;
};

IfcExportResult export_ifc(const model::Document& doc, const IfcExportOptions& opts = {});

// Writes to `path` (UTF-8 text); throws std::runtime_error on failure.
IfcExportResult export_ifc_file(const model::Document& doc, const std::filesystem::path& path, IfcExportOptions opts = {});

}  // namespace mcc::exporter
