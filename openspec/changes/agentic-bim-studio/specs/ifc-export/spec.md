## ADDED Requirements

### Requirement: Native IFC4 export
The system SHALL export the model to an IFC4 STEP file. The file SHALL contain IfcProject, IfcSite, IfcBuilding and one IfcBuildingStorey per level, plus IfcGrid/IfcGridAxis for grids and IfcColumn, IfcBeam, IfcSlab and IfcWall with IfcExtrudedAreaSolid geometry and IfcMaterial associations.

#### Scenario: Export a storey
- **WHEN** `export_ifc` is called on a model with 1 level, 11 grids, 40 columns and 60 beams
- **THEN** the IFC file contains matching counts of each entity type, contained in the correct storey

#### Scenario: Schema validity
- **WHEN** an exported file is checked with the IfcOpenShell validator in tests
- **THEN** it reports no schema errors

### Requirement: Agent provenance in IFC
Each exported element SHALL include a property set `Pset_MCC_Agent` with StepId, Confidence, Status and Evidence.

#### Scenario: Unverified element exported
- **WHEN** an `Unverified` column is exported
- **THEN** its `Pset_MCC_Agent.Status` is `Unverified`

### Requirement: Units and placement
The IFC file SHALL declare millimetre length units. Element placements SHALL match model coordinates within 0.5 mm.

#### Scenario: Coordinate fidelity
- **WHEN** a column at (12000, 8400) mm is exported and re-read
- **THEN** its placement is (12000, 8400) mm within 0.5 mm
