# Error record for the remaining error paths (#1304)

Tracking issue: #1298. The error record and ErrorRecordService came in #1299; the backend error
dialog in #1300 to #1303. This plan moves the other error paths of the application to the same
record, one path in each pull request.

## Rule for each path

1. The path converts each error to an `ErrorRecord` (`utils/diagnostics/error_record.hpp`) at the
   boundary to the UI. A text that `ErrorRecordFromMessage` knows (a Vulkan result, a kernel module,
   AI Denoise, the Develop color transform) keeps its category, so a backend error of any path opens
   the backend error dialog. Other errors get a category of the path.
2. The path reports the record to `ErrorRecordService::Report`. The service writes the log line and
   selects the display position from the scope.
3. A path with its own display place (a queue row, a panel, a card, a task entry) reports with
   `FunctionErrorDisplay::ReportingPath` and shows the record through `ErrorRecordVariant`: the
   title of the category and the detail. A path without one leaves a function record to the red
   error notice.
4. The path has no error text property of its own that QML shows as is.

The red error notice shows records of the function scope only (#1299).

## Categories

Appended to `ErrorCategory`; a token never changes once it is in a release.

| Token | Scope | Retry | Paths | Title |
| --- | --- | --- | --- | --- |
| `source_file_missing` | photo | no | export, mounted folders | The source file of this photo is missing |
| `export_failed` | function | yes | export | The photo cannot be exported |
| `file_write_failed` | function | yes | export | The output file cannot be written |
| `import_failed` | function | yes | import | The import cannot start |
| `import_files_failed` | function | no | import | Some files cannot be imported |
| `project_save_failed` | function | yes | import, mounted folders | The project cannot be saved |
| `ai_runtime_unavailable` | function | yes | AI Mask, semantic labels | The AI runtime cannot start |
| `ai_mask_failed` | function | yes | AI Mask | AI Mask failed |
| `semantic_labels_failed` | function | yes | semantic labels | AI labels cannot be generated |
| `package_check_failed` | function | yes | LUT packages, AI model packages | The package list cannot be checked |
| `package_install_failed` | function | yes | LUT packages, AI model packages | The package cannot be installed |
| `package_remove_failed` | function | yes | LUT packages, AI model packages | The package cannot be removed |
| `mount_folder_unreachable` | function | yes | mounted folders | The mounted folder cannot be reached |
| `mount_operation_refused` | function | no | mounted folders | The folder operation cannot be done |
| `storage_failed` | function | yes | mounted folders | The project storage failed |
| `project_file_unreadable` | function | no | Welcome preview | The project file cannot be opened |
| `project_rows_skipped` | function | no | project open (#1526, #1535) | Damaged project data was skipped when the project opened |

Each pull request adds the categories of its path.

## Pull requests

| Part | Path | Display place |
| --- | --- | --- |
| 1 | Thumbnail and editor render errors | Thumbnail tile, editor viewport alert, AI Denoise card, comparison view |
| 2 | Export queue | Export queue row |
| 3 | Import | Red error notice |
| 4 | AI Denoise, AI Mask, semantic labels | Export queue row, AI Mask panel, task entry |
| 5 | LUT packages and AI model packages | Package card and check badge |
| 6 | Mounted folders and missing source files | Red error notice, thumbnail tile, Welcome preview |

### Part 1: thumbnail and editor render errors (2026-12-02)

| Place | Change |
| --- | --- |
| `ErrorRecordVariant` (`error_record_service.hpp`) | The one QML form of a record: `category`, `scope`, `title`, `detail`, `retryPossible`. An unclassified function record uses its detail as the title. |
| Editor | `EditorSessionController.renderError` is the variant of the render record. `aiDenoiseError` (`{kind, text}`) is removed: `EditorAiDenoiseErrorCard` shows the `ai_denoise_*` records of `renderError` with the record title; the message of each category stays in the card. |
| Thumbnail tile | The tile text of a failed thumbnail is the record title, for example "The GPU is out of memory" or "This photo cannot be rendered". The detail is in the log line of the record. A thumbnail without an image and without a message reports a record too. |
| Comparison view | `EditorComparisonController.errorText` of a failed pair is the record title. The image load failure of the view keeps its own text. |

The missing source text of the thumbnail tile changes in part 6.

### Part 2: export queue (2026-12-02)

| Place | Change |
| --- | --- |
| `ExportErrorRecord` (`app/export_service.hpp`) | The record of a failed export task: a missing photo or source file is `source_file_missing` (photo); a Vulkan or AI Denoise text keeps its category; another text is `file_write_failed` in the stages `prepare-output`, `encode`, `verify`, `commit`, and `export_failed` in the others. `ExportProgress::task_failed_stage_` carries the stage. |
| `ImportExportHandler` | Each failed photo reports its record with `ReportingPath`; a backend record opens the backend error dialog. `exportItemErrors` (status key to `ErrorRecordVariant`) replaces `exportItemAiDenoiseErrors` and `exportErrorSummary`. A run in which no photo renders (no task queued, or the GPU release failed) reports one record to the error notice. |
| `ExportQueue` | A failed photo stays in the queue with its record, as a missing and an AI Denoise photo do, and joins the next run. |
| Export panel | The status line of a failed row is the record title, with the detail as its tooltip. Manage shows for `ai_denoise_model_not_installed`. The red summary label is removed. |
| Automation | `export.status` items of a failed photo have `error` (`category`, `scope`, `retry_possible`, `detail`). `error_summary` is the details of the records of the run, at most 8. |
### Part 3: import (2026-12-02)

The import has no task entry, and its failure texts went to `taskStatus` and `serviceMessage`,
which the window does not show. Each error is now a record for the red error notice, reported
after the import state change, so the notice replaces the import end message.

| Error | Record |
| --- | --- |
| The import cannot start (`ImportToFolder` throws, for example a mounted destination folder) | `import_failed` with the exception text |
| The import ends without a log snapshot | `import_failed` |
| Files that cannot be read (`ImportLogSnapshot::metadata_failed_` without the unsupported, not selected, canceled, and Nikon HE files) | One `import_files_failed` record (`ImportFilesFailedRecord`, `app/import_service.hpp`); the detail names the count, then each file with its error text, at most 20 |
| The project state or package cannot be saved after the import | `project_save_failed` with the exception or package text |

`importStatus` and the task text keep their content for automation.
### Part 4: AI Denoise, AI Mask, semantic labels (2026-12-02)

AI Denoise render errors moved in part 1 (editor) and part 2 (export queue row). This part adds
`ErrorRecordFromMessageOr(text, fallback)` (`error_record.hpp`): a known text keeps its category,
another text gets the category of the path.

| Path | Change |
| --- | --- |
| AI Mask tool | `error` (`ErrorRecordVariant`) replaces `errorText`, and `previewError` is a record too. The sidecar lease, the sidecar start, the model load, and the model status give `ai_runtime_unavailable`; the analysis image, the edit open, a failed step, the preview, and the commit give `ai_mask_failed`, or the category of a known text (a Vulkan error opens the backend error dialog). Each record is reported with `ReportingPath`; the panel badge shows the title with the detail as its tooltip (`AlertBadge.detail`). A missing precondition of Open (no image, no Color Grade node, no selected AI Mask) is a notice, not an error. |
| Semantic labels | A start that does not run reports `ai_runtime_unavailable` (the runtime service, the runtime start, a runtime that is not ready) or `semantic_labels_failed` (no project, the GPU release, the model registration). A generation that labels no photo and has failures, and a failed model activation, report `semantic_labels_failed`. The task entry shows a record of a registered task; a failure before the task exists goes to the error notice. A cancel and "Activate an AI model" are not errors. |
### Part 5: LUT packages and AI model packages (2026-12-02)

The package services are in the app layer, so they keep the category of each error next to its
text and report through a sink that the host connects to `ErrorRecordService`.

| Place | Change |
| --- | --- |
| `PackageErrorRecords` (`app/package_error_records.hpp`) | Each state change passes the errors of the feed check and of each package; an error whose text differs from the last report of its key is reported one time. |
| `LutPackageService`, `AiModelPackageService` | `lastErrorCategory` (`package_check_failed`) next to `lastError`; each package row has `errorCategory`: `package_install_failed` for a download or installation error, `package_remove_failed` for a removal error. |
| Host | The sink reports with `ReportingPath`: the card and the check badge show the record. |
| `ErrorRecordService.title(category, detail)` | The record title of a category token, for a path that keeps the category next to the text. |
| Settings pages | The check badge and the package card show the record title with the detail as the tooltip (`PackageCard.errorDetail`, `AlertBadge.detail`). The texts "The package check failed: %1" and "The AI model check failed: %1" are removed. |
### Part 6: mounted folders, missing source files, Welcome preview (2026-12-02)

| Place | Change |
| --- | --- |
| Mount commands (`FolderController`) | Mount, Synchronize, Unmount, Locate Folder, Remove Missing Photos, Locate Photo, and Show in File Manager had their failure texts in `taskStatus` only, which the window does not show. Each failure now reports a record to the error notice: `MountCommandErrorRecord` gives `mount_folder_unreachable` for an unreachable folder, `storage_failed` for a storage failure, and `mount_operation_refused` for every other refusal. A volume card whose volume is gone reports `mount_folder_unreachable`. `taskStatus` keeps the text for automation. |
| Mount scans (`MountScanCoordinator`) | A scan that cannot store its changes reports `storage_failed` with the storage error; a scan whose project save fails reports `project_save_failed`. The task entry shows them (`ReportingPath`). An offline mount is a state, not an error. |
| Missing source file | The thumbnail text is the title of `source_file_missing` ("The source file of this photo is missing"). The tile shows the missing source icon, as before. The export queue row uses the same record (part 2). |
| Welcome preview | `previewError` (`ErrorRecordVariant`: `project_file_unreadable`, or the category of a known text) replaces the `previewErrorMessage` property; the overview shows the title with the detail as the tooltip. `PreviewErrorMessage()` stays as a C++ accessor. |

Found while testing this part (2026-12-02): `ProjectTests.DataSummary_WarnsOnTamperedMetadata` and
`DataSummary_WarnsOnDbChanged` fail without the changes of #1304; #1173 tracks them.