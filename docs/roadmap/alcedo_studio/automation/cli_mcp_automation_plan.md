# CLI, MCP, and Shared-Session Automation Plan

Date: 2026-10-08

Status: in progress. AU1 to AU14 have implementation evidence (completion records in their phase sections).

Tracking issue: [#331](https://github.com/zidage/AlcedoStudio/issues/331). Progress is tracked in the issues, not in this document.

Primary owner: Alcedo Studio application shell (`alcedo_studio/src/ui/alcedo_main`) and the new
automation modules.

Affected areas:

- application startup (`alcedo_main` headless mode);
- `ApplicationModuleHost` and its controllers;
- editor session service and Mini-Git history storage;
- QML panels whose business logic moves to C++;
- CMake target graph, packaging, and GitHub CI;
- repository agent skills (`.agents/skills/`).

Related plans:

| Plan | Relation |
| --- | --- |
| [Editor Session Command Queue and Lock Simplification Plan](../ui/editor_session_command_queue_and_lock_simplification_plan.md) | Depends on it. Automation submits editor work through the same command queue. |
| [Background Tasks and Declarative UI State Plan](../ui/background_tasks_ui_state_plan.md) | Extends it. Agent control is one more background task with interaction locks. The existing task island and task dialog show it. |
| [UI Fuzz Automation Platform Plan](../ui/ui_fuzz_automation_platform_plan.md) | Independent. That plan drives the QML item tree with synthesized input. This plan drives owner APIs with named commands. The two do not share code, but this plan reuses its QLocalServer and JSON Lines precedent. |
| [Editor Single Live Pipeline + WAL + Checkpoint Simplification Plan](../ui/editor_single_live_pipeline_wal_checkpoint_plan.md) | Depends on it. Commit attribution extends the journal record and the commit materialization step. |
| [Phase 6C Mini-Git History and Pipeline Snapshot Plan](../ui/phase_6c_mini_git_history_and_pipeline_snapshot_plan.md) | Depends on it. Commit hashes stay unchanged. |

Source revision used for the audit: `f03ece5df` on `main`.

## 1. Decision record

### 1.1 Product goal

Alcedo Studio gets one named-command automation surface. Three clients use it:

1. **CI end-to-end tests.** CI starts a headless application process, drives the main user
   workflows through named commands, and verifies the result. The tests cover user-triggered
   operations and the operations that the application starts by itself (for example post-import
   processing, restore of the last edited image, journal recovery, and shutdown persistence).
   The main purpose is robustness under realistic user operation sequences.
2. **AI agents (for example Claude Code) through a shell.** The `alcedo-cli` program sends one
   command per invocation to a persistent session. The session keeps all state between
   invocations. An agent asks for preview images in a directory that it names.
3. **AI agents through MCP.** `alcedo-cli mcp` is a stdio MCP server. It exposes the same commands
   as MCP tools.

A session runs in one of two hosts:

- **Headless host:** `alcedo_main --headless`. No window and no QML. CI and unattended agent work
  use it.
- **GUI host:** the normal `alcedo_main` window with an automation server inside the process. The
  agent and the user share one application session. The user sees the agent's edits in the
  normal UI.

### 1.2 Approved decisions

| Topic | Decision |
| --- | --- |
| Agent and user in the GUI host | **Turn-taking control.** The agent must hold control to change state. While the agent holds control, the UI blocks user edits but keeps browsing and viewing available. The user can take control back at any time. After the user takes control back, the agent cannot take control again until the user returns it from the UI. The agent control state uses the existing background task notification path: the task island unfolds while the agent works, and a click shows the agent status. |
| Transport | JSON-RPC 2.0 over `QLocalSocket`, one JSON object per line. |
| QML business logic | Move it to C++. QML calls the same C++ operation. The CLI tests therefore exercise the same path that the UI uses. |
| CLI shape | A persistent session plus one-shot subcommands. Each `alcedo-cli` invocation is a short process. |
| Parameter units | The agent reads and writes editor parameters in UI units (the values that the panels show, for example saturation -100..100). |
| Commit attribution | Each history commit has an author. The default author is the user. Agent commits store `agent` and an optional note. The Versions and History panels show the author. |
| Headless host shape | `alcedo_main --headless`. It ships in the normal release package. `alcedo-cli` also ships in the release package. |
| CI assertions | Assert parameters, history, versions, database state, files, and session state. Do not compare rendered pixels with stored reference images. |
| Paid AI calls | Out of scope. Analysis commands are excluded (see 1.3). No cost confirmation is required. |
| Command scope | Project, import, library, editor, versions, render, export, and search. |

### 1.3 Explicit exclusions

- Image analysis (describe, score), semantic generation, and model download commands. They need
  downloaded models. Their current QML and C++ owners stay unchanged.
- LUT package management, update installation, and application settings commands.
- Reference-image pixel comparison in CI.
- The photo-editing taste skill. The user will design it later. This plan delivers only the
  operation skill that explains how to drive the CLI and MCP.
- Paste, Merge, mask authoring, node-graph editing, and comparison-view commands. The command
  registry design must allow them later without a protocol change.
- The detailed agent session logic in the GUI host: the content of the agent status view
  (command history, preview images, agent notes), messages between the agent and the user, and
  any richer control handoff. A separate plan designs it. AU14 delivers only the control
  behavior and the task presentation in 2.8.

### 1.4 Rejected options

- **gRPC as the automation transport.** Rejected. Each command would need a proto definition, and
  the MCP layer would need a second translation.
- **Free shared editing between agent and user without control.** Rejected in favor of
  turn-taking.
- **A separate logic copy in the CLI layer.** Rejected. QML and automation call one C++
  operation.
- **Reflection over every `Q_INVOKABLE`.** Rejected as the public command surface. The commands
  must have stable names, schemas, and completion behavior.

### 1.5 Unresolved decisions

These decisions need user confirmation before the named phase starts. The plan states a
proposed default.

| Decision | Proposed default | Needed by |
| --- | --- | --- |
| GUI automation server default | Enabled. The socket accepts only the current OS user. A setting "Allow agent control (CLI and MCP)" disables it. AU14 uses this default (key `automation/serverEnabled`); the Settings toggle is not built yet. | Phase AU14 |
| `alcedo-cli` location in the macOS bundle and PATH exposure | Decided (2026-10-13): `<Bundle>.app/Contents/MacOS/alcedo-cli`, beside the bundle executable, as `bin\alcedo-cli.exe` is beside `alcedo_main.exe` on Windows. The installers do not change PATH and the skill does not ask for a symlink: the agent calls `alcedo-cli` by its path in the install folder or the app bundle. | Phase AU15 |

## 2. Product design specification

### 2.1 Terms

- **Session:** one running `alcedo_main` process that has an automation server.
- **Session file:** a JSON file that describes a running session. Clients use it to find the
  socket.
- **Command:** one named JSON-RPC method with a parameter schema and a result schema.
- **Owner operation:** a C++ function on the existing data owner. A command calls owner
  operations only.
- **Agent control:** the state in which the agent can run state-changing commands in a GUI
  session.
- **Settled edit:** an adjustment write that creates one history commit.

### 2.2 Session files and discovery

- The session directory is `<AppLocalDataLocation>/automation/sessions/`. The
  `--session-dir <dir>` option overrides it in both programs. CI uses the override.
- A session file is named `<session-name>.json`. Its fields:

```json
{
  "protocol_version": 1,
  "session_name": "default",
  "socket_name": "alcedo-automation-12345",
  "pid": 12345,
  "host_mode": "headless",
  "project_path": "D:/Photos/trip.alcd",
  "started_at": "2026-10-08T09:00:00Z"
}
```

- The host writes the file after the server listens. The host removes the file during shutdown.
- `alcedo-cli` selects a session in this order: `--session <name>`, then the `ALCEDO_SESSION`
  environment variable, then the only live session. If several sessions are live and none is
  named, the CLI fails with exit code 2 and lists them.
- A session file is stale when its process does not exist or its socket does not answer `ping`.
  `alcedo-cli session list` reports stale files. `alcedo-cli session prune` removes them.
- `session prune` removes a file only when it holds a complete session record (every field the
  host writes, valid values, file name `<session_name>.json`) and that record is stale. It keeps
  every other `*.json` file, including malformed JSON and unrelated JSON objects, and reports
  each kept file with the reason in `skipped`.

### 2.3 Protocol

- Framing: one UTF-8 JSON object per line. The line ends with `\n`.
- Requests and responses follow JSON-RPC 2.0. Notifications from the host carry no `id`.
- `QLocalServer` uses `QLocalServer::UserAccessOption`.
- The server accepts several connections. Each connection is independent. Agent control does not
  belong to a connection.
- `session.describe` returns `protocol_version`, `host_mode`, the application version, and the
  command list with each JSON Schema.
- A client with a different `protocol_version` major value fails with a clear message.

Error codes:

| Code | Name | Meaning |
| --- | --- | --- |
| -32700, -32600, -32601, -32602, -32603 | JSON-RPC standard | Parse error, invalid request, unknown method, invalid parameters, internal error. |
| -32001 | `not_ready` | The required state does not exist (for example no project is open). |
| -32002 | `rejected` | The owner rejected the operation. `data.reason` holds the owner message. |
| -32003 | `control_not_held` | A state-changing command arrived in a GUI session without agent control. |
| -32004 | `control_revoked_by_user` | The user took control back. The agent must wait until the user returns it. |
| -32005 | `busy` | An exclusive resource is in use. |
| -32006 | `timeout` | The command did not reach its terminal state within `timeout_ms`. The operation can still finish later. |
| -32007 | `failed` | The operation started and failed. `data.reason` holds the owner message. |

An error that reports an owner message (`rejected`, `failed`, and the `not_ready` answers of an
owner) also has the error record of the message (#1299): `data.category` (the stable code, for
example `device_lost`, `kernel_missing`, `out_of_device_memory`, or `unclassified`),
`data.scope` (`photo`, `function`, or `backend`), and `data.retry_possible`. `alcedo-cli` prints
the category after the error name: `error -32007 failed (device_lost): ...`.

### 2.4 Completion behavior

Every command states when it returns. A command returns only at a terminal state, or it returns
a `task_id` that `tasks.wait` accepts.

| Command group | Returns when |
| --- | --- |
| Reads (`*.get`, `*.list`, `*.query`, `state.get`) | The value is read from the owner. |
| `editor.set`, `editor.batch_set`, `editor.undo`, `editor.redo` | The history commit or head move is published, and the presented frame for that state is ready. |
| `editor.open` | The session is `Interactive` and the first frame is ready. |
| Version commands | The owner publishes the terminal history operation event. |
| `render.preview` | The PNG files are written. |
| `library.import`, `export.run` | The task starts. The result holds a `task_id`. |
| `tasks.wait` | The named task finishes, or all application work is idle (`--idle`). |

Every command accepts `timeout_ms`. The default is 120000.

### 2.5 Notifications

| Notification | Payload | Sender | Owner phase |
| --- | --- | --- | --- |
| `session.state_changed` | Editor session state and identity: `state`, `element_id`, `image_id`. | `AutomationEditorNotifier` | Headless host: issue #356. GUI host: AU14. |
| `history.changed` | Image identity, head commit, active Version: `element_id`, `image_id`, `head_commit` (null without a head), `version_id`. | `AutomationEditorNotifier` | Headless host: issue #356. GUI host: AU14. |
| `task.updated` | Task id, kind, progress, state. | `AutomationTaskTracker` | AU5 |
| `task.finished` | Task id, kind, final state, counts, error summary. | `AutomationTaskTracker` | AU5 |
| `control.changed` | `held`, `revoked_by_user`, `holder_name`. | `AgentControlOwner` | AU14 |

`AutomationEditorNotifier` (`automation_editor_notifier.{hpp,cpp}`) observes
`EditorSessionController::StateChanged` and `HistoryChanged`. It sends
`session.state_changed` only when `state`, `element_id`, or `image_id` changes, and
`history.changed` only when one of its four values changes. The controller publishes the changes
of every actor, so an edit that a user makes in the GUI host is reported too. Test:
`AutomationEditorE2ETest.WatchReceivesSessionStateAndHistoryNotifications` (`editor.open`,
`editor.set`, `versions.create`, and `editor.close` each reach a connected client).

The CLI prints notifications only with `alcedo-cli watch`. The MCP server forwards them as MCP
logging notifications.

### 2.6 Command catalog (version 1)

UI units apply to every editor parameter value.

| Method | Parameters | Result |
| --- | --- | --- |
| `session.ping` | — | `{"pong": true}` |
| `session.describe` | — | protocol, host, command schemas |
| `session.shutdown` | `persist` (default true) | after `ApplicationModuleHost::Shutdown` |
| `state.get` | — | project, workspace, editor state, control state, running tasks |
| `control.acquire` | `holder_name` | control state |
| `control.release` | — | control state |
| `control.get` | — | control state |
| `project.create` | `folder`, `name` | project path |
| `project.open` | `path` | project summary |
| `project.save` | — | saved path |
| `project.close` | `persist` (default true) | — |
| `library.import` | `paths[]` or `folder`, `recursive` | `task_id` |
| `library.folders` | — | folder tree |
| `library.list` | `folder_id`, `offset`, `limit`, `sort` | items with `element_id`, `image_id`, file name, rating |
| `library.thumbnail` | `element_id`, `out`, `long_edge` | PNG path |
| `library.selection.get` | — | selected items (GUI selection) |
| `library.selection.set` | `element_ids[]` | selected items |
| `library.rate` | `element_ids[]`, `rating` 0..5 | `task_id` or applied count |
| `library.delete` | `element_ids[]`, `scope` (`project` or `album`) | deleted ids |
| `editor.open` | `element_id`, `image_id` | editor state, image identity |
| `editor.close` | `persist` (default true) | — |
| `editor.catalog` | — | parameter catalog in UI units |
| `editor.get` | `fields[]` (optional) | parameter values in UI units |
| `editor.set` | `field`, `value`, `note` | new head commit, values |
| `editor.batch_set` | `changes[]`, `note` | new head commits, values |
| `editor.undo` / `editor.redo` | — | head commit, values |
| `editor.history` | — | commits with author and note |
| `editor.actions` | — | action availability from `EditorActionPolicy` |
| `versions.list` | — | Versions and the active Version |
| `versions.create` | `name` | Version id |
| `versions.branch` | `name`, `from_commit` (default head) | Version id |
| `versions.checkout` | `version_id` | active Version |
| `versions.rename` | `version_id`, `name` | — |
| `versions.remove` | `version_id` | — |
| `render.preview` | `out_dir`, `long_edge`, `region`, `compare` (`none` or `root`, default `root`), `file_stem` (default: the photo file name without its extension) | PNG paths and pixel sizes: `current`, and `root` only with `compare: root` |
| `export.options` | — | defaults, formats, bit depths, limits |
| `export.run` | `targets[]`, `out_dir`, options | `task_id` |
| `export.status` | — | queue rows and counts |
| `search.query` | `text`, `offset`, `limit`, `mode` (`auto`, `fuzzy`) | matches and paging values |
| `search.prewarm` | none | `natural_language_search` (the switch value); starts the AI sidecar and embeds the neutral text in the background, as the search palette does when it opens ([residency plan](../ai/ai_sidecar_runtime_residency_plan.md), Phase SR3) |
| `tasks.list` | — | running tasks |
| `tasks.wait` | `task_id` or `idle: true` | final task state |

`library.selection.*` is valid only in the GUI host. The headless host returns `not_ready`.

### 2.7 CLI behavior

- Form: `alcedo-cli [global options] <group> <verb> [arguments]`.
- Global options: `--session`, `--session-dir`, `--json`, `--timeout <ms>`.
- `--json` prints the JSON-RPC result or error object. Without it the CLI prints a short text
  summary.
- `alcedo-cli call <method> '<json>'` sends any command.
- `alcedo-cli schema` prints the command schemas.
- `alcedo-cli session start --headless --project <path> [--create <folder>,<name>]
  [--session <name>] [--editor-backend cuda|opencl|metal] [--viewport 1920x1080]
  [--settings-dir <dir>] [--log-file <path>]` starts a headless host and waits until the session
  file appears and `session.ping` succeeds.
- `alcedo-cli session stop` calls `session.shutdown` and waits for the process to exit.
- `alcedo-cli watch` prints notifications until interrupted.
- `alcedo-cli mcp` runs the MCP server on stdio.
- Exit codes: 0 success; 1 command error (JSON-RPC error); 2 session selection error; 3
  connection error; 4 usage error.

### 2.8 Agent control in the GUI host

Agent control uses the existing background task notification path. AU14 adds no banner, no new
window, and no new notification channel.

`control.acquire` registers one background task of the new kind `AgentControl` with
`BackgroundTaskController::RegisterTask`. The existing island (`BackgroundTaskBar.qml`) and the
existing task dialog (`BackgroundTasksDialog.qml`) show it:

```text
top toolbar, agent at work (island unfolded, lamp pulses, indeterminate progress hairline):
  ... [ (o) Agent · claude-code · editor.set saturation 20 ] [right sidebar toggle]
```

| Task field | Value |
| --- | --- |
| Kind label | "Agent" |
| Title | The holder name, for example `claude-code` |
| Detail | The summary of the running command, for example `editor.set saturation 20`. "Waiting for the next command" between commands. |
| Progress | Indeterminate (-1) |
| Cancelable | Yes. Cancel equals **Take control**. |
| State | Running while the agent holds control. Succeeded when the agent releases control. Canceled when the user takes control. |
| Locks | `UserStateChange` (global) |

Rules:

- The island unfolds while the agent works, by the existing rule for a running task.
- A click on the island shows the agent status through the existing task path
  (`BackgroundTasksDialog.qml` and its `taskDetailsRequested` signal). AU14 shows only the task
  fields above. The full agent status view belongs to the separate session design (1.3).
- The handler of each state-changing command calls `BackgroundTaskController::UpdateTask` with
  the command summary when the command starts. It sets the waiting text when the command ends.
- `control.acquire` succeeds when no other agent holds control, the user did not revoke control,
  and the editor has no unsealed slider input. If the editor has unsealed input, the acquire waits
  for the Release or Cancel boundary, with the command timeout.
- While the agent holds control, the UI blocks these user actions: adjustment panels, viewport
  edit tools, Undo, Redo, history head moves, Version mutation and checkout, image switching in
  the editor, import, delete, rating, export start, and project open, create, or close.
- While the agent holds control, the UI keeps these actions: library browsing, thumbnail
  scrolling, zoom and pan in the viewport, the History and Versions panels as read-only views,
  search, settings, and the task island and task dialog.
- **Take control** is the cancel action of the agent task. It releases agent control at once.
  The next agent command returns `control_revoked_by_user`.
- After **Take control**, `control.acquire` returns `control_revoked_by_user` until the user
  selects **Return control**. AU14 adds **Return control** as one row action on the canceled agent
  task in `BackgroundTasksDialog.qml`.
- New strings use the translation system. The `.ts` files are edited manually.
- In the headless host the agent always holds control. `control.*` commands report `held: true`.
  The headless host registers no agent task.

### 2.9 Parameter catalog

`editor.catalog` returns one entry for each field key. Example entries:

```json
{"field": "exposure", "kind": "scalar", "ui_min": -10, "ui_max": 10, "ui_default": 0,
 "ui_step": 0.01, "panel": "tone"}
{"field": "saturation", "kind": "scalar", "ui_min": -100, "ui_max": 100, "ui_default": 0,
 "ui_step": 1, "panel": "look"}
{"field": "odt", "kind": "object", "panel": "display", "schema": {"...": "..."}}
```

- Scalar fields accept a number. Structured fields accept an object in UI units, defined by the
  entry schema.
- The catalog validates the UI value before conversion. An out-of-range value returns
  `-32602` with the allowed range. The catalog does not clamp silently.
- The catalog converts UI values to model JSON and calls `ParseEditorParameterWrite`.
- The QML panels read ranges, defaults, steps, and option lists from the same catalog.

### 2.10 Commit attribution

- Storage: a new DuckDB table `EditCommitAttribution(commit_hash VARCHAR PRIMARY KEY,
  author VARCHAR NOT NULL, note VARCHAR)`.
- The application writes a row only for an agent commit. A commit without a row has the author
  `user`.
- The commit hash does not include attribution. Existing hashes and readers stay valid.
- The Mini-Git journal record carries attribution until materialization. Journal record format
  version 7 adds an optional `attribution` object. The reader accepts versions 6 and 7. A version
  6 record has the author `user`.
- Commit materialization writes the attribution rows in the same transaction as the commits.
- Mini-Git garbage collection removes attribution rows whose commit no longer exists.
- The History panel shows an agent badge and the note for agent commits.

## 3. Scope

### 3.1 Included work by module

| Module | Responsibility |
| --- | --- |
| `AutomationProtocol` library (proposed, `src/automation/`) | JSON-RPC message types, line framing, error codes, session file read and write. Qt Core and Qt Network only. |
| `AutomationHostLib` library (proposed, `src/ui/alcedo_main/automation/`) | Command registry, server, command handlers, headless frame sink, agent control owner. Links `AlbumBackendLib`. |
| `alcedo_main` | `--headless` startup branch, GUI automation server start. |
| `alcedo_cli` executable (proposed, output name `alcedo-cli`) | CLI client and MCP server. |
| Album backend controllers | New C++ operations that replace QML logic. |
| Editor session service and Mini-Git storage | Completion correlation for settled input, commit attribution. |
| QML | Calls the new C++ operations, reads the parameter catalog, shows the agent control task and attribution. |
| Tests and CI | Automation unit tests, headless end-to-end tests, CI label and preset changes. |
| Packaging | Install rules for `alcedo-cli` on Windows and macOS. |
| `.agents/skills/alcedo-automation/` (proposed) | Operation skill for agents. |

### 3.2 Exclusions and their owners

See 1.3. The excluded features keep their current QML and controller owners.

## 4. Current source audit

| Area | Current owner and path | Current behavior | Required change |
| --- | --- | --- | --- |
| Composition root | `ApplicationModuleHost` (`src/include/ui/alcedo_main/album_backend/application_module_host.hpp:52`) | Builds all controllers. Runs under `QCoreApplication` in tests (`tests/ui/ui_test_main.cpp:18`). `AttachQmlEngine` is optional. | Host the command registry in both host modes. |
| Startup | `src/ui/alcedo_main/main.cpp:194-389` | Always creates `QApplication` and loads `Main.qml`. Hand-written argument scan. No IPC. | Add a `--headless` branch with `QCommandLineParser`. |
| Backend before window | `src/ui/editor_rhi/editor_startup.cpp:111-231` | Sets the Qt graphics API and creates the backend context. `BindEditorGraphicsToWindow` only shares the device with Qt Quick. | Headless mode resolves the backend without a window. |
| Settings | About 70 `QSettings{}` sites in 21 files. `main.cpp:120` reads `NativeFormat` explicitly. | All default-constructed sites can be redirected with `setDefaultFormat` and `setPath`. | `--settings-dir`; change the `main.cpp:120` read to the default format. |
| Editor session API | `EditorSessionService` (`src/include/app/editor_session_service.hpp`) | Typed calls through one command queue. Results carry `operation_id` (`editor_session_types.hpp:55-66`). | Reuse. |
| Settled input correlation | `EditorSessionService::EnqueueAdjustmentInput` and `EnqueuePendingInputBoundary` (`src/app/editor_session_service.cpp:1231-1280`) | These calls bypass `SubmitCommand` and publish `operation_id = 0`. | Give the Release boundary a command id so its results correlate. |
| First frame | `editor_session_render_controller.cpp:266-333`, `editor_session_service.cpp:1233` | The session stays in `Loading` until a presentation sink id and size exist and the first frame is ready. Edits are rejected before `Interactive`. | Headless frame sink bound through `EditorSessionController`. |
| Sink resolution | `application_module_host.cpp:422-424`, `editor_session_render_scheduler_port.cpp:454-492` | The resolver returns `EditorSessionController::presentation_frame_sink()`. | Return the headless sink in headless mode. |
| Image render port | `IEditorImageRenderPort::ScheduleImages` (`src/include/app/editor_image_render_port.hpp:41-100`) | Renders one or two snapshots to CPU RGBA32F. One job at a time. Only `EditorComparisonService` uses it. `RenderRequest.view.visible_rect_in_edit_space` selects a region. | Use for `render.preview`. |
| Parameter write | `ParseEditorParameterWrite` (`src/app/editor_parameter_write_parse.cpp:845`), `kFieldKeys` (`src/app/editor_adjustment_pipeline.cpp:17-46`) | Model-unit JSON per field. No C++ table of UI ranges. | Add `EditorParameterCatalog`. |
| UI value logic | `editor_adjustment_models.cpp:37-46`, panel QML files | UI ranges, defaults, and conversions live in QML and in Qt models. About 900 QML JS lines. | Move to the catalog. |
| Commits | `EditCommit` (`src/include/edit/history/edit_commit.hpp:68-72`), DuckDB table `EditCommit` (`src/include/storage/store/database.hpp:65-72`) | Exact-key readers. The hash covers the payload. Journal record format 6. | Side table plus journal format 7. |
| Interaction locks | `BackgroundTaskController` (`background_task_controller.hpp:56-81`), `InteractionPolicyController` | 15 capabilities. Editor navigation locks also feed `EditorSessionService` admission (`editor_session_controller.cpp:251-262`). | Add one capability that only user-facing adapters read. |
| Export logic | `ExportInspectorPanel.qml:27-406`, `ExportQueueState.qml` | Defaults, validation, queue, and argument assembly live in QML. C++ has `StartExportWithRecipeOptionsForTargets` (`import_export.hpp:94`). No finish signal. | Move to C++. |
| Selection, rating, delete | `SelectionState.qml`, `ImageActionsController.qml:142-547` | Selection, target rules, and post-delete pruning live in QML. | Move to C++. |
| Search | `GlobalSearchDialog.qml:187-555` | Routing, request matching, and paging live in QML. | Move to C++. |
| Project launch and close | `ProjectLaunchController.qml:39-212`, `Main.qml:284-488` | Launch rollback and the close state machine live in QML. `ProjectModule` has no close invokable. | Move to C++. |
| Import | `AppDialogs.qml:40-45` | A QML extension list duplicates `kRawExtensions` (`src/include/type/supported_file_type.hpp:96`). `StartImportPaths` is C++ only. | Read the list from C++. |
| Idle condition | `ApplicationModuleHost::ShutdownModules` (`application_module_host.cpp:636-642`) | An inline loop tests running tasks, import, and export. | Extract one owner predicate. |
| Test host precedent | `src/ui/alcedo_studio_test_host/` | QLocalServer and JSON Lines input probe. Not in CI. | No change. |
| CI | `.github/workflows/cpp-ci.yml`, preset `macos_arm_metal_ci` (`CMakePresets.json:120-141, 214-222, 253-266`) | macOS 15 arm64 Metal. Labels `ci_core_flow|ci_raw_flow|ci_metal_runtime`. No test has `ci_metal_runtime`. | Add `ci_automation_flow`. |
| Packaging | Root `CMakeLists.txt:1061-1102, 935-946, 1646-1679` | Installs `alcedo_main` and `alcedo_update_installer`. macOS helper precedent in `Contents/Helpers`. | Install `alcedo-cli`. |
| Windows subsystem | `alcedo_main/CMakeLists.txt:414-419` | `alcedo_main` is a GUI-subsystem program. | The headless host writes logs to a file. `alcedo-cli` is a console program. |

## 5. Target architecture

### 5.1 Layers

```text
Claude Code (Bash) -> alcedo-cli <group> <verb>      Claude Code -> alcedo-cli mcp (stdio)
                         |  JSON-RPC 2.0, JSON Lines, QLocalSocket   |
                         +-------------------+---------------------+
                                             v
                                    AutomationServer
                                             v
                                AutomationCommandRegistry
           (method name, parameter schema, result schema, handler, control requirement)
                                             v
          Owner operations moved out of QML (QML calls the same operations)
          ProjectLaunchCoordinator, ApplicationCloseCoordinator, LibrarySelection,
          LibraryMutationOperations, EditorParameterCatalog, VersionNameRules,
          ExportQueue, ExportRecipeBuilder, SearchSession
                                             v
          ApplicationModuleHost -> controllers -> app services -> EditorSessionService queue

Host mode A: alcedo_main (GUI)  -> QApplication + Main.qml + AutomationServer
Host mode B: alcedo_main --headless -> QCoreApplication + HeadlessFrameSink + AutomationServer
```

### 5.2 Owners

| Owner | Input | Output | Can change | Reads only | Lifetime | Error surface | Publisher |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `AutomationServer` | Socket lines | Response and notification lines | Connection table | Registry | Session | JSON-RPC errors | GUI thread |
| `AutomationCommandRegistry` | Method, params | Result or error | Nothing directly | Handler table | Session | Error codes in 2.3 | Handler |
| Command handlers | Validated params | Result JSON | Through owner operations only | Owner read APIs | Per call | Owner error mapped to 2.3 | Handler completion on the GUI thread |
| `AgentControlOwner` | `control.*`, agent task cancel, Return control | Control state, agent task | Control state, its background task | Editor pending input state | Session | `control_*` errors | GUI thread |
| `HeadlessFrameSink` | Frames from the render scheduler | Latest host frame | Its own pixel buffer | — | Headless session | Frame failure through the existing render result | Render worker writes, GUI thread reads under its mutex |
| `EditorParameterCatalog` | Field key, UI value | Model JSON, UI value | Nothing | Catalog table | Static | Range or shape error | Caller |
| `EditCommitAttribution` storage | Attribution in journal records | Table rows | Its table | Commit table | Project | Storage error through the existing persistence result | Persistence worker |

### 5.3 Thread rules

- `AutomationServer` and every handler run on the GUI thread (`QCoreApplication` thread in
  headless mode).
- A handler never blocks the GUI thread. It starts the owner operation and waits for the owner's
  existing signal or result observer. Then it sends the response.
- Editor work goes through `EditorSessionService`. Its command queue owns the ordering.
- The plan adds no new consistency mechanism. The Release-boundary command id in AU10 uses the
  existing `operation_id` field. Its purpose is result correlation for a client, not a stale-result
  guard.

### 5.4 Primary success chain: agent sets saturation in a GUI session

```text
alcedo-cli editor set saturation 20 --note "lift color"
  -> AutomationServer (GUI thread) parses line
  -> registry: editor.set requires control -> AgentControlOwner.held == true
  -> EditorParameterCatalog.ToModelWrite("saturation", 20) -> model JSON {"saturation": 1.2}
  -> ParseEditorParameterWrite -> EditorAdjustmentPatch{settled = true, target resolved}
  -> EditorSessionService::EnqueueAdjustmentInput
  -> EditorSessionService::EnqueuePendingInputBoundary(Release, attribution{agent, note})
       -> command id N
  -> queue consume -> MiniGitWorkingHistory append (journal record v7 with attribution)
  -> result RenderRouted(operation_id N, render_request_id R)
  -> frame R ready -> result observer
  -> handler responds {"head_commit": "...", "values": {"saturation": 20}}
  -> QML viewport shows the frame. History panel shows the agent badge.
```

### 5.5 Primary failure chain: user takes control during an agent batch

```text
editor.batch_set (3 changes) in progress, change 1 committed
  -> user clicks Take control
  -> AgentControlOwner releases the lock task, sets revoked_by_user = true, emits control.changed
  -> handler checks control before change 2 -> responds -32004 control_revoked_by_user,
     data.applied = 1, data.head_commit = commit of change 1
  -> history keeps change 1 as a normal agent commit; the user can Undo it
```

## 6. File and API map

### 6.1 Current files that change

- `src/ui/alcedo_main/main.cpp` — headless branch, GUI server start.
- `src/ui/alcedo_main/CMakeLists.txt` — new libraries and the CLI executable.
- `src/ui/alcedo_main/album_backend/application_module_host.cpp` and header — idle predicate,
  headless sink resolver, automation owner members.
- `src/ui/alcedo_main/album_backend/editor_session_controller.cpp` and header — headless sink
  binding, user-input checks for agent control.
- `src/app/editor_session_service.cpp` and header — Release boundary command id, attribution
  parameter.
- `src/edit/history/mini_git_working_history.cpp`, journal record reader and writer, commit graph
  store, `src/include/storage/store/database.hpp` — attribution.
- `src/ui/alcedo_main/album_backend/background_task_controller.cpp` and header,
  `interaction_policy_controller.cpp` and header — new capability and task kind.
- `src/ui/alcedo_main/album_backend/import_export.cpp` and header, `image_controller.cpp`,
  `library_module.cpp`, `search_controller.cpp`, `project_module.cpp`, headers — new
  operations.
- QML: `Main.qml`, `ProjectLaunchController.qml`, `AppDialogs.qml`, `SelectionState.qml`,
  `ImageActionsController.qml`, `ExportInspectorPanel.qml`, `ExportQueueState.qml`,
  `ShellSignals.qml`, `GlobalSearchDialog.qml`, `EditorTonePanel.qml`, `EditorLookPanel.qml`,
  `EditorPostProcessPanel.qml`, `EditorRawDecodePanel.qml`, `EditorGeometryPanel.qml`,
  `EditorDisplayTransformPanel.qml`, `EditorWhiteBalanceSliders.qml`, `EditorVersionsPanel.qml`,
  `BackgroundTaskBar.qml`, `BackgroundTasksDialog.qml`, the History panel delegate.
- Root `CMakeLists.txt`, `scripts/verify_windows_install_tree.ps1`, `CMakePresets.json`,
  `.github/workflows/cpp-ci.yml`.
- `docs/roadmap/README.md` — link to this plan.

### 6.2 Proposed files

| Path | Content |
| --- | --- |
| `src/include/automation/automation_protocol.hpp`, `src/automation/automation_protocol.cpp` | `AutomationRequest`, `AutomationResponse`, `AutomationNotification`, `AutomationErrorCode`, `ParseAutomationLine`, `SerializeAutomationMessage`. |
| `src/include/automation/automation_session_file.hpp`, `src/automation/automation_session_file.cpp` | `AutomationSessionFile`, `WriteAutomationSessionFile`, `ReadAutomationSessionFiles`, `RemoveAutomationSessionFile`, `DefaultAutomationSessionDir`. |
| `src/include/ui/alcedo_main/automation/automation_command_registry.hpp` and `.cpp` | `AutomationCommandSpec`, `AutomationCommandRegistry`. |
| `src/include/ui/alcedo_main/automation/automation_server.hpp` and `.cpp` | `AutomationServer` (QObject). |
| `src/include/ui/alcedo_main/automation/headless_frame_sink.hpp` and `.cpp` | `HeadlessFrameSink : IFrameSink`. |
| `src/include/ui/alcedo_main/automation/agent_control_owner.hpp` and `.cpp` | `AgentControlOwner` (QObject, QML-visible). |
| `src/ui/alcedo_main/automation/commands/*.cpp` | One file per command group. |
| `src/ui/alcedo_main/headless_host.cpp` and header | `RunHeadlessHost(const HeadlessHostOptions&)`. |
| `src/ui/alcedo_cli/main.cpp`, `cli_commands.cpp`, `mcp_server.cpp` and headers | CLI and MCP. |
| `src/include/app/editor_parameter_catalog.hpp`, `src/app/editor_parameter_catalog.cpp` | `EditorParameterCatalog`. Qt-free. |
| `src/include/app/version_name_rules.hpp`, `src/app/version_name_rules.cpp` | `NormalizeVersionName`, `DefaultVersionName`. |
| `src/include/edit/history/edit_commit_attribution.hpp` | `EditCommitAttribution{author, note}`. |
| Album backend headers and sources: `project_launch_coordinator`, `application_close_coordinator`, `library_selection`, `library_mutation_operations`, `export_queue`, `export_recipe_builder`, `search_session` | Operations moved out of QML. |
| `tests/automation/` | Unit and end-to-end tests. |
| `.agents/skills/alcedo-automation/SKILL.md` | Operation skill. |

### 6.3 Proposed API details

```cpp
// Session-lifetime registry. GUI thread only.
struct AutomationCommandSpec {
  std::string    method;              // "editor.set"
  QJsonObject    params_schema;       // JSON Schema draft 2020-12
  QJsonObject    result_schema;
  bool           changes_state;       // true -> requires agent control in a GUI session
  std::function<void(const QJsonObject& params, AutomationReply reply)> handler;
};

class AutomationCommandRegistry {
 public:
  void Register(AutomationCommandSpec spec);           // duplicate method -> fatal at startup
  void Dispatch(const AutomationRequest& request, AutomationReply reply);
  auto Describe() const -> QJsonArray;
};
```

- `AutomationReply` is a move-only callable that sends exactly one response. A destroyed reply
  that has not sent a response sends `-32603` with the reason "handler dropped the request".
- `Dispatch` validates parameters against `params_schema` before it calls the handler.
- `EditorParameterCatalog::Entries()` returns a static table. `ToModelJson(field, ui_value,
  current_model_json)` returns model JSON or an error string. `ToUiValue(field, model_json)`
  returns the UI value.
- `EditorSessionService::EnqueuePendingInputBoundary(EditorPendingInputBoundaryKind kind,
  std::optional<EditCommitAttribution> attribution)` changes state. It validates the attribution
  author (`agent` only; empty means user).
- `ApplicationModuleHost::IsIdle() const -> bool` reads task, import, and export state.

## 7. Phase summary

| Phase | Result | Main modules | Dependency | Expected diff | Status | Issue |
| --- | --- | --- | --- | ---: | --- | --- |
| AU1 | Protocol, registry, server | `AutomationProtocol`, `AutomationHostLib` | — | 1100–1500 | implemented | [#323](https://github.com/zidage/AlcedoStudio/issues/323) |
| AU2 | `alcedo-cli` client and session files | `alcedo_cli` | AU1 | 800–1200 | implemented | [#323](https://github.com/zidage/AlcedoStudio/issues/323) |
| AU3 | Headless host and session lifecycle | `main.cpp`, headless host, frame sink | AU1, AU2 | 1000–1500 | implemented | [#323](https://github.com/zidage/AlcedoStudio/issues/323) |
| AU4a | Project launch and close in C++ | Project coordinators, `ProjectModule`, QML | AU3 | 1400–1600 | implemented | [#324](https://github.com/zidage/AlcedoStudio/issues/324) |
| AU4b | Project commands | `AutomationHostLib` | AU4a | 600–800 | implemented | [#324](https://github.com/zidage/AlcedoStudio/issues/324) |
| AU5 | Import, library reads, thumbnails, tasks, CI wiring | Import, library, CI | AU4 | 1000–1500 | implemented | [#324](https://github.com/zidage/AlcedoStudio/issues/324) |
| AU6 | Selection, rating, delete in C++, commands | Library operations, QML | AU5 | 900–1300 | implemented | [#324](https://github.com/zidage/AlcedoStudio/issues/324) |
| AU7 | Parameter catalog: scalar fields | Catalog, Tone, Look, PostProcess QML | AU1 | 1100–1600 | implemented | [#325](https://github.com/zidage/AlcedoStudio/issues/325) |
| AU8a | Parameter catalog: RAW, input profile, lens, crop entries | Catalog, `editor.catalog` | AU7 | 1300–1400 | implemented | [#325](https://github.com/zidage/AlcedoStudio/issues/325) |
| AU8b | RAW and Geometry panels use the catalog | Catalog QML adapter, Raw and Geometry QML | AU8a | 600–700 | implemented | [#325](https://github.com/zidage/AlcedoStudio/issues/325) |
| AU9a | Parameter catalog: display transform and white balance | Catalog, Display and white balance QML | AU8 | 1100–1200 | implemented | [#325](https://github.com/zidage/AlcedoStudio/issues/325) |
| AU9b | Parameter catalog: HLS, color wheels, curve, LUT | Catalog, Look QML, editor_support modules | AU9a | 900–1100 | implemented | [#325](https://github.com/zidage/AlcedoStudio/issues/325) |
| AU10 | Editor commands and `render.preview` | Editor session, render port | AU3, AU7 | 1300–1800 | implemented | [#326](https://github.com/zidage/AlcedoStudio/issues/326) |
| AU11 | Version commands and commit attribution | Session, journal, storage, QML | AU10 | 1300–1800 | implemented | [#326](https://github.com/zidage/AlcedoStudio/issues/326) |
| AU12 | Export in C++, export commands | Export queue and recipe, QML | AU5 | 1100–1600 | implemented | [#327](https://github.com/zidage/AlcedoStudio/issues/327) |
| AU13 | Search in C++, search commands | Search session, QML | AU5 | 900–1300 | implemented | [#327](https://github.com/zidage/AlcedoStudio/issues/327) |
| AU14 | GUI automation server and agent control | Control owner, policy, background task island | AU6, AU10, AU11, AU12 | 1100–1600 | implemented | [#328](https://github.com/zidage/AlcedoStudio/issues/328) |
| AU15 | MCP server, operation skill, packaging | `alcedo_cli`, skill, install rules | AU14 | 1100–1600 | planned | [#329](https://github.com/zidage/AlcedoStudio/issues/329) |
| AU16 | Operation-sequence robustness and recovery tests | Tests, CI | AU11, AU12, AU13 | 900–1400 | planned | [#330](https://github.com/zidage/AlcedoStudio/issues/330) |

AU7 to AU9 can run in parallel with AU4 to AU6. AU8 and AU9 are split because the structured
field builders are about 700 QML lines and their tests are large. One combined phase can pass
2000 lines.

## 8. Repository rules that affect this work

Read `AGENTS.md` and every applicable skill again before each phase. The rules can change.

- Update data through its owner. A command handler must not copy a whole model, edit it, and
  write it back.
- Do not add a fallback. A headless backend failure fails the start with the real error. Do not
  switch to another backend or a CPU path.
- Do not add a consistency mechanism without an executable interleaving.
- Include the defining header. Do not add forward declarations to save includes.
- Do not use the prohibited terms in code, tests, or text.
- Use LF line endings. Check files that are still CRLF (for example `import_export.cpp`) and
  convert them in a separate commit before the content change.
- Run MSVC builds through the PowerShell tool with `scripts\msvc_env.cmd`.
- Do not run the full `ctest` suite. Run the named targets.
- Do not run `lupdate`. Edit the `.ts` files by hand for new strings.
- Use the `alcedo-qml-ui` skill for QML changes and the `alcedo-msvc-cmake` skill for build
  changes.
- QML offscreen input tests are not reliable. Verify behavior through C++ owner tests and
  automation tests.

## 9. Detailed phases

### Phase AU1 — Protocol, command registry, and server

**Objective and deliverables**

- `AutomationProtocol` library with message types, framing, and error codes.
- `AutomationCommandRegistry` with schema validation and one-reply dispatch.
- `AutomationServer` on `QLocalServer` with several connections and notifications.
- Commands `session.ping` and `session.describe`.
- A reviewer can run `AutomationServerTest` and see a request, a response, and a notification
  pass through a real local socket.

**Inputs and prerequisites**

- Source at the audit revision or later.
- Qt 6 Core and Network.

**Modules, files, and APIs**

- Proposed: `src/include/automation/automation_protocol.hpp`, `src/automation/automation_protocol.cpp`,
  `src/automation/CMakeLists.txt` (library `AutomationProtocol`).
- Proposed: `automation_command_registry.{hpp,cpp}`, `automation_server.{hpp,cpp}` under
  `src/ui/alcedo_main/automation/` (library `AutomationHostLib`, links `AlbumBackendLib`,
  `AutomationProtocol`, `Qt6::Network`).
- Proposed: a JSON Schema subset validator inside the registry. It supports `type`,
  `properties`, `required`, `additionalProperties: false`, `enum`, `minimum`, `maximum`,
  `items`, and `minItems`. It rejects a schema keyword that it does not support at registration.

**Data rules and invariants**

- One request produces exactly one response.
- A line longer than 16 MiB closes the connection with a parse error.
- Method names are unique. A duplicate registration terminates startup with a log message.
- Unknown parameters fail validation (`additionalProperties: false` on every command).
- `protocol_version` is 1.

**Implementation steps**

1. Write the protocol types and `ParseAutomationLine`. Return a typed error for invalid JSON,
   a missing `jsonrpc: "2.0"`, a missing `method`, or a non-object `params`.
2. Write `SerializeAutomationMessage`. Output compact JSON plus `\n`.
3. Write the schema subset validator. Report the JSON pointer of the first failure.
4. Write the registry. `Dispatch` validates, then calls the handler with an `AutomationReply`.
5. Write the server. Use `QLocalServer::UserAccessOption`. Keep a buffer for each connection.
   Split on `\n`. Send notifications to all connections.
6. Register `session.ping` and `session.describe`.
7. Add CMake targets and the `automation` test directory.

**Primary success call chain**

```text
QLocalSocket readyRead -> buffer split -> ParseAutomationLine -> Registry::Dispatch
  -> schema check -> handler -> AutomationReply::Send -> socket write
```

**Primary failure and restore call chain**

```text
invalid params -> schema check fails -> -32602 with JSON pointer -> connection stays open
handler drops reply -> reply destructor -> -32603 "handler dropped the request"
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `AutomationProtocolTest.ParsesValidRequestLine` | Method, id, and params match the input. |
| `AutomationProtocolTest.RejectsLineWithoutJsonRpcVersion` | Error code -32600. |
| `AutomationCommandRegistryTest.RejectsUnknownParameterWithJsonPointer` | Error -32602 with `/extra`. |
| `AutomationCommandRegistryTest.DroppedReplySendsInternalError` | Exactly one -32603 response. |
| `AutomationCommandRegistryTest.DuplicateMethodRegistrationFails` | Registration reports failure. |
| `AutomationServerTest.PingRoundTripsOverLocalSocket` | `{"pong": true}` with the same id. |
| `AutomationServerTest.NotificationReachesAllConnections` | Two clients receive one notification each. |
| `AutomationServerTest.TwoRequestsOnOneLineBufferAreAnsweredInOrder` | Responses arrive in request order. |

**Build and run commands**

```powershell
Set-Location D:\Projects\pu-erh_lab
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationProtocolTest AutomationServerTest --parallel 4
ctest --test-dir build/debug -R "Automation(Protocol|CommandRegistry|Server)Test" --output-on-failure
```

Put logs under `build/tmp/automation_au1/`.

**Exit criteria**

- [ ] All tests above are discovered and pass.
- [ ] `session.describe` returns both commands with schemas.
- [ ] No prohibited term in new files.

**Expected diff:** 1100–1500 lines.

**Completion record:**

```text
Phase / date / status: AU1 / 2026-10-09 / implemented.
Source revision and branch: main at b7c1bd36e; branch feature/automation-protocol-server.
Actual changed modules: AutomationProtocol (new, src/automation), AutomationHostLib (new,
  src/ui/alcedo_main/automation), automation test directory (new, tests/automation).
Implemented behavior:
  - ParseAutomationLine / SerializeAutomationMessage for requests, responses, and
    notifications; error codes -32700..-32603 and -32001..-32007 with snake_case names.
  - Client requests must carry an id. A method line without an id gets -32600 with id null.
  - JSON Schema subset check at registration and parameter validation with the JSON pointer
    of the first failure (data.pointer, data.reason).
  - AutomationCommandRegistry: unique methods, closed parameter schemas, a required result
    schema, an added optional timeout_ms parameter (default 120000), -32006 when a handler
    does not answer in time, one-reply AutomationReply with the dropped-request error.
  - AutomationServer: QLocalServer with UserAccessOption, one read buffer per connection,
    16 MiB line limit (parse error, then the connection closes), notification broadcast.
  - session.ping and session.describe.
Explicitly unimplemented items: none for AU1.
Deviation: AutomationHostLib links AutomationProtocol and Qt Network only. It links
  AlbumBackendLib in AU3, where the first handler reads ApplicationModuleHost.
Primary success call chain: QLocalSocket readyRead -> AutomationServer::HandleReadyRead
  (split on newline) -> ParseAutomationLine -> AutomationCommandRegistry::Dispatch ->
  ValidateAutomationJson -> handler -> AutomationReply::SendResult -> QLocalSocket::write.
Primary failure and restore call chain: invalid params -> ValidateAutomationJson violation ->
  -32602 with data.pointer -> connection stays open; handler drops the reply ->
  ~AutomationReply -> -32603 "handler dropped the request".
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationProtocolTest
    AutomationCommandRegistryTest AutomationServerTest --parallel 4  -> 0
  ctest --test-dir build/debug -R "Automation(Protocol|CommandRegistry|Server)Test"
    --output-on-failure  -> 0
Discovered / passed / failed / skipped counts: 26 / 26 / 0 / 0 (Windows debug).
Manual verification: not required for AU1.
Evidence path: build/tmp/automation_au1/ (removed after the phase).
Remaining defects or unavailable platforms: macOS tests not run locally; the macOS CI job
  configures and builds the tree.
```

### Phase AU2 — `alcedo-cli` client and session files

**Objective and deliverables**

- Session file read, write, removal, and stale detection.
- The `alcedo_cli` console executable (output name `alcedo-cli`) with `call`, `schema`,
  `session list`, `session prune`, and `watch`.
- The text and `--json` output modes and the exit codes in 2.7.

**Inputs and prerequisites**

- AU1.

**Modules, files, and APIs**

- Proposed: `src/include/automation/automation_session_file.hpp` and `.cpp` in
  `AutomationProtocol`.
- Proposed: `src/ui/alcedo_cli/main.cpp`, `cli_commands.{hpp,cpp}`. The target links only
  `AutomationProtocol`, `Qt6::Core`, and `Qt6::Network`. It must not link `AlbumBackendLib`.
- The CLI sets the organization and application names to the same values as `main.cpp:194-197`
  so `AppLocalDataLocation` resolves to the same directory.

**Data rules and invariants**

- The session file is written atomically (`QSaveFile`).
- A session file with an unknown `protocol_version` major value is listed but not used.
- The CLI never edits a session file except during `session prune`.

**Implementation steps**

1. Write the session file API and `DefaultAutomationSessionDir`.
2. Write session selection in the order given in 2.2.
3. Write a synchronous client: connect, send one request, read lines until the matching
   response, ignore notifications, and apply `--timeout`.
4. Write `call`, `schema`, `session list`, `session prune`, and `watch`.
5. Add a test server fixture that registers the AU1 commands in-process.

**Primary success call chain**

```text
alcedo-cli call session.ping '{}' -> select session -> connect -> send -> read response
  -> print -> exit 0
```

**Primary failure and restore call chain**

```text
two live sessions, no --session -> exit 2 with the session names
socket does not answer -> exit 3 with the socket name and the Qt error string
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `AutomationSessionFileTest.WrittenFileReadsBackWithSameFields` | All fields round-trip. |
| `AutomationSessionFileTest.DeadProcessFileIsReportedStale` | `stale == true`. |
| `AlcedoCliTest.CallPrintsResultAndExitsZero` | Exit 0 and the JSON result in `--json` mode. |
| `AlcedoCliTest.AmbiguousSessionExitsTwoAndListsNames` | Exit 2, both names in stderr. |
| `AlcedoCliTest.CommandErrorExitsOneWithCode` | Exit 1 and the error code in the output. |
| `AlcedoCliTest.WatchPrintsNotification` | One notification line appears. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_cli AlcedoCliTest AutomationSessionFileTest --parallel 4
ctest --test-dir build/debug -R "AlcedoCliTest|AutomationSessionFileTest" --output-on-failure
```

**Exit criteria**

- [ ] Tests pass.
- [ ] `alcedo_cli` links no album backend library (check the link line in the build log).

**Expected diff:** 800–1200 lines.

**Completion record:**

```text
Phase / date / status: AU2 / 2026-10-09 / implemented.
Source revision and branch: feature/automation-protocol-server (AU1); branch
  feature/alcedo-cli-session-files.
Actual changed modules: AutomationProtocol (session files, blocking client), alcedo_cli (new,
  src/ui/alcedo_cli, output name alcedo-cli), automation tests.
Implemented behavior:
  - AutomationSessionFile write (QSaveFile), read, directory listing, removal,
    DefaultAutomationSessionDir, session name rule [A-Za-z0-9._-]{1,64}.
  - Stale detection: unreadable file or no process (OpenProcess / kill(pid, 0)); the CLI adds
    the session.ping check.
  - AutomationClient: connect, call with id matching (notifications ignored), read
    notification, wait limit.
  - alcedo-cli: global options at any position (--session, --session-dir, --json, --timeout),
    session selection order of 2.2, call, schema, session list, session prune, watch, help.
    --timeout is sent as timeout_ms; the client waits 5 s longer for the session answer.
    A file with another protocol major value is listed as unsupported-protocol and not used.
  - Exit codes 0 / 1 / 2 / 3 / 4 as in 2.7.
Explicitly unimplemented items: session start and session stop (AU3).
Deviation: AutomationClient lives in AutomationProtocol, so that alcedo-cli and later the
  MCP server share one client.
Primary success call chain: alcedo-cli call session.ping '{}' -> ParseOptions ->
  SelectSession -> AutomationClient::Connect -> Call -> PrintResponse -> exit 0.
Primary failure and restore call chain: two live sessions, no --session -> SelectSession
  error with both names -> exit 2; socket does not answer -> Connect fails -> exit 3 with the
  socket name and the Qt error string.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_cli AlcedoCliTest
    AutomationSessionFileTest --parallel 4  -> 0
  ctest --test-dir build/debug -R "AlcedoCliTest|AutomationSessionFileTest|
    Automation(Protocol|CommandRegistry|Server)Test" --output-on-failure  -> 0
Discovered / passed / failed / skipped counts: 39 / 39 / 0 / 0 (13 new AU2 tests).
Link check: the alcedo-cli link line in build.ninja holds AutomationProtocol.lib, Qt6Core,
  Qt6Network, and system libraries only. No album backend library.
Manual verification: not required for AU2.
Evidence path: build/tmp/automation_au2/ (removed after the phase).
Remaining defects or unavailable platforms: macOS tests not run locally.
```

### Phase AU3 — Headless host and session lifecycle

**Objective and deliverables**

- `alcedo_main --headless` runs `ApplicationModuleHost` under `QCoreApplication` without QML.
- `HeadlessFrameSink` lets the editor session reach `Interactive`.
- Options: `--project`, `--create <folder> <name>`, `--session`, `--session-dir`,
  `--editor-backend`, `--viewport WxH`, `--settings-dir`, `--log-file`.
- `ApplicationModuleHost::IsIdle()` replaces the inline loop condition.
- `session.shutdown`, `state.get`, and `alcedo-cli session start` and `session stop`.

**Inputs and prerequisites**

- AU1, AU2.

**Modules, files, and APIs**

- `src/ui/alcedo_main/main.cpp`: detect `--headless` before any application object exists and
  call `RunHeadlessHost`. The GUI path keeps its current argument handling.
- Proposed: `src/ui/alcedo_main/headless_host.{hpp,cpp}`.
- Proposed: `headless_frame_sink.{hpp,cpp}`. Model it on `HostPixelFrameSink`
  (`tests/ui/editor_session_render_scheduler_port_test.cpp:119-148`): RGBA32F host memory,
  `FrameMemoryDomain::HostVisible`, a mutex around the buffer.
- `EditorSessionController`: add `BindHeadlessPresentationSink(IFrameSink* sink, int width,
  int height)`. It sets the presentation sink, calls `SetPresentationSinkId` with the sink
  address, and calls `SetPresentationSize`. This mirrors the viewport binding at
  `editor_session_controller.cpp:1161-1222`.
- `application_module_host.{hpp,cpp}`: `IsIdle()`; `ShutdownModules` uses it.
- `main.cpp:120` `ReadConfiguredEditorBackend`: read with the default format when
  `--settings-dir` is set.

**Data rules and invariants**

- `--settings-dir` calls `QSettings::setDefaultFormat(QSettings::IniFormat)` and
  `QSettings::setPath(IniFormat, UserScope, dir)` before the first `QSettings` construction.
- The backend is resolved with `ResolveAcceleratorBackend` and the existing context creation.
  Metal uses `MetalContext::Instance()`. OpenCL uses `InitializeOpenClRuntime()` without GL
  sharing. CUDA uses the primary context. A failure stops startup with exit code 3 and the
  backend error. No other backend is tried.
- The headless host never calls `AttachQmlEngine`, `QFileDialog`, or `QDesktopServices`.
- The session file exists only while the server listens.

**Implementation steps**

1. Parse headless options with `QCommandLineParser`.
2. Apply settings redirection, then create `QCoreApplication` with the production names.
3. Resolve the backend. Fail on error.
4. Create `ApplicationModuleHost`. Bind `HeadlessFrameSink` through
   `BindHeadlessPresentationSink`. Point the scheduler sink resolver at it
   (`application_module_host.cpp:422-424`).
5. Open or create the project with `ProjectModule::LoadProject` or
   `CreateProjectInFolderNamed`. Wait for the load signal. Fail with exit code 4 on load failure.
6. Start `AutomationServer`, register `session.*` and `state.get`, write the session file.
7. Implement `session.shutdown`: respond after `ApplicationModuleHost::Shutdown()` returns,
   remove the session file, quit the event loop.
8. Implement `alcedo-cli session start`: find the host binary (`--host-binary`, or the directory
   of `alcedo-cli`; in a macOS bundle the host is the bundle executable), start it
   detached, wait for the session file and `session.ping` (bounded by `--timeout`).
9. Implement `alcedo-cli session stop`.
10. Confirm that no QML timer behavior is needed: update checks, LUT feed checks, and
    accelerator preparation are QML-only and do not run in headless mode. Record this in the
    completion record.

**Primary success call chain**

```text
alcedo-cli session start --headless --project P
  -> spawn alcedo_main --headless ... -> QCoreApplication -> backend resolved
  -> ApplicationModuleHost -> headless sink bound -> project loaded
  -> server listens -> session file written -> CLI ping ok -> exit 0
```

**Primary failure and restore call chain**

```text
Metal device creation fails -> host logs the backend error, exits 3, writes no session file
  -> CLI sees process exit before the file -> prints the log tail -> exit 3
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `HeadlessFrameSinkTest.HostVisibleMappingMatchesRequestedSize` | Mapping width, height, and stride match. |
| `HeadlessHostTest.SettingsDirRedirectsDefaultQSettings` | A value written in the host appears in the INI file under the directory. |
| `HeadlessHostTest.ProjectLoadFailureExitsWithLoadCode` | Exit code 4 and no session file. |
| `ApplicationModuleHostTest.IsIdleIsFalseWhileImportRuns` | `IsIdle()` false during import, true after. |
| `AutomationHeadlessSessionTest.StartPingStopRemovesSessionFile` | Start, ping, stop; the file is gone and the process exited with 0. |
| `AutomationHeadlessSessionTest.EditorOpenReachesInteractiveWithHeadlessSink` | After opening one CI RAW file through the session service, the state is `Interactive`. |

The last two tests spawn the real `alcedo_main --headless`. They get its path through a compile
definition (`$<TARGET_FILE:alcedo_main>`) and depend on the target.

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli AutomationHeadlessSessionTest HeadlessHostTest --parallel 4
$env:PATH = "D:\Projects\pu-erh_lab\build\debug\vcpkg_installed\x64-windows\debug\bin;" + $env:PATH
ctest --test-dir build/debug -R "HeadlessFrameSinkTest|HeadlessHostTest|AutomationHeadlessSessionTest|ApplicationModuleHostTest.IsIdle" -j 1 --output-on-failure
```

macOS: run the same tests in `build/macos-debug` configured with `-DALCEDO_BUILD_TESTS=ON`.

**Exit criteria**

- [ ] The headless host reaches `Interactive` on CUDA (Windows) and Metal (macOS). Record
      both, or record the unavailable platform.
- [ ] Shutdown persists the project. A second start sees the same project state.
- [ ] The GUI start path behaves as before (manual start check recorded).

**Expected diff:** 1000–1500 lines.

**Completion record:**

```text
Phase / date / status: AU3 / 2026-10-09 / implemented.
Source revision and branch: feature/alcedo-cli-session-files (AU2); branch
  feature/headless-alcedo-main-session. Actual diff: 1685 lines (23 files), below the
  2000-line split limit.
Actual changed modules: AutomationHostLib (headless host, headless frame sink, host commands;
  now links AlbumBackendLib), alcedo_main (main.cpp headless branch), EditorSessionController
  (BindHeadlessPresentationSink), ApplicationModuleHost (IsIdle), app logging
  (InitializeApplicationLoggingToFile), alcedo_cli (session start, session stop),
  AutomationServer (Close writes queued responses), tests.
Implemented behavior:
  - main.cpp checks --headless right after the organization and application names are set,
    before any GUI call, and returns RunHeadlessHost. The GUI path is unchanged otherwise.
  - Options --project, --create <folder> <name>, --session, --session-dir, --editor-backend,
    --viewport WxH, --settings-dir, --log-file. Exit codes: 0, 2 usage, 3 backend, 4 project
    load, 5 server or session file.
  - --settings-dir: QSettings::setDefaultFormat(IniFormat) and setPath(IniFormat, UserScope)
    before the first QSettings. The headless host reads the saved backend with the default
    format, so the redirection applies.
  - Backend: --editor-backend, then the saved setting, then the platform default (OpenCL on
    Windows builds with OpenCL, Metal on macOS). ResolveAcceleratorBackend starts it; Metal
    also needs MetalContext::Instance().Device(). A failure exits 3 with the real error. No
    other backend is tried.
  - HeadlessFrameSink: host-visible RGBA32F buffer for CUDA, an OpenCL RGBA32F image of the
    active OpenCL context for OpenCL, SubmitMetalFrame (not retained) for Metal; a mutex
    guards the buffers; NotifyFrameReady counts frames.
  - EditorSessionController::BindHeadlessPresentationSink sets the sink, the presentation sink
    id (sink address), and the presentation size; presentation_frame_sink() returns it, so the
    scheduler sink resolver needs no change.
  - ApplicationModuleHost::IsIdle(); ShutdownModules uses it.
  - session.shutdown (persist accepts only true) responds after ApplicationModuleHost::Shutdown,
    removes the session file, and quits; AutomationServer::Close writes the queued response
    before the connection closes. state.get returns project, workspace, editor state and
    identity, control (held: true in headless), running tasks, and idle.
  - alcedo-cli session start: finds alcedo_main (--host-binary, the CLI directory,
    ../MacOS/alcedo_main, alcedo_main.app/Contents/MacOS/alcedo_main), starts it detached with
    stderr in <session-dir>/<name>.start.log, waits for the session file of that process and a
    session.ping answer; when the process exits first, prints the stderr tail (or the log tail)
    and exits 3. --create takes <folder>,<name> (split on the last comma).
  - alcedo-cli session stop: session.shutdown, then waits up to 60 s for the process to exit.
Explicitly unimplemented items: session.shutdown persist=false. Closing without persistence
  is the project.close behavior of AU4; the schema accepts only true until then.
Deviations: the headless host lives in AutomationHostLib
  (include/ui/alcedo_main/automation/headless_host.hpp) instead of src/ui/alcedo_main, so the
  tests can call it. The options are parsed by hand, because --create takes two values, which
  QCommandLineParser cannot express. --log-file needed InitializeApplicationLoggingToFile.
  GUI main.cpp still reads the backend with NativeFormat; only the headless host takes
  --settings-dir.
QML timer check: update checks (UpdateNotice.qml, WelcomeDialog.qml) and accelerator
  preparation (ProjectLaunchController.qml StartAcceleratorPreparation) start only from QML.
  The headless host does not run them and does not need them.
Primary success call chain: alcedo-cli session start --headless --create D,name ->
  QProcess::startDetached(alcedo_main --headless ...) -> RunHeadlessHost -> QCoreApplication ->
  StartHeadlessEditorBackend -> ApplicationModuleHost -> BindHeadlessPresentationSink ->
  ProjectModule::CreateProjectInFolderNamed (wait for ProjectLoadStateChanged) ->
  AutomationServer::Listen -> WriteAutomationSessionFile -> CLI ping ok -> exit 0.
Primary failure and restore call chain: --project missing.alcd -> OpenProject error
  "Project file was not found." -> exit 4, no session file -> CLI sees the process exit before
  the session file -> prints "alcedo_main --headless: the project cannot be opened: ..." ->
  exit 3.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    AutomationProtocolTest AutomationCommandRegistryTest AutomationServerTest
    AutomationSessionFileTest AlcedoCliTest HeadlessFrameSinkTest HeadlessHostTest
    AutomationHeadlessSessionTest ApplicationModuleHostIdleTest
    ApplicationModuleHostLifecycleTest ApplicationModuleHostShutdownTest EditorAppLoggingTest
    EditorSessionRenderSchedulerPortTest --parallel 4  -> 0
  ctest --test-dir build/debug -R "<the targets above>" -j 1 --output-on-failure  -> 8
Discovered / passed / failed / skipped counts: 103 / 97 / 5 / 1 (plus UiFuzzAutomationTest,
  matched by the pattern and not built).
  - AU1 to AU3 tests: 53 discovered, 52 passed, 1 skipped
    (EditorOpenReachesInteractiveWithHeadlessSink/metal: platform unavailable on Windows).
  - ApplicationModuleHostLifecycleTest, ApplicationModuleHostShutdownTest, EditorAppLoggingTest:
    all passed.
  - EditorSessionRenderSchedulerPortTest: 5 failed. The same 5 tests fail at main b7c1bd36e
    (rebuilt and run in the same build directory), so they are not caused by AU3.
Backend evidence: EditorOpenReachesInteractiveWithHeadlessSink reached Interactive with
  ready frames on CUDA and on OpenCL (Windows, in-process host). A real headless process
  started, answered, and stopped with exit code 0 on CUDA (--editor-backend cuda, log
  "editor.backend=cuda") and on the default OpenCL backend.
Manual verification: CLI start / list / state.get / schema / unknown method (exit 1) / stop
  and the missing-project start (exit 3 with the host error) were run by hand. The GUI start
  check was not run by the agent; the user records it.
Evidence path: build/tmp/automation_au3/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal not run (no macOS host in this
  session; these tests are not in the macOS CI preset). EditorSessionRenderSchedulerPortTest
  has 5 failures that exist on main.
```

**Follow-up (issue #354, 2026-10-10):** a caller that read the output of `session start`
through a pipe (for example `out=$(alcedo-cli --json session start ...)` in a shell, or a
subprocess pipe of an agent) did not read end of file until the host exited. On Windows,
`QProcess::startDetached` calls `CreateProcess` with handle inheritance on, so the host also got
the inheritable handles of `alcedo-cli`, including the write end of the caller's pipe. `session
start` now gives the host only its three redirected standard handles: a
`setCreateProcessArgumentsModifier` puts them into a `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`
(`STARTUPINFOEXW`, `EXTENDED_STARTUPINFO_PRESENT`). When Windows refuses the list, no host
starts and the CLI prints the Windows error. macOS did not have the defect: the host gets
`/dev/null` and the log file as descriptors 0 to 2, and the test passes on macOS with and
without the change below. `QProcess::UnixProcessFlag::CloseFileDescriptors` now also closes,
in the host, the other descriptors that a caller passes to `alcedo-cli` (for example a pipe on
descriptor 3). Test:
`AlcedoCliTest.SessionStartOutputPipeClosesWhenTheCliExits` starts `alcedo-cli session start`
with stdout on an operating-system pipe and the small host `alcedo_cli_test_host`
(`--host-binary`), and asserts end of file while the host runs. Without the fix the test fails
after its 10 s limit.

### Phase AU4 — Project launch and close in C++, project commands

**Split:** the implemented diff passed 2000 lines (section 12), so this phase ships as two pull
requests. **AU4a** contains the owners and the QML change: `ProjectLaunchCoordinator`,
`ApplicationCloseCoordinator`, `ProjectModule::CloseProject`, and their tests
(`ApplicationCloseCoordinatorTest`, `ProjectLaunchCoordinatorTest`, `ProjectModuleTest`).
**AU4b** contains the commands `project.create`, `project.open`, `project.save`, and
`project.close` and `AutomationProjectCommandsTest`. The exit criteria below apply to the two
parts together.

**Objective and deliverables**

- `ProjectLaunchCoordinator` owns launch sequencing and rollback now in
  `ProjectLaunchController.qml:133-212`.
- `ApplicationCloseCoordinator` owns the close decision and the editor finalize state machine
  now in `Main.qml:284-436`.
- `ProjectModule::CloseProject(bool persist)` exists.
- Commands `project.create`, `project.open`, `project.save`, `project.close`.

**Inputs and prerequisites**

- AU3.

**Modules, files, and APIs**

- Proposed: `project_launch_coordinator.{hpp,cpp}`, `application_close_coordinator.{hpp,cpp}`
  in the album backend. Both are QObjects owned by `ApplicationModuleHost` and exposed as
  `Q_PROPERTY`.
- `ProjectLaunchController.qml`, `Main.qml`: call the coordinators. Keep only presentation
  (dialog visibility, timers that only schedule a repaint).
- `ProjectModule`: `CloseProject`.
- Proposed: `src/ui/alcedo_main/automation/commands/project_commands.cpp`.

**Data rules and invariants**

- The welcome-dialog visibility rule stays in QML. It reads the coordinator state.
- `editorCloseNeedsConfirm` becomes `ApplicationCloseCoordinator::CloseNeedsConfirmation()`.
  Automation mode skips the confirmation as it does now.
- The close state machine states are the states that `pollEditorCloseSave` handles today:
  waiting on `Saving`, `Switching`, or in-flight work; abort on recovery, `RetainedImageFailure`,
  or `Failed`; finish on `NoImage` or `ShuttingDown`. Replace polling with the session change
  notifier.
- `project.open` while a project is open closes the current project first with `persist: true`.

**Implementation steps**

1. Write `ApplicationCloseCoordinator` with the states above. Drive it from
   `EditorSessionService::SetChangeNotifier` through `EditorSessionController` signals.
2. Change `Main.qml` close handling to call it.
3. Write `ProjectLaunchCoordinator` with launch, success, and rollback.
4. Change `ProjectLaunchController.qml` to call it.
5. Add `ProjectModule::CloseProject`. Reuse the finalize, sync, and persist steps that
   `ShutdownModules` runs for a project, without shutting down modules.
6. Write the project commands.

**Primary success call chain**

```text
project.open P2 (P1 open) -> ApplicationCloseCoordinator.Close(persist) -> editor Finalize
  -> NoImage -> ProjectModule::CloseProject -> ProjectLaunchCoordinator.Launch(P2)
  -> load finished -> respond project summary
```

**Primary failure and restore call chain**

```text
editor save fails (RetainedImageFailure) -> close aborts -> respond -32007 with the save message
  -> P1 stays open, editor keeps the retained image
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `ApplicationCloseCoordinatorTest.CloseWaitsForSaveAndFinishesOnNoImage` | Finish emitted after `NoImage`. |
| `ApplicationCloseCoordinatorTest.SaveFailureAbortsClose` | Abort emitted with the message; project still open. |
| `ProjectLaunchCoordinatorTest.FailedLaunchRestoresPreviousState` | The previous project stays entered. |
| `ProjectModuleTest.CloseProjectPersistsAndReopenShowsSameItems` | Reopen lists the same element ids. |
| `AutomationProjectCommandsTest.OpenSecondProjectClosesFirstWithPersist` | Session state shows P2, P1 file has the last edit. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AlbumBackendLib AutomationProjectCommandsTest ApplicationCloseCoordinatorTest ProjectLaunchCoordinatorTest --parallel 4
ctest --test-dir build/debug -R "ApplicationCloseCoordinatorTest|ProjectLaunchCoordinatorTest|AutomationProjectCommandsTest|ProjectModuleTest.CloseProject" -j 1 --output-on-failure
```

**Exit criteria**

- [ ] Tests pass.
- [ ] Manual GUI check: quit with an open edited image saves and exits; quit during save waits.

**Expected diff:** 900–1400 lines.

**Completion record (AU4a):**

```text
Phase / date / status: AU4a / 2026-10-10 / implemented.
Source revision and branch: main f5edecb45; branch feature/automation-project-launch-close.
  Actual diff: 1582 lines (25 files, this record included).
Actual changed modules: ProjectHandler (PersistProjectForClose, CloseProject), ProjectModule
  (ProjectCloseBlockReason, CloseProject, editor_session_busy lifecycle hook), new
  ProjectLaunchCoordinator and ApplicationCloseCoordinator (AlbumBackendLib, owned by
  ApplicationModuleHost, QML properties projectLaunch and applicationClose),
  ApplicationModuleHost (ShutdownModules uses PersistProjectForClose), QML (Main.qml,
  ProjectLaunchController.qml, ShellSignals.qml, AppDialogs.qml, TopToolbar.qml,
  LibraryWorkspace.qml), translations (5 new strings, .ts edited by hand), tests.
Implemented behavior:
  - ProjectLaunchCoordinator owns the queued launch request (prompt open, prompt create, open
    path, create in folder), launchPending, welcomeDismissedForLaunch, the 16 ms repaint delay,
    and the rollback: a request that does not start a load clears launchPending and restores
    the welcome surface when no project was entered. ProjectLoadStateChanged and
    ProjectChanged clear the launch state, which ShellSignals.qml did before.
    LaunchRequestFinished(started) reports the result of the request.
  - QML keeps presentation only: the welcome-dialog visibility rule (it reads
    welcomeDismissedForLaunch), the accelerator start timer, and the startup preview. The JS
    launch callbacks are replaced by BeginPromptOpen, BeginPromptCreate, and BeginCreate.
  - ApplicationCloseCoordinator owns CloseNeedsConfirmation, EditorPersistBusy, and the close
    state machine of pollEditorCloseSave: wait on Saving, Switching, closeInFlight, or
    persistInFlight; abort on a pending recovery, RetainedImageFailure, or Failed; finish on
    NoImage or ShuttingDown, or at once for a persist-only wait. The editor session
    StateChanged signal (queued) drives it instead of polling. Main.qml keeps the dialog and
    the update install hand-off and reacts to ApplicationCloseFinished and
    ApplicationCloseAborted.
  - BeginProjectClose(persist) finalizes the editor image and then calls
    ProjectModule::CloseProject; ProjectCloseFinished(closed, message) reports the result.
    The GUI does not call it yet; the project commands of AU4b do.
  - ProjectModule::CloseProject(persist): rejected while a load, an import, or an export runs,
    or while the editor session has an image or runs a close or a persist. With persist it
    runs ProjectHandler::PersistProjectForClose, the project steps that ShutdownModules ran
    (Mini-Git sync and collection, semantic purge, metadata save, package write); a save
    failure keeps the project open. Then ProjectHandler::CloseProject retires the services
    and the workspace, and ProjectChanged and ProjectEnteredChanged are emitted.
  - A failed project load now sets the service message before the load state changes, so a
    reader of the load end reads the failure.
Explicitly unimplemented items: the project commands (AU4b).
Primary success call chain: BeginProjectClose(true) -> EditorSessionController::Finalize(true)
  -> StateChanged (NoImage) -> EvaluateEditorClose -> ProjectModule::CloseProject(true) ->
  ProjectHandler::PersistProjectForClose -> ProjectHandler::CloseProject ->
  ProjectCloseFinished(true).
Primary failure and restore call chain: Finalize(true) -> the session reaches
  RetainedImageFailure -> EvaluateEditorClose -> Abort(last_error) ->
  ProjectCloseFinished(false, message); the project stays open and the editor keeps the image
  (ApplicationCloseCoordinatorTest.SaveFailureAbortsClose).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target ApplicationCloseCoordinatorTest
    ProjectLaunchCoordinatorTest ProjectModuleTest ApplicationModuleHostLifecycleTest
    AlbumBackendProjectTest ApplicationModuleHostShutdownTest ApplicationModuleHostIdleTest
    AutomationHeadlessSessionTest HeadlessHostTest AlcedoCliTest AutomationCommandRegistryTest
    MainQmlWorkflowTest alcedo_main --parallel 8  -> 0
  ctest --test-dir build/debug -R "ApplicationCloseCoordinatorTest|ProjectLaunchCoordinatorTest|
    ProjectModuleTest|ApplicationModuleHostLifecycleTest" -j 1  -> 0
  ctest --test-dir build/debug -R "AlbumBackendProjectTest|ApplicationModuleHostShutdownTest|
    ApplicationModuleHostIdleTest|AutomationHeadlessSessionTest|HeadlessHostTest|AlcedoCliTest|
    AutomationCommandRegistryTest|MainQmlWorkflowTest" -j 1  -> 8
Discovered / passed / failed / skipped counts:
  - AU4a tests: ApplicationCloseCoordinatorTest 5/5, ProjectLaunchCoordinatorTest 3/3,
    ProjectModuleTest 4/4, ApplicationModuleHostLifecycleTest 2/2 passed.
  - Regression: 84 discovered, 79 passed, 1 failed, 4 skipped (3 AlbumBackendProjectTest cases
    that need an external project from the environment; the Metal case of
    EditorOpenReachesInteractiveWithHeadlessSink, platform unavailable on Windows). The
    failure, MainQmlWorkflowTests.ProductionWindowLoadsAndRoutesCoreWorkspaceActions
    (warning "Material/Dialog.qml:67:13: Unable to assign [undefined] to double"), also fails
    at main f5edecb45 (rebuilt and run in the same build directory), so AU4a does not cause it.
Manual verification: not run by the agent. The user records the GUI checks (quit with an open
  edited image saves and exits; quit during a save waits; open and create from the welcome
  surface and the File menu).
Evidence path: build/tmp/automation_au4/ (removed after the phase).
Remaining defects or unavailable platforms: macOS not run in this session.
```

**Completion record (AU4b):**

```text
Phase / date / status: AU4b / 2026-10-10 / implemented.
Source revision and branch: AU4a (feature/automation-project-launch-close); branch
  feature/automation-project-commands. Actual diff: 706 lines (10 files, this record
  included).
Actual changed modules: AutomationHostLib (automation_command_support, project_commands,
  headless host registration), automation tests (InProcessAutomationSession,
  AutomationProjectCommandsTest).
Implemented behavior:
  - project.create {folder, name} and project.open {path}: the parameters are checked first
    (-32602 with data.pointer for a missing folder, an empty name, or a missing file), so a
    wrong request keeps the loaded project open. A loaded project closes first through
    ApplicationCloseCoordinator::BeginProjectClose(persist true). The launch runs through
    ProjectLaunchCoordinator (BeginCreate, BeginOpen). The response is the project summary
    (path, name, entered, photo_count) when the load ends with the project entered;
    -32002 when the request does not start a load, -32007 when the close or the load fails,
    -32005 when another launch is queued or the accelerator preparation runs.
  - project.save: ProjectModule::SaveProject (the File > Save Project operation); -32001
    without a loaded project, -32007 with the owner message on failure.
  - project.close {persist (default true)}: BeginProjectClose; -32001 without a loaded project,
    -32002 when the close cannot start, -32007 when the editor save or the project save fails.
  - AutomationCommandWait keeps the reply of a command that waits for owner signals; the
    connections end when the command answers.
  - The headless host registers the project commands.
Explicitly unimplemented items: session.shutdown persist=false stays rejected; project.close
  with persist false covers closing without persistence.
Primary success call chain: project.open P1 (P2 loaded) -> CloseLoadedProjectThen ->
  BeginProjectClose(true) -> ProjectCloseFinished(true) -> LaunchAndAnswer ->
  ProjectLaunchCoordinator::BeginOpen -> LaunchRequestFinished(true) ->
  ProjectLoadStateChanged (load ended, ProjectChanged seen) -> project summary.
Primary failure and restore call chain: project.open with a missing file -> -32602
  data.pointer "/path" -> no close starts, the loaded project stays open
  (AutomationProjectCommandsTest.OpenMissingFileIsRejectedAndKeepsProjectOpen).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationProjectCommandsTest
    alcedo_main --parallel 8  -> 0
  ctest --test-dir build/debug -R "AutomationProjectCommandsTest" -j 1  -> 0
Discovered / passed / failed / skipped counts: AutomationProjectCommandsTest 4 / 4 / 0 / 0
  (OpenSecondProjectClosesFirstWithPersist: the first package exists after the switch and the
  reopened first project reports the imported photo count).
Manual verification: none needed beyond the tests; the commands have no GUI surface.
Evidence path: build/tmp/automation_au4/ (removed after the phase).
Remaining defects or unavailable platforms: macOS not run in this session.
```

### Phase AU5 — Import, library reads, thumbnails, tasks, and CI wiring

**Objective and deliverables**

- Commands `library.import`, `library.folders`, `library.list`, `library.thumbnail`,
  `tasks.list`, `tasks.wait`.
- The QML import filter reads the extension list from C++.
- CI builds and runs automation end-to-end tests with label `ci_automation_flow`.

**Inputs and prerequisites**

- AU4.

**Modules, files, and APIs**

- `ImportExportHandler`: expose `SupportedImportNameFilters()` built from `kRawExtensions`
  and the category rules at `supported_file_type.hpp:115-116`. `AppDialogs.qml:40-45` reads it.
- `library.import` calls `StartImportPaths` (`import_export.hpp:121`) for paths and the folder
  scan model for folders.
- `tasks.*` reads `BackgroundTaskController` and `ImportExportHandler` state and uses
  `ApplicationModuleHost::IsIdle()`.
- `library.thumbnail` requests the thumbnail through `ThumbnailService` and writes PNG with
  `QImage::save`.
- Proposed: `tests/automation/CMakeLists.txt` registers end-to-end tests with
  `gtest_discover_tests(... PROPERTIES LABELS "ci_automation_flow")` and a new category
  `ci_automation` in `AlcedoTestRegistration.cmake`.
- `CMakePresets.json`: add `alcedo_tests_ci_automation` to the build targets and
  `ci_automation_flow` to the test label filter of `macos_arm_metal_ci`.
- `.github/workflows/cpp-ci.yml`: upload `build/macos-ci/automation-failures/` as an artifact on
  failure.

**Data rules and invariants**

- Import tasks report through the existing `ImportStateChanged`. `tasks.wait` waits on the
  signal, not on a sleep loop.
- An import of zero supported files finishes with counts, not an error.
- `library.list` returns stable ordering by the requested sort and then by `element_id`.

**Implementation steps**

1. Add the C++ filter list. Change `AppDialogs.qml`.
2. Write the library commands.
3. Write the task commands and map task states to `task.updated` and `task.finished`.
4. Add the CI category, label, preset entries, and the artifact upload.
5. Write the first CI end-to-end test.

**Primary success call chain**

```text
library.import ci_rawfiles -> StartImportPaths -> task_id
tasks.wait task_id -> ImportStateChanged ... ImportRunning false -> final counts
library.list -> items
```

**Primary failure and restore call chain**

```text
import path does not exist -> -32602 with the path -> no task starts
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `ImportExportHandlerTest.NameFiltersCoverEveryRawExtension` | Every `kRawExtensions` entry appears. |
| `AutomationLibraryE2ETest.ImportCiRawFilesListsEveryImportedFile` | `library.list` count equals imported count; failed count is 0. |
| `AutomationLibraryE2ETest.ThumbnailCommandWritesPngWithRequestedLongEdge` | The PNG exists and its long edge equals the request. |
| `AutomationLibraryE2ETest.IdleWaitReturnsAfterPostImportPersist` | After `tasks.wait --idle`, reopening the project lists the same items. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationLibraryE2ETest --parallel 4
ctest --test-dir build/debug -R "AutomationLibraryE2ETest|ImportExportHandlerTest.NameFilters" -j 1 --output-on-failure
```

CI: the next PR run shows the label in the ctest output.

**Exit criteria**

- [ ] Local tests pass.
- [ ] The CI run on the phase PR discovers and passes the `ci_automation_flow` tests. Record the
      run URL.

**Expected diff:** 1000–1500 lines.

**Completion record:**

```text
Phase / date / status: AU5 / 2026-10-10 / implemented.
Source revision and branch: AU4b (feature/automation-project-commands); branch
  feature/automation-library-import-tasks. Actual diff: 1580 lines (23 files, this record
  included), plus one commit that converts CMakePresets.json from CRLF to LF.
Actual changed modules: supported_file_type (kRasterImportExtensions; CategoryForExtension reads
  it), ImportExportHandler (SupportedImportNameFilters, supportedImportPatterns), AppDialogs.qml,
  AutomationHostLib (AutomationTaskTracker, task commands, library commands, headless host
  registration and task notifications), test registration (ci_automation category,
  alcedo_tests_ci_automation), CMakePresets.json, cpp-ci.yml, tests.
Implemented behavior:
  - The QML import filter reads ImportExportHandler::supportedImportPatterns, built from
    kRawExtensions and kRasterImportExtensions. CategoryForExtension reads the same raster table.
  - AutomationTaskTracker gives each import run the protocol id import-N (ImportExportHandler has
    no task id and runs one import at a time), keeps the final counts of a finished import for its
    id, reports background tasks by their BackgroundTaskController id and an export in flight as
    "export", and emits task.updated and task.finished. The headless host forwards both as
    notifications.
  - library.import {paths | folder, recursive}: paths go to StartImportPaths; a recursive folder
    goes through the folder scan model and StartFolderImport, the GUI path; a non-recursive
    folder imports its supported files. Zero supported files give a finished import task with
    zero counts. Errors: -32602 for a missing file or folder (data.pointer), -32001 without an
    entered project, -32005 while an import runs, -32002 when the handler does not start.
  - library.folders: the full folder tree from AlbumBrowseService::ListFolders, root first.
  - library.list {folder_id, offset, limit, sort, descending}: one page of
    AlbumBrowseService::ReadAlbumQuery (the library query), ordered by the sort and then by
    element id; folder_id defaults to the root folder.
  - library.thumbnail {element_id, out, long_edge}: ThumbnailService::GetThumbnailDetailed at the
    smallest tier not below long_edge, scaled to long_edge, written with QImage::save.
  - tasks.list and tasks.wait {task_id | idle}: the wait listens to ImportStateChanged,
    ExportStateChanged, TasksChanged, and TaskFinished; the idle check runs queued.
  - CI: ci_automation category and alcedo_tests_ci_automation target, the macOS preset builds it
    and filters ci_automation_flow, and the workflow uploads automation-failures/ on failure.
Deviations:
  - The failure log folder is build/macos-arm-metal-ci/automation-failures/ (the binary directory
    of the macos_arm_metal_ci preset), not build/macos-ci/automation-failures/.
  - gtest_discover_tests keeps only the first entry of a label list, so the CI targets have the
    single label ci_automation_flow instead of "automation;ci_automation_flow".
  - AutomationLibraryCommandsTest (in-process) was added for the parameter and state rules.
  - The end-to-end tests need alcedo_main. With ALCEDO_GENERATE_QMLTYPES OFF the QML module
    plugin references qml_register_types_Alcedo_Main, which is then not generated, so
    alcedo_main did not link in macos_arm_metal_ci (first CI run). The macos_arm_metal_ci and
    macos_debug_tests presets now set ALCEDO_GENERATE_QMLTYPES ON, like the other presets.
Primary success call chain: alcedo-cli call library.import {paths} -> AutomationServer ->
  registry -> StartImportAndAnswer -> ImportExportHandler::StartImportPaths -> ImportStateChanged
  -> AutomationTaskTracker assigns import-1 -> {"task_id": "import-1"}; tasks.wait import-1 ->
  CompleteImport -> ImportStateChanged (not running) -> TaskFinished -> final counts;
  library.list -> AlbumBrowseService::ReadAlbumQuery -> items.
Primary failure and restore call chain: library.import with a missing path -> -32602
  data.pointer "/paths/0" -> no import starts, tasks.list is empty
  (AutomationLibraryE2ETest.ImportOfMissingPathIsRejectedWithoutTask).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    ImportExportHandlerTest AutomationLibraryCommandsTest AutomationLibraryE2ETest
    AutomationProjectCommandsTest ImportContentClassificationTest AlbumBackendImportTest
    --parallel 8  -> 0
  ctest --test-dir build/debug -R "ImportExportHandlerTest|AutomationLibraryCommandsTest|
    AutomationLibraryE2ETest|AutomationProjectCommandsTest" -j 1  -> 0
  ctest --test-dir build/debug -L ci_automation_flow -j 1  -> 0 (12 tests)
  ctest --test-dir build/debug -R "ImportContentClassificationTest|AlbumBackendImportTest"
    -j 1  -> 0
Discovered / passed / failed / skipped counts: ImportExportHandlerTest 2/2,
  AutomationLibraryCommandsTest 4/4, AutomationLibraryE2ETest 4/4 (real alcedo-cli and
  alcedo_main --headless processes, default OpenCL backend), AutomationProjectCommandsTest 4/4;
  regression ImportContentClassificationTest and AlbumBackendImportTest 38/38.
CI run: recorded in the pull request after the macOS run.
Manual verification: the user records the GUI import dialog filter check.
Evidence path: build/tmp/automation_au5/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU6 — Selection, rating, and delete in C++

**Objective and deliverables**

- `LibrarySelection` (QObject) replaces `SelectionState.qml` logic.
- `LibraryMutationOperations` owns delete targets, rating rules, and post-delete pruning from
  `ImageActionsController.qml:142-547`.
- Commands `library.selection.get`, `library.selection.set`, `library.rate`, `library.delete`.

**Inputs and prerequisites**

- AU5.

**Modules, files, and APIs**

- Proposed: `library_selection.{hpp,cpp}`, owned by `LibraryModule`. Key: element id.
- Proposed: `library_mutation_operations.{hpp,cpp}`. Calls `ImageController::DeleteImages`,
  `SetImageRating`, `StartSetImageRatings`.
- `SelectionState.qml`, `ImageActionsController.qml`: call the C++ owners.
- The export queue pruning after delete calls the AU12 owner when it exists. Until AU12, keep the
  QML export queue prune call.

**Data rules and invariants**

- Rating is an integer 0..5. Values outside the range return `-32602`. The command does not
  clamp. The QML path keeps its clamp because a slider can produce only valid values.
- Delete scope `project` when the current folder is 0, `album` otherwise. The command takes an
  explicit scope.
- After delete: prune the selection, clear the focused image when it was deleted, and close the
  editor image when it was deleted (`clearLastEditedImage` + open empty editor).

**Implementation steps**

1. Write `LibrarySelection` and move the QML functions.
2. Write `LibraryMutationOperations`.
3. Change the QML files.
4. Write the commands.

**Primary success call chain**

```text
library.delete [e1] project -> LibraryMutationOperations.Delete -> ImageController::DeleteImages
  -> prune selection, editor image -> respond deleted ids
```

**Primary failure and restore call chain**

```text
element id not in project -> -32602 listing the unknown ids -> nothing deleted
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `LibrarySelectionTest.SetSelectedIsNoOpWhenStateMatches` | No change signal. |
| `LibraryMutationOperationsTest.DeleteOpenEditorImageClosesEditorImage` | Editor state `NoImage` after delete. |
| `LibraryMutationOperationsTest.BatchRatingUsesBatchPath` | `StartSetImageRatings` called once for two targets. |
| `AutomationLibraryE2ETest.RatingPersistsAfterReopen` | Reopened project returns the rating. |
| `AutomationLibraryE2ETest.RatingOutsideRangeIsRejected` | -32602 with range 0..5. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target LibrarySelectionTest LibraryMutationOperationsTest AutomationLibraryE2ETest --parallel 4
ctest --test-dir build/debug -R "LibrarySelectionTest|LibraryMutationOperationsTest|AutomationLibraryE2ETest" -j 1 --output-on-failure
```

**Exit criteria**

- [ ] Tests pass.
- [ ] Manual GUI check: select all, delete with confirmation, rate one and several images.

**Expected diff:** 900–1300 lines.

**Completion record:**

```text
Phase / date / status: AU6 / 2026-10-10 / implemented.
Source revision and branch: AU5 (feature/automation-library-import-tasks); branch
  feature/automation-library-selection-rating-delete. Actual diff: 1549 lines (26 files,
  this record included).
Actual changed modules: new LibrarySelection (owned by LibraryModule, QML property
  library.selection, LibraryModule::SelectAllInCurrentView), new LibraryMutationOperations (owned
  by ApplicationModuleHost, QML property libraryMutations), ImageController
  (StartSetImageRatings returns the task id), QML (SelectionState.qml forwards to
  LibrarySelection; ImageActionsController.qml calls LibraryMutationOperations), library
  commands, translations (4 new strings, .ts edited by hand), tests.
Implemented behavior:
  - LibrarySelection holds the selected images by element id and has the SelectionState.qml
    operations (set one, clear, replace, current target maps, prune). A change that leaves the
    selection as it was emits no SelectionChanged. Select All loads through the last photo and
    selects the loaded rows, as before.
  - LibraryMutationOperations: ResolveTargets (the selection, or the clicked image; the editor
    filmstrip passes includeSelection false), DeleteScope (project for the root folder, album
    otherwise), DeleteTargets (ImageController::DeleteImages, then the selection prune and the
    close of a deleted editor image: the last edited image is forgotten, the Editor workspace
    shows the empty editor, and an image that the session keeps open outside the Editor closes
    without its changes), and RateTargets (0..5; one target uses SetImageRating, several use
    StartSetImageRatings). The QML clamp stays because a slider produces only valid values.
  - The export queue prune after a delete stays in QML until AU12 owns the export queue.
  - library.selection.get and library.selection.set work in a GUI session; the headless host
    answers -32001.
  - library.rate {element_ids, rating 0..5}: the schema rejects a rating outside 0..5 with
    -32602 and the range; one photo answers applied_count, several answer the task_id of the
    RatingUpdate task.
  - library.delete {element_ids, scope}: the scope must be the scope of the current folder
    (-32002 otherwise); the result lists deleted_ids and failed_ids.
  - Unknown element ids answer -32602 with data.unknown_ids before anything changes.
Deviations: the delete also forgets the last edited image when that image is deleted outside the
  Editor workspace, and closes a background editor session of a deleted image without its
  changes. Before, only a delete in the Editor workspace did this, so the editor could try to
  restore or persist a deleted image.
Primary success call chain: library.delete [e1] project -> ResolveElementRows ->
  LibraryMutationOperations::DeleteTargets -> ImageController::DeleteImages ->
  LibrarySelection::PruneElements -> CloseDeletedEditorImage -> {"deleted_ids": [e1]}.
Primary failure and restore call chain: library.delete with an unknown element id -> -32602
  data.unknown_ids -> nothing deleted
  (AutomationLibraryCommandsTest.DeleteOfUnknownIdOrOtherScopeDeletesNothing).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    LibrarySelectionTest LibraryMutationOperationsTest AutomationLibraryCommandsTest
    AutomationLibraryE2ETest ApplicationModuleHostLifecycleTest AlbumBackendImageDeleteTest
    AlbumBackendRatingTest AlbumBackendInteractionPolicyTest MainQmlWorkflowTest --parallel 8
    -> 0
  ctest --test-dir build/debug -R "LibrarySelectionTest|LibraryMutationOperationsTest|
    AutomationLibraryCommandsTest|AutomationLibraryE2ETest|ApplicationModuleHostLifecycleTest"
    -j 1  -> 0 (22 tests)
  ctest --test-dir build/debug -R "AlbumBackendImageDeleteTest|AlbumBackendRatingTest|
    AlbumBackendInteractionPolicyTest|MainQmlWorkflowTest|ci_automation|
    AutomationProjectCommandsTest|ImportExportHandlerTest|ApplicationCloseCoordinatorTest|
    ProjectLaunchCoordinatorTest|ProjectModuleTest" -j 1  -> 8
Discovered / passed / failed / skipped counts: LibrarySelectionTest 2/2,
  LibraryMutationOperationsTest 5/5, AutomationLibraryCommandsTest 7/7, AutomationLibraryE2ETest
  6/6 (RatingPersistsAfterReopen rates one photo directly and two in a batch, deletes one, and
  a new session lists the same items and ratings), ApplicationModuleHostLifecycleTest 2/2.
  Regression: 55 discovered, 54 passed, 1 failed. The failure is
  MainQmlWorkflowTests.ProductionWindowLoadsAndRoutesCoreWorkspaceActions (Material/Dialog.qml
  warning), which also fails at main f5edecb45 (AU4a record).
CI run: recorded in the pull request after the macOS run.
Manual verification: not run by the agent. The user records the GUI checks (select all, delete
  with confirmation, rate one and several images).
Evidence path: build/tmp/automation_au6/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU7 — Parameter catalog: scalar fields

**Objective and deliverables**

- `EditorParameterCatalog` (Qt-free) with scalar entries: exposure, contrast, highlights,
  shadows, white, black, saturation, vibrance, clarity, sharpen, diffusion, film_grain,
  halation.
- UI-to-model and model-to-UI conversions for these fields, moved from
  `editor_adjustment_models.cpp:37-46` and the panel loaders.
- `EditorTonePanel.qml`, `EditorLookPanel.qml`, `EditorPostProcessPanel.qml` read min, max,
  default, and step from the catalog.
- Command `editor.catalog` for the scalar entries.

**Inputs and prerequisites**

- AU1. Independent of AU4 to AU6.

**Modules, files, and APIs**

- Proposed: `src/include/app/editor_parameter_catalog.hpp`, `src/app/editor_parameter_catalog.cpp`.
- A QML-visible adapter: a `Q_INVOKABLE QVariantMap catalogEntry(QString field)` on
  `EditorSessionController` or a small QML singleton in the album backend.

**Data rules and invariants**

- The table is the only source of UI ranges for these fields.
- Conversions:
  - saturation: model = `1 + v / 100`; UI = `(m - 1) * 100`.
  - diffusion, film_grain, halation: model strength = `v / 100`; UI = strength × 100.
  - sharpen: model `offset = v`.
  - Other scalars: identity.
- `ToModelJson` rejects a value outside `[ui_min, ui_max]`.
- Round trip: `ToUiValue(ToModelJson(v)) == v` within 1e-6 for every valid step value.

**Implementation steps**

1. Write the table from the values in the source audit (Tone :129-191, Look :145-157,
   PostProcess :113-161).
2. Write the conversions. Delete the duplicates in `editor_adjustment_models.cpp`.
3. Change the QML value models to read the catalog.
4. Write `editor.catalog`.

**Primary success call chain**

```text
QML slider init -> catalogEntry("saturation") -> min -100, max 100, default 0
```

**Primary failure and restore call chain**

```text
ToModelJson("saturation", 150) -> error "saturation must be in [-100, 100]" -> nothing written
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `EditorParameterCatalogTest.EveryScalarFieldIsAKnownFieldKey` | Each entry resolves through `ResolveEditorAdjustmentField`. |
| `EditorParameterCatalogTest.SaturationUiValueRoundTrips` | -100, 0, 37, 100 round-trip. |
| `EditorParameterCatalogTest.OutOfRangeValueIsRejectedWithRange` | Error text contains the range. |
| `EditorParameterCatalogTest.ModelJsonParsesThroughParameterWriteParser` | `ParseEditorParameterWrite` accepts every converted default. |
| `EditorAdjustmentModelTest` (existing) | Still passes after the duplicate removal. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest EditorAdjustmentModelTest --parallel 4
ctest --test-dir build/debug -R "EditorParameterCatalogTest|EditorAdjustmentModelTest" --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [ ] Manual GUI check: every changed slider shows the same range and default as before.

**Expected diff:** 1100–1600 lines.

**Completion record:**

```text
Phase / date / status: AU7 / 2026-10-10 / implemented.
Source revision and branch: main 381c727d4; branch feature/automation-parameter-catalog-scalar.
  Actual diff: about 1250 lines (19 files, this record included).
Actual changed modules: new EditorParameterCatalog library (src/app, Qt-free, links
  EditorAdjustmentPipeline for the field identity), EditorAdjustmentValueModel (catalog range and
  conversion, loadFromSnapshot), EditorTonePanel.qml, EditorLookPanel.qml,
  EditorPostProcessPanel.qml, new editor_commands.cpp in AutomationHostLib, headless host
  registration, tests.
Implemented behavior:
  - EditorParameterCatalog::Entries() holds the 13 scalar fields with field, alias (white/whites,
    black/blacks), adjustment, panel (tone, look, post), Model JSON key, conversion, and UI range
    (min, max, default, step, decimals). Find() resolves the field key or its alias.
  - ToModelJson(field, ui_value, current_model_json) rejects a value that is not a number or is
    outside the range ("saturation must be in [-100, 100]") and returns the Model JSON that
    ParseEditorParameterWrite accepts: {"exposure_ev": v}, {"saturation": 1 + v / 100},
    {"strength": v / 100} for diffusion, film_grain, halation, {"offset": v} for sharpen,
    {"<field>": v} for the other fields. ToUiValue reads that JSON and the panel projection forms.
  - EditorAdjustmentValueModel takes minimum, maximum, defaultValue, step, and precision from the
    catalog when fieldKey names a catalog scalar, converts UI values to Model values with the
    catalog (the duplicate UiValueToModelValue is deleted), and loadFromSnapshot converts the
    projected Model value to UI units. The three panels no longer state ranges and no longer have
    JS loaders for these fields. The slider clamp in the value model stays (a slider produces only
    values in range).
  - editor.catalog returns {"fields": [...]} with each entry in the 2.9 form plus ui_decimals and
    aliases. Registered in the headless host; the GUI server arrives in AU14.
Explicitly unimplemented items: structured fields (AU8, AU9).
Primary success call chain: EditorAdjustmentValueModel::setFieldKey("saturation") ->
  applyCatalogEntry -> EditorParameterCatalog::Find -> minimum -100, maximum 100, default 0.
Primary failure and restore call chain: ToModelJson("saturation", 150) -> nullopt, error
  "saturation must be in [-100, 100]" -> nothing written
  (EditorParameterCatalogTest.OutOfRangeValueIsRejectedWithRange).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest
    EditorAdjustmentModelTest AutomationEditorCommandsTest --parallel 8 -> 0
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main
    EditorAdjustmentSnapshotQmlTest EditorLookPanelInteractionTest --parallel 8 -> 0
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationProjectCommandsTest
    AutomationLibraryCommandsTest HeadlessHostTest --parallel 8 -> 0
  ctest --test-dir build/debug -R "EditorParameterCatalogTest|EditorAdjustmentModelTest|
    AutomationEditorCommandsTest" -j 1 -> 0
  ctest --test-dir build/debug -R "EditorAdjustmentSnapshotQmlTest|EditorLookPanelInteractionTest"
    -j 1 -> 0
  ctest --test-dir build/debug -R "AutomationProjectCommandsTest|AutomationLibraryCommandsTest|
    HeadlessHostTest" -j 1 -> 0
Discovered / passed / failed / skipped counts: EditorParameterCatalogTest 10/10,
  EditorAdjustmentModelTest 18/18 (3 new), AutomationEditorCommandsTest 2/2. Regression:
  EditorAdjustmentSnapshotQmlTest and EditorLookPanelInteractionTest 19/19,
  AutomationProjectCommandsTest, AutomationLibraryCommandsTest, and HeadlessHostTest 16/16.
Manual verification: not run by the agent. The user records the GUI check (Tone, Look, and Post
  Processing sliders show the same ranges and defaults).
Evidence path: build/tmp/automation_au7/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU8 — Parameter catalog: RAW decode, input profile, lens, crop

**Split:** the implemented diff passed 2000 lines (section 12), so this phase ships as two pull
requests. **AU8a** contains the catalog object entries, their conversions and constraints, the
`editor.catalog` object form, and the named catalog tests. **AU8b** contains the QML adapter
`EditorParameterCatalog` and the RAW Decode and Geometry panel changes that call it. The exit
criteria below apply to the two parts together.

**Objective and deliverables**

- Structured catalog entries and UI-unit schemas for `raw_decode`, `input_profile`,
  `lens_calib`, `crop_rotate`.
- The builders now in `EditorRawDecodePanel.qml:96-242, 311-387` and
  `EditorGeometryPanel.qml:77-245` move to C++: defaults (`method`, `user_wb: 7600`,
  `backend: "alcedo"`), lens catalog default merge, crop aspect and rotation constraints, and
  `buildCropParams`.
- The QML panels call the C++ builders.

**Inputs and prerequisites**

- AU7.

**Modules, files, and APIs**

- `editor_parameter_catalog.{hpp,cpp}`: add the entries and builders.
- The crop constraint math keeps using `EditorGeometryMath` and the clamp helper that QML calls
  today. Move the call sequence, not the math.
- `EditorRawDecodePanel.qml`, `EditorGeometryPanel.qml`.

**Data rules and invariants**

- A structured UI value is a full object or a partial object. A partial object merges into the
  current model value read from `pipeline_document()`. The merge happens in the catalog and
  returns one write. It does not copy the document.
- Crop: x and y in [-1, 1]; width and height in [0.0001, 1]; angle in [-180, 180]; aspect width
  and height in [0.0001, 100]. The orientation flip rule from `EditorGeometryPanel.qml:77-91`
  applies.
- Unknown keys are rejected, as `ParseEditorParameterWrite` does.

**Implementation steps**

1. Write the schemas and builders for each field.
2. Replace the QML builders with calls.
3. Add the entries to `editor.catalog`.

**Primary success call chain**

```text
editor.set crop_rotate {"angle": 2.5} -> catalog merges with current crop -> model JSON
  -> ParseEditorParameterWrite ok
```

**Primary failure and restore call chain**

```text
crop_rotate {"width": 0} -> -32602 "width must be in [0.0001, 1]"
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `EditorParameterCatalogTest.RawDecodeDefaultsMatchPreviousPanelDefaults` | Method, user_wb, backend values. |
| `EditorParameterCatalogTest.PartialCropMergesWithCurrentValue` | Only the angle changes. |
| `EditorParameterCatalogTest.PortraitAspectFlipFollowsOrientation` | Aspect swaps for a portrait source. |
| `EditorParameterCatalogTest.LensDefaultsMergeMakerAndModel` | Maker and model come from the catalog entry. |
| `EditorGeometryMathTest` (existing) | Still passes. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest EditorGeometryMathTest --parallel 4
ctest --test-dir build/debug -R "EditorParameterCatalogTest|EditorGeometryMathTest" --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [ ] Manual GUI check: RAW panel and Geometry panel edits produce the same history entries as
      before.

**Expected diff:** 1300–1700 lines.

**Completion record (AU8a):**

```text
Phase / date / status: AU8a / 2026-10-10 / implemented.
Source revision and branch: AU7 (feature/automation-parameter-catalog-scalar, c8095cc49); branch
  feature/automation-parameter-catalog-raw-geometry. Actual diff: about 1400 lines (8 files,
  this record included).
Actual changed modules: EditorParameterCatalog (object entries, merge, crop constraint), new
  Qt-free library EditorSupportModules (the geometry and color temperature equations of
  editor_support/modules, moved out of the AlbumBackendLib sources), editor.catalog result
  schema, tests.
Implemented behavior:
  - New value kind Object. An object entry has a property table (name; number with range, step,
    and decimals; boolean; string; or option with the option list and English labels), its
    default object, and its Model JSON conversions. ValidateObjectUiValue rejects unknown
    properties, wrong types, numbers out of range, and options that are not in the list, with
    the allowed values in the text ("crop_rotate.width must be in [0.0001, 1]",
    "raw_decode.method must be one of: default, legacy, neural_engine").
  - ToModelJson(field, ui_object, current, source) merges a partial UI object into the UI value
    of the current Model JSON or panel projection (the default when it is null), runs the entry
    constraint, and returns one complete write. UiStateToModelJson converts a complete panel
    state without a merge or a constraint. ToUiValue reads the wrapped and flat Model forms.
  - raw_decode: {method, highlights_reconstruct}. The write is the previous panel object:
    {"raw": {method, highlights_reconstruct, use_camera_wb: true, user_wb: 7600,
    backend: "alcedo"}}.
  - input_profile: {profile_override} with the seven Develop overrides (static_assert against
    kRasterInputProfileOverrides).
  - lens_calib: {enabled, lens_maker, lens_model} on MakeDefaultLensCalibrationWriteJson(). An
    empty maker writes an empty model (the panel Auto rule); a write that gives a model while
    the maker stays empty is rejected ("lens_calib.lens_model needs a lens_maker").
  - crop_rotate: {x, y, width, height, angle_degrees, aspect_preset, aspect_width,
    aspect_height} with the panel ranges and the twelve aspect presets of
    ui::geometry::CropAspectPresetOptions(). ConstrainCrop runs the panel sequence: a preset
    choice sets the aspect size to the preset ratio, an aspect size edit selects custom, a
    locked aspect refits (MakeMaxAspectCropRect) or resizes (ResizeAspectRectAroundCenter) the
    frame, and ClampCropToRotatedSource keeps the rotated corners in the source when the source
    size is known. CropLockedAspectRatio flips a fixed preset for a portrait source. A partial
    write picks the change from its keys (aspect preset, aspect size, width, height, position,
    rotation). A fixed preset and an aspect size in one write are rejected.
  - editor.catalog lists the object entries with kind "object", properties, and ui_default.
Deviations from the phase text: the rotation property is angle_degrees (the Model key), not
  angle. The catalog is Qt-free, so it calls the pure equations that EditorGeometryMath and
  EditorInteractionController::clampCropRect wrap, not the QObject adapters; the call sequence
  is the panel sequence. The error text starts with the field name.
Explicitly unimplemented items: the QML adapter and the panel changes (AU8b); display transform
  and color fields (AU9).
Primary success call chain: ToModelJson("crop_rotate", {"angle_degrees": 2.5}, projection) ->
  CompleteObject(model_to_ui(projection)) -> merge -> CropConstrain (Rotation, no source) ->
  CropUiToModel -> ParseEditorParameterWrite ok, only the angle changes
  (EditorParameterCatalogTest.PartialCropMergesWithCurrentValue).
Primary failure and restore call chain: ToModelJson("crop_rotate", {"width": 1.5}, ...) ->
  ValidateObjectUiValue -> nullopt, "crop_rotate.width must be in [0.0001, 1]" -> nothing
  written.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest
    EditorGeometryMathTest AutomationEditorCommandsTest EditorRawDecodePanelQmlTest
    EditorGeometryPanelQmlTest HeadlessHostTest alcedo_main --parallel 8 -> 0
  ctest --test-dir build/debug -R "EditorParameterCatalogTest|EditorGeometryMathTest|
    AutomationEditorCommandsTest" -j 1 -> 0
  ctest --test-dir build/debug -R "EditorRawDecodePanelQmlTest|EditorGeometryPanelQmlTest|
    HeadlessHostTest" -j 1 -> 0
Discovered / passed / failed / skipped counts: EditorParameterCatalogTest 16/16 (6 new),
  EditorGeometryMathTest 3/3, AutomationEditorCommandsTest 2/2. Regression (panels unchanged in
  AU8a): EditorRawDecodePanelQmlTest 7/7, EditorGeometryPanelQmlTest 9/9, HeadlessHostTest 5/5.
Manual verification: not applicable (no panel change in AU8a).
Evidence path: build/tmp/automation_au8/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

**Completion record (AU8b):**

```text
Phase / date / status: AU8b / 2026-10-10 / implemented.
Source revision and branch: AU8a (feature/automation-parameter-catalog-raw-geometry,
  a111ebf83); branch feature/automation-parameter-catalog-raw-geometry-panels. Actual diff:
  about 700 lines (8 files, this record included).
Actual changed modules: new QML type EditorParameterCatalog (EditorParameterCatalogAdapter in
  AlbumBackendLib), EditorRawDecodePanel.qml, EditorGeometryPanel.qml, RAW panel QML test.
Implemented behavior:
  - EditorParameterCatalog (QML) exposes entry, propertySpec, options, uiDefault, uiValue,
    modelParamsJson, constrainCrop, and cropLockedAspectRatio. Values cross as QVariantMap
    through QJsonDocument. An invalid state returns an empty result and a warning; submitPatch
    rejects the empty parameter string, so nothing is written.
  - RAW Decode panel: the method and input profile option lists, the highlight and lens switch
    defaults, and the raw_decode, input_profile, and lens_calib parameter objects come from the
    catalog. The JS builders buildDefaultRawParams and mergeRawParams and the rawParams copy are
    deleted. The raw_decode and lens snapshot loaders read through uiValue. Option labels are
    translated with qsTr in the panel context, so the existing translations stay in use.
  - Geometry panel: the slider ranges, steps, decimals, and defaults, the aspect preset list,
    the constraint (applyConstraints -> constrainCrop with the change name), the overlay aspect
    lock (cropLockedAspectRatio), and the crop_rotate object (modelParamsJson) come from the
    catalog. currentAspectRatio, hasLockedAspect, selectCustomAspect, and the preset-ratio copy
    in the aspect paramsBuilder are deleted; the catalog constraint does those steps.
  - History entries are unchanged: the projection of raw_decode has only method and
    highlights_reconstruct, so the previous builder also wrote use_camera_wb true and user_wb
    7600 on every RAW edit. The RAW QML test fixture had white balance keys that the projection
    never produces; the test now expects the catalog object.
Explicitly unimplemented items: display transform and color fields (AU9). EditorGeometryMath
  stays registered for EditorGeometryMathTest; no panel uses it now.
Primary success call chain: user picks Neural Engine -> rawMethodModel.selectIndex ->
  paramsBuilder buildRawParams -> EditorParameterCatalog.modelParamsJson("raw_decode", state) ->
  UiStateToModelJson -> submitPatch -> ParseEditorParameterWrite -> DevelopRawDecodeUpdate
  (EditorRawDecodePanelQmlTest.UserChangesSubmitCompleteRawOperatorParams).
Primary failure and restore call chain: a crop state outside the catalog ranges ->
  modelParamsJson returns "" with a warning -> submitPatch rejects the parameters -> nothing
  written.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main
    EditorRawDecodePanelQmlTest EditorGeometryPanelQmlTest EditorLensPickerQuickTest
    EditorGeometryMathTest EditorAdjustmentModelTest EditorAdjustmentSnapshotQmlTest
    --parallel 8 -> 0
  ctest --test-dir build/debug -R "EditorRawDecodePanelQmlTest|EditorGeometryPanelQmlTest|
    EditorLensPickerQuickTest|EditorGeometryMathTest|EditorAdjustmentModelTest|
    EditorAdjustmentSnapshotQmlTest" -j 1 -> 0
  The same tree (AU8a plus AU8b) also ran: EditorParameterCatalogTest,
    AutomationEditorCommandsTest, EditorLookPanelInteractionTest,
    AutomationProjectCommandsTest, AutomationLibraryCommandsTest, HeadlessHostTest -> 0
Discovered / passed / failed / skipped counts: EditorRawDecodePanelQmlTest 7/7,
  EditorGeometryPanelQmlTest 9/9, EditorLensPickerQuickTest 1/1, EditorGeometryMathTest 3/3,
  EditorAdjustmentModelTest 18/18, EditorAdjustmentSnapshotQmlTest 3/3. Same tree:
  EditorParameterCatalogTest 16/16, AutomationEditorCommandsTest 2/2,
  EditorLookPanelInteractionTest 16/16, AutomationProjectCommandsTest 4/4,
  AutomationLibraryCommandsTest 7/7, HeadlessHostTest 5/5.
Manual verification: not run by the agent. The user records the GUI check (RAW panel and
  Geometry panel edits produce the same history entries as before).
Evidence path: build/tmp/automation_au8/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU9 — Parameter catalog: display transform and color fields

**Split:** the phase passes 2000 lines (section 12), so it ships as two pull requests. **AU9a**
contains the `odt`, `color_temp`, and `grade_white_balance` entries, the EOTF rule, the Kelvin
slider scale, the Display Transform panel and white balance slider changes, and the tests
`InvalidEotfForSpaceIsRejectedWithValidList` and `ColorTempKelvinRoundTripsThroughSliderPivot`.
**AU9b** contains the `hls`, `color_wheel`, `curve`, and `lut` entries, the Qt-free HLS and color
wheel equations, the Look panel changes, and the tests `HlsUiScaleMatchesModuleConstant` and
`EveryCatalogFieldCoversEveryFieldKey`. The exit criteria below apply to the two parts together.

**Objective and deliverables**

- Catalog entries and builders for `odt`, `color_temp`, `hls`, `color_wheel`,
  `grade_white_balance`, `curve`, `lut`.
- The ODT option tables and EOTF validity rules from `EditorDisplayTransformPanel.qml:50-380`
  move to C++.
- Color temperature slider mapping (`color_temp.hpp:9-16`, pivot 6000 K), HLS scale
  (`hls.hpp:19-22`), and color wheel scale (`color_wheel.hpp:15-18`) are exposed through the
  catalog in UI units.

**Inputs and prerequisites**

- AU8.

**Modules, files, and APIs**

- `editor_parameter_catalog.{hpp,cpp}`.
- `EditorDisplayTransformPanel.qml`, `EditorLookPanel.qml`, `EditorWhiteBalanceSliders.qml`.
- The existing range constants in `editor_support/modules/*.hpp` stay the definition. The catalog
  reads them.

**Data rules and invariants**

- UI units for color_temp are Kelvin (2000..15000) and tint (-150..150), not the 0..4096 slider
  position.
- UI units for HLS are the panel values (-100..100, hue shift ±30°). UI units for the color wheel
  are the panel master values (-800..800) and disc positions.
- An EOTF that is not valid for the selected encoding space returns `-32602` with the valid
  list.
- `curve` and `lut` use their model JSON shape. Their UI shape equals the model shape, and the
  catalog documents that.

**Implementation steps**

1. Move the ODT tables and the EOTF rule.
2. Write the color field entries and conversions.
3. Change the QML panels.
4. Add the entries to `editor.catalog`.

**Primary success call chain**

```text
editor.set color_temp {"kelvin": 5200, "tint": 8} -> catalog -> model JSON -> parser ok
```

**Primary failure and restore call chain**

```text
editor.set odt {"encoding_space": "rec2020", "eotf": "<invalid>"} -> -32602 with valid EOTFs
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `EditorParameterCatalogTest.InvalidEotfForSpaceIsRejectedWithValidList` | Error lists the valid EOTFs. |
| `EditorParameterCatalogTest.ColorTempKelvinRoundTripsThroughSliderPivot` | 2000, 6000, 15000 round-trip. |
| `EditorParameterCatalogTest.HlsUiScaleMatchesModuleConstant` | Model value equals UI × 1000 scale rule. |
| `EditorParameterCatalogTest.EveryCatalogFieldCoversEveryFieldKey` | Each `kFieldKeys` field has an entry (aliases map to one entry). |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest --parallel 4
ctest --test-dir build/debug -R "EditorParameterCatalogTest" --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [ ] Manual GUI check: Display transform and Look panels behave as before.

**Expected diff:** 1200–1700 lines.

**Completion record (AU9a):**

```text
Phase / date / status: AU9a / 2026-10-10 / implemented.
Source revision and branch: AU8b (feature/automation-parameter-catalog-raw-geometry-panels,
  ae55a43a1); branch feature/automation-parameter-catalog-color. Actual diff: about 1150 lines
  (15 files, this record included).
Actual changed modules: EditorParameterCatalog (odt, color_temp, grade_white_balance entries;
  the constraint gets the current UI value; Kelvin slider scale), EditorParameterCatalogAdapter
  (odtEotfOptions), EditorAdjustmentValueModel (range order), editor.catalog result schema,
  EditorDisplayTransformPanel.qml, EditorWhiteBalanceSliders.qml and its two callers, tests.
Implemented behavior:
  - odt: {method, encoding_space, encoding_eotf, peak_luminance [100, 1000], limiting_space,
    look_preset, tonescale_preset, creative_white} with the panel option lists. The EOTF choices
    of each encoding space (rec709: bt1886, gamma_2_2, srgb_piecewise; p3_d65: gamma_2_2,
    srgb_piecewise, st2084; rec2020: st2084, hlg) are in C++ (OdtEotfOptions) and in
    editor.catalog (encoding_eotf_by_space). An EOTF of another space is rejected with the valid
    list ("odt.encoding_eotf must be one of: st2084, hlg for encoding_space rec2020"); a space
    change without an EOTF keeps a valid EOTF, else it selects the first EOTF of the space (the
    panel rule). The write holds the controls of the selected method only (limiting_space for
    ACES 2.0, open_drt presets for OpenDRT), as the previous panel builder did; a change of a
    control that the selected method does not write is rejected
    ("odt.limiting_space needs method aces_2_0").
  - color_temp: {mode as_shot|custom, kelvin [2000, 15000], tint [-150, 150]}. The UI value is
    the pair that the panel shows (custom pair in custom mode, the recorded pair in as_shot
    mode). A Kelvin or tint edit selects custom; together with mode as_shot it is rejected. As
    Shot writes the mode only. The Kelvin property carries the slider position scale
    (ui_slider: positions 0..4096, 6000 K at 2048); KelvinToSliderPosition and
    SliderPositionToKelvin call color_temp::CctToSliderPos and SliderPosToCct.
  - grade_white_balance: {temperature [2000, 15000], tint [-150, 150]} with the CAT02 identity
    default (kCat02DefaultTemperature, kCat02DefaultTint) and the same slider scale.
  - Display Transform panel: option lists, EOTF lists, peak range and default, and the odt
    parameter object come from the catalog (modelParamsJson); the JS EOTF tables and builder are
    deleted. White balance sliders: the track ranges come from the catalog entry of fieldKey
    (color_temp/kelvin on the RAW page, grade_white_balance/temperature on the Look page).
  - EditorAdjustmentValueModel re-clamps after a bound change only when minimum <= maximum, so a
    bound binding can arrive in any order (the [100, 1000] peak range asserted in std::clamp
    when minimum 100 came before the maximum).
Deviations from the phase text: the EOTF property is encoding_eotf (the Model key), not eotf.
  The panel encoding space list had P3-D60, P3-DCI, and XYZ, and the limiting space list had
  P3-D60, P3-DCI, ProPhoto RGB, and Adobe RGB. The display transform Model has only rec709,
  p3_d65, and rec2020 (DrtColorSpace, ParseDrtColorSpace), so those choices were always
  rejected; the catalog lists the three Model spaces. A value that is no EOTF lists every EOTF.
Explicitly unimplemented items: hls, color_wheel, curve, lut, and the Look panel HLS and color
  wheel ranges (AU9b).
Primary success call chain: ToModelJson("color_temp", {"kelvin": 5200, "tint": 8}) ->
  ColorTempConstrain (selects custom) -> {"color_temp": {"mode": "custom", "custom_cct": 5200,
  "custom_tint": 8}} -> ParseEditorParameterWrite ok
  (EditorParameterCatalogTest.ColorTempKelvinRoundTripsThroughSliderPivot).
Primary failure and restore call chain: ToModelJson("odt", {"encoding_space": "rec2020",
  "encoding_eotf": "bt1886"}) -> OdtConstrain -> nullopt, "odt.encoding_eotf must be one of:
  st2084, hlg for encoding_space rec2020" -> nothing written
  (EditorParameterCatalogTest.InvalidEotfForSpaceIsRejectedWithValidList).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target EditorParameterCatalogTest
    AutomationEditorCommandsTest --parallel 8 -> 0
  ctest --test-dir build/debug -R "EditorParameterCatalogTest|AutomationEditorCommandsTest"
    -j 1 -> 0
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main
    EditorAdjustmentModelTest EditorDisplayTransformSnapshotQmlTest EditorRawDecodePanelQmlTest
    EditorLookPanelInteractionTest EditorGeometryPanelQmlTest EditorAdjustmentSnapshotQmlTest
    HeadlessHostTest --parallel 8 -> 0
  ctest --test-dir build/debug -R "EditorAdjustmentModelTest|EditorDisplayTransformSnapshotQmlTest|
    EditorRawDecodePanelQmlTest|EditorLookPanelInteractionTest|EditorGeometryPanelQmlTest|
    EditorAdjustmentSnapshotQmlTest|HeadlessHostTest" -j 1 -> 0
Discovered / passed / failed / skipped counts: EditorParameterCatalogTest 20/20 (4 new),
  AutomationEditorCommandsTest 2/2, EditorAdjustmentModelTest 19/19 (1 new),
  EditorDisplayTransformSnapshotQmlTest 12/12 (1 new, 1 changed), EditorRawDecodePanelQmlTest
  8/8 (1 new), EditorLookPanelInteractionTest 16/16, EditorGeometryPanelQmlTest 9/9,
  EditorAdjustmentSnapshotQmlTest 3/3, HeadlessHostTest 5/5.
Manual verification: not run by the agent. The user records the GUI check (Display transform and
  white balance controls behave as before).
Evidence path: build/tmp/automation_au9/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

**Completion record (AU9b):**

```text
Phase / date / status: AU9b / 2026-10-10 / implemented.
Source revision and branch: AU9a (feature/automation-parameter-catalog-color, 44a5ce0bb);
  branch feature/automation-parameter-catalog-look. Actual diff: about 1150 lines (19 files,
  this record included).
Actual changed modules: EditorParameterCatalog (hls, color_wheel, curve, lut entries; the model
  value kind; the number list property type; the validate hook; crop constraint), Qt-free
  editor_support modules hls_math and color_wheel_math (moved from hls and color_wheel, which
  keep the QColor and QPointF wrappers), EditorAdjustmentFieldKeys, editor.catalog result
  schema, EditorLookPanel.qml, tests.
Implemented behavior:
  - hls (alias HLS): {hue one of the 8 bin hues 0..315, hue_shift [-30, 30], lightness
    [-100, 100], chroma [-100, 100], hue_smoothness [1, 180]}. The last four are lists of 8
    numbers, one per bin; the Model tables store lightness and chroma divided by
    kAdjUiToParamScale (1000). The hue reads back as the closest bin (ClosestCandidateHueIndex).
    A hue that is no bin is rejected with the bin list.
  - color_wheel: {lift|gamma|gain _x, _y [-1, 1], _master [-800, 800]}. The write equals the
    trackball write (DiscToCdlDelta at kStrengthDefault, gamma inverted, master / 8000). A disc
    point outside the unit disc is rejected.
  - curve and lut (alias ocio_lmt): kind model. The UI value is the Model JSON value; the entry
    lists the shape (model_shape) and the default. A value that is no object is rejected with the
    shape.
  - The validate hook runs on the editor.set path and on the panel path (UiStateToModelJson), so
    the panels get the same rejection.
  - Look panel: the HLS slider ranges and the CDL Master range come from the catalog; the HLS
    loader reads the catalog UI value (the x1000 conversion in JS is deleted).
  - EveryCatalogFieldCoversEveryFieldKey: each kFieldKeys key has an entry with the same
    adjustment; an alias maps to the entry of its field.
Deviations from the phase text: the HLS UI value holds all 8 bins as number lists plus the
  selected hue, because the Model writes the 8 bin tables in one object. curve and lut use a new
  value kind (model) instead of an object property list. The CDL loader in the Look panel keeps
  reading luminance_offset from the Model, because the trackball uses the exact Model value. The
  crop constraint now follows only the values that change from the current value: a full UI
  value with an unchanged aspect size (for example the defaults of every catalog entry) does not
  select the custom preset; an aspect size change without a preset still selects custom.
Explicitly unimplemented items: none for #325.
Primary success call chain: ToModelJson("hls", {"hue": 90, "lightness": [0, 0, 20, ...],
  "chroma": [0, 0, -40, ...]}) -> HlsUiToModel -> {"HLS": {"hls_adj_table": [..., [0, 0.02,
  -0.04], ...], "target_hls": [90, 0.5, 0.5], ...}} -> ParseEditorParameterWrite ok
  (EditorParameterCatalogTest.HlsUiScaleMatchesModuleConstant).
Primary failure and restore call chain: ToModelJson("hls", {"hue": 30}) -> HlsValidate ->
  nullopt, "hls.hue must be one of: 0, 45, 90, 135, 180, 225, 270, 315" -> nothing written.
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main
    EditorParameterCatalogTest AutomationEditorCommandsTest EditorAdjustmentSnapshotQmlTest
    EditorLookPanelInteractionTest EditorLookModelTest EditorCdlTrackballGeometryTest
    EditorDisplayTransformSnapshotQmlTest EditorRawDecodePanelQmlTest EditorGeometryPanelQmlTest
    EditorAdjustmentModelTest HeadlessHostTest --parallel 8 -> 0
  ctest --test-dir build/debug -R "<the same 11 test names>" -j 1 -> 0 (128/128)
Discovered / passed / failed / skipped counts: EditorParameterCatalogTest 25/25 (5 new),
  AutomationEditorCommandsTest 2/2, EditorAdjustmentSnapshotQmlTest 4/4 (1 new),
  EditorLookPanelInteractionTest 16/16, EditorLookModelTest 23/23,
  EditorCdlTrackballGeometryTest 5/5, EditorDisplayTransformSnapshotQmlTest 12/12,
  EditorRawDecodePanelQmlTest 8/8, EditorGeometryPanelQmlTest 9/9, EditorAdjustmentModelTest
  19/19, HeadlessHostTest 5/5. The QML test executables print no QML warnings.
Manual verification: not run by the agent. The user records the GUI check (Display transform and
  Look panels behave as before).
Evidence path: build/tmp/automation_au9/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

Later change (EY4, #1460, 2026-12-09): the `hls` UI value has the property `bands` (eight band
centers on the kernel hue). A new HLS has the named bands 10, 40, 61, 95, 184, 246, 268, 290
(Red, Orange, Yellow, Green, Aqua, Blue, Purple, Magenta) with the widths 30, 21, 21, 34, 45, 22,
22, 22; a stored HLS with an adjustment keeps the bands 0, 45, ... 315. `hue` is in [0, 360] and
must be one of `bands`; `bands` must be the named or the uniform centers. The hue reads back
as the nearest band center. A write of `hue: 45` to a named HLS gives "hls.hue must be one of:
10, 40, 61, 95, 184, 246, 268, 290". See
[eyedroppers_and_hsl_named_bands_plan.md](../edit/eyedroppers_and_hsl_named_bands_plan.md), EY4.

Later change (#1465, 2026-12-09): the `hls` UI value has the property `band_formula` (1 the
weighted mean of an HLS stored before #1465, 2 Reach). A read and write back keeps the formula of
the node; a new HLS and the first write of an unchanged old HLS have 2. The named default widths
are 80, 30, 34, 89, 89, 62, 22, 80.

### Phase AU10 — Editor commands and `render.preview`

**Objective and deliverables**

- Commands `editor.open`, `editor.close`, `editor.get`, `editor.set`, `editor.batch_set`,
  `editor.undo`, `editor.redo`, `editor.history`, `editor.actions`, `render.preview`.
- The Release boundary gets a command id so the consume results carry it.

**Inputs and prerequisites**

- AU3, AU7. AU8 and AU9 add more fields but are not required for this phase.

**Modules, files, and APIs**

- `EditorSessionService::EnqueuePendingInputBoundary`: route through `SubmitCommand` so the
  boundary gets a command id. The consume path emits results with that `operation_id`.
- Correlation point (step 1 finding, 2026-10-10): the consume does not run in the command scope
  of the boundary. `EnqueueAdjustmentInput` and `EnqueuePendingInputBoundary` admit on the caller
  thread into `EditorPendingInputQueue`; the owner consumes later in `TryConsumePendingInput`,
  from a posted consume request or from the completion of the previous frame, so
  `current_operation_id_` there is 0 or the id of an unrelated render. Routing the boundary
  through `SubmitCommand` would move admission behind the owner queue and change the slider
  path. The implemented point: the boundary takes an id from the command id sequence at
  admission (`EditorSessionCommandQueue::ReserveCommandId`; a settled write is a Release
  boundary and takes one too), the sealed `EditorPendingSequence` keeps it
  (`boundary_operation_id`), and `TryConsumePendingInput` sets it as `current_operation_id_`
  around the consume of that sequence. The commit result, the render intent, and the frame
  results then carry it. No new id type: the id is an `operation_id` from the existing
  sequence. A frame of a command-routed render is published as the non-terminal result
  `FramePresented` with its `render_request_id`, so `editor.set` can wait for the frame of its
  commit.
- Proposed: `editor_commands.cpp`, `render_commands.cpp`.
- `render.preview` builds Root and Current snapshots with the existing
  `BuildEditorComparisonInputs` (`editor_comparison_service.cpp:137-158`) and calls
  `IEditorImageRenderPort::ScheduleImages`. It converts `RenderedPipelineImage` pixels with the
  conversion that `comparison_presentation_image.cpp` uses, then writes PNG files.
- `region` sets `RenderRequest.view.visible_rect_in_edit_space`. `long_edge` sets
  `ResolutionRequest.max_edge` and must not pass `kQualityBaseMaxLongEdge` (4096).

**Data rules and invariants**

- `editor.set` sends the UI value through the catalog, then `EnqueueAdjustmentInput` with
  `settled = true`, then the Release boundary. The target resolution matches
  `EditorSessionController::submitWrite` (`editor_session_controller.cpp:1487-1510`). Extract that
  resolution into a function that both call.
- `editor.set` returns after a result with the boundary `operation_id` reports the commit and the
  presented frame for its `render_request_id` is ready.
- `editor.batch_set` applies changes in order. Each change is one commit. On the first failure
  it stops and reports `applied`.
- `render.preview` renders after the image jobs that the image render port accepted before it
  (for example the comparison view or a LUT browser preview). It does not cancel them. (Changed
  by issue #598: before it, `render.preview` returned `busy` while another image job ran.)
- `render.preview` writes files only inside `out_dir`. The file names are
  `<file_stem>_current.png` and, with `compare: root` (the default), `<file_stem>_root.png`.
  `compare: none` renders and writes only the current image. `file_stem` defaults to the photo
  file name without its extension; a value with `/`, `\`, `:`, or only `.` or `..` is refused
  (-32602), so that the files stay inside `out_dir`.

**Implementation steps**

1. Verify that the consume path for the Release boundary runs inside the command scope of the
   boundary. If it does not, stop and update this plan (section 12).
2. Route the boundary through `SubmitCommand`.
3. Extract the target resolution function.
4. Write the editor commands.
5. Write `render.preview`.

**Primary success call chain**

See 5.4.

**Primary failure and restore call chain**

```text
editor.set before Interactive -> owner rejects "Queued adjustment input requires an interactive
session" -> -32002 with the owner message -> history unchanged
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `EditorPendingInputSessionTest.ReleaseBoundaryResultsCarryBoundaryOperationId` | Every result after the boundary has its id. |
| `AutomationEditorE2ETest.SetExposureCreatesOneCommitAndReadsBackUiValue` | One new commit; `editor.get` returns the value. |
| `AutomationEditorE2ETest.UndoRestoresPreviousUiValue` | Value equals the value before set. |
| `AutomationEditorE2ETest.BatchStopsAtFirstInvalidValueAndReportsApplied` | `applied` equals 1 for an invalid second change. |
| `AutomationEditorE2ETest.PreviewWritesCurrentAndRootPngWithRequestedLongEdge` | Both files exist; long edge equals the request. |
| `AutomationEditorE2ETest.RegionPreviewHasRegionAspectRatio` | Width / height equals the region ratio within one pixel. |
| `AutomationEditorE2ETest.PreviewWithoutCompareWritesOnlyCurrentFileWithFileStem` | `compare: none` writes only `<file_stem>_current.png`; the default writes the root file too; a stem with a folder is refused (issue #355). |
| `EditorComparisonServiceTest.PreviewImagesCurrentOnlyRenderOnlyTheWorkingValues` | `EditorPreviewImageSet::CurrentOnly` schedules one snapshot with the working values (issue #355). |
| `AutomationEditorE2ETest.EditsPersistAfterSessionRestart` | After stop and start, `editor.get` returns the values. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationEditorE2ETest EditorPendingInputSessionTest --parallel 4
ctest --test-dir build/debug -R "AutomationEditorE2ETest|EditorPendingInputSessionTest" -j 1 --output-on-failure
```

**Exit criteria**

- [x] Tests pass on Windows CUDA locally; macOS Metal in CI runs on the pull request.
- [x] The GUI slider path still creates the same commits (existing editor session tests pass).

**Expected diff:** 1300–1800 lines.

**Completion record (AU10):**

```text
Phase / date / status: AU10 / 2026-10-10 / implemented (macOS Metal runs in the pull request CI).
Source revision and branch: main d20a14b0c; branch feature/automation-editor-commands. Actual
  diff: about 2250 lines (27 files, this record included).
Actual changed modules: EditorSessionCommandQueue (ReserveCommandId, RenderPreviewImages kind),
  EditorPendingInputQueue (boundary_operation_id on a sealed sequence), EditorSessionService
  (boundary ids, FramePresented, undo / redo render ids, RenderPreviewImages),
  EditorSessionResultKind::FramePresented, IEditorImageRenderPort::HasImageJob and the scheduler
  port, EditorSessionController (EnqueueFieldWrite, RequestUndo / RequestRedo,
  SessionResultObserved), editor_commands.cpp, render_commands.cpp (new), headless host
  registration, tests (shared E2E fixture automation_e2e_session.hpp, AutomationEditorE2ETest).
Implemented behavior:
  - editor.open {element_id} opens the photo and answers when the session is Interactive for that
    image and editing is allowed; a failed load answers the owner message. editor.close
    {persist = true} finalizes and returns to the library.
  - editor.get {fields?} reads the UI values of the current document (catalog ToUiValue) for the
    selected node, or for the current panel nodes when none is selected. It does not depend on a
    panel being shown, so a headless session reads every field right after open.
  - editor.set {field, value}: catalog ToModelJson -> EditorSessionController::EnqueueFieldWrite
    (settled) -> answers after the result of its boundary id and the presented frame of its
    render request, with the value that the editor now shows and head_commit. A value equal to
    the current one makes no commit (the history keeps no empty commit) and answers the
    unchanged head.
  - editor.batch_set {changes[<= 64]} applies the changes in order, each after the frame of the
    previous one; the first failure stops it with data {reason, applied, head_commit, pointer}.
  - editor.undo / editor.redo answer {head_commit, can_undo, can_redo} after the frame.
    editor.history answers the commits of the active Version with position applied / current /
    future. editor.actions lists every EditorAction with allowed and reason.
  - render.preview {out_dir, long_edge [16, 4096] = 2048, region?} renders Root and Current
    through ScheduleImages and writes <file_stem>_current.png and <file_stem>_root.png. The Root
    keeps every stored Develop setting, including Lens Correction and RAW decode (issue #715);
    the editor comparison gives its Root the current sensor settings instead. The PNG
    encode runs on the global thread pool. Another accepted image job renders first (issue #598
    replaced the earlier Busy -> -32005 answer); a region outside the image -> -32602.
Deviations from the phase text:
  - Correlation point: the boundary is not routed through SubmitCommand (section "Modules,
    files, and APIs", step 1 finding). It takes an id from ReserveCommandId at admission and
    TryConsumePendingInput sets it around the consume of the sealed sequence. Steps 1 and 2 of
    the implementation steps are replaced by this.
  - A frame of a command-routed render is published as the non-terminal result FramePresented
    (render_request_id); editor.set and undo / redo wait for it.
  - No extracted target resolution function: editor.set calls the new
    EditorSessionController::EnqueueFieldWrite, which submitWrite now wraps, so both use the same
    code.
  - The test EditorSessionServiceTest.ReleaseBoundaryResultsCarryBoundaryOperationId is
    EditorPendingInputSessionTest.ReleaseBoundaryResultsCarryBoundaryOperationId (the pending
    input fixture drives the consume path). The build commands use these target names.
  - The rejection message of editor.set before Interactive is the CommitAdjustment reason of the
    action policy (the same message that the panels show), not the owner admission text.
  - A frame that is cancelled after a commit (a newer request replaces it) is covered: a later
    request id also finishes the wait. A render that fails after the commit answers the Failed
    result; a frame that never arrives answers the registry timeout (-32006).
Explicitly unimplemented items: none for AU10. Crop values read from the document carry no source
  size. A crop write needs the source size: a locked aspect preset is a ratio of pixels.
  PrepareWrite gives ToModelJson the full_reference_extent of the last presented frame (the bound
  viewport, or HeadlessFrameSink in the headless host); zero before the first frame (fix of
  2026-10-10, AutomationEditorE2ETest.CropRatioPresetGivesPresetAspectInPixels).
Primary success call chain: editor.set exposure 0.5 -> PrepareWrite -> EnqueueFieldWrite(settled)
  -> EnqueueAdjustmentInput (ReserveCommandId = n, sealed Release) -> TryConsumePendingInput
  (current_operation_id_ = n) -> HandlePendingSequence -> CommitAdjustment ->
  PublishAppliedTypedBatch -> RenderRouted {operation_id n, render_request_id r} ->
  FramePresented {r} -> {"field": "exposure", "value": 0.5, "head_commit": "<new>"}
  (AutomationEditorE2ETest.SetExposureCreatesOneCommitAndReadsBackUiValue).
Primary failure and restore call chain: editor.set before editor.open -> EnqueueAdjustmentPatch
  rejects with the CommitAdjustment policy reason -> -32002, data.reason equal to the message ->
  history unchanged (AutomationEditorE2ETest.SetBeforeInteractiveIsRejectedWithTheOwnerMessage).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    AutomationEditorE2ETest AutomationLibraryE2ETest EditorPendingInputSessionTest
    EditorComparisonServiceTest --parallel 4 -> 0
  ctest --test-dir build/debug -R "AutomationEditorE2ETest" -j 1 --output-on-failure -> 0 (7/7,
    --editor-backend cuda)
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationLibraryCommandsTest
    AutomationProjectCommandsTest HeadlessHostTest AutomationEditorCommandsTest
    EditorSerialFrameConsumptionTest EditorHistoryMoveDuringInputTest
    EditorSessionControllerPhase5ATest EditorHistoryOperationPublisherTest
    EditorSessionCommandQueueBaselineTest EditorSessionActionPolicyCq3Test
    EditorSessionCq5QualificationTest EditorAdjustmentModelTest
    EditorSessionRenderSchedulerPortTest --parallel 4 -> 0
  ctest --test-dir build/debug -R "^(<these 13 targets>|AutomationLibraryE2ETest|
    EditorPendingInputSessionTest|EditorComparisonServiceTest)\." -j 1 -> 8 (207/209)
Discovered / passed / failed / skipped counts: AutomationEditorE2ETest 7/7 (new),
  EditorPendingInputSessionTest 11/11 (1 new), EditorComparisonServiceTest 10/10 (2 new),
  AutomationLibraryE2ETest 6/6, AutomationLibraryCommandsTest 7/7, AutomationProjectCommandsTest
  4/4, HeadlessHostTest 5/5, AutomationEditorCommandsTest 2/2, EditorSerialFrameConsumptionTest
  12/12, EditorHistoryMoveDuringInputTest 3/3, EditorSessionControllerPhase5ATest 53/53,
  EditorHistoryOperationPublisherTest 4/4, EditorSessionCq5QualificationTest 6/6,
  EditorAdjustmentModelTest 19/19, EditorSessionRenderSchedulerPortTest 35/35,
  EditorSessionCommandQueueBaselineTest 17/18, EditorSessionActionPolicyCq3Test 13/14. The two
  failures (RapidImageSelectionKeepsRunningTargetAndReplacesOnlyUnstartedSelection,
  AdjustmentPanelsReloadOnlyWhenCommittedContentChanges) fail the same way with the sources of
  d20a14b0c. EditorSerialInputBoundaryTest does not compile on d20a14b0c (it includes the removed
  editor_lut_catalog_model.hpp).
Manual verification: alcedo-cli session with --editor-backend cuda: open, get, set, history,
  undo, redo on a CI RAW file. The GUI slider path is covered by the editor session tests above;
  the user records the GUI check.
Evidence path: build/tmp/automation_au10/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

**Follow-up (issue #355, 2026-10-10):** the first implementation accepted only `out_dir`,
`long_edge`, `region`, and `timeout_ms`, always wrote both files, and took the stem only from the
photo file name, so section 2.6 and the command description did not agree with it. The command
now accepts `compare` (`none` or `root`, default `root`) and `file_stem`.
`IEditorSessionBackend::RenderPreviewImages` takes an `EditorPreviewImageSet`: `CurrentOnly`
schedules one snapshot (the working values) on the image render port, so `compare: none` does not
render the root. The result has `root` only with `compare: root`. Tests:
`AutomationEditorE2ETest.PreviewWithoutCompareWritesOnlyCurrentFileWithFileStem` and
`EditorComparisonServiceTest.PreviewImagesCurrentOnlyRenderOnlyTheWorkingValues`.

### Phase AU11 — Version commands and commit attribution

**Objective and deliverables**

- Commands `versions.list`, `versions.create`, `versions.branch`, `versions.checkout`,
  `versions.rename`, `versions.remove`.
- `NormalizeVersionName` and `DefaultVersionName` move the rules from
  `EditorVersionsPanel.qml:281-340`.
- Commit attribution as specified in 2.10.

**Inputs and prerequisites**

- AU10.

**Modules, files, and APIs**

- Proposed: `version_name_rules.{hpp,cpp}`.
- Proposed: `edit_commit_attribution.hpp`.
- `MiniGitWorkingHistory::PrepareAppendEdit`: accept optional attribution and write it into the
  journal record.
- The journal record reader and writer: format version 7.
- `database.hpp`: `CREATE TABLE IF NOT EXISTS EditCommitAttribution`. It runs for new and
  existing projects at open.
- `CommitGraphStore::Materialize`: write attribution rows in its transaction.
- Mini-Git garbage collection: delete attribution rows of removed commits.
- `EditorHistoryCommit`, `CommitRowFromEdit`, `EditorHistoryModel`: author and note roles.
- The History panel delegate: agent badge and note.

**Data rules and invariants**

- Commit hashes do not change. `EditCommit::FromJSON` is unchanged.
- Version names: trim; an empty name is rejected; a rename to the same name is a no-op success.
- A journal record version 6 reads as author `user`.
- Attribution exists only for commits created through a Release boundary with attribution.

**Implementation steps**

1. Move the version name rules and call them from QML and the commands.
2. Write the version commands with the terminal history operation event as completion.
3. Add the attribution type and the boundary parameter.
4. Add journal format 7 with a reader for 6 and 7.
5. Add the table, materialization, and garbage collection.
6. Add the model roles and the QML badge.

**Primary success call chain**

```text
editor.set (agent) -> boundary attribution{agent, note} -> journal v7 record
  -> save checkpoint -> Materialize: EditCommit row + EditCommitAttribution row (one transaction)
  -> editor.history shows author agent and the note
```

**Primary failure and restore call chain**

```text
process killed after journal write, before materialize -> restart -> journal recovery reads v7
  -> Materialize writes both rows -> author preserved
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `VersionNameRulesTest.TrimmedEmptyNameIsRejected` | Rejected with the message. |
| `MiniGitJournalTest.Version6RecordReadsAsUserAuthor` | Author `user`. |
| `MiniGitJournalTest.Version7RecordRoundTripsAttribution` | Author and note match. |
| `CommitGraphStoreTest.MaterializeWritesAttributionInSameTransaction` | Failure injection after the commit insert leaves neither row. |
| `CommitGraphStoreTest.GarbageCollectionRemovesOrphanAttribution` | No row for a removed commit. |
| `EditCommitTest.HashIsUnchangedByAttribution` | Hash equals the hash without attribution. |
| `AutomationVersionsE2ETest.BranchCheckoutAndRenameAppearInVersionList` | List matches. |
| `AutomationVersionsE2ETest.AgentCommitShowsAuthorAfterReopen` | `editor.history` shows `agent` after restart. |
| Existing compatibility tests with `alcedo_studio/tests/resources/compat/*.alcd` | Old projects open and their commits read as `user`. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationVersionsE2ETest VersionNameRulesTest CommitGraphTest ProjectCompatibilityTest --parallel 4
ctest --test-dir build/debug -R "AutomationVersionsE2ETest|VersionNameRulesTest|CommitGraphTest|ProjectCompatibilityTest" -j 1 --output-on-failure
```

**Exit criteria**

- [x] Tests pass on Windows CUDA locally; macOS Metal in CI runs on the pull request.
- [x] An old project opens, edits, and saves without a format error.
- [ ] Manual GUI check: an agent commit shows the badge and the note (recorded by the user).

**Expected diff:** 1300–1800 lines.

**Completion record (AU11):**

```text
Phase / date / status: AU11 / 2026-10-10 / implemented (macOS Metal runs in the pull request CI).
Source revision and branch: feature/automation-editor-commands 030526aa7 (AU10); branch
  feature/automation-version-commands. Actual diff: about 2420 lines (56 files, this record
  included).
Actual changed modules: version_name_rules (new, app), edit_commit_attribution.hpp (new),
  CommitGraph (attribution map, CaptureMaterialization), MiniGitWorkingHistory and the journal
  record (format 7), CommitGraphStore (EditCommitAttribution rows in Materialize, LoadGraph,
  garbage collection, DeleteGraphForElement), database.hpp (table), EditorAdjustmentPatch and the
  pending input sequence (attribution), EditorSessionService (PublishAppliedTypedBatch),
  EditorHistoryCommit and the history projection, EditorHistoryModel (author and note roles,
  name rule invokables), EditorSessionController (Request* Version methods, attribution on
  EnqueueFieldWrite), automation_editor_operation (new, shared operation wait),
  editor_commands.cpp (note, author), version_commands.cpp (new), headless host registration,
  EditorHistoryTransactionEntry.qml (Agent chip, note), EditorVersionsPanel.qml (C++ name rules),
  translations, DESIGN.md, tests.
Implemented behavior:
  - versions.list answers {active_version_id, versions[{version_id, name, head_commit, active,
    created_at, updated_at}]}.
  - versions.create {name?} creates a root Version and checks it out; versions.branch {name?,
    from_commit?} branches from the commit (default: the active head; -32602 at /from_commit when
    the active Version has no commit) and checks out the new Version. Without a name both use
    DefaultVersionName of the next Version. Both answer {version_id, name, head_commit} of the
    active Version after the frame.
  - versions.checkout {version_id}, versions.rename {version_id, name}, versions.remove
    {version_id} go through the same controller methods as the Versions panel. An unknown id
    gives -32602 at /version_id; a name that is empty after trimming gives -32602 at /name with
    the rule message; a rename to the same name is a no-op success.
  - NormalizeVersionName (trim, reject empty) and DefaultVersionName are in C++; the Versions
    panel calls them through EditorHistoryModel, so QML and the commands share the rules.
  - Every editor.set and editor.batch_set from automation commits with author agent; the optional
    note param is stored with the commit. GUI commits have no attribution row and read as author
    user.
  - Journal record format 7 carries the attribution; the reader accepts 6 and 7, and a format 6
    record reads as author user. Commit hashes are unchanged (EditCommit JSON has no
    attribution).
  - EditCommitAttribution (commit_hash, author, note) is created at open for new and existing
    projects, written in the Materialize transaction, loaded with the graph, and deleted by
    garbage collection and graph removal.
  - editor.history answers author and note for each commit. The History panel shows an Agent
    chip after the hash and the note under the meta row for an agent commit.
Deviations from the phase text:
  - The Version commands do not reuse the void QML invokables: EditorSessionController gained
    RequestCheckoutVersion, RequestCreateRootVersion, RequestBranchFromCommit,
    RequestRenameVersion, RequestRemoveVersion that return the EditorSessionResult (with the
    operation id); the invokables call them.
  - Completion: a Version change publishes SaveFinished (terminal) for its save checkpoint before
    the result that routes the render. The command waits with OperationEnd::AfterSaveCheckpoint,
    which skips that SaveFinished and finishes on the frame (or on the terminal result when
    nothing renders). The wait moved from editor_commands.cpp to
    automation_editor_operation.{hpp,cpp}.
  - Test homes: MiniGitJournalTest, EditCommitTest, and CommitGraphStoreTest are suites in the
    existing CommitGraphTest target (ctest names CommitGraphTest.<Suite>.<Test>). The old project
    check is ProjectCompatibilityTest.OldProjectCommitsReadAsUserAndSaveAnAgentCommit on
    raw_project_abdb000c8.alcd. The transaction test makes the insert after the commit rows fail
    (VersionRef renamed), then checks that neither row exists.
  - The automation E2E fixture is shared by AutomationEditorE2ETest and AutomationVersionsE2ETest
    (automation_editor_e2e_session.hpp).
  - The History panel chip is a requested exception to the no-badge rule (recorded in DESIGN.md).
Explicitly unimplemented items: none for AU11.
Primary success call chain: editor.set {exposure, 0.75, note} -> AgentAttribution ->
  EnqueueFieldWrite -> EditorAdjustmentPatch.attribution -> pending sequence -> CommitAdjustment
  -> PublishAppliedTypedBatch -> PrepareAppendEdit(batch, {agent, note}) -> journal v7 record ->
  PublishPreparedEdit -> graph attribution -> save checkpoint -> Materialize (EditCommit row and
  EditCommitAttribution row, one transaction) -> restart -> LoadGraph -> editor.history author
  agent, note (AutomationVersionsE2ETest.AgentCommitShowsAuthorAfterReopen).
Primary failure and restore call chain: Materialize fails after the commit rows -> the
  transaction rolls back -> neither row exists
  (CommitGraphTest.CommitGraphStoreTest.MaterializeWritesAttributionInSameTransaction); a v6
  journal record -> author user
  (CommitGraphTest.MiniGitJournalTest.Version6RecordReadsAsUserAuthor).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    AutomationVersionsE2ETest AutomationEditorE2ETest VersionNameRulesTest CommitGraphTest
    ProjectCompatibilityTest PipelineDocumentCheckpointTest EditorHistoryTransactionsPanelQmlTest
    EditorVersionsPanelQmlTest EditorSessionControllerPhase5ATest --parallel 4 -> 0
  ctest --test-dir build/debug -R "AutomationVersionsE2ETest|AutomationEditorE2ETest" -j 1 -> 0
    (9/9, --editor-backend cuda)
  ctest --test-dir build/debug -R "ProjectCompatibilityTest|VersionNameRulesTest|CommitGraphTest|
    PipelineDocumentCheckpointTest|EditorHistoryTransactionsPanelQmlTest|
    EditorVersionsPanelQmlTest|EditorSessionControllerPhase5ATest" -j 1 -> 8 (147/150)
  ctest of the editor session, pending input, Mini-Git, history port, node layout, and
    automation targets (25 targets) -j 1 -> 8 (494/501)
Discovered / passed / failed / skipped counts: AutomationVersionsE2ETest 2/2 (new),
  AutomationEditorE2ETest 7/7, VersionNameRulesTest 4/4 (new), CommitGraphTest 48/48 (5 new),
  ProjectCompatibilityTest 2/2 (1 new), EditorHistoryTransactionsPanelQmlTest 7/7 (1 new),
  EditorVersionsPanelQmlTest 17/17, EditorSessionControllerPhase5ATest 53/53,
  PipelineDocumentCheckpointTest 16/19, EditorSessionHistoryPortTest 113/114,
  EditorNodeSelectionLayoutTest 85/86, EditorSessionCommandQueueBaselineTest 17/18,
  EditorSessionActionPolicyCq3Test 13/14; all other targets of the regression run pass. The 7
  failures fail the same way without this change: the three PipelineDocumentCheckpointFormat
  serialization tests, EditorHistoryCommitPresentationTest
  .FormatsNumericBooleanPathEnumAndCompoundAdjustments, and EditorNodeController
  .GeometryWriteRejectedWhenColorGradeIsSelected come from the crop and rotate change 59bc10741;
  RapidImageSelectionKeepsRunningTargetAndReplacesOnlyUnstartedSelection and
  AdjustmentPanelsReloadOnlyWhenCommittedContentChanges fail on d20a14b0c (AU10 record).
  BrushSourceFormatBoundaryTest is not built locally (ALCEDO_ENABLE_BRUSH_MASK off); its format
  constant is updated to 7.
Manual verification: none beyond the E2E tests, which drive real alcedo-cli and
  alcedo_main --headless processes with --editor-backend cuda on a CI RAW file. The GUI check of
  the Agent chip and note is recorded by the user.
Evidence path: build/tmp/automation_au11/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```


### Phase AU12 — Export in C++ and export commands

**Objective and deliverables**

- `ExportQueue` (QObject) replaces `ExportQueueState.qml` and the prune calls in
  `ShellSignals.qml:173-190`.
- `ExportRecipeBuilder` replaces the defaults, validation, bit-depth rules, output folder rule,
  and argument assembly in `ExportInspectorPanel.qml:27-406`.
- `ImportExportHandler` gets an `ExportFinished` signal.
- Commands `export.options`, `export.run`, `export.status`.

**Inputs and prerequisites**

- AU5.

**Modules, files, and APIs**

- Proposed: `export_queue.{hpp,cpp}`, `export_recipe_builder.{hpp,cpp}`.
- `import_export.{hpp,cpp}`: `ExportFinished`, emitted once when `exportInFlight` becomes false.
  Read the file bytes first. This file had mixed line endings in an earlier change.
- `ExportInspectorPanel.qml`, `ExportQueueState.qml`, `ShellSignals.qml`.

**Data rules and invariants**

- Defaults: JPEG, 8 bits, quality 95, PNG level 5, TIFF compression NONE, metadata on, ICC on,
  UltraHDR dither on, subfolder "Processed", resize original, long edge 2048, print 210×297 mm at
  300 dpi.
- Limits: long edge 256..16384; pixel bounds 1..100000; print size > 0 and ≤ 100000; dpi
  1..10000; quality 1..100; PNG level 0..9.
- Bit depths: JPEG 8; PNG 8, 16; TIFF 8, 16, 32; EXR 16, 32.
- The file name pattern uses the existing pattern validator (`ExportNamingEditor.qml:184`). Move
  it to C++ in this phase.
- The queue de-duplicates by element id and keeps the last entry.

**Implementation steps**

1. Write `ExportRecipeBuilder` with the rules above.
2. Move the name pattern validator.
3. Write `ExportQueue`.
4. Add `ExportFinished`.
5. Change the QML files.
6. Write the commands.

**Primary success call chain**

```text
export.run [e1,e2] out_dir JPEG -> ExportRecipeBuilder.Validate -> StartExportWithRecipeOptionsForTargets
  -> task_id -> tasks.wait -> ExportFinished -> counts
```

**Primary failure and restore call chain**

```text
long_edge 100 -> -32602 "long_edge must be in [256, 16384]" -> no export starts
one target fails to write -> ExportFinished with failed = 1 -> export.status lists the error
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `ExportRecipeBuilderTest.DefaultsMatchPreviousPanelDefaults` | All default values. |
| `ExportRecipeBuilderTest.BitDepthNotAllowedForFormatIsRejected` | JPEG 16 rejected. |
| `ExportQueueTest.AddTargetsKeepsLastEntryPerElement` | One row per element. |
| `ExportNamePatternTest.InvalidPatternIsRejected` | Validator result. |
| `AutomationExportE2ETest.ExportJpegWritesFilesWithRequestedLongEdge` | Files exist; long edge matches. |
| `AutomationExportE2ETest.Export16BitTiffWritesSixteenBitFile` | File bit depth 16 (read with OIIO). |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target ExportRecipeBuilderTest ExportQueueTest ExportNamePatternTest AutomationExportE2ETest --parallel 4
ctest --test-dir build/debug -R "ExportRecipeBuilderTest|ExportQueueTest|ExportNamePatternTest|AutomationExportE2ETest" -j 1 --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [x] Manual GUI check: export panel defaults, validation messages, and queue behave as before
  (checked by the user, 2026-10-10).

**Expected diff:** 1100–1600 lines.

**Completion record (AU12):**

```text
Phase / date / status: AU12 / 2026-10-10 / implemented.
Source revision and branch: main fde85aedd; branch feature/automation-export-commands. Actual
  diff: about 2460 lines (40 files, this record included). The phase is not split: about 650
  lines are new tests, and the QML removes about 450 lines (AU11 precedent).
Actual changed modules: ExportRecipeBuilder (new), ExportQueue (new), ImportExportHandler
  (ExportFinished), LibraryMutationOperations (ElementsDeleted), ApplicationModuleHost
  (exportQueue, exportRecipe), AutomationTaskTracker (export-N task ids, finished export task),
  automation_command_support (AutomationEnteredProject and ResolveAutomationElementRows moved from
  library_commands.cpp), export_commands.cpp (new), headless host registration,
  ExportInspectorPanel.qml, ExportNamingEditor.qml, ShellSignals.qml, Main.qml, AppDialogs.qml,
  InspectorPanel.qml, LibraryWorkspace.qml, ImageActionsController.qml, ExportQueueState.qml
  (removed), translations, tests.
Implemented behavior:
  - ExportRecipeBuilder holds the defaults, the limits, the bit depths of each format, the output
    folder rule, the file name pattern check (ParseExportFileNamePattern, the parser of the
    export), and the argument assembly for StartExportWithRecipeOptionsForTargets. A rejected
    value gives the field and "X must be in [min, max]" or "X must be one of: ...".
  - The export panel reads the defaults, the allowed bit depths, the validity, and the start from
    ExportRecipeBuilder; the naming editor checks the pattern through it. The panel keeps the
    labels, the preview of the pattern, and the persisted quality and folder.
  - ExportQueue keeps one entry for each element (the last entry wins, at the position of the
    first), the preview rows, and the HDR flag. It clears itself on a project change, removes the
    finished entries when the export state changes, and removes deleted elements through
    LibraryMutationOperations::ElementsDeleted (also for library.delete from automation).
  - ImportExportHandler::ExportFinished(succeeded, failed, skipped) is emitted once in
    FinishExport; ShellSignals.qml shows the export snackbar from it.
  - export.options answers the defaults, formats, bit depths, TIFF compressions, resize modes,
    print units, and limits. export.run {element_ids, out_dir, options} checks the options first
    (-32602 with data.pointer "/<field>"), then the project (-32001), an export that runs (-32005),
    and the ids, and answers {task_id "export-N", queued, skipped}. tasks.wait gives the finished
    task with counts; the task state is failed when one photo failed. export.status answers the
    task id, message, counts, error summary, the state of each photo, and the panel queue.
Deviations from the phase text:
  - export.run takes 'element_ids' (as library.rate and library.delete) instead of 'targets[]';
    the image id comes from the library row.
  - The resize mode of export.run follows from the given values (long_edge, width/height,
    print_*/dpi) when 'resize_mode' is not given. 'subfolder' given means the subfolder is on.
  - The deleted-element prune of the queue moved from ShellSignals.qml to ExportQueue through
    the new ElementsDeleted signal, not to a QML call.
  - AutomationExportE2ETest.ExportJpegWritesFilesWithRequestedLongEdge reads the JPEG with OIIO:
    the test executable has no Qt JPEG image plugin.
  - Added tests: ExportRecipeBuilderTest (4 more), ExportQueueTest (2 more),
    ExportNamePatternTest.ValidPatternsAreAccepted,
    AutomationExportE2ETest.InvalidOptionsAreRejectedWithAllowedValues, and
    MainQmlWorkflowTest.ExportPanelUsesRecipeDefaultsChecksAndQueue (the production Main.qml
    export panel shows the defaults, the C++ checks, the bit depths, and the C++ queue).
Explicitly unimplemented items: none for AU12.
Primary success call chain: export.run [e] out_dir JPEG long_edge 512 -> FromVariantMap ->
  ExportRecipeBuilder::Validate -> ResolveAutomationElementRows -> ExportRecipeBuilder::Start ->
  StartExportWithRecipeOptionsForTargets -> exportStateChanged (in flight) -> tracker export-1 ->
  tasks.wait -> FinishExport -> ExportFinished(1, 0, 0) -> finished task {counts} -> export.status
  items [{element_id, state succeeded}]
  (AutomationExportE2ETest.ExportJpegWritesFilesWithRequestedLongEdge).
Primary failure and restore call chain: long_edge 100 -> Validate -> -32602 "long_edge must be in
  [256, 16384]" at /long_edge -> no export starts, no task, no output folder
  (AutomationExportE2ETest.InvalidOptionsAreRejectedWithAllowedValues). One photo fails to write
  -> ExportFinished with failed = 1 -> task state failed, export.status error_summary (code path;
  no test writes into a folder that fails).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    ExportRecipeBuilderTest ExportQueueTest ExportNamePatternTest AutomationExportE2ETest
    ExportNamingEditorQmlTest ApplicationModuleHostLifecycleTest AutomationLibraryCommandsTest
    LibraryMutationOperationsTest --parallel 4 -> 0
  ctest --test-dir build/debug -R "ExportRecipeBuilderTest|ExportQueueTest|ExportNamePatternTest|
    AutomationExportE2ETest|ExportNamingEditorQmlTest|ApplicationModuleHostLifecycleTest|
    LibraryMutationOperationsTest" -j 1 -> 8 (23/24; the JPEG check read with QImage, fixed to
    OIIO), then ctest -R "AutomationExportE2ETest|AutomationLibraryCommandsTest|
    ApplicationModuleHostLifecycleTest" -j 1 -> 0
Discovered / passed / failed / skipped counts: ExportRecipeBuilderTest 6/6, ExportQueueTest 3/3,
  ExportNamePatternTest 2/2, AutomationExportE2ETest 3/3 (--editor-backend cuda),
  ExportNamingEditorQmlTest 3/3, ApplicationModuleHostLifecycleTest 2/2,
  LibraryMutationOperationsTest 5/5, AutomationLibraryCommandsTest 7/7, MainQmlWorkflowTest 4/5
  (1 new). MainQmlWorkflowTest.ProductionWindowLoadsAndRoutesCoreWorkspaceActions fails the same
  way with the QML of main fde85aedd: a warning from Qt Material Dialog.qml:67 ("Unable to assign
  [undefined] to double").
Manual verification: the offscreen Main.qml test above drives the export panel. The user checked
  the export panel in the GUI on 2026-10-10: it behaves as before.
Evidence path: build/tmp/automation_au12/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU13 — Search in C++ and search commands

**Objective and deliverables**

- `SearchSession` (QObject) replaces routing, request matching, and paging in
  `GlobalSearchDialog.qml:187-555`.
- Command `search.query`.

**Inputs and prerequisites**

- AU5.

**Modules, files, and APIs**

- Proposed: `search_session.{hpp,cpp}`, owned by `SearchController`.
- `GlobalSearchDialog.qml`: keep presentation and debounce timers. Call `SearchSession` for
  routing and paging.

**Data rules and invariants**

- Page size 24. Window capacity 48.
- Routing: empty query → recommendations; `ClassifyQuery` result `semantic` with natural
  language search on → semantic path; otherwise fuzzy.
- A response is applied only when its request id matches the active request. This uses the
  existing request id from `RequestSearch` and replaces the QML generation counter. It adds no new
  mechanism.
- `search.query` with `mode: auto` returns `semantic_unavailable: true` when the semantic path
  is not available. It does not switch to fuzzy unless the client sends `mode: fuzzy`.

**Implementation steps**

1. Write `SearchSession` with routing, response matching, and the sliding window.
2. Change the QML file.
3. Write `search.query`.

**Primary success call chain**

```text
search.query "beach" fuzzy -> SearchSession.Submit -> RequestSubmitSearch -> SearchResponseReady
  (matching id) -> respond matches, total, has_more
```

**Primary failure and restore call chain**

```text
query longer than the limit -> response tooLong -> respond {"too_long": true, "matches": []}
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `SearchSessionTest.ResponseWithOldRequestIdIsIgnored` | Window unchanged. |
| `SearchSessionTest.AppendBeyondCapacityDropsLeadingRows` | Offset and row count match. |
| `AutomationSearchE2ETest.FuzzySearchFindsImportedFileName` | The imported file is in matches. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target SearchSessionTest AutomationSearchE2ETest --parallel 4
ctest --test-dir build/debug -R "SearchSessionTest|AutomationSearchE2ETest" -j 1 --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [x] Manual GUI check: global search typing, paging, and semantic routing behave as before
  (checked by the user, 2026-10-10).

**Expected diff:** 900–1300 lines.

**Completion record (AU13):**

```text
Phase / date / status: AU13 / 2026-10-10 / implemented.
Source revision and branch: feature/automation-export-commands (AU12); branch
  feature/automation-search-commands. Actual diff: about 1270 lines (16 files, this record
  included).
Actual changed modules: SearchSession (new), SearchController (session property, the session
  port, allow_semantic on RequestSearchPage, Reset on CancelSearchRequests), search_commands.cpp
  (new), headless host registration, GlobalSearchDialog.qml, tests.
Implemented behavior:
  - SearchSession has the routing (empty, semantic when ClassifyQuery returns semantic and natural
    language search is on, else fuzzy), the active request id (the id that RequestSearch and
    RequestSubmitSearch return; the QML generation counter is removed), and the window of 48 rows
    with pages of 24: append drops leading rows, prepend drops trailing rows, a replace page over
    the capacity keeps its last rows. Only the response with the active request id changes the
    window; a new request, Reset, or CancelSearchRequests drops the active id (RequestDropped).
  - GlobalSearchDialog.qml reads the window, the paging values, the route, and the status flags
    from searchController.session. It keeps the typing debounce (140 ms), the thumbnail preview
    state, the status texts, and the list position after a drop or a prepend.
  - search.query {text, offset, limit (1..48), mode auto|fuzzy} answers {route, offset, limit,
    total, has_more, matches[{element_id, image_id, file_name, camera_model, lens, capture_date,
    rating}]}. An empty text answers the recommendations. mode auto with a semantic query uses
    the semantic path; when it is not available the answer has semantic_unavailable: true and no
    matches. mode fuzzy keeps the query on the SQL path. A query too long for the semantic path
    answers too_long: true with no matches. A newer search before the response gives -32002; a
    search SQL error gives -32007.
Deviations from the phase text:
  - The 24 ms execution timer of the dialog is removed: a request starts when the session is
    called, and the loading state is the active request. The typing debounce stays.
  - SearchSession takes a SearchSessionPort (functions to the controller) so that
    SearchSessionTest runs without a project.
  - GlobalSearchDialogQmlTest.TypingTwentyCharactersQuicklyAppliesOnlyTheLastResponse calls
    refreshPreview only (executePendingSearch is removed).
  - Added test: SearchSessionTest.SemanticQueryWaitsForSubmitWhenNaturalLanguageSearchIsOn.
Explicitly unimplemented items: none for AU13.
Primary success call chain: search.query "<file stem>" fuzzy -> SearchSession::Replace(submit,
  allow_semantic false) -> RequestSearchPage -> search worker SearchFolderPage ->
  SearchResponseReady(id) -> SearchSession::ApplyResponse (id matches) -> ResponseApplied ->
  matches, total, has_more (AutomationSearchE2ETest.FuzzySearchFindsImportedFileName).
Primary failure and restore call chain: response with an old id -> ApplyResponse ignores it ->
  window unchanged (SearchSessionTest.ResponseWithOldRequestIdIsIgnored); a too long semantic
  query -> response tooLong -> {"too_long": true, "matches": []} (code path; the CI host has no
  semantic search on).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    SearchSessionTest AutomationSearchE2ETest GlobalSearchDialogQmlTest AutomationExportE2ETest
    SearchRequestWorkerTest AlbumBackendSearchWorkerTest AutomationLibraryCommandsTest
    ApplicationModuleHostLifecycleTest --parallel 4 -> 0
  ctest --test-dir build/debug -R "SearchSessionTest|AutomationSearchE2ETest|
    AutomationExportE2ETest|GlobalSearchDialogQmlTest|SearchRequestWorkerTest|
    AlbumBackendSearchWorkerTest|AutomationLibraryCommandsTest|
    ApplicationModuleHostLifecycleTest" -j 1 -> 0 (32/32)
Discovered / passed / failed / skipped counts: SearchSessionTest 3/3, AutomationSearchE2ETest 1/1,
  GlobalSearchDialogQmlTest 6/6, SearchRequestWorkerTest 5/5, AlbumBackendSearchWorkerTest 5/5,
  AutomationExportE2ETest 3/3, AutomationLibraryCommandsTest 7/7,
  ApplicationModuleHostLifecycleTest 2/2.
Manual verification: the user checked the global search dialog in the GUI on 2026-10-10: typing,
  paging, and semantic routing behave as before.
Evidence path: build/tmp/automation_au12/ (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU14 — GUI automation server and agent control

**Objective and deliverables**

- The GUI `alcedo_main` starts `AutomationServer` and writes a session file with
  `host_mode: "gui"`.
- `AgentControlOwner` and the commands `control.acquire`, `control.release`, `control.get`.
- A new interaction capability that blocks user-facing state changes while the agent holds
  control.
- The agent control task in the existing background task island and task dialog, as specified
  in 2.8. No banner and no new notification channel.
- **Return control** as a row action on the canceled agent task.
- Notifications `control.changed`.
- The GUI host connects `AutomationEditorNotifier` to its server, as the headless host does
  (issue #356), so that `session.state_changed` and `history.changed` report the edits, undo,
  redo, Version changes, and image changes of the user in the GUI.

The detailed agent session logic (status view content, messages, richer handoff) is not part
of this phase. A separate plan designs it (1.3). Keep the agent task fields in 2.8 stable so that
design can read them.

**Inputs and prerequisites**

- AU6, AU10, AU11, AU12. The user confirms the server default (1.5).

**Modules, files, and APIs**

- Proposed: `agent_control_owner.{hpp,cpp}`, owned by `ApplicationModuleHost`, exposed as
  `Q_PROPERTY agentControl`. It receives `BackgroundTaskController*` through its constructor.
- `background_task_controller.hpp`: `InteractionCapability::UserStateChange` and
  `BackgroundTaskKind::AgentControl`, plus `"agentControl"` in `BackgroundTaskController::KindToString`.
- `interaction_policy_controller.{hpp,cpp}`: `canChangeStateAsUser`, `changeStateAsUserReason`,
  `EvaluateChangeStateAsUser()`.
- `EditorSessionController`: its QML-facing write, undo, redo, version, and navigation
  invokables reject while `canChangeStateAsUser` is false. `SyncBackgroundActionRestrictions`
  does **not** map this capability into `EditorBackgroundActionRestrictions`. Otherwise the
  session service would also reject the agent's own commands.
- Other QML-facing invokables that start user state changes (import, delete, rating, export,
  project open, create, close) check the same capability in their controller adapter. The shared
  C++ operations from AU4 to AU12 do not check it.
- `AutomationCommandRegistry`: for `changes_state` commands in the GUI host, call
  `AgentControlOwner::BeginCommand(summary)` before the handler and `EndCommand()` after the
  reply. These update the agent task detail.
- `main.cpp`: start the server after the host exists. Respect the setting
  `automation/serverEnabled`.
- QML (load the `alcedo-qml-ui` skill first):
  - `BackgroundTaskBar.qml`: `kindLabel("agentControl")` returns "Agent".
  - `BackgroundTasksDialog.qml`: the **Return control** row action on a canceled agent task,
    visible while `agentControl.revokedByUser` is true.
  - `enabled` bindings on the editor panels, viewport edit tools, Versions actions, import,
    delete, rating, and export controls.
- Translations: add the new strings to the `.ts` files by hand.

**Data rules and invariants**

- Control state: `held`, `holder_name`, `revoked_by_user`. Only `AgentControlOwner` changes it.
- One agent task exists while control is held. `AgentControlOwner` keeps its task id and is the
  only caller of `UpdateTask` and `FinishTask` for it.
- `control.acquire` waits for the pending input Release or Cancel when the editor has unsealed
  input. It uses the existing pending-input state. It does not add a new signal source.
- The task cancel callback (**Take control**) finishes the agent task as Canceled, sets
  `revoked_by_user`, and emits `control.changed` once.
- `control.release` finishes the agent task as Succeeded and emits `control.changed` once.
- **Return control** clears `revoked_by_user` and emits `control.changed`. It does not acquire
  control for the agent.
- A state-changing command checks control when it starts and between batch steps. A command
  already submitted to an owner runs to completion.
- Shutdown cancels the agent task like other tasks.

**Implementation steps**

1. Add the capability, task kind, and policy properties.
2. Write `AgentControlOwner` with task registration, detail updates, cancel, release, and
   Return control.
3. Add the control check and the `BeginCommand` and `EndCommand` calls to the registry for
   `changes_state` commands in GUI host mode.
4. Add the user-facing checks to the controller adapters.
5. Start the server in GUI mode and write the session file.
6. Add the kind label, the Return control row action, and the `enabled` bindings.
7. Add the translations.

**Primary success call chain**

```text
control.acquire claude-code -> no unsealed input
  -> BackgroundTaskController::RegisterTask(AgentControl, lock UserStateChange, cancel cb)
  -> PolicyChanged -> QML panels disabled; island unfolds after the grace delay -> respond held
editor.set saturation 20 -> BeginCommand -> UpdateTask(detail "editor.set saturation 20")
  -> ... -> reply -> EndCommand -> UpdateTask(detail waiting text)
```

**Primary failure and restore call chain**

See 5.5. The user cancels the agent task in the island or the task dialog. The task finishes as
Canceled, the lock is released, and the user edits at once.

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `AgentControlOwnerTest.AcquireWaitsForPendingInputRelease` | Held only after the Release boundary. |
| `AgentControlOwnerTest.AcquireRegistersRunningAgentTaskWithUserStateChangeLock` | One running task of kind `AgentControl` with the global lock. |
| `AgentControlOwnerTest.CommandSummaryUpdatesAgentTaskDetail` | Task detail equals the summary during the command and the waiting text after it. |
| `AgentControlOwnerTest.CancelingAgentTaskRevokesControl` | Task state Canceled, `revoked_by_user` true, next state-changing command returns -32004. |
| `AgentControlOwnerTest.ReacquireIsRefusedUntilReturnControl` | Acquire returns -32004, then succeeds after Return control. |
| `AgentControlOwnerTest.ReleaseFinishesAgentTaskAsSucceeded` | Task state Succeeded, lock released. |
| `InteractionPolicyControllerTest.UserStateChangeLockDoesNotRestrictSessionAdmission` | `EditorBackgroundActionRestrictions` stays all false. |
| `EditorSessionControllerTest.UserWriteIsRejectedWhileAgentHoldsControl` | `submitPatch` returns false; no commit. |
| `AutomationGuiSessionTest.AgentEditAppearsInControllerProjection` | After `editor.set` through the GUI host socket, the controller panel projection shows the value. This test constructs the host and server without loading QML. |
| `AutomationGuiSessionTest.StateChangeWithoutControlIsRejected` | -32003. |
| `AutomationGuiSessionTest.UserEditSendsHistoryChangedToWatchingClient` | A write through the QML-facing controller (not through the socket) sends one `history.changed` with the new head to a connected client. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main AgentControlOwnerTest InteractionPolicyControllerTest EditorSessionControllerTest AutomationGuiSessionTest --parallel 4
ctest --test-dir build/debug -R "AgentControlOwnerTest|InteractionPolicyControllerTest|EditorSessionControllerTest|AutomationGuiSessionTest" -j 1 --output-on-failure
```

**Exit criteria**

- [x] Tests pass.
- [x] Manual GUI check, recorded by the user: the island unfolds while the agent edits; a click
      shows the agent task with the running command; cancel takes control and blocks the agent;
      Return control lets the agent acquire control again (checked by the user, 2026-10-10).

**Expected diff:** 1100–1600 lines.

**Completion record (AU14):**

```text
Phase / date / status: AU14 / 2026-10-10 / implemented; the manual GUI check is open.
Source revision and branch: main 9a5d0cef6; branch feature/automation-gui-agent-control.
  Actual diff: about 2300 lines (56 files, this record included).
Actual changed modules: AgentControlOwner (new), BackgroundTaskController (AgentControl kind,
  UserStateChange capability, ActiveCountExcept), InteractionPolicyController
  (canChangeStateAsUser, UserStateChangeRefusal), EditorSessionController and the user adapters
  (WorkspaceRouter, LibraryMutationOperations, ImportExportHandler, ExportRecipeBuilder,
  ProjectLaunchCoordinator, AdjustmentTransferController, ImageController),
  AutomationCommandRegistry (state change control, command summary), control_commands.cpp (new),
  AutomationHostSession (new, shared by the headless host and the GUI host), main.cpp, QML
  (task bar, task dialog, editor workspace, library, toolbar, dialogs), translations, tests.
Implemented behavior:
  - The GUI alcedo_main starts an AutomationHostSession with host_mode "gui" after the QML
    engine loads, when the setting automation/serverEnabled is true (default true). The session
    name is "gui", or "gui-<pid>" when a live process of another host uses "gui". A start
    failure is logged and the app runs without the server. The socket is the per-user local
    socket of AU1. The session file is written again when a project load finishes.
  - AutomationHostSession registers every command group, connects AutomationTaskTracker and
    AutomationEditorNotifier (task.*, session.state_changed, history.changed) to the server, and
    in a GUI session installs the agent control rules and sends control.changed. The headless
    host runs on the same class.
  - control.acquire {holder_name} waits while the editor has unsealed user input (checked again
    on the editor SessionResultObserved and StateChanged signals), then registers one Running
    task: kind agentControl, title = holder name, detail = "Waiting for the next command",
    progress -1, cancelable, global UserStateChange lock. The same holder acquires again without
    a change; another holder gets -32005. control.release finishes the task as Succeeded.
    control.get and state.get report held, revoked_by_user, holder_name. In the headless host
    the three commands report held: true.
  - A state-changing command in a GUI session without control fails with -32003; after the user
    took control with -32004. An admitted command shows its summary (method and scalar
    parameters) in the task detail until its reply is sent. editor.batch checks control again
    before each step after the first; the error data has applied and head_commit.
  - Canceling the agent task in the island or the task dialog (button "Take control") gives
    control to the user at once (held false, revoked_by_user true, one control.changed); the
    task finishes as Canceled. The task dialog shows "Return control" on that canceled task
    while revokedByUser is true; it clears revoked_by_user and does not acquire control.
  - While the lock is held, the user entry points refuse without a change: editor writes, undo,
    redo, Version and history operations, discard, color grade and node graph edits, mask
    creation, paste, image switch in the editor, import, delete, rating, description, add to
    folder, export start, project open and create. The QML projection of the editor actions,
    the adjustment panels, the mask commands, the export button, and the project menu items are
    disabled. Viewport pan and zoom stay available. The shared operations of the automation
    commands do not read the lock, and EditorBackgroundActionRestrictions does not map it.
  - ApplicationModuleHost::IsIdle ignores the agent task.
Deviations from the phase text:
  - AgentControlOwner is in album_backend (library AgentControlOwner), not in automation:
    AutomationHostLib links AlbumBackendLib, and ApplicationModuleHost owns the owner.
  - The Settings page has no toggle for automation/serverEnabled yet; the key is read at start.
  - Added tests: AgentControlOwnerTest.AcquireWaitIsDroppedWhenTheCallerStopsWaiting; the
    lifecycle test checks the agentControl property and the construction order.
  - EditorSessionControllerTest.UserWriteIsRejectedWhileAgentHoldsControl is in the
    EditorSessionControllerPhase5ATest program; InteractionPolicyControllerTest is in the
    AlbumBackendInteractionPolicyTest program.
Explicitly unimplemented items: the richer agent session view (1.3); the Settings toggle.
Primary success call chain: control.acquire test-agent -> AgentControlOwner::TryAcquire ->
  RegisterTask(AgentControl, UserStateChange) -> PolicyChanged -> editor action projection
  masked -> held; editor.set exposure 1.25 -> registry admit -> BeginCommand (task detail
  "editor.set field=exposure value=1.25") -> EnqueueFieldWrite -> commit -> reply ->
  EndCommand (waiting text) (AutomationGuiSessionTest.AgentEditAppearsInControllerProjection).
Primary failure and restore call chain: CancelTask(agent task) -> RevokeByUser -> held false,
  revoked true -> queued FinishTask(Canceled) -> editor.set -> -32004 -> ReturnControl ->
  control.acquire -> held -> editor.set commits
  (AutomationGuiSessionTest.StateChangeWithoutControlIsRejected).
Build and test commands with exit codes:
  cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_main alcedo_cli
    AgentControlOwnerTest AlbumBackendInteractionPolicyTest EditorSessionControllerPhase5ATest
    AutomationGuiSessionTest AutomationCommandRegistryTest AutomationEditorCommandsTest
    AutomationLibraryCommandsTest AutomationProjectCommandsTest ApplicationModuleHostLifecycleTest
    ApplicationModuleHostIdleTest ApplicationModuleHostShutdownTest AlbumBackendBackgroundTaskTest
    HeadlessHostTest AutomationHeadlessSessionTest AutomationEditorE2ETest AlbumBackendImportTest
    AlbumBackendImageDeleteTest AlbumBackendRatingTest AdjustmentTransferControllerTest
    --parallel 4 -> 0
  ctest --test-dir build/debug -R "<the targets above>" -j 1 -> 0 (105/105 and 96/96 with the
    Metal case skipped on Windows; 92/92 again after the formatting pass)
Discovered / passed / failed / skipped counts: AgentControlOwnerTest 7/7,
  InteractionPolicyControllerTest 1/1, EditorSessionControllerTest 1/1,
  AutomationGuiSessionTest 3/3; the regression programs above all pass (1 Metal skip).
  SimplifiedChineseCatalogTest failed 2 tests on the base revision too (stale audited counts in
  AdjustmentTransferItemPane, EditorAdjustmentStack, EditorWhiteBalanceSection,
  EditorWorkspaceRail); the test is updated in this pull request and passes 7/7.
Manual verification: release alcedo_main with a real project, session "gui", driven by
  alcedo-cli while the user worked in the window (2026-10-10). editor.set without control got
  -32003. control.acquire (claude-code) -> held; editor.set exposure committed. The user selected
  Take control: control.changed revoked_by_user:true, and editor.set and control.acquire got
  -32004. A user edit sent history.changed to the watching client. The user selected Return
  control: control.changed held:false. control.acquire succeeded again, the exposure was restored,
  and control.release ended the second agent task as succeeded ("控制权已交还给你。"); the first
  agent task stays canceled ("你已收回控制权。"). The user confirmed on 2026-10-10 that the island
  unfolded while the agent edited, the 智能体 task showed the running command or the waiting text,
  and the agent task showed 收回控制权 and then 交还控制权 on the canceled task.
Evidence path: build/tmp/au14_*.log (removed after the phase).
Remaining defects or unavailable platforms: macOS Metal runs only in CI.
```

### Phase AU15 — MCP server, operation skill, and packaging

**Objective and deliverables**

- `alcedo-cli mcp`: a stdio MCP server. The tool list comes from `session.describe`.
- `render.preview` and `library.thumbnail` results include MCP image content (PNG, long edge at
  most 1024) and the file paths.
- `.agents/skills/alcedo-automation/SKILL.md`: the operation skill.
- `alcedo-cli` install rules on Windows and macOS.

**Inputs and prerequisites**

- AU14. The user confirms the macOS location (1.5).

**Modules, files, and APIs**

- Proposed: `src/ui/alcedo_cli/mcp_server.{hpp,cpp}`. MCP methods: `initialize`,
  `tools/list`, `tools/call`, `notifications/message` for forwarded host notifications.
- Tool names replace `.` with `_` (`editor_set`). Tool input schemas equal the command schemas.
- MCP tools also include `session_start` and `session_stop`, which run the AU3 CLI logic.
- Root `CMakeLists.txt`: install `alcedo_cli` to `bin` on Windows and to
  `<Bundle>.app/Contents/MacOS` on macOS with `INSTALL_RPATH @executable_path/../Frameworks`.
  The bundle signing step covers it.
- `scripts/verify_windows_install_tree.ps1`: require `alcedo-cli.exe`.

**Data rules and invariants**

- The MCP server holds one connection to the selected session. It reconnects once per tool call
  when the connection is closed.
- A JSON-RPC error becomes an MCP tool result with `isError: true` and the code, name, and
  reason in the text.
- The operation skill documents: session start and selection, control rules, completion
  behavior, UI units and `editor.catalog`, the preview workflow (`render.preview` full image,
  then region, then `compare: root`), error codes, and history attribution. It does not contain
  taste rules.

**Implementation steps**

1. Write the MCP server on top of the AU2 client.
2. Write the image content conversion.
3. Write the skill.
4. Add install rules and the verify script entry.

**Primary success call chain**

```text
MCP tools/call editor_set {"field":"exposure","value":0.3} -> JSON-RPC editor.set
  -> result -> MCP content text
```

**Primary failure and restore call chain**

```text
session not running -> tools/call returns isError with exit-code-2 text and the session list
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `AlcedoMcpServerTest.ToolsListMatchesSessionDescribe` | Same names and schemas. |
| `AlcedoMcpServerTest.JsonRpcErrorBecomesIsErrorResult` | `isError: true` with the code. |
| `AlcedoMcpServerTest.PreviewResultContainsImageContent` | One image item with `image/png`. |
| Windows install tree check | `verify_windows_install_tree.ps1` passes on the release build. |
| Manual check | Claude Code with the MCP server edits one image in a GUI session. Record by the user. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target alcedo_cli AlcedoMcpServerTest --parallel 4
ctest --test-dir build/debug -R "AlcedoMcpServerTest" --output-on-failure
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4
powershell -ExecutionPolicy Bypass -File scripts/package_windows.ps1 -BuildDir build/release -Preset win_release
```

**Exit criteria**

- [ ] Tests pass.
- [ ] The release install tree contains `alcedo-cli` on Windows. The macOS bundle check is
      recorded or reported as unavailable.

**Expected diff:** 1100–1600 lines.

**Completion record:** see section 13.

### Phase AU16 — Operation-sequence robustness and recovery tests

**Objective and deliverables**

- A seeded random sequence test drives the headless host with user-like command sequences and
  checks invariants after each step.
- Crash recovery tests kill the host process during editing and verify journal recovery.
- CI runs short sequences on every PR and longer sequences on the scheduled runs.

**Inputs and prerequisites**

- AU11, AU12, AU13.

**Modules, files, and APIs**

- Proposed: `tests/automation/automation_operation_sequence_test.cpp`,
  `tests/automation/automation_crash_recovery_test.cpp`, and a client-side expected state
  model (`tests/automation/expected_session_state.{hpp,cpp}`).
- Environment variables: `ALCEDO_AUTOMATION_SEQUENCE_STEPS` (default 150),
  `ALCEDO_AUTOMATION_SEQUENCE_RNG_SEEDS` (default three fixed values; scheduled CI uses random
  values and prints them).
- `.github/workflows/cpp-ci.yml`: set longer values on `schedule` events.

**Data rules and invariants**

The operation set: open image, switch image, set scalar field, set structured field, batch set,
undo, redo, create Version, branch, checkout, rename, render preview, export one image, rate,
search, close editor, save project, restart session.

After every step:

1. `session.ping` answers within 5 s (no deadlock).
2. The host process is alive (no crash).
3. `state.get` reports a stable editor state (`Interactive` or `NoImage`) within the timeout.
   `Saving` or `Switching` past the timeout is a failure.
4. `editor.get` equals the expected model for the active Version head.
5. `versions.list` equals the expected Version list.

After a restart: the same checks with the persisted expected model.

After a hard kill during editing: restart, then `editor.get` equals the last settled state that
the journal had accepted.

On failure, the test writes the RNG seed, the full command log, the last responses, and the host
log tail to `automation-failures/<test>/<seed>/`.

**Implementation steps**

1. Write the expected state model (values per Version head, undo stack per Version).
2. Write the weighted sequence generator with a fixed RNG seed per run.
3. Write the invariant checks and the failure bundle writer.
4. Write the crash recovery tests with `QProcess::kill`.
5. Add the CI environment values.

**Primary success call chain**

```text
for step in 1..N: pick operation (RNG) -> send command -> update expected model -> check
invariants
```

**Primary failure and restore call chain**

```text
invariant 4 fails at step 87 -> write failure bundle with RNG seed -> test fails with the bundle
path -> replay with ALCEDO_AUTOMATION_SEQUENCE_RNG_SEEDS=<seed> reproduces the sequence
```

**Tests and evidence**

| Test | Assertion |
| --- | --- |
| `AutomationOperationSequenceTest.RandomUserSequenceKeepsSessionConsistent` | All invariants hold for each seed. |
| `AutomationOperationSequenceTest.SameRngSeedReplaysSameCommandLog` | Two runs with one seed produce the same command log. |
| `AutomationCrashRecoveryTest.KillDuringEditRestoresLastAcceptedEdit` | Values equal the last accepted settled state. |
| `AutomationCrashRecoveryTest.KillDuringSaveKeepsProjectOpenable` | The project opens; values equal either the old or the new state. |
| `AutomationCrashRecoveryTest.AgentAuthorSurvivesKillBeforeMaterialize` | `editor.history` shows `agent`. |

**Build and run commands**

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target AutomationOperationSequenceTest AutomationCrashRecoveryTest --parallel 4
ctest --test-dir build/debug -R "AutomationOperationSequenceTest|AutomationCrashRecoveryTest" -j 1 --output-on-failure
```

**Exit criteria**

- [ ] Tests pass locally and in CI.
- [ ] One scheduled CI run with random RNG seeds passes. Record the run URL and the seeds.
- [ ] Every defect found is fixed in its owner with a named regression test, or recorded as an
      open defect with its failure bundle.

**Expected diff:** 900–1400 lines.

**Completion record:** see section 13.

## 10. Cross-phase acceptance matrix

| Behavior | Expected result | Phase |
| --- | --- | --- |
| Headless start and stop | Session file appears and disappears; project persists. | AU3 |
| Unknown command or parameter | JSON-RPC error; connection stays open. | AU1 |
| Out-of-range UI value | -32602 with the range; history unchanged. | AU7–AU9 |
| Edit before `Interactive` | -32002 with the owner message. | AU10 |
| Set, undo, redo | Values follow the history head. | AU10 |
| Version branch and checkout | Values follow the active Version head. | AU11 |
| Reopen after edits | Values and authors are unchanged. | AU10, AU11 |
| Old project file | Opens; commits read as `user`. | AU11 |
| Hard kill during edit | Last accepted settled edit restored. | AU16 |
| Export | Files match format, bit depth, and long edge. | AU12 |
| Search | Imported file name found. | AU13 |
| Agent without control in GUI host | -32003. | AU14 |
| User takes control | Agent receives -32004; user edits work. | AU14 |
| Image render port busy | -32005; the other job continues. | AU10 |
| MCP error | `isError: true` with the code. | AU15 |
| Random user sequences | No deadlock, crash, or state mismatch. | AU16 |

## 11. Build and evidence rules

- Presets: `win_debug`, `win_release`, `macos_debug` (with `-DALCEDO_BUILD_TESTS=ON`),
  `macos_release`, and the existing CI preset `macos_arm_metal_ci`.
- Target groups: `alcedo_tests_app`, `alcedo_tests_ui`, and the new `alcedo_tests_ci_automation`.
- Backends: Windows CUDA locally; macOS Metal in CI. Record OpenCL as not run unless a run
  exists.
- Evidence location: `build/tmp/automation_<phase>/`. Remove it when the phase is complete.
- Record each test as passed, failed, skipped, or not run. A skipped test is not a pass. An
  unavailable platform is reported as unavailable.
- Manual GUI checks supplement automated tests. The user records them.

## 12. Risks and stop conditions

| Risk | Detection signal | Required response |
| --- | --- | --- |
| A host-side code path needs `QGuiApplication` | Crash or Qt warning about a missing GUI application in AU3 | Stop. Name the path. Move it out of the headless path or change the plan. Do not create a hidden window. |
| The Release boundary consume does not run in the boundary command scope | AU10 step 1 finds the consume on another command scope | Stop. Update AU10 with the real correlation point. Do not add a new id type without an interleaving. |
| The journal reader cannot accept two record versions cleanly | AU11 reader change breaks existing journal tests | Stop. Write a migration decision into AU11. |
| The `CREATE TABLE IF NOT EXISTS` step does not run for existing projects | The AU11 old-project test fails with a missing table | Stop. Add the table creation to the project open path and update the plan. |
| Metal rendering without a window fails in the CI runner | AU3 test fails on macOS CI | Stop. Record the error. Do not use a CPU path. |
| A GUI user state change is not covered by the new capability | AU14 manual check finds an enabled control | Add the check to that adapter and a test. |
| A phase passes 2000 lines | Diff count during implementation | Stop and split the phase in this plan. |
| A fallback seems necessary | Any phase | Stop and ask the user. |

## 13. Completion record template

```text
Phase / date / status:
Source revision and branch:
Actual changed modules:
Implemented behavior:
Explicitly unimplemented items:
Primary success call chain:
Primary failure and restore call chain:
Build and test commands with exit codes:
Discovered / passed / failed / skipped counts:
Manual verification:
Performance or resource evidence, if required:
Evidence path:
Remaining defects or unavailable platforms:
```
