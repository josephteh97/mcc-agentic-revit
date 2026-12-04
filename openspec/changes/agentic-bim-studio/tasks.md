## 0. Toolchain prerequisites (user-installed)

- [x] 0.1 Install Visual Studio 2022 Build Tools with "Desktop development with C++" and the ".NET Framework 4.8 targeting pack"
- [x] 0.2 Install CMake (≥ 3.27) and vcpkg; set `VCPKG_ROOT` (installed at `%USERPROFILE%\vcpkg`, tag 2026.10.16)
- [x] 0.3 Confirm `cl`, `cmake`, `vcpkg`, `dotnet`, `python` and `ollama` resolve from a Developer PowerShell
- [ ] 0.4 With user confirmation, rename the stale `%APPDATA%\Autodesk\Revit\Addins\2023\RevitService.addin` to `.disabled`

## 1. Repository scaffold

- [x] 1.1 Create `CMakeLists.txt`, `CMakePresets.json` (x64-debug/release, MSVC) and a `vcpkg.json` manifest (imgui[docking,glfw-binding,opengl3-binding], glfw3, glad, nlohmann-json, cpp-httplib, sqlitecpp, spdlog, gtest)
- [x] 1.2 Add a PDFium prebuilt binaries fetch step (`cmake/FetchPdfium.cmake`) and link it
- [x] 1.3 Create the `src/{app,model,mcp,agent,drawing,export,ui}`, `tools/mcp-stdio-shim`, `addin/MccRvtConverter`, `tests`, `config`, `data` folders and `.gitignore`
- [x] 1.4 Fetch `josephteh97/grid-detector` scripts at the commit pinned in `vendor/grid-detector.lock` (`scripts/fetch-grid-detector.ps1`; the full repo is 272 MB, so it is not a submodule) plus a venv bootstrap script (`scripts/setup-grid-venv.ps1`)
- [x] 1.5 Add `config/studio.json` with VLM defaults (`http://localhost:11434/v1`, `qwen3.5:4b`), confidence threshold 0.7 and paths
- [x] 1.6 Verify an empty app and the test target build with `cmake --build --preset x64-debug`

## 2. Model core

- [x] 2.1 Implement element and type records (Level, Grid, Column, Beam, Slab, Wall; rectangle/circle/thickness profiles; material) in mm
- [x] 2.2 Implement provenance fields (step_id, evidence, confidence, status)
- [x] 2.3 Implement the command stack with step grouping (begin/commit/rollback) and undo/redo
- [x] 2.4 Implement step idempotency (re-running a step_id updates instead of duplicating)
- [x] 2.5 Implement SQLite `.mccbim` save/load for model, job queue, ledger and checkpoints
- [x] 2.6 GoogleTest: creation and validation, rollback, undo, idempotency, save/load round-trip

## 3. UI shell and viewport

- [x] 3.1 GLFW + OpenGL 3.3 + ImGui docking main window with the default panel layout
- [x] 3.2 3D viewport: extrusion mesh generation, orbit/pan/zoom camera, level filter, picking, Unverified styling
- [x] 3.3 Properties panel with provenance and a link to evidence
- [x] 3.4 Offscreen render for `snapshot_view` (PNG of plan or 3D view per level)
- [x] 3.5 View cube in the 3D viewport (faces, edges, corners clickable; drag to orbit; Home; compass ring; animated turn) and the same named views in `snapshot_view`

## 4. Embedded MCP

- [x] 4.1 JSON-RPC 2.0 + MCP core (`initialize`, `tools/list`, `tools/call`) with JSON Schema argument validation
- [x] 4.2 Transport interface; in-process transport; model-thread dispatch queue
- [x] 4.3 Named-pipe server `\\.\pipe\mcc-bim-studio-mcp` with a current-user-only ACL
- [x] 4.4 `mcc-mcp-stdio.exe` shim relaying stdio ↔ pipe, with a clear error when the app is not running
- [x] 4.5 Register model tools (create_levels … rollback_step), with batch semantics and per-item errors
- [x] 4.6 GoogleTest: protocol conformance, schema errors, concurrency serialisation; verify no listening sockets
- [x] 4.7 Manual check: attach an MCP client to the shim and call `tools/list` and `place_columns` (verified with a scripted stdio MCP client against the live app, incl. snapshot_view; registering the shim in Claude Code is a user config step)

## 5. Drawing ingestion

- [x] 5.1 PDFium sheet loader, page render and `crop_region` with a pixel↔sheet transform
- [x] 5.2 Text-span extraction and `search_text` (substring + regex); flag raster sheets
- [x] 5.3 Drawing viewer panel with pan/zoom and grid/evidence overlays
- [x] 5.4 `detect_grids`: run grid-detector in the venv, parse its JSON (add a `--json` flag upstream if absent), map refusals to refusal results
- [x] 5.5 Test: the MRS-326 RRC6-00 reference returns 7 V × 4 H; a missing Python returns a named-dependency error

## 6. IFC4 export

- [x] 6.1 STEP writer core (entity ids, header, string escaping, units in mm)
- [x] 6.2 Spatial structure, storeys, IfcGrid/IfcGridAxis
- [x] 6.3 IfcColumn/IfcBeam/IfcSlab/IfcWall with IfcExtrudedAreaSolid (rectangle and circle profiles) and materials
- [x] 6.4 `Pset_MCC_Agent` property sets
- [x] 6.5 Golden-file tests plus a test-time `ifcopenshell.validate` check and placement fidelity (≤ 0.5 mm)

## 7. VLM client

- [x] 7.1 OpenAI-compatible chat client (cpp-httplib) with image content parts, tools, timeouts and streaming off
- [x] 7.2 Capability probe (image input, tool calling) with the result shown in the UI; offline handling
- [x] 7.3 Structured-JSON fallback mode with schema validation and a single retry
- [x] 7.4 Prompt library (system prompt with the figured-text rule, tool usage guidance, lesson injection slot)

## 8. Agent loop and job runner

- [x] 8.1 Tool-calling loop over the in-process MCP registry with a step limit and error feedback
- [x] 8.2 Ingest stage: sheet classification and storey/drawing number capture
- [x] 8.3 Planner: per-storey work list with evidence, persisted to the queue
- [x] 8.4 Executor: run-until-empty, per-item failure isolation, confidence threshold → Verified / Unverified / skipped
- [x] 8.5 Per-category self-check (snapshot_view vs drawing crop) → uncertainties
- [x] 8.6 Checkpoint/resume: roll back `running` steps on startup and continue
- [x] 8.7 Completion report in chat; pause/resume controls
- [x] 8.8 Cited Q&A mode for free-form questions
- [x] 8.9 Tests with a mock VLM: one failing item doesn't stop the job; resume produces no duplicates

## 9. Learn-and-do

- [x] 9.1 Uncertainty ledger storage and tools (`record_uncertainty`, status transitions)
- [x] 9.2 Lesson proposal from chat corrections, with user confirmation; stored in `data/memory/memory.sqlite`
- [x] 9.3 Apply a confirmed lesson to matching open items as undoable steps; resolve their ledger entries
- [x] 9.4 Lesson retrieval at plan time (scope + trigger matching); lessons panel to list/disable/delete
- [x] 9.5 Uncertainty panel with answer/dismiss routed through chat
- [x] 9.6 Visual memory dictionary: SQLite schema + PNG store in `data/memory/`, perceptual hash, bge-m3 caption embeddings
- [x] 9.7 MCP tools `memory_add`, `memory_lookup_term` and `memory_lookup_image` (perceptual-hash shortlist + VLM side-by-side confirm)
- [x] 9.8 Teaching detection + self-summary draft (rule, example crops, scope, affected elements); confirm/edit loop in chat; save only on confirmation
- [x] 9.9 Consult memory at plan time and before each category; write the memory entry ids used into element evidence
- [x] 9.10 Memory panel in the UI: browse, search, edit and delete dictionary entries and summaries
- [x] 9.11 Tests: a lesson fixes N items; a disabled lesson is not retrieved; a new job reuses a lesson; a taught symbol is recalled by image on a new sheet; nothing is saved before confirmation

## 10. RVT conversion add-in

- [x] 10.1 C# net48 `MccRvtConverter` add-in project referencing Revit 2023 `RevitAPI.dll`/`RevitAPIUI.dll` (no copy-local) plus an `.addin` manifest
- [x] 10.2 Named-pipe listener + ExternalEvent handler (port the threading pattern from v5 `revit_server/RevitAddin/App.cs`)
- [x] 10.3 IFC open with Revit's configured IFC import template (`DefaultIFCProjectTemplate`; the API cannot set it per call), SaveAs `.rvt`, and a category count report
- [x] 10.4 `export_rvt` tool in the app, with the single-Revit-2023-instance guard and a generic-model mismatch flag
- [x] 10.5 Build/deploy script `addin/build_and_deploy.ps1`

## 12. Screenshot-guided edits

- [x] 12.1 Chat attachments: clipboard paste (CF_DIB/CF_DIBV5), PNG/JPG drag-and-drop, thumbnails, sent as image content with the message
- [x] 12.2 Capture view on the 3D view (image + camera + offscreen element-id buffer) and on the Drawings panel (image + sheet id + region)
- [x] 12.3 Mark tools on an attachment (rectangle, freehand ring); marks sent with the image; ids under the mark resolved from the id buffer
- [x] 12.4 External screenshots: agent proposes the elements meant (renders + queries), highlights them in 3D, user confirms
- [x] 12.5 Edit proposal card (element, field, before -> after; add; delete) with Apply / Cancel; nothing changes before Apply
- [x] 12.6 Apply as one undoable step `edit-<n>`; Verified + evidence to the screenshot; `attachments` table in the project file; Properties can open it
- [x] 12.7 Offer a lesson when an edit corrects a systematic mistake (learn-and-do confirm flow)
- [x] 12.8 Tests: id-buffer resolution, proposal-before-change, one-step undo, evidence and attachment stored, external-screenshot confirm path (mock VLM)

## 13. Incomplete drawings: build on guesses, ask, assume

- [x] 13.1 `Assumed` status: model, serialisation, MCP enums (threshold rule keeps Assumed), own colour in the viewport, IFC `Pset_MCC_Agent`, Properties, model summary counts
- [x] 13.2 Missing levels: the runner creates them at an assumed storey height (`agent.assumed_storey_height_mm`, default 4000) as Unverified with a question, and the build continues
- [x] 13.3 A confirmed answer updates existing levels/elements (set_properties) instead of failing on "already exists"; they become Verified
- [x] 13.4 "Can't answer" (Uncertainties panel button, "I don't know" answers): ledger `unanswerable`, linked elements Assumed; report lists Assumed elements
- [ ] 13.5 Tests and a live MRS run; then the head-to-head of qwen3.5:4b and Gemma-SEA-LION 4B VL on the same sheet with a 32k context

## 11. End-to-end validation

- [ ] 11.1 Choose an evaluation set of CR301 storey sheets with ground-truth counts (with the user)
- [ ] 11.2 E2E run with the placeholder model: levels, grids and columns built through MCP, report and uncertainties shown
- [ ] 11.3 Kill and restart the app mid-job; confirm resume without duplicates
- [ ] 11.4 Answer an uncertainty in chat; confirm the lesson is applied and reused on the next storey
- [ ] 11.5 Export IFC, convert to RVT in Revit 2023, verify category counts
- [ ] 11.6 Switch `vlm.model` to SEA-LION once it is pulled; rerun the probe and the eval set and record the results
