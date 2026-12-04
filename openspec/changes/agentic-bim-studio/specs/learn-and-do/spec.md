## ADDED Requirements

### Requirement: Uncertainty ledger
The system SHALL record each uncertain item with the affected element or work item, a question for the user, the best guess (if any), the evidence and a status (`open`, `resolved` or `dismissed`).

#### Scenario: Record uncertainty
- **WHEN** the agent cannot read a column's type mark
- **THEN** an `open` ledger entry is created with a question and the crop of that region

### Requirement: Build confident work first
Items at or above the configured confidence threshold (default 0.7) SHALL be built as `Verified`. Items below it SHALL be built as `Unverified` when a defensible best guess exists, or skipped otherwise. In both cases a ledger entry SHALL be created.

#### Scenario: Low-confidence beam
- **WHEN** a beam's confidence is 0.5 and a best guess exists
- **THEN** the beam is placed as `Unverified` and an open ledger entry references it

### Requirement: Corrections become lessons
When the user answers an uncertainty or gives a correction in chat, the agent SHALL propose a lesson with a scope (`project`, `drawing_family` or `global`), a trigger, a rule and an example. The lesson SHALL be saved after the user confirms it.

#### Scenario: User corrects a size
- **WHEN** the user writes "C1 is 800x800 on all levels"
- **THEN** the agent proposes a project-scoped lesson "type mark C1 → 800x800", and saves it once the user confirms

### Requirement: Apply lessons immediately
A confirmed lesson SHALL be applied at once, as undoable steps, to every matching open uncertainty and element, and the resolved ledger entries SHALL be marked `resolved`.

#### Scenario: Lesson fixes many elements
- **WHEN** the C1 lesson is confirmed and 12 unverified C1 columns exist
- **THEN** all 12 are updated to 800x800, set to `Verified`, and their ledger entries are resolved

### Requirement: Reuse lessons in future jobs
At planning time the agent SHALL retrieve lessons that match the job's project, drawing family and triggers, and include them in its instructions. The UI SHALL allow listing, disabling and deleting lessons.

#### Scenario: Next storey uses lesson
- **WHEN** a new storey of the same project is built after the C1 lesson exists
- **THEN** C1 columns are built at 800x800 without asking

#### Scenario: Disable a lesson
- **WHEN** the user disables a lesson
- **THEN** it is no longer retrieved for new jobs
