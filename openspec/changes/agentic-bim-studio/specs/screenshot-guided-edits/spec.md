## ADDED Requirements

### Requirement: Attach a screenshot in chat
The chat box SHALL accept image attachments by pasting from the clipboard, by dropping a PNG or JPG file, and by a **Capture view** action on the 3D view and on the Drawings panel. Each attachment SHALL appear as a thumbnail in the message being written, and SHALL be sent to the agent with the message.

#### Scenario: Paste a screenshot
- **WHEN** the user copies a screenshot to the clipboard and presses Ctrl+V in the chat box
- **THEN** the image is attached to the message as a thumbnail

#### Scenario: Capture the 3D view
- **WHEN** the user presses Capture view in the 3D view
- **THEN** the current view is attached to the message together with its camera and element-id buffer

#### Scenario: Unsupported file
- **WHEN** the user drops a file that is not a PNG or JPG image
- **THEN** it is not attached and the chat says which formats are accepted

### Requirement: Mark what to change
The user SHALL be able to mark an area on an attached screenshot with a rectangle or a freehand ring before sending. The marks SHALL be sent with the image.

#### Scenario: Mark an area
- **WHEN** the user draws a rectangle around three columns on an attached 3D capture and writes "make these 900x900"
- **THEN** the message carries the image, the rectangle, and the text

### Requirement: Resolve the marked elements
For a captured 3D view, the system SHALL determine the marked elements exactly from the element-id buffer. For an external screenshot, the agent SHALL propose the elements it believes are meant by comparing the screenshot with model renders and queries, and SHALL highlight them in the 3D view for the user to confirm before proposing any change.

#### Scenario: Captured view
- **WHEN** the marked rectangle on a captured 3D view covers columns 41, 42 and 43
- **THEN** the agent receives element ids 41, 42 and 43 without having to infer them

#### Scenario: External screenshot
- **WHEN** the user attaches a screenshot taken in Revit and marks a beam
- **THEN** the agent highlights the beam it believes is meant in the 3D view and asks the user to confirm it before proposing an edit

#### Scenario: Nothing recognisable
- **WHEN** the agent cannot match the marked area to any element
- **THEN** it says so and asks the user to capture the view in the app or select the elements instead

### Requirement: Edit proposal before any change
The agent SHALL present the requested change as a list of edits (element, field, before → after; elements to add; elements to delete) with Apply and Cancel. The model SHALL NOT change before the user presses Apply.

#### Scenario: Cancel
- **WHEN** the user presses Cancel on an edit proposal
- **THEN** the model is unchanged

### Requirement: Apply as one undoable step with evidence
Applying an edit proposal SHALL run all of its edits in one step, so a single undo reverts them. Edited and added elements SHALL be marked Verified with evidence referring to the user's screenshot and words, and the screenshot SHALL be stored with the project so the evidence can be opened later.

#### Scenario: Apply and undo
- **WHEN** the user applies a proposal that resizes three columns and then presses Undo
- **THEN** all three columns return to their previous size

#### Scenario: Evidence kept
- **WHEN** the user selects an element changed by a screenshot-guided edit
- **THEN** the Properties panel shows the user's words as evidence and can open the screenshot

### Requirement: Offer to learn from a correction
When an applied edit corrects something the agent built wrongly, the agent SHALL offer to save the correction as a lesson through the learn-and-do flow, and SHALL save nothing unless the user confirms the lesson.

#### Scenario: Systematic mistake
- **WHEN** the user's edit changes every column of type C1 from 800x800 to 900x900
- **THEN** the agent offers a lesson "type C1 is 900x900" and saves it only if the user confirms
