## ADDED Requirements

### Requirement: Configurable OpenAI-compatible VLM
The agent SHALL call an OpenAI-compatible chat-completions endpoint whose base URL, model id, timeout and temperature are read from `config/studio.json`. The defaults SHALL be the local Ollama endpoint and the placeholder model `qwen3.5:4b`. Changing to `aisingapore/Qwen-SEA-LION-v4.5-27B-IT:q6_k` SHALL require only a config change.

#### Scenario: Swap model
- **WHEN** `vlm.model` is changed in the config and the app restarts
- **THEN** all agent calls use the new model with no code change

### Requirement: Capability probe
At startup the agent SHALL probe the configured model for image input and tool calling, and SHALL show the result in the UI. If tool calling is unsupported, the agent SHALL use structured-JSON mode, validated against the tool schemas. If image input is unsupported, vision-dependent steps SHALL be refused with a visible message.

#### Scenario: Model lacks tool calling
- **WHEN** the probe finds that the model does not emit valid tool calls
- **THEN** the agent runs in structured-JSON mode and the UI shows "tool calling: fallback"

#### Scenario: Ollama not running
- **WHEN** the endpoint is unreachable
- **THEN** the UI shows the agent as offline, and manual modelling and the MCP tools remain usable

### Requirement: Tool-calling loop
The agent SHALL run a loop that sends the conversation, the available tools and relevant images to the VLM, executes the returned tool calls through the MCP registry, and feeds the results back until the VLM returns a final answer or a step limit is reached.

#### Scenario: Malformed tool call
- **WHEN** the VLM returns a tool call with invalid arguments
- **THEN** the agent returns the validation error to the VLM once, and on a second failure records an uncertainty and continues

#### Scenario: Tool call written as text
- **WHEN** the VLM writes a call to an offered tool into its reply text instead of making the call
- **THEN** the agent runs it as a tool call (validated like any other)

#### Scenario: Tool mode set in config
- **WHEN** `agent.tool_mode` is `json` or `tool_calling`
- **THEN** that mode is used whatever the startup probe found, and the probe notes say so; `auto` keeps the probe's choice

#### Scenario: Compact tool list and example call
- **WHEN** the agent runs in structured-JSON mode, or starts a build work item
- **THEN** tools are listed by their argument names (`{a, b?: [{c}, ...]}`), not full schemas, and the build item shows one example call with confidence and evidence once at the top level

#### Scenario: Reply cut off at the turn cap
- **WHEN** a model turn reaches the configured token cap (`agent.max_tokens_per_turn`)
- **THEN** the agent runs the tool calls completed before the cut, drops the one cut mid-way, and tells the model to continue in shorter replies; a cut-off reply with no complete call counts as an invalid reply

#### Scenario: Build item ends with nothing built
- **WHEN** a build work item's final answer comes with nothing built, and it is not `NONE: <why>`
- **THEN** the agent sends the model back once to build with what it has (guesses at low confidence, so Unverified)

#### Scenario: Rounds running out
- **WHEN** four tool rounds remain on a build work item and the model has not called the build tool
- **THEN** the agent tells it once to stop searching and build

#### Scenario: Evidence up front
- **WHEN** a build work item starts on a sheet with a text layer
- **THEN** its instructions carry the text that marks or sizes that category, each span on the plan placed at its nearest grid intersection

### Requirement: Cited Q&A
When the user asks a question about the drawings or the model, the agent SHALL answer using tools, and SHALL cite the sheet and region, or the element ids, that support each factual claim. It SHALL say when it cannot find supporting evidence.

#### Scenario: Ask a column size
- **WHEN** the user asks "what size is column C3 on level 2?"
- **THEN** the answer states the size and cites the sheet id and the quoted text it came from

### Requirement: Figured text over measurement
The agent SHALL take dimensions from figured text (dimension strings, schedules, type marks). A value derived from pixel measurement SHALL be marked estimated and SHALL create an uncertainty.

#### Scenario: No figured dimension
- **WHEN** a beam size is only obtainable by scaling the drawing
- **THEN** the beam is placed as `Unverified`, with an estimated size and a ledger entry asking for the size
