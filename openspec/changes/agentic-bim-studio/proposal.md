## Why

The previous system (mcc-amplify-v5) is a fixed YOLO → fusion → monolithic Revit `/build-model` pipeline with a passive chat bot. It cannot reason about a drawing, cannot recover when one element is wrong, and cannot learn from corrections. REA (morluto/rea) was considered as the build engine, but it is a reverse-engineering toolkit and cannot author models. We need our own Windows modelling software with an MCP interface built in, so that a SEA-LION vision-language agent can read construction drawings, answer questions about them, and build the 3D structural model itself, continuously and correctably.

## What Changes

- **New C++20 Windows desktop application, "MCC BIM Studio"**: a 3D structural model core (levels, grids, columns, beams, slabs, structural walls), an undo/redo command stack, a 3D viewport, a drawing viewer, a chat panel, job progress and an uncertainty list.
- **Embedded MCP tool registry inside the app**: the built-in agent calls it in-process, and external MCP clients reach it through a stdio shim relayed over a local named pipe. It is local only: no website, no WebSocket, no web server.
- **Drawing ingestion**: PDF rendering, crops and text-layer extraction via PDFium. Grid detection reuses `josephteh97/grid-detector` as a Python subprocess.
- **SEA-LION VLM agent runtime**: an OpenAI-compatible client to local Ollama, with a configurable model (placeholder `qwen3.5:4b` until `aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k` is available), a capability probe and a tool-calling loop.
- **Continuous job runner**: plan → work queue → execute until empty. It records uncertainty instead of halting, verifies itself with view snapshots, and checkpoints so it can resume.
- **Learn-and-do**: an uncertainty ledger, a lessons store and a **visual memory dictionary** that stores drawing-crop images with their meaning. After each teaching exchange, the agent **summarises what it learned** and saves the summary to memory once the user confirms. It consults that memory while building, so later builds improve.
- **Screenshot-guided edits** after the model is built: the user attaches a screenshot in chat (pasted, dropped, or captured from the 3D view) and marks what to change. The agent works out which elements are meant, shows the proposed change for the user to apply or cancel, and applies it as an undoable step. A correction that reflects a systematic mistake can be saved as a lesson.
- **IFC4 export** written natively by the app. **RVT** is produced by an optional, thin C# Revit 2023 add-in that imports the IFC and saves it as `.rvt`.
- **BREAKING**: mcc-amplify-v5 is retired. Its Python backend, React web UI, YOLO detectors and TCP Revit bridge are not carried forward. The stale `RevitService.addin` manifest in the Revit 2023 add-ins folder is disabled.

## Capabilities

### New Capabilities
- `bim-model-core`: In-memory structural model, element types and profiles, command stack with undo/redo, step tagging (step id, evidence, confidence, verification status), persistence.
- `embedded-mcp-server`: In-process MCP tool registry (initialize, tools/list, tools/call), the tool catalogue, the named-pipe transport and the stdio shim for external clients.
- `drawing-ingestion`: Loading PDF sheets, rendering, cropping, text-layer search, sheet classification and grid detection via grid-detector.
- `vlm-agent`: SEA-LION/Ollama client configuration, capability probe, tool-calling loop and cited Q&A about drawings and the model.
- `continuous-job-runner`: Planning a per-storey work list, a persistent work queue, run-until-done execution, self-verification, checkpoint and resume, and a completion report.
- `learn-and-do`: Uncertainty ledger, turning chat corrections into lessons, the visual memory dictionary (image + meaning entries looked up by term or by similarity), self-summaries after teaching, and consulting memory while building.
- `ifc-export`: Native IFC4 STEP writer for the structural scope, including agent provenance property sets.
- `rvt-conversion`: Optional Revit 2023 add-in that converts the exported IFC to RVT on request, with a single-Revit-instance guard.
- `studio-ui`: Desktop UI panels: 3D viewport, drawing viewer with overlays, chat, job progress and the uncertainty list.
- `screenshot-guided-edits`: Screenshot attachments in chat (paste, drag-and-drop, capture of the 3D view or a drawing), marking the area to change, resolving the marked elements, an edit proposal the user applies or cancels, and applying it as an undoable step.

### Modified Capabilities
<!-- None: this is a new repository with no existing specs. -->

## Impact

- **New repository layout**: `CMakeLists.txt`, `vcpkg.json`, `src/{app,model,mcp,agent,drawing,export,ui}/`, `tools/mcp-stdio-shim/`, `addin/MccRvtConverter/` (C#), `vendor/grid-detector` (pinned fetch), `data/`, `tests/`.
- **Dependencies**: MSVC (VS 2022 Build Tools), CMake, vcpkg (Dear ImGui, GLFW, glad, nlohmann-json, cpp-httplib, SQLiteCpp, spdlog, GoogleTest), PDFium prebuilt binaries, Python (grid-detector only), Ollama with a SEA-LION model, Revit 2023 + .NET Framework 4.8 targeting pack (RVT conversion only).
- **Systems**: runs entirely on the local Windows PC. Cloud hosting is deferred to a later change that happens only after the local build succeeds.
- **Hardware**: the 27B SEA-LION model exceeds the 4 GB T500 GPU and will run largely on CPU (32 GB RAM), so agent turns are slow.
