## ADDED Requirements

### Requirement: Binary glTF export of the structural model
The studio SHALL export the current model to a binary glTF (`.glb`) file without
requiring Revit or the OpenGL window. The exporter SHALL mesh elements from the
same `model::build_scene` the viewport uses, so the exported geometry matches
what the user sees. Lengths are millimetres in the model; the exported scene
SHALL be Y-up (glTF convention) via a single root-node transform. The file SHALL
be a valid self-contained `.glb` (JSON + binary chunk, no external buffers).

#### Scenario: Export with a model present
- **WHEN** `export_glb_file(doc, path)` is called on a document with columns, beams, slabs or walls
- **THEN** a valid `.glb` file is written at `path` whose meshes correspond one-to-one to the meshed elements, and the returned result reports the per-category counts

#### Scenario: Export an empty model
- **WHEN** `export_glb_file` is called on a document with no meshable elements
- **THEN** a valid `.glb` is still written (an empty scene) and the result reports zero counts rather than throwing

#### Scenario: Write failure is reported
- **WHEN** the target path cannot be written (missing parent directory that cannot be created, or a read-only location)
- **THEN** the call throws `std::runtime_error` with the path in the message, consistent with `export_ifc_file`

### Requirement: Element colour encodes category and status
Each exported mesh SHALL carry a glTF material whose base colour matches the
viewport palette: the per-`Category` base colour, tinted toward orange for
`Unverified` elements and toward purple for `Assumed` elements, so that a
reviewer opening the `.glb` sees the same verified/guessed distinction the app
shows. Meshes SHALL be named `{category}_{id}` (e.g. `column_12`) so a viewer can
identify an element.

#### Scenario: An unverified element is visibly distinct
- **WHEN** the model contains an `Unverified` beam and a `Verified` beam and is exported
- **THEN** the two beams carry different material base colours in the `.glb`, the `Unverified` one tinted orange

### Requirement: Stable, deterministic output
Re-exporting an unchanged model SHALL produce byte-identical geometry and
material assignments (stable element ordering and no timestamps in the binary
buffers), so exports can be diffed and golden-tested.

#### Scenario: Re-export is stable
- **WHEN** the same document is exported twice to two paths
- **THEN** the two `.glb` files are byte-identical
