## ADDED Requirements

### Requirement: Desktop window with docked panels
The application SHALL be a native Windows desktop program with dockable panels: 3D viewport, drawing viewer, chat, job progress, uncertainty list and lessons. It SHALL NOT require a web browser.

#### Scenario: Launch
- **WHEN** the user starts MCC BIM Studio
- **THEN** the main window opens with the default panel layout and the agent status (model, probe result)

### Requirement: 3D viewport
The viewport SHALL render all elements with orbit, pan and zoom, a level filter, selection with property display (including provenance), and distinct styling for `Unverified` elements.

#### Scenario: Inspect an unverified element
- **WHEN** the user clicks an `Unverified` beam
- **THEN** its properties, evidence and linked uncertainty are shown, and the evidence region can be opened in the drawing viewer

### Requirement: View cube for turning the model
The 3D viewport SHALL show a view cube (like Revit's ViewCube) in its top-right corner so the user can turn the model around to check what was generated. Clicking a face (Top, Bottom, Front, Back, Left, Right), an edge or a corner SHALL turn the camera smoothly to that view, keeping the model centred; dragging the cube SHALL orbit the camera; a Home button SHALL return to the default 3D view; the cube SHALL always show the current orientation, with a compass ring (N/E/S/W) under it. The same named views SHALL be available to `snapshot_view`, so the agent can check its own model from the same directions.

#### Scenario: Check the model from the front
- **WHEN** the user clicks the Front face of the view cube
- **THEN** the camera turns to look at the model from the front, the cube shows Front facing the user, and orbiting, pan, zoom and selection keep working from there

#### Scenario: Back to the default view
- **WHEN** the user has turned the model around and clicks Home
- **THEN** the camera returns to the default 3D view of the whole model

#### Scenario: Agent checks from a named view
- **WHEN** the agent calls `snapshot_view` with `view: "front"` (or another cube face, edge or corner name)
- **THEN** the PNG shows the model from that direction, matching what the cube shows for the same view

### Requirement: Drawing viewer with overlays
The drawing viewer SHALL display sheets with pan and zoom and overlay the detected grids and the evidence regions of selected elements or uncertainties.

#### Scenario: Show evidence
- **WHEN** the user selects an uncertainty
- **THEN** the viewer jumps to its sheet and highlights its region

### Requirement: Chat panel
The chat panel SHALL let the user ask questions, start, pause and resume builds, answer uncertainties and confirm or reject proposed lessons. It SHALL show the agent's tool activity in a collapsible form.

#### Scenario: Pause a build
- **WHEN** the user types or clicks Pause during a job
- **THEN** the runner stops after the current step commits, and Resume continues it

### Requirement: Progress and uncertainty panels
The progress panel SHALL show the queue counts per category and storey. The uncertainty panel SHALL list open items, so the user can answer or dismiss each one.

#### Scenario: Answer from the list
- **WHEN** the user answers an uncertainty in the panel
- **THEN** the answer is sent to the agent exactly as if it had been typed in chat
