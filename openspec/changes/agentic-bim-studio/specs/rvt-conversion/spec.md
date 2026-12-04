## ADDED Requirements

### Requirement: Optional Revit IFC-to-RVT converter
An optional C# Revit 2023 add-in (`MccRvtConverter`) SHALL accept conversion requests over a local named pipe, open the given IFC file in Revit using Revit's configured IFC import template and category mapping (reported back with the result), and save it as `.rvt`. All Revit API work SHALL run on Revit's main thread through an ExternalEvent.

#### Scenario: Convert to RVT
- **WHEN** `export_rvt` is called and Revit 2023 is running with the add-in loaded
- **THEN** an `.rvt` file is written next to the IFC, and the result reports element counts per Revit category

#### Scenario: Add-in not available
- **WHEN** `export_rvt` is called and no converter answers on the pipe
- **THEN** the tool returns an error explaining that Revit 2023 with MccRvtConverter must be running, and the IFC export remains available

### Requirement: Single Revit instance guard
Before converting, the system SHALL check the running Revit processes. It SHALL refuse to convert when more than one Revit instance or a non-2023 version is running.

#### Scenario: Two Revit instances
- **WHEN** two Revit.exe processes are running
- **THEN** conversion is refused with a message asking the user to keep only one Revit 2023 instance open

### Requirement: Category mapping check
After conversion, the add-in SHALL report how many elements landed in Structural Columns, Structural Framing, Floors, Walls and Grids, and the app SHALL flag any element type imported as a generic model.

#### Scenario: Mis-mapped beams
- **WHEN** beams are imported as Generic Models
- **THEN** the conversion result flags the mismatch and an uncertainty is recorded
