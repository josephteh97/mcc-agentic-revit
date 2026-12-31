# MCC BIM Studio — progress note

Snapshot: 2026-12-04, after task group 12 and the view cube (3.5). Read this before continuing.
The plan of record is the OpenSpec change `openspec/changes/agentic-bim-studio/`
(proposal, design D1–D13, specs, `tasks.md`). Progress: **74 / 81 tasks** (`openspec list`).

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
| 10 | RVT conversion: C# Revit 2023 add-in (pipe + ExternalEvent, IFC open, SaveAs, category counts), `export_rvt` tool + File menu + `--export-rvt`, single-Revit-2023 guard, Generic-Model flag → uncertainty, `addin/build_and_deploy.ps1` | done; installed, live round trip passed |
| 12 | Screenshot-guided edits (design D12, `specs/screenshot-guided-edits`) | done (external-screenshot path not yet run against a real model) |
| 3.5 | View cube in the 3D viewport (design D13, added 2026-12-04 at the user's request) + named views in `snapshot_view` | done |
| 13 | Incomplete drawings: build on guesses, ask once, **Assumed** status (design D14) | done; head-to-head run 2026-12-04 |
| 11 | End-to-end validation (CR301 eval set, SEA-LION run, IFC→RVT check) | not started |
| gltf | glTF/`.glb` export + render fallback when Revit is absent (OpenSpec `add-gltf-fallback`) | code written on Linux, **needs a Windows build + test run** |

Tests: **139 GoogleTest tests passing** (`build/x64-debug/Debug/mcc_tests.exe`), plus `tests/gltf_export_test.cpp`
(7 new, not yet run on Windows). The cross-language RVT pipe test needs `addin/FakeRevitHost` built
(`addin/build_and_deploy.ps1` builds it) and is skipped otherwise.

**glTF render fallback (`add-gltf-fallback`, 2026-12-14).** `src/export/gltf_export.{hpp,cpp}` writes the model
to a binary `.glb` (meshes from `model::build_scene`, coloured by Category/Status like the viewport, Y-up via a
root-node rotation, deterministic). `export_rvt` no longer fails when Revit 2023 is unreachable: it writes the IFC
and a sibling `.glb` and returns `fallback:true` instead of throwing; the Revit-connected path is unchanged. No new
vcpkg dependency (reuses `nlohmann-json` + `glm`). CMake auto-globs the new source/test. **Written on the Linux dev
box, which cannot compile this Windows app — build and run `mcc_tests` on Windows to verify.**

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
`--snapshot out.png [--plan | --view front] [--level L2 --size WxH]`, `--start-view top-front-left` (turns the 3D view once started), `--ui-capture out.png` (saves the window once idle, then exits),
`--confirm-teaching` (**test only**: confirms a teaching proposal without the user),
`--export-rvt out.rvt` (IFC + RVT through Revit 2023 once started),
`--attach-image PATH|capture --attach-mark x0,y0,x1,y1 --attach-message "..." --apply-edit` (**test only**: a screenshot
edit without the user; mark in image pixels, or fractions when all values are <= 1).

## Layout

`src/model` document, geometry, project file · `src/mcp` server, dispatcher, pipe, model/drawing tools ·
`src/drawing` PDFium, images/hash, grid bridge · `src/export` STEP/IFC4, RVT client (Revit guard, pipe, category check) ·
`src/mcp/rvt_tools` `export_rvt` · `src/agent` VLM client, probe,
tool caller, prompts, agent loop, ingest, planner, job store/runner/tools, memory store/tools, teaching ·
`src/ui` app, renderer, camera, drawing viewer, agent panels, memory panel, screenshot panel, clipboard ·
`src/agent/screenshot_edit` attachments, marks, edit proposals, apply, lessons · `src/core` config, process, utf8 ·
`tools/mcp-stdio-shim` · `tests/` · `scripts/` · `config/studio.json` · `addin/MccRvtConverter/` (C# net48 Revit add-in) ·
`addin/FakeRevitHost/` (serves the same pipe protocol without Revit, for tests) · `addin/build_and_deploy.ps1`.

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

## Agent model: Gemma-SEA-LION 4B VL (since 2026-12-04)

`config/studio.json` `vlm.model` = `aisingapore/Gemma-SEA-LION-v4-4B-VL:q8_0` (the user's choice for model building;
gemma3 3.9B, 5 GB, vision + native tools; probe: text, vision and tool calling all pass, ~70 % CPU / 30 % GPU).
Ollama's `/v1` endpoint loads models with a **4096-token context** and ignores per-request `num_ctx`, which made the
first build fail ("the prompt is longer than the context length"). `vlm.num_ctx` (32768) now makes the app create a local
copy `mcc/<model>-ctx32k` (`/api/create`, same weights, no download, no extra disk) and send requests to it; the UI
still shows the configured model. `target_model` (Qwen-SEA-LION 27B) is unchanged.

## View cube (task 3.5, done)

`src/ui/view_cube.cpp`: an overlay in the 3D view's top-right. Click a face, edge or corner (26 views, hover shows the
name) to turn the camera (eased 0.35 s, the model re-centred); drag the cube to orbit; Home returns to the default view;
compass ring with N (= Back, +Y). Names and angles live in `src/core/named_view.*`, shared with `snapshot_view`'s new
`view` argument (and `--snapshot --view`). Checked: front snapshot and a `--start-view top-front-left` UI capture
(TOP/LEFT/FRONT faces, W/S on the ring). Clicking was not driven by a test (no input automation); try it by hand.

## Incomplete drawings (group 13, design D14)

- Statuses: Verified · Unverified (orange: a guess waiting for the user) · **Assumed** (purple: a guess the user could
  not confirm). The confidence threshold only demotes Verified to Unverified.
- Levels item: when the model can't create the levels, the runner creates them from `agent.assumed_storey_height_mm`
  (4000; spaced from known levels with the same prefix), Unverified 0.3, evidence `assumed`, asks **one** question that
  names the guesses, and the build continues. An answer ("L2 is at 4500 mm") corrects existing levels in place
  (`create_stated_levels`) and they become Verified.
- "Can't answer" (button, or a reply such as "I don't know" / "not available" with no digits) marks the question's
  elements Assumed (step `assume-<id>`) and resolves it as `unanswerable`.

## Head-to-head, 2026-12-04 (MRS sheet, 32k context, fresh memory, build → answer L2 4500 / L3 9000 → resume)

| | Gemma-SEA-LION 4B VL q8_0 | qwen3.5:4b |
|---|---|---|
| Time | 31 + 24 min | 60 min (stopped at the limit) + 22 min |
| Levels | created L2 **550**, RF **750** itself, *Verified, no evidence* (wrong); answer corrected L2, added L3 | failed (12 rounds) → runner assumed L2 4000 / L3 8000 + one question; answer corrected both |
| Grid | 7 V × 4 H | 7 V × 4 H |
| Columns / beams / slabs | 0: tries the build tools but with bad arguments (`place_columns` written as text, `define_type` without `types`); defined 11 slab types then stopped | 0: never calls a build tool; loops `search_text` until the 12-round limit |
| Walls | "no walls on this sheet" (recorded, reasonable) | 12-round limit |
| Other | one Ollama timeout (resumed cleanly) | — |
| Result | 2 done, 7 skipped, 1 uncertain | 2 done, 4 skipped, 4 uncertain |

Neither 4B model builds the frame. Gemma is closer (it attempts the build tools); qwen only searches. The D14 path
worked as designed for qwen (assumed levels, one question, in-place correction). Gaps found:
1. A model can claim **Verified with no evidence** (Gemma's L2 550 / RF 750 at confidence 1.0). Fix: demote to Unverified.
2. A tool call written as text in the final reply (Gemma) ends the item as "skipped". Fix: parse it, or nudge once.
3. A final reply that announces more work ("Now let's create the slabs") ends the item. Fix: nudge to continue.
4. Searching without building (qwen): give the item the evidence it needs up front (grid intersections, schedule text).

## Live findings with the earlier placeholder model `qwen3.5:4b`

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

## Group 10 — RVT conversion (done; how it works)

- `addin/MccRvtConverter/` (C# net48, references Revit 2023 `RevitAPI`/`RevitAPIUI` with no copy-local). `App` starts
  `PipeServer` on `\\.\pipe\mcc-rvt-converter` (current user only, network denied, one instance: a second Revit with
  the add-in fails to start it and logs why). Newline JSON: `{"op":"health"}` / `{"op":"convert","ifc":..,"rvt":..,"timeout_s":..}`.
  Work goes to Revit's main thread through an `ExternalEvent` queue; the pipe thread waits for the result.
- `Converter`: `OpenIFCDocument` (Open, **Parametric** intent, AutoJoin, correct off-axis: the same options as Revit's
  File > Open > IFC, read from the journal; **Reference intent crashes Revit 2023** in plan-topology regeneration and
  fails with "Importer could not finalize the import process", even for a near-empty IFC) → count Structural Columns / Framing / Floors / Walls / Grids /
  Levels / Generic Models → list generic models with their IFC class and our `ElementKey`/`StepId` (from `Pset_MCC_Agent`)
  → `SaveAs` (overwrite) → close. The template is Revit's own IFC import template (`DefaultIFCProjectTemplate`, read-only
  in the API) and is reported back, with the category mapping table path. Log: `%TEMP%\MccRvtConverter.log`.
- App: `export_rvt` tool (withheld from the build agent, like `export_ifc`), File > Export RVT, `--export-rvt`. Order:
  single-Revit guard (exactly one `Revit.exe`, version 2023 from its file version) → IFC export on the model thread →
  health (add-in must report Revit 2023) → convert → `check_category_mapping`. Mismatches become an uncertainty pointing
  at our elements. Without Revit/add-in the IFC is still written and the error says what is needed. Config: `revit.*`.
- **Installed** for the user (2026-12-04, with their OK) via `addin\build_and_deploy.ps1 -Deploy` (Revit must be closed).
  **Live round trip passed** (demo storey, Revit 2023, no project open): `MccBimStudio.exe --demo --export-rvt
  data\exports\demo.rvt` → 6.3 MB `.rvt` in 8 s; Structural Columns 32, Structural Framing 48, Floors 2, Walls 2,
  Grids 8, Levels 3, Generic Models 0 (all elements import as DirectShapes in the right categories). The user also
  opened the IFC by hand and the frame looks right in plan and 3D. Task 11.5 still needs a CR301 eval-set model.
- Revit 2023's importer logs a missing profile `Position` as an ERROR (optional in IFC4); the IFC writer now always
  writes one, and the import log is clean.
- Still pending (needs the user's OK): `-DisableStaleRevitService` (task 0.4): the stale `RevitService.addin` shows a
  load-error dialog at every Revit start, and while any dialog is open Revit won't run the add-in's work (requests wait).

## Group 12 — screenshot-guided edits (done; how it works)

- Attach: **Capture view** on the 3D view (colour image + an offscreen element-id buffer + camera) or on the Drawings
  panel (sheet + region); **Ctrl+V** / Paste image (CF_DIBV5/CF_DIB); drop a PNG/JPG on the window (PDFs dropped are
  added as drawings). Thumbnails sit above the chat input; click one to mark it (rectangle or freehand ring).
- Resolve: 3D captures use the id buffer (exact; an element needs >= 4 marked pixels). For a size edit, slabs/walls under
  the mark are ignored; columns and beams marked together are ambiguous and go to the model. Drawing captures go the
  question/teaching path with a `region_tag`. External screenshots: the VLM compares them with a model render and the
  element table, the candidates are highlighted pink, and the user answers Yes/No.
- Propose: "make these NNNxNNN" and "delete these" are rule-based (no model); anything else asks the VLM for an edit
  list, which is checked against the marked elements, known fields and types. The card shows before -> after.
- Apply: one step `edit-<attachment id>` through the MCP tools (one Undo); edited elements become Verified with
  evidence `user-screenshot` + the quote + `attachment_id` (Properties shows "Open screenshot"). Screenshots are kept in
  the project's `attachments` table. When every element of a type is corrected, a lesson is offered (confirm to save).
- Live check (2026-12-04): demo storey, capture, mark the front-right column, "make these 900x900", Apply -> exactly
  `col-D1` changed to a new type `C1 900x900`, step `edit-1`, and the screenshot was stored in the project.

### Fixes for gaps 1–4 (commit e7ceeb8) and what the Gemma reruns showed (2026-12-07)
- Gap 1: Verified with an empty evidence list is stored Unverified.
- Gap 2: tool calls written as text (`{"name"/"tool": ..., "arguments"/"parameters": ...}`, OpenAI shape too) are run.
- Gap 3: a build item that ends with nothing built and no `NONE: <why>` is sent back once ("call the tool NOW,
  confidence 0.3 for guesses, or reply NONE"); 4 rounds before the limit a searching-only item is told to stop searching.
- Gap 4: each build item starts with a **sheet digest**: the category's text from the sheet (`search_text` with a
  category regex), placed on the nearest grid intersection (`["V","H"] +dx/+dy` mm, least-squares sheet→mm fit).
- Rerun 1: a columns turn generated for 10 min (~3000 tokens) and timed out. → `agent.max_tokens_per_turn`
  (1024) caps each turn; `vlm.timeout_s` 900. On CPU Gemma writes ~5 tok/s (2.7 tok/s at an 8k-token prompt), so
  turn size, not context, is the limit.
- Rerun 2/3: every build turn hit the cap. The log (cut-off replies are logged) showed **correct** `place_columns`
  calls — right grid refs, type, evidence — but several calls per turn with evidence repeated per element.
  → build tools take call-level `confidence`/`status`/`evidence`; prompt asks ≤5 elements per call; and a cut-off
  reply now **runs the calls completed before the cut** and tells the model to continue (only a reply with no
  complete call is invalid).
- Rerun 3 also showed the start-up probe can fail at random (phase 2 ran in StructuredJson mode); both modes work.
- **Rerun 4 (cut-off salvage, 60 + 26 min): first frame element.** Result: 4 done, 3 skipped, 3 uncertain;
  model 3 levels, 11 grid lines, **1 wall** (Unverified). Gemma created L2 550 / RF 875 with no evidence → stored
  **Unverified** (gap 1 works); the answer corrected L2 → 4500 and added L3 9000. The wall self-check raised a
  plausible "missing wall" question. Still open:
  - In native tool mode a cut-off tool call comes back from Ollama as **empty content and no calls** (`0 chars`), so
    nothing can be salvaged; salvage only helps in StructuredJson mode or when calls are written as text.
  - Columns: `at_grid` given as an object; slabs: `memory_ids` on a type; beams: an invented `{"tool_call": ...}`
    wrapper, start = end, evidence repeated per beam (the first beam alone passes 1024 tokens).
  - The wall's top level is RF (875 mm), now **below** its base L2 (4500 mm) after the correction: nothing checks
    top > base after levels move, and the stale RF level is left in place.
- **Rerun 5 (forced JSON mode, compact tool list, example call; 35 + 35 min): no frame elements.** Result: 2 done,
  4 skipped, 4 uncertain; levels assumed then corrected to 4500/9000, grid 7 × 4. Gemma still writes confidence,
  status, evidence and step_id on **every element**, so one `place_columns` call of 5 columns (~2000 chars) does not
  finish inside 1024 tokens and there is no complete call to salvage. Also: a call with no `"tool"` key, beams with
  start = end, `define_type` with an extra `type` field, quote "C1 800x800" for a "C1 400x400" type, and one Ollama
  "token repeat limit reached" error (paused, resumed). The compact tool list did make prompts and turns faster
  (phase 1 in 35 min instead of hitting the 60 min limit).

### Qwen-SEA-LION 27B on MRS (2026-12-08/09)

Same flow (build -> answer "L2 4500 / L3 9000" -> confirm -> resume), its own run folder and config:
`tool_mode` auto (the probe chose **native tool calling**), `timeout_s` 3600, 1024-token cap unchanged.

- **Speed:** ~1.5 tok/s generation on this CPU (23 GB model, ~17 GB RAM free, so part of it pages); one turn
  takes 5-30 min. About 16.7 h of awake compute: phase 1 hit the 10 h limit mid-beams (wall clock 24.7 h, the PC
  slept 12 h overnight), and phase 2 took 6.7 h and resumed cleanly from the beams step.
- **Result: 64 elements**: 2 levels (corrected to 4500/9000 by the lesson), 11 grid lines (7 × 4), **14 columns**,
  3 walls, 33 beams, 2 slabs. Gemma 4B never placed a column; the 27B placed all 14 with types and grid
  positions in one item.
- **Work items:** levels and walls, beams and slabs all stopped at the 12-round limit with partial output
  (levels fell back to the assumed-elevation question as designed). Column and wall checks raised 6 + 6 questions.
  Of those, the A-row column question may be real (no columns on row A in the model). The beam and slab checks
  were skipped because "the comparison reply was not JSON". One cut-off at 1024 tokens (beams, prose before
  the calls).
- **Gaps found:**
  - Every element is still `Verified`, including the ones built in items that ended uncertain.
  - Some beams run diagonally across bays (an X between grids 2-3), which is not plausible framing.
  - The self-check reply needs JSON repair or a JSON-mode retry for this model.
  - 12 rounds is too few for a slow, careful model that reads a lot before building.

### Easy start: New Project window (2026-12-09)

- Double-click `Start MCC BIM Studio.cmd` (repo root): checks that `config/studio.local.json` (the
  SEA-LION API key, gitignored) exists, then opens the release build of the studio
  with the **New Project** window. `scripts/make-desktop-shortcut.ps1` puts a shortcut to it on the desktop.
- The window (also File > New project..., Ctrl+N, and any start with no arguments): add PDFs (picker or drop),
  name + folder (saved as `<folder>/<name>.mccbim`, never overwriting), choose the model (the chat models the
  API key can use, or any other id), and "Create project and build".
- `agent.tool_mode` is now per model: Gemma 4B keeps forced JSON, every other model (the 27B) uses the probe's
  choice. Since 2026-12-28 the agent uses the hosted SEA-LION API
  (`vlm.timeout_s` 300; HTTP 429 waits 12 s and retries, up to 6 times).
- Checked: the window renders (UI capture). Not yet clicked through by hand: Create with real drawings.
- Context meter (2026-12-28): Chat shows the tokens in use against `agent.context_window` (per model), Progress shows
  the current item. From `agent.compact_at` (0.7) on, older messages are summarised; "Compact" does it by hand.
- Delete (2026-12-28): select in the 3D view (Ctrl+click for more, or "Select elements" on a question), then Delete or Del;
  one undoable step, blocked while the agent works. Rerunning a work item still rebuilds that item from zero.
- Walls (2026-12-28, live run on TGCH-TD-S-200-L2, v5 397B): the "build NOW, guesses are fine" nudge made a wall on every
  grid line of a plan that only has a wall-thickness note, hiding the columns. Walls are no longer guessed; create_walls
  refuses grid-line walls from a build item. "Elements..." above the 3D view hides or selects a whole category.
- Same place (2026-12-28): elements were matched by step + key only, so overlapping sheets (-00 overall, -01.. enlarged) and
  confirmed corrections doubled them. The create tools now update what stands at the same place (user > Verified > higher
  confidence). "Elements..." > "Select duplicates" cleans up older projects.
- Properties panel (2026-12-29): Revit-style instead of raw JSON: type selector, Edit Type, grouped name / value rows, `<varies>` for
  several elements, edits in place as one undo. An edit counts as the user's word: a rerun neither clears nor overwrites it. Logic in
  `model/properties`, drawing in `ui/properties_panel`; `ui/theme` loads Segoe UI and follows the monitor's scale.
- Off-grid elements (2026-12-29): `drawing/vectors` reads lines, rectangles and circles from the PDF itself. Two MCP tools use it:
  `locate_elements` (position: grid intersection + offset_mm) and `measure_drawing` (distances and sizes). place_columns and the
  beam / wall / slab points take `offset_mm`. On TGCH-TD-S-200-L3-00 (1:400): 437 columns, 46 off the grid, about 35 mm precision;
  2 C9 marks without a shape. Slabs are not located. A figured dimension over several bays is now shared between them (16800 = 2 x 8400).
- Questions (2026-12-29): a live run left 62, most about work that stood. An item is now judged by comparing the measured drawing with
  the model (`agent/sheet_check`), not by whether the model said it was done; columns left out are placed when their type is certain;
  a part plan that shows nothing new costs no model call; a rerun or new build closes its old questions. "Dismiss all..." added.
- One question per storey and category (`agent/questions`), for every element type: doubtful elements of all sheets together ("They are
  right" verifies them), and one for what is drawn but missing. It closes once no element in it is Unverified. A question already
  asked or dismissed is not asked again. After 4 rounds without anything new the agent is told to finish.
- Missing drawings (2026-12-29): numbers in the notes that are not loaded (`agent/missing_drawings`) give one question each, with "Add
  drawing...". The agent leaves out what only they define; when the drawing arrives the question closes and that work is queued again.
- Visual training tab (2026-12-29, `ui/training_panel`, `agent/visual_training`): box something on a plan and name it, ask the agent what it
  is, or let it find elements in the view and mark each right or wrong. Own element types can be added. The weights do not change: the
  named pictures go to the model as one contact sheet when it builds that category and when it is asked. "Test the agent" counts what it
  names rightly with the tested example left out. Stored in data/memory (visual.sqlite, visual/), shared by all projects.
- Grid (2026-12-31): a dimension that does not fit its bay (over 15% off on an axis drawn to scale) no longer stretches the model; the drawn
  bay is used, flagged as estimated, and the user is asked. During a build only the grid item, which reads a plan, may call create_grids.
- Grid the detector refuses (2026-12-31): the grid item lets the agent read it from the plan, lengthens every line across the whole grid
  (`model/grid_ops`, tool `extend_grids`) and asks the user to check it. Edit > Extend grid lines to the full grid does the same by hand.

### Delete grid lines (2026-12-31)
- MCP tool `delete_grids {labels}`: an unknown label deletes nothing; during a build only the grid item may use it, and lines the user set stay. One undo step. Other elements do not move.
- Chat: "delete grid line RDG", "delete grid lines RDD to RDM", "delete all grid lines", "delete these grid lines" show a card; nothing goes before Apply. Read without the model (`agent/grid_request`).
- 3D view: a click on a grid bubble, or on a line with no element in front, selects it (blue); then Delete as for any element.

### More model tools, and changes from chat (2026-12-31)
- Read only: `list_grids` (order and spacings), `check_model` (built twice, off the grid, beam ends and columns without support).
- Edits (`model/edit_ops`, `mcp/edit_tools`): `move_grids`, `rename_grid`, `move_elements`, `copy_to_levels`, `snap_to_grid`, `rename_level`, `undo`, `redo`. Refused while a build runs, and not offered to the build agent.
- Chat: the agent may call the tools that change the model, but they run on a copy (`agent/draft_edits`). The user gets a card; Apply repeats the calls on the model as one undo step and marks the elements as the user's. If the model changed in between, Apply refuses.
- An order ("delete ...", "RDG is wrong, move it") is no longer read as teaching, also with questions open (`asks_for_change`). "always ...", "from now on ..." and answers to questions still are.

### Memory retrieval (light RAG, 2026-12-09)

- `MemoryStore::search` ranks everything taught in scope (lessons, dictionary, teaching summaries): IDF-weighted
  keyword overlap with the task, plus bge-m3 cosine when the memory has 30+ items (below that, keywords only, so
  the embedding model is never loaded next to the 27B for a small memory). Item vectors are cached in
  `memory.sqlite` (`item_vectors`, keyed by text hash: an edited item is embedded again), at most 8 new per search.
- Build items and chat questions get pinned items (untriggered lessons, triggers or terms found in the task) and
  the 6 best-ranked, within 1600 characters. New read-only tool `memory_search` for the agent to look things up.
- Desktop shortcut created (`MCC BIM Studio` on the desktop).

## Next

- 27B follow-ups **done** (2026-12-09): a round that adds elements to the item no longer counts toward the
  round limit (cap 3x in all); an item that stops without finishing marks its Verified elements Unverified;
  a beam parallel to no grid line is stored Unverified with a note back to the model; a self-check reply
  without JSON is asked once more for the JSON alone (JSON inside prose or a fence is accepted). Not yet rerun.
- Speed: the 27B is usable only as an overnight batch on this PC. A GPU or a smaller quant is needed for
  interactive use.
- Gemma 4B on CPU: steering gains are flattening out. One more lever: repair a cut-off call (keep the
  elements completed before the cut, close the brackets) so every capped turn still builds something.
- Group 11: end-to-end validation (CR301 eval set, SEA-LION run, 11.5 on a real model).
- Task 0.4 still needs the user's OK.
