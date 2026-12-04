# MCC BIM Studio — progress note

Snapshot: 2026-12-04, after task group 9 (commit `bd5e045`). Read this before continuing.
The plan of record is the OpenSpec change `openspec/changes/agentic-bim-studio/`
(proposal, design D1–D12, specs, `tasks.md`). Progress: **71 / 84 tasks**.

## What this is

A C++20 Windows desktop app (MSVC + CMake + vcpkg, Dear ImGui + GLFW + OpenGL 3.3) in which a
SEA-LION vision-language agent reads structural drawings (PDF), answers questions about them, and
builds a structural 3D model (levels, grids, columns, beams, slabs, walls) **through an MCP tool
registry built into the app**. Output: native IFC4; RVT via an optional Revit 2023 add-in (group 10).
It replaces mcc-amplify-v5. Everything runs locally: no web server, no WebSocket, no network listener
(cloud hosting is a later, separate change).

## Status by task group

| Group | What | State |
|---|---|---|
| 0 | Toolchain (VS 2022 Build Tools, CMake, vcpkg at `%USERPROFILE%\vcpkg`) | done, except 0.4 (disable stale `RevitService.addin`: **needs the user's OK**) |
| 1–2 | Scaffold, model core (elements, types, provenance, step command stack, undo, idempotent keys, `.mccbim` SQLite) | done |
| 3 | UI shell, 3D viewport, properties, PNG snapshots | done |
| 4 | Embedded MCP (JSON-RPC, schema validation, dispatcher to UI thread, named pipe `\\.\pipe\mcc-bim-studio-mcp` current-user ACL, `mcc-mcp-stdio.exe` shim, model tools) | done |
| 5 | Drawings (PDFium sheets/text/crops, viewer, `detect_grids` via pinned grid-detector) | done |
| 6 | IFC4 export (validated with IfcOpenShell, golden file) | done |
| 7 | VLM client, capability probe, JSON fallback, prompts | done |
| 8 | Agent loop, ingest, planner, continuous job runner, chat Q&A, progress/uncertainty panels | done |
| 9 | Learn-and-do: memory store, teaching summaries (confirm before save), visual dictionary, Memory panel | done |
| **10** | **RVT conversion add-in (next)** | not started |
| 12 | Screenshot-guided edits (spec'd in design D12 + `specs/screenshot-guided-edits`) | not started |
| 11 | End-to-end validation (CR301 eval set, SEA-LION run, IFC→RVT check) | not started |

Tests: **88 GoogleTest tests passing** (`build/x64-debug/Debug/mcc_tests.exe`).

## Build, test, run

```powershell
$env:VCPKG_ROOT = "$env:USERPROFILE\vcpkg"; $env:Path = "C:\Program Files\CMake\bin;$env:Path"
cmake --preset x64-debug            # first configure builds vcpkg deps (slow: GitHub is ~32 KB/s here)
cmake --build --preset x64-debug -- /m
.\build\x64-debug\Debug\mcc_tests.exe --gtest_brief=1
.\build\x64-debug\Debug\MccBimStudio.exe            # the app
```

One-time Python helpers (venvs under `vendor/`, git-ignored):
`scripts/setup-grid-venv.ps1` (grid-detector), `scripts/setup-tools-venv.ps1` (IfcOpenShell + pytest, test only),
`scripts/fetch-test-sheets.ps1` (MRS/TGCH reference PDFs into `data/test-plan/`, git-ignored — never commit drawings).

Useful app options (`src/app/main.cpp`):
`--demo`, `--drawing file.pdf`, `--detect-grids`, `--save-as p.mccbim`, `--build`, `--resume`, `--ask "..."`,
`--probe [--model X]`, `--model X`, `--no-agent`, `--memory-dir DIR`, `--pipe NAME`,
`--snapshot out.png [--plan --level L2 --size WxH]`, `--ui-capture out.png` (saves the window once idle, then exits),
`--confirm-teaching` (**test only**: confirms a teaching proposal without the user).

## Layout

`src/model` document, geometry, project file · `src/mcp` server, dispatcher, pipe, model/drawing tools ·
`src/drawing` PDFium, images/hash, grid bridge · `src/export` STEP/IFC4 · `src/agent` VLM client, probe,
tool caller, prompts, agent loop, ingest, planner, job store/runner/tools, memory store/tools, teaching ·
`src/ui` app, renderer, camera, drawing viewer, agent panels, memory panel · `src/core` config, process, utf8 ·
`tools/mcp-stdio-shim` · `tests/` · `scripts/` · `config/studio.json` · `addin/MccRvtConverter/` (empty, group 10).

## Key decisions (see design.md for the full list)

- Dimensions come from **figured text**, never scaled pixels; estimates are flagged Unverified and asked about.
- Grid labels are case-sensitive; a grid-detector refusal is an answer, never replaced by a guessed grid.
- The **runner owns steps** (each work item = one step, clean-slate rerun → no duplicates on resume);
  the build agent is not offered `begin/commit/rollback_step`, `export_ifc`, `add_drawings`, `memory_add`;
  during a work item it may edit/delete **only elements of that item** (`edit_scope` guard).
- Below the confidence threshold (0.7) elements are stored Unverified regardless of what the model says.
- Facts the user states (level elevations) and grids from grid-detector are applied **deterministically**,
  not left to the model.
- Nothing is learned until the user **confirms** the agent's teaching summary.
- Memory is shared across projects in `data/memory/` (git-ignored); lessons are scoped project / drawing_family / global.

## Live findings with the placeholder model `qwen3.5:4b`

Works: capability probe (text, vision, native tools), sheet classification, grid (MRS: 7 V × 4 H at
34,500 × 11,450 mm, all Verified), cited Q&A on the grid (all numbers correct after `detect_grids` was
changed to state positions/bays/spans outright), the full learn-and-do loop (answer → summary → confirm →
levels created → question resolved → items requeued → resume → no open questions).

Does **not** work yet: building columns/walls/beams/slabs from the MRS sheet — the 4B model searches and
gives up. That is model capability, to be measured with SEA-LION (task 11.6) on a CR301 eval set (11.1).
It also tends to call `set_properties` on things it did not build (now blocked) and to misread raw JSON
(tool outputs now carry plain summaries).

SEA-LION (`aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k`, 23 GB, Ollama reports vision/tools/thinking) is
pulled but **not yet run**: with ~15.5 GB RAM free it will page heavily. Run it when the PC can be busy:
`MccBimStudio.exe --probe --model aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k`.

## Environment gotchas (also in Claude memory)

- GitHub downloads ~32 KB/s and big clones fail → resumable `curl -C -`, pinned single-file fetches.
- Ollama: use `127.0.0.1` (the client maps `localhost`; Ollama listens on IPv4 only); thinking models need
  `reasoning_effort: "none"` on `/v1` (`think:false` is ignored).
- Write C++ with backslash escapes via the editor tools, not bash heredocs (backslashes got collapsed).
- Don't round-trip UTF-8 files through PowerShell 5.1 `Get-Content`/`Set-Content` (mojibake).
- Build with PowerShell (Git Bash mangles MSBuild `/m`); redirect test output to a file and wait with a timeout.
- nlohmann/json: never iterate `.items()` of a temporary (`x.value(...).items()` dangles).
- `*.ifc` is `-text` in `.gitattributes` (golden file compared byte-for-byte).

## Next: group 10 — RVT conversion add-in (plan)

1. `addin/MccRvtConverter/` — C# SDK-style project targeting **net48**, referencing
   `C:\Program Files\Autodesk\Revit 2023\RevitAPI.dll` / `RevitAPIUI.dll` with `Private=false`;
   `MccRvtConverter.addin` manifest (Application, new GUID, VendorId MCCS).
2. `IExternalApplication` starts a **named-pipe** listener thread (`\\.\pipe\mcc-rvt-converter`, current-user
   ACL); requests are newline JSON `{"op":"convert","ifc":...,"rvt":...,"template":...}` / `{"op":"health"}`.
   Work is marshalled to Revit's UI thread with an `ExternalEvent` + queue — the pattern from v5
   `revit_server/RevitAddin/App.cs` (read it from GitHub for reference; do not copy its TCP server).
3. Conversion: open the IFC (`Application.OpenIFCDocument` with `IFCImportOptions`, or link via
   `Autodesk.Revit.DB.IFC` import into a document from the structural template), `SaveAs` `.rvt`
   (overwrite), then count elements per category (Structural Columns, Structural Framing, Floors, Walls, Grids,
   Generic Models) and return them.
4. App side: `export_rvt` MCP tool + File menu — exports IFC first, checks **exactly one `Revit.exe` and it is
   2023** (D11; the user's desk note: never two Revit versions at once), sends the request, flags any
   element type that landed in Generic Models (and records an uncertainty).
5. `addin/build_and_deploy.ps1`: `dotnet build -c Release`, copy DLL + manifest to
   `%APPDATA%\Autodesk\Revit\Addins\2023\`. **Ask the user before deploying**, and before disabling the stale
   `RevitService.addin` (task 0.4) — both change their Revit set-up.
6. Tests: C++ side with a fake pipe server (request format, single-instance guard, mismatch flag); the real
   Revit round trip is manual/live (needs Revit 2023 running, licence) — task 11.5.
