## ADDED Requirements

### Requirement: Load and render PDF sheets
The system SHALL load one or more PDF drawing files, list their pages as sheets, and render any sheet or rectangular region at a requested DPI to PNG.

#### Scenario: Crop a region for the VLM
- **WHEN** `crop_region` is called with a sheet id, a bbox in sheet coordinates and 200 DPI
- **THEN** a PNG of exactly that region is returned with its pixel-to-sheet transform

### Requirement: Text-layer extraction and search
The system SHALL extract the text spans of each vector PDF page with their positions, and support substring and regex search across sheets.

#### Scenario: Find a type mark
- **WHEN** `search_text` is called with the pattern `C1`
- **THEN** every span containing `C1` is returned with sheet id, text and bbox

#### Scenario: Raster sheet
- **WHEN** a sheet has no text layer
- **THEN** the sheet is flagged `raster` and text search returns no spans for it, without error

### Requirement: Sheet classification
The system SHALL classify each sheet (for example plan, section, elevation, schedule or detail) and record its title-block storey and drawing number when present.

#### Scenario: Classify a storey plan
- **WHEN** a structural floor plan sheet is ingested
- **THEN** it is classified `plan` with its storey recorded

### Requirement: Grid detection via grid-detector
`detect_grids` SHALL run the vendored `josephteh97/grid-detector` as a subprocess and return its labelled vertical and horizontal lines, their endpoints, and bay dimensions, each flagged as figured or estimated. Grid labels SHALL be compared case-sensitively.

#### Scenario: Reference sheet
- **WHEN** `detect_grids` is run on the MRS-326 RRC6-00 reference sheet
- **THEN** it returns 7 vertical and 4 horizontal grid lines

#### Scenario: Detector refuses
- **WHEN** grid-detector refuses a sheet
- **THEN** the tool returns a refusal result (not a crash), and no grid is invented

#### Scenario: Python runtime missing
- **WHEN** the configured Python interpreter or the submodule is missing
- **THEN** the tool returns an error that names the missing dependency
