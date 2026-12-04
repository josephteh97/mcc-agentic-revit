## ADDED Requirements

### Requirement: In-process MCP tool registry
The application SHALL embed an MCP tool registry that implements JSON-RPC 2.0 with the `initialize`, `tools/list` and `tools/call` methods. Every tool SHALL be described by a JSON Schema for its input.

#### Scenario: List tools
- **WHEN** a client sends `tools/list`
- **THEN** the response lists every registered tool with its name, description and input schema

#### Scenario: Invalid arguments
- **WHEN** `tools/call` is sent with arguments that violate the tool's schema
- **THEN** the response is a tool error describing the violation and the model is unchanged

### Requirement: Local-only transports
The registry SHALL be reachable in-process by the built-in agent and through a Windows named pipe `\\.\pipe\mcc-bim-studio-mcp`, whose ACL is restricted to the current user. The application SHALL NOT open any network listening socket.

#### Scenario: No network listener
- **WHEN** the application is running
- **THEN** it has no listening TCP or UDP port

#### Scenario: Built-in agent call
- **WHEN** the built-in agent calls a tool
- **THEN** the call is dispatched in-process without any network or pipe I/O

### Requirement: Stdio shim for external MCP clients
A separate executable `mcc-mcp-stdio.exe` SHALL relay MCP messages between its stdin/stdout and the named pipe, so standard MCP clients can attach to the running application.

#### Scenario: External client attaches
- **WHEN** an MCP client launches `mcc-mcp-stdio.exe` while the application is running
- **THEN** the client can list and call the same tools as the built-in agent, acting on the same live model

#### Scenario: Application not running
- **WHEN** the shim starts and the pipe does not exist
- **THEN** the shim returns an MCP error stating that MCC BIM Studio is not running

### Requirement: Thread-safe dispatch
Tool calls that read or modify the model SHALL be marshalled onto the model thread and executed one at a time.

#### Scenario: Concurrent calls
- **WHEN** the agent and an external client call model tools at the same time
- **THEN** the calls execute sequentially and each returns a consistent result

### Requirement: Tool catalogue
The registry SHALL provide at least these tools:
- drawing tools: list_sheets, render_sheet, crop_region, search_text, detect_grids
- model tools: create_levels, create_grids, define_type, place_columns, create_beams, create_slabs, create_walls, set_properties, query_elements, delete_elements, snapshot_view, begin_step, commit_step, rollback_step
- job tools: get_job_state, record_uncertainty, get_lessons, add_lesson
- memory tools: memory_add, memory_lookup_term, memory_lookup_image
- export tools: export_ifc, export_rvt

All lengths SHALL be in millimetres.

#### Scenario: Batch placement
- **WHEN** `place_columns` is called with 40 column items in one call
- **THEN** all valid items are placed, and the result lists the element id per item plus an error for each invalid item
