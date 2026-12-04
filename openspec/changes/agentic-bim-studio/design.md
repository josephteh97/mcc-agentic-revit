## Context

- **Current state:** mcc-amplify-v5 (Python/FastAPI + React + YOLO + a C# Revit TCP add-in) builds a model in one opaque batch call. Its chat agent can only observe. When one detection is wrong, the whole build is wrong, and nothing is learned from corrections.
- **Target users:** MCC Singapore BIM modellers (for example on CR301 CRL West Depot), working on Windows PCs that have Revit 2023 installed.
- **This PC:** Windows 10, i7-1165G7, 32 GB RAM, NVIDIA T500 4 GB, Ollama (installed models include `qwen3.5:4b`; `aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k` is being pulled), `dotnet` SDK, Python. MSVC/CMake/vcpkg are **not** installed yet.
- **Constraints:**
  - Local only for now: no website, WebSocket or web server. Cloud hosting comes later, only if this succeeds.
  - C++ is the implementation language.
  - Dimensions must be defensible to a main contractor. The drawings say "do not scale", so values come from figured text, not from pixel measurement (this rule is inherited from grid-detector).
  - "Don't open two Revit versions at the same time" (an operational rule on the user's desk).

## Goals / Non-Goals

**Goals:**
- One self-contained C++ desktop app in which a SEA-LION agent reads drawings, answers questions, and builds a structural 3D model through MCP tools.
- The agent runs until every planned element is handled. Uncertain items are recorded, not blocking.
- User corrections in chat become reusable lessons (learn-and-do).
- Native IFC4 output. RVT through Revit's own IFC import.
- The same MCP tools are reachable by external MCP clients for debugging.

**Non-Goals:**
- Architectural elements (doors, windows, stairs, lifts, MEP) are out of milestone 1.
- Writing `.rvt` without Revit. The format is proprietary, and only the Revit API can author it.
- Cloud deployment, multi-user collaboration, or a web front end.
- Re-implementing grid detection in C++ (it may come in a later change).
- Training or fine-tuning the VLM.
- Using REA to produce models. REA is at most an optional developer aid.

## Decisions

### D1. Own C++20 desktop app with an immediate-mode UI
Dear ImGui (docking branch) + GLFW + OpenGL 3.3 (glad), built with MSVC + CMake + vcpkg (manifest mode).
- *Why:* a single native process gives full control of the model and makes embedding MCP trivial. ImGui keeps the UI code small and lets a dense tool-panel layout stay simple.
- *Alternatives:*
  - Qt: heavier, with licensing considerations.
  - Driving Revit directly as the modeller (v5 approach): Revit's UI-thread constraint and the batch call were the root problems, and Revit can't be the agent's sandbox.
  - Extending an open-source BIM tool (FreeCAD/BIM, Blender+Bonsai): Python-centric and a large surface area, which works against the C++ requirement.

### D2. Model core = explicit element records + command stack
Elements: `Level`, `Grid`, `Column`, `Beam`, `Slab`, `Wall`, each with a type (profile/material) reference. All mutations go through `Command` objects that are undoable and grouped per agent step (`begin_step` / `commit_step` / `rollback_step`). Every element carries `{step_id, evidence[], confidence, status: Verified|Unverified}`. Units are mm. Persistence is a SQLite project file (`.mccbim`).
- *Why:* provenance and idempotency are what make continuous running and learn-and-do possible. Re-running a step with the same `step_id` updates the elements instead of duplicating them.
- *Alternative:* building straight into an IFC object graph. That is too verbose for edits and has a poor undo story.

### D3. Embedded MCP: in-process registry, named-pipe transport, stdio shim
`src/mcp/` implements JSON-RPC 2.0 + MCP methods (`initialize`, `tools/list`, `tools/call`) over a transport interface.
- **In-process transport:** used by the built-in agent, with zero network.
- **Named-pipe transport** (`\\.\pipe\mcc-bim-studio-mcp`): lets `mcc-mcp-stdio.exe` relay stdio so Claude Desktop/Code can attach.
- Tool calls are marshalled onto the model thread through a queue, the same idea as Revit's ExternalEvent but under our control.
- *Why:* the user asked for no web server. Named pipes are local-only and ACL-protected. The transport interface means a later cloud change can add HTTP without touching the tools.
- *Alternative:* MCP Streamable HTTP on localhost. Rejected for now, per the user.

### D4. Tool catalogue (all lengths in mm, model tools idempotent per `step_id`)
- **Drawing:** `list_sheets`, `render_sheet`, `crop_region`, `search_text`, `detect_grids`
- **Model:** `create_levels`, `create_grids`, `define_type`, `place_columns`, `create_beams`, `create_slabs`, `create_walls`, `set_properties`, `query_elements`, `delete_elements`, `snapshot_view`, `begin_step`, `commit_step`, `rollback_step`
- **Job:** `get_job_state`, `record_uncertainty`, `get_lessons`, `add_lesson`
- **Export:** `export_ifc`, `export_rvt`

Batch tools (for example `place_columns` taking N items) keep the number of VLM turns low, which matters because the model is slow on CPU.

### D5. Drawings via PDFium; grids via grid-detector subprocess
PDFium (`pdfium-binaries`) renders pages and extracts text spans with positions. Grid detection runs `scripts/grid_detect_json.py <pdf>` (a thin wrapper that imports `detect()` and prints JSON, so grid-detector itself needs no change) in a dedicated venv and parses its result. The detector scripts are fetched at a commit pinned in `vendor/grid-detector.lock`, not added as a submodule, because the full repo is 272 MB of mostly test sheets (labelled V/H lines, endpoints, figured bays, estimate flags).
- *Why:* grid-detector carries hard-won regression invariants (case-sensitive identity, figured-text-wins, deliberate refusal). Porting it would put those invariants at risk.
- *Cost:* a Python runtime dependency for this one tool. If the script lacks a JSON flag, a small upstream change adds one.

### D6. VLM client: OpenAI-compatible chat completions to local Ollama
Config file `config/studio.json`: `vlm.base_url` (default `http://localhost:11434/v1`), `vlm.model` (placeholder `qwen3.5:4b`, target `aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k`), timeouts and temperature.
At startup the app probes the model:
- (a) Does it accept image content?
- (b) Does it emit valid tool calls?

If tool calling fails, the agent switches to **structured-JSON mode**: the model returns a JSON action that the runtime validates against the tool schema. If image input fails, the agent refuses vision-dependent steps and surfaces this to the user.
- *Why:* the user is still pulling SEA-LION, so swapping the model must be a config change only.
- *Alternative:* a hosted SEA-LION API. It remains possible through the same `base_url`, but was not chosen now (local only).

### D7. Continuous job runner
1. **Ingest** (sheets, classification, grids).
2. **Plan:** the VLM produces a per-storey work list ordered levels → grids → columns → beams → slabs → walls. Each item has evidence (sheet id, bbox, quoted text).
3. **Work queue:** stored in the project SQLite (`pending/running/done/uncertain/skipped`).
4. **Executor loop:** runs until no `pending` items remain. A per-item failure or low confidence never stops the loop.
5. **Self-check:** after each category, the runner compares a `snapshot_view` against the drawing crop using the VLM, and discrepancies become uncertainties.
6. **Checkpoint:** after every committed step. On restart the runner resumes from the queue, and `running` items are rolled back and retried.
7. **Completion report:** counts per category, and uncertainties listed in chat.

### D8. Learn-and-do
- **Uncertainty ledger entry:** `{item, question, best_guess, evidence, status}`.
- **Low-confidence items:** when a defensible best guess exists, the element is placed with `status=Unverified`. Otherwise it is skipped.
- **Lesson:** a user reply in chat is parsed by the agent into `{scope: project|drawing_family|global, trigger (text pattern / element type / sheet type), rule, example}`. The user confirms it, and it is saved to `data/lessons.sqlite`.
- **Applying a lesson:** it is applied at once to every matching open uncertainty, as new undoable steps.
- **Retrieval:** at plan time, lessons matching the job's scope and triggers are injected into the prompt. It starts as keyword/scope matching; an embedding search (`bge-m3` via Ollama, already installed) is a later option.
- **Visual memory dictionary** (`data/memory/`): entries are stored in SQLite (`term, meaning, rule, scope, source, created_at, use_count, image_path, phash, caption, text_embedding`), with the PNG crops stored as files beside the database.
  - **Lookup by term:** text match on `term`/`caption`, plus `bge-m3` text embeddings through Ollama (already installed).
  - **Lookup by image:** a perceptual hash (dHash/pHash, computed in C++) shortlists candidates. The VLM then gets the new crop next to the top-k stored images to confirm a match.
  - *Why not a dedicated image-embedding model:* this keeps everything on the existing local stack. A CLIP-style embedder can be added later behind the same interface.
- **Self-summary after teaching:** when a chat turn is classified as teaching (a correction, an explanation or an answer to an uncertainty), the agent drafts a summary: rule, example crops, scope, affected elements. It posts the summary in chat and waits for confirmation or edits. Only a confirmed summary is written to memory (lesson + dictionary entries). The summary text itself is stored, and it is the first thing retrieved at plan time.
- **Memory in the loop:** relevant lessons, summaries and dictionary entries are retrieved at plan time and again before each element category. Their ids are written into element evidence, so the user can see why the agent built something the way it did.
- *Why:* the agent improves without retraining, and every lesson, summary and dictionary entry is inspectable and deletable.

### D9. Figured text wins
Any dimension the agent writes must cite figured text (a dimension string, a schedule, a type mark). Pixel-derived values are allowed only as `estimated=true`, and they always create an uncertainty. This mirrors grid-detector's invariant and keeps the model defensible.

### D10. IFC4 writer in-house; RVT via Revit import
A minimal IFC4 STEP (ISO 10303-21) writer covers the milestone scope:
- spatial structure: IfcProject / IfcSite / IfcBuilding / IfcBuildingStorey
- IfcGrid with IfcGridAxis
- IfcColumn / IfcBeam / IfcSlab / IfcWall with IfcExtrudedAreaSolid over rectangle and circle profiles
- IfcMaterial
- `Pset_MCC_Agent` (StepId, Confidence, Status, Evidence)

The RVT add-in (C#, net48, Revit 2023) listens on a named pipe and runs on an ExternalEvent. Its threading pattern is ported from v5 `revit_server/RevitAddin/App.cs`. On request it opens the IFC (`Application.OpenIFCDocument` / IFC import options) and runs `SaveAs .rvt`.
- *Why:* only Revit can write RVT, and IFC is an open deliverable that stays useful on its own.
- *Alternative:* IfcOpenShell C++. It is more complete but brings an OpenCASCADE dependency and a heavy build. It could be revisited if the scope grows (for example, curved geometry).

### D11. Single-Revit guard
Before conversion the app counts running `Revit.exe` processes. If more than one is running, or a version other than 2023 is running, it refuses with a clear message.

### D12. Screenshot-guided edits
After a build, the user can show the agent what to change instead of describing it:
- **Attaching.** A screenshot is attached in the chat box by pasting from the clipboard (Win32 `CF_DIB`/`CF_DIBV5`), dropping a PNG/JPG file, or pressing **Capture view** on the 3D view or the Drawings panel. The attachment shows as a thumbnail; the user can draw a rectangle or freehand ring on it to mark the area, then type what to change ("make these 900x900", "this beam is missing", "delete this wall").
- **Resolving what is meant.**
  - A *captured* 3D view is rendered together with an **element-id buffer** (each element drawn in a unique colour in an offscreen pass, plus the camera). The elements under the mark are therefore known exactly, without asking the model.
  - A *captured* drawing view carries its sheet id and the sheet-point region, so it is treated like a region the user pointed at.
  - An *external* screenshot (from Revit, a photo of a screen, another viewer) has no ids. The agent compares it with `snapshot_view` renders of the model and with `query_elements`, proposes the elements it thinks are meant, and **highlights them in the 3D view for the user to confirm** before going further.
- **Proposing the edit.** The agent drafts the change as a list of edits (element, field, before → after; new elements; deletions) and shows it as a card with **Apply** / **Cancel**. Nothing changes until Apply.
- **Applying.** Apply runs the edits through the normal model tools in one step (`edit-<n>`), so a single undo reverts them. Edited elements get `Verified` status and evidence `{sheet_id: "user-screenshot", quote: <the user's words>}`; the screenshot is kept with the project (`attachments` table) so the evidence can be opened later.
- **Learning from it.** When an edit corrects something the agent got systematically wrong (e.g. every C1 placed at the wrong size), the agent offers to save it as a lesson through the learn-and-do flow (D8), so the next build does not repeat it.
- *Why the id buffer:* resolving "these columns" from pixels with a VLM is unreliable (the 4B model misreads coordinates); a picking buffer is exact and cheap. The VLM is used only where there are no ids.
- *Alternative:* asking the user to click elements in the 3D view. Still supported (selection is included with the message), but a screenshot is how users already report problems, and it also works for screenshots taken outside the app.

### D13. View cube
A Revit-style view cube sits in the 3D viewport's top-right corner, so checking the generated model from every side is one click, as users expect from Revit.
- **Drawing.** The cube is drawn as an ImGui overlay, rotated with the camera's view matrix and labelled Top/Bottom/Front/Back/Left/Right. A compass ring (N/E/S/W, with north along +Y of the model) sits under it. The face, edge or corner under the mouse is highlighted.
- **Interaction.** Clicking a face, edge or corner (26 views) turns the camera to that direction (yaw/pitch eased over about 0.35 s) and centres and frames the model; any mouse orbit, pan or zoom takes over at once. Dragging the cube orbits. A Home button returns to the default 3D view and fit. Top is the plan view.
- **Agent.** The same named views (`front`, `top`, `front-right`, `top-front-left`, ...) are accepted by `snapshot_view`, so the agent's self-check and the user's check look at the model the same way.
- *Alternative:* only the orbit mouse controls. Rejected: they are hard to use for straight elevations, and users coming from Revit expect the cube.

### D14. Incomplete drawings: build on guesses, ask, assume
Drawings are often incomplete, so a missing fact must not stop the job. The runner builds what is sure first. Where a dependency is missing (a level elevation, a bay not figured), it builds on a stated best guess marked `Unverified` (orange) and asks one question naming the guess. A confirmed answer corrects the guess in place (update, not re-create) and sets it `Verified`. If the user cannot answer, the guess is kept as `Assumed` (purple), so the model is complete and honest about what nobody could confirm. *Why:* blocking on every gap leaves an empty model (live MRS run: nothing beyond the grid was built because L2 had no elevation).

## Risks / Trade-offs

- **[27B SEA-LION on a 4 GB GPU mostly runs on CPU, so turns are slow, and Revit + the model together strain 32 GB RAM]**
  - Batch tools, a compact prompt with crops instead of full sheets, and a checkpointed runner (slow is acceptable, losing work is not).
  - Revit is only needed for the final RVT conversion.
- **[Placeholder model (qwen3.5:4b) is much weaker than SEA-LION]** → Treat milestone results as plumbing validation. The capability probe and an eval set (a few CR301 sheets with known answers) quantify quality per model.
- **[VLM tool-calling via Ollama may be unreliable for some models]** → Fall back to structured-JSON mode, with schema validation and one retry with the error message before an item is marked uncertain.
- **[In-house IFC writer fidelity: Revit may import elements as generic models or misread profiles]** → Golden-file tests, `ifcopenshell.validate` at test time, and a Revit round-trip check in the e2e test that verifies category mapping (IfcColumn → Structural Columns, and so on).
- **[grid-detector refuses some sheets]** → A refusal becomes an uncertainty asking the user for the grid (or a lesson), never a guessed grid.
- **[Python dependency for one tool]** → Isolated venv, a commit-pinned fetch, and clear error reporting if it is missing.
- **[Named-pipe security]** → The pipe ACL is restricted to the current user. There is no network listener.
- **[Learned lessons can be wrong and spread errors]** → Lessons require user confirmation, carry a scope, and can be listed, disabled and deleted in the UI. Each application of a lesson is an undoable step.

## Migration Plan

1. The user installs the toolchain: VS 2022 Build Tools ("Desktop development with C++" + ".NET Framework 4.8 targeting pack"), CMake, vcpkg.
2. Disable the stale `%APPDATA%\Autodesk\Revit\Addins\2023\RevitService.addin` by renaming it to `.disabled`, after the user confirms.
3. Build and run MCC BIM Studio locally. v5 stays untouched in its own repository for reference and is not run alongside.
4. Rollback: the new app is independent. Removing it plus the `MccRvtConverter.addin` manifest restores the previous state.
5. Later change: cloud hosting (adds an HTTP transport behind D3's interface), only after local success.

## Open Questions

- Does `aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k` accept image input in Ollama? The capability probe will answer this. If it doesn't, which SEA-LION vision variant should we use?
- Which Revit template and family mapping should be used for IFC import (structural template, concrete column/beam families)?
- Which CR301 sheets form the evaluation set, and what are their ground-truth counts?
- What is the confidence threshold for "build now" versus "ask the user"? It starts at 0.7 and gets tuned on the eval set.
