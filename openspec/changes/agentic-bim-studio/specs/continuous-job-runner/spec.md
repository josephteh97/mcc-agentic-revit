## ADDED Requirements

### Requirement: Plan a per-storey work list
When the user starts a build, the system SHALL ingest the drawings and produce a persistent work list per storey, ordered levels, grids, columns, beams, slabs, walls. Each item SHALL carry its evidence.

#### Scenario: Start a build
- **WHEN** the user loads a storey drawing set and presses Build
- **THEN** a work queue is created and shown with each item's category, target and evidence

### Requirement: Run until done
The executor SHALL process queue items until none remain `pending`. A failure or low confidence on one item SHALL NOT stop the job. Such items SHALL be marked `uncertain` or `skipped`, and the job SHALL continue.

#### Scenario: One item fails
- **WHEN** one column out of 50 cannot be placed
- **THEN** the other 49 are placed, the failed one is marked `uncertain` with its reason, and the job continues to beams

### Requirement: Self-verification
After each category on each storey, the runner SHALL capture a `snapshot_view` and ask the VLM to compare it with the corresponding drawing crop. Discrepancies SHALL be recorded as uncertainties.

#### Scenario: Missing element detected
- **WHEN** the comparison finds a column on the drawing that is absent in the model
- **THEN** an uncertainty is recorded with the drawing region as evidence

### Requirement: Checkpoint and resume
The runner SHALL checkpoint after every committed step. After a crash or restart, it SHALL roll back any step left `running` and resume from the remaining queue without duplicating elements.

#### Scenario: App restarts mid-job
- **WHEN** the application is closed during the beams category and reopened
- **THEN** the job resumes at the first unfinished beam item, and the column and beam counts contain no duplicates

### Requirement: Completion report
When the queue is empty, the runner SHALL post a report in chat with the counts per category (placed, unverified, skipped) and the list of open uncertainties.

#### Scenario: Job completes
- **WHEN** the last item finishes
- **THEN** the chat shows the report and the uncertainty list is populated
