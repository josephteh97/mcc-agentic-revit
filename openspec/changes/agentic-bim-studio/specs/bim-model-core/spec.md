## ADDED Requirements

### Requirement: Structural element model
The system SHALL hold an in-memory model of Levels, Grids, Columns, Beams, Slabs and Walls, with all lengths in millimetres. Each element SHALL reference a type that defines its profile (rectangle, circle or thickness) and material.

#### Scenario: Create a column on a level
- **WHEN** a column is created with a type `C1 800x800`, base level `L1`, top level `L2` and position (x, y)
- **THEN** the model contains one Column element with those references and an extrusion height equal to the level difference

#### Scenario: Reject reference to a missing level
- **WHEN** an element is created referencing a level that does not exist
- **THEN** the operation fails with an error naming the missing level and the model is unchanged

### Requirement: Undoable command stack grouped by step
Every model mutation SHALL be executed as a command on an undo/redo stack. Commands SHALL be grouped into steps through begin/commit/rollback, so that one undo reverts a whole agent step.

#### Scenario: Roll back a failed step
- **WHEN** a step places 10 columns and is then rolled back
- **THEN** none of the 10 columns remain in the model

#### Scenario: Undo a committed step
- **WHEN** the user presses undo after a committed step
- **THEN** all elements created or changed in that step revert to their prior state

### Requirement: Provenance tagging
Every element SHALL carry a `step_id`, a list of evidence references (sheet id, region, quoted text), a confidence value between 0 and 1, and a status of `Verified`, `Unverified` (a guess waiting for the user) or `Assumed` (a guess the user could not confirm).

#### Scenario: Query provenance
- **WHEN** an element is queried
- **THEN** its step_id, evidence, confidence and status are returned

#### Scenario: Verified needs evidence
- **WHEN** an element is created or updated as `Verified` with an empty evidence list
- **THEN** it is stored `Unverified`, as it is when its confidence is below the threshold

#### Scenario: Beam off the grid directions
- **WHEN** a beam is created that is parallel to none of the grid lines (more than 2 degrees off), and the model has grid lines
- **THEN** it is stored `Unverified` whatever status was asked for, and the tool result for it says why

#### Scenario: Top level above base
- **WHEN** a column or wall is created with a top level at or below its base level
- **THEN** it is rejected; and when a level correction later leaves an existing column or wall so, it is marked `Unverified` and the correction's summary names it and asks for its top level

### Requirement: Idempotent steps
Applying a step whose `step_id` already exists SHALL update the elements previously created by that step instead of creating duplicates.

#### Scenario: Re-run the same step
- **WHEN** the step `L2-columns` is executed twice with the same inputs
- **THEN** the model contains each column exactly once

### Requirement: Project persistence
The system SHALL save and load the complete model, the job queue, the uncertainty ledger and the undo checkpoints to a single SQLite project file (`.mccbim`).

#### Scenario: Reopen a project
- **WHEN** a saved project is closed and reopened
- **THEN** all elements, provenance, job state and open uncertainties are restored identically
