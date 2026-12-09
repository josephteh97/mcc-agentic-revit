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

### Requirement: Incomplete drawings never stop the build
Construction drawings are often incomplete. When information the build depends on is missing (for example a level elevation), the runner SHALL NOT block the dependent work: it SHALL build on a stated best guess (for a missing level, a configurable typical storey height, default 4000 mm), mark the guessed elements `Unverified`, open a ledger entry that names the guess, and continue with the rest of the job. Work the agent is sure of SHALL be built `Verified` first.

#### Scenario: Level elevation not on the sheet
- **WHEN** the plan needs level L2 and no drawing gives its elevation
- **THEN** L2 and the level above are created at assumed elevations as `Unverified`, a question asks for the real elevations, and columns, walls, beams and slabs on L2 are still built

#### Scenario: The answer fixes the guess
- **WHEN** the user answers "L2 is at 4500 mm, L3 at 9000 mm"
- **THEN** after the teaching summary is confirmed the existing levels are moved to those elevations and set `Verified`, and the elements on them follow

### Requirement: Questions the user cannot answer
The user SHALL be able to say a question cannot be answered (a "Can't answer" button, or an answer such as "I don't know"). The best guess SHALL then be kept with status `Assumed`, shown in its own colour (distinct from `Unverified` orange and the pink highlight), exported with that status, and the ledger entry SHALL be closed as `unanswerable`. Assumed elements SHALL be listed in the completion report.

#### Scenario: User cannot give the elevation
- **WHEN** the user presses "Can't answer" on the L2 elevation question
- **THEN** L2 keeps its assumed elevation with status `Assumed` (purple), the question closes, and the report lists it as assumed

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

### Requirement: Visual memory dictionary
The system SHALL keep a persistent visual memory dictionary. Each entry SHALL store:
- an image (a drawing crop as PNG)
- a key/term (for example `column type mark C1`, `beam dashed hidden line`, `slab hatch`)
- the meaning and the building rule it implies
- source (project, sheet, region), scope, the time it was created, and how often it has been used

The agent SHALL be able to add entries, look them up by term, and look them up by visual similarity to a new crop. Lookup results SHALL return the stored images, so the VLM can compare them side by side with the new drawing.

#### Scenario: Store a taught symbol
- **WHEN** the user teaches that a symbol in a crop marks a construction joint
- **THEN** a dictionary entry is saved with that crop image, the term `construction joint`, its meaning and its source

#### Scenario: Recall during a later build
- **WHEN** the agent meets a similar symbol on a new sheet
- **THEN** a similarity lookup returns the stored entry with its image, and the agent cites the entry when it applies the meaning

#### Scenario: Look up by term
- **WHEN** the agent looks up the term `C1`
- **THEN** every entry for that term is returned with its images, meaning and scope

### Requirement: Self-summary after teaching
Whenever the user teaches or corrects the agent, the agent SHALL write a short summary of what it learned. The summary SHALL cover:
- the rule in its own words
- the example images it will remember
- the scope it will apply the rule to
- which existing elements it will change

The agent SHALL show the summary in chat. Once the user confirms it, the agent SHALL save it to memory, as a lesson plus the visual dictionary entries. If the user rejects or edits the summary, the agent SHALL revise it and ask again.

#### Scenario: Summarise a teaching session
- **WHEN** the user spends several chat messages explaining how to read the beam schedule
- **THEN** the agent posts one consolidated summary with the rule, the example crops and the scope, and saves it after the user confirms

#### Scenario: Summary corrected
- **WHEN** the user replies that the summary's scope is wrong
- **THEN** the agent revises the summary and saves nothing until the revised version is confirmed

### Requirement: Memory consulted while building
Before planning and before each element category, the agent SHALL consult its memory: lessons, teaching summaries, and the visual dictionary filtered by scope and similarity. Builds that use memory SHALL record which entries they used in the element evidence.

#### Scenario: Better build after teaching
- **WHEN** a storey is rebuilt after the user taught the agent a symbol that was previously marked uncertain
- **THEN** the elements using that symbol are built as `Verified` with the dictionary entry cited, and no new uncertainty is raised for them

### Requirement: Reuse lessons in future jobs
At planning time the agent SHALL retrieve lessons that match the job's project, drawing family and triggers, and include them in its instructions. The UI SHALL allow listing, disabling and deleting lessons.

#### Scenario: Next storey uses lesson
- **WHEN** a new storey of the same project is built after the C1 lesson exists
- **THEN** C1 columns are built at 800x800 without asking

#### Scenario: Disable a lesson
- **WHEN** the user disables a lesson
- **THEN** it is no longer retrieved for new jobs

### Requirement: Memory retrieval
The agent SHALL retrieve what the user has taught (lessons, dictionary entries and teaching summaries in scope for the project) by ranking: IDF-weighted keyword overlap with the task, plus cosine similarity of embeddings when an embedding model is configured and the memory holds enough items to need it. Item embeddings SHALL be computed once per text and cached in the memory store, with a bounded number computed per search. Prompt context SHALL hold the pinned items (untriggered lessons, triggers or terms found in the task) and the best-ranked items within a fixed character budget. The agent SHALL have a read-only `memory_search` tool that ranks on its query alone.

#### Scenario: Taught item found without shared words
- **WHEN** the user taught "construction joint: a dashed line where pours stop" and a task asks where the pour breaks, with embeddings available
- **THEN** that entry is retrieved

#### Scenario: Small memory stays fast
- **WHEN** fewer items than `min_items_for_embeddings` (30) are in scope
- **THEN** retrieval uses keywords only and makes no embedding calls

#### Scenario: Prompt budget
- **WHEN** many items match a task
- **THEN** the lines added to the prompt stay within the budget (1600 characters by default), pinned items first

#### Scenario: Nothing matches
- **WHEN** `memory_search` finds nothing above its threshold
- **THEN** it returns no matches and tells the model to say so rather than guess
