## ADDED Requirements

### Requirement: Render fallback when Revit is unavailable
`export_rvt` SHALL NOT fail the export when it cannot reach a Revit 2023
converter. When no single Revit 2023 is running (`revit_guard_error`), or the
add-in pipe does not answer (`ConverterUnavailable` or a failed health check), it
SHALL write the IFC (as today) and a sibling glTF `.glb`, and SHALL return a
result marked as a fallback that names both files and states that the native RVT
round-trip was skipped because Revit was not connected. When a Revit 2023
converter IS reachable, `export_rvt` SHALL behave exactly as before (IFC → RVT,
category check) and SHALL NOT write a `.glb`.

#### Scenario: Revit not running
- **WHEN** `export_rvt` is called and no Revit 2023 process is available
- **THEN** an IFC and a sibling `.glb` are written, and the result reports `fallback: true` with both paths and a message that RVT was skipped because Revit is not connected, rather than raising a tool error

#### Scenario: Converter pipe absent
- **WHEN** a Revit 2023 is running but the MccRvtConverter add-in pipe does not answer the health check
- **THEN** the export still writes IFC + `.glb` and returns the fallback result naming both files

#### Scenario: Revit connected — unchanged
- **WHEN** `export_rvt` is called with exactly one Revit 2023 and a healthy converter
- **THEN** the model is converted to `.rvt` with the category check as before, `fallback` is false, and no `.glb` is written
