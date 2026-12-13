# Background project save scheduling

- Draft dated 2026-12-11.
- Implementation status as of 2026-12-12. BS1 and BS2 are complete.
- Source audit at upstream `main` revision `e75eb6b56a73ddfdde6ba36cf420a8131eae90ee`.
- Parent [development roadmap](../../README.md).

## Goal and scope

Show a new star rating immediately. Keep Library navigation responsive while Alcedo records
the change and refreshes the portable `.alcd` file. Publish one package for a group of edits.

Use the same writer for edits that already request a package save and for committed editor
checkpoints. Keep **Save Project**, project switch, and a normal close as immediate save points.
Preserve the existing close preparation and editor checkpoint rules. The scope for this plan is
the save schedule and the work needed to make that schedule safe. Snapshot compression and
quit-time optimization are separate work.

## Current implementation

| Entry point | Behavior on the audited revision |
| --- | --- |
| [Library rating dispatch](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/library_mutation_operations.cpp) and [ImageController](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/image_controller.cpp) | A single rating updates DuckDB and rewrites the package before the UI call returns. Multi-photo ratings use an existing worker entry point. That worker also waits for a package write. |
| [ProjectHandler](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/project_handler.cpp) and [ProjectModule](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/project_module.cpp) | Save Project packages the database inline. A loader can save the departing project. Worker jobs share the handler's package mutex. Lifecycle code finalizes the editor before saving. |
| [WorkspaceRouter](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/workspace_router.cpp) and [editor checkpoint store](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/editor_session_checkpoint_store.cpp) | Editor → Library requests an editor checkpoint. The checkpoint writes edit history to working DuckDB on a worker. The route has no package write. |
| [Folder actions](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/folder_controller.cpp), [import completion](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/import_export.cpp), and [mount scans](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/mount_scan_coordinator.cpp) | Folder actions can save inline. Import and mount workers can also request package saves. Image details, adjustment paste, and semantic results have their own call sites. |
| [StorageMaintenance](../../../../alcedo_studio/src/storage/store/storage_maintenance.cpp) and [package backend](../../../../alcedo_studio/src/app/project_package_backend.cpp) | Storage holds its connection lock while it builds a consistent DuckDB copy. The backend writes the portable package and replaces it under the existing cross-process lock. Maintenance uses checked replacement. |

The existing [rating tests](../../../../alcedo_studio/tests/ui/album_backend_rating_test.cpp)
cover stored ratings and worker completion. The [package tests](../../../../alcedo_studio/tests/app/project_package_backend_test.cpp)
cover package replacement and retry after a failed snapshot. The audited revision has no timed
package writer or project-wide replay journal.

## Save timing

Use **2 seconds of quiet** and a **15-second maximum wait** as the proposed defaults. A
*durable edit* is a change whose owner has committed it to working DuckDB and flushed its
local replay record. Measure both timers from durable edits with a monotonic clock.

- The first durable edit opens a pending group. It sets both deadlines.
- Each later durable edit in that group moves the quiet deadline. The maximum deadline stays
  at 15 seconds from the first edit.
- The earlier deadline makes the group ready. The writer takes it when the writer is free.
  The 15 seconds apply to the start of a save. The package becomes current after publication.
- Durable edits that arrive after the writer takes a group open or join the next group.
  Both timers for that group run during the current save. If its deadline has passed when the
  current save finishes, start it immediately.
- Explicit publication bypasses the timers. It waits for earlier accepted work and the
  relevant editor checkpoint. It then joins the same writer queue.
- A timed save failure keeps the pending work and shows a persistent error with **Retry**.
  Suspend timed attempts until **Retry** or **Save Project** requests publication.

The Library model shows the requested rating while the write is pending. Use the loaded
model to accept GUI input. Resolve any required storage reads on the rating worker.
Acknowledge the rating after the local durable edit. Show package completion after
replacement succeeds. A copy of the `.alcd` made while edits are pending contains the last
published state.

Use the existing project and Background Tasks surfaces for pending, saving, and failed
states. Use one project save entry for a group. Keep rating shortcuts available during
publication. Keep the existing action components, keyboard focus, localized labels, and
accessible names. An error must remain readable in the narrow layout.

### Benchmark basis

The Release prototype at `d9d2629fb` ran three trials per setting on copies of a
9,685-photo project. Each trial submitted 30 ratings at intervals of 0.65 to 3.1 seconds.
The median interval was about 1.05 seconds. Mount scans were disabled. Each reopened
package contained all trial ratings.

| Quiet / maximum with current compression | Autosaves per run, median | Process writes per run, median | Rating acknowledgement, p95 | Rating to portable file, p95 |
| --- | ---: | ---: | ---: | ---: |
| 400 ms / 3 s | 18 | 7,775 MiB | 1,109 ms | 4.35 s |
| 2 s / 15 s | 4 | 1,728 MiB | 530 ms | 16.51 s |

With the longer timing, the last rating reached the portable file in 3.81 seconds median.
The benchmark supports the longer schedule with the current snapshot codec. The values are
prototype measurements on one machine. Repeat the comparison on the implementation branch.

## Owners and ordering

| Owner | Responsibility |
| --- | --- |
| Mutation owners | Validate IDs and values. Commit through the existing storage owner. Route GUI ratings through a serial worker. Acknowledge durable completion on the Qt thread. Restore the last committed star value after a failed write when no later value is pending. |
| Proposed `ProjectRecoveryStore` | Own the exact verified base, typed replay records, and the package checksum and journal offset. Pin the base on the loader before admitting edits. Replay only the suffix after the matching publication. |
| Proposed `ProjectPackageWriter` | Run one joined worker per entered project. Own the request queue, both deadlines, and the staged package files. Return the failed step and error through the request's completion callback. |
| `StorageMaintenance` and `ProjectPackageService` | Capture one immutable DuckDB copy under the existing storage lock. Use that copy to produce the package metadata. Release the storage lock before streaming the package. Publish with the current replacement API. |
| `ProjectHandler`, `ProjectModule`, and lifecycle coordinators | Own runtime lifetime and explicit save barriers. Drain admitted work before switch or close. Retain the open project for Retry or Keep Project Open after a failed final save. |
| Automation handlers | Preserve method names and result fields. Keep the existing single-photo `library.rate` reply and multi-photo task completion boundaries. Use queued completions for commands that wait for a package write. |

The writer takes a group under its queue lock and releases that lock before capture. The
recovery owner serializes mutation and capture long enough to bind the journal offset to
the database copy. Package streaming uses that copy without holding the live database lock.
A captured package can contain an edit that arrived after the writer took its group. The
later group retains its own deadlines and completion.

Exercise this ordering through the production writer. Pause publication A after capture.
Commit edit B on the mutation worker and let B's deadline pass. Finish A. Verify that A
contains its captured offset, that B starts immediately, and that B appears when its
package reopens. Also exercise B arriving before A obtains its storage lock. Verify that
A's completion leaves B's group scheduled even when A's capture includes B.

### Failure and recovery

Keep a private copy of the exact older package while edits are pending. Use the current
package checksum and project UUID to identify it. Keep the base immutable. Store compact
versioned replay records with stable IDs and committed values. Reuse each owner's existing
representations for edit history, mask assets, and imported entries. Store new asset bytes
when replay requires them.

If a journal flush fails after the database write, keep the failed record in order.
Suspend later commits and package capture until retry flushes that record. Acknowledge
it only after the flush succeeds. Keep the rating pending while the UI reports the journal
error. Preserve the last published package.

Record the prepared package checksum and captured journal offset before replacement.
Mark that publication complete after replacement succeeds. On reopen, verify the package
against both records. This covers a crash between replacement and the local completion
record. Resume from the matched offset and apply the exact remaining records. Reject a
damaged journal or base with an actionable error.

Keep ordinary concurrent saves last-writer-wins. If crash recovery finds a different
external package and pending local edits, ask which copy to open and preserve both.
Project Maintenance keeps its checked replacement and verified backup. Unpublished
local records survive a recoverable write failure. A failed final save keeps the project
open and offers **Retry** and **Keep Project Open**.

### Call chains

```text
Rating input → pending model value → serial rating commit → durable replay append
  → rating acknowledgement → timed request → snapshot → package replacement

Save Project or normal project leave → settle accepted work and editor checkpoint
  → immediate request → publication result → report save or complete leave

Snapshot or replacement fails → preserve pending journal and available package
  → report the failed step → Retry → capture and publish through the same writer
```

## Implementation phases

Before each phase, read `AGENTS.md` and all applicable skills again. Recheck the source
calls when applying work from the earlier prototype. The phase estimates count code, tests,
build registration, and documentation.

| Phase | Result | Modules | Depends on | Expected changed lines | Status |
| --- | --- | --- | --- | ---: | --- |
| BS1 | One package writer and asynchronous explicit save | App, project lifecycle, package service, automation | Audited main | 1,500–1,850 | Complete |
| BS2 | Exact recovery base and durable replay infrastructure | App, loader, package backend | BS1 | 1,600–1,950 | Complete |
| BS3 | Replayable Library operations and responsive rating input | Library, image pool, image and folder stores | BS2 | 1,300–1,800 | Planned |
| BS4 | Replayable editor checkpoints and assets | Editor, pipeline history, mask storage | BS2 | 750–1,200 | Planned |
| BS5 | Replayable import, mount, and semantic work | Import, mounts, semantic results | BS2–BS4 | 1,300–1,850 | Planned |
| BS6 | Timed publication and paced verification | Writer, project status, rating and lifecycle tests | BS1–BS5 | 1,200–1,750 | Planned |

BS1–BS5 preserve each route's immediate publication or checkpoint behavior while the
durability paths are added. Enable timed publication only after each affected mutation
has a replay path. Keep each phase independently testable.

### BS1 — One package writer

**Work and result.** Add the proposed `app/project_package_writer.cpp` and
`include/app/project_package_writer.hpp`. Register them in the existing app target.
Let `ProjectHandler` own the writer for each entered runtime.

1. Route explicit saves, outgoing project saves, and worker save jobs through that writer.
2. Use the existing snapshot and replacement APIs. Report errors at the failed step.
3. Post explicit results back to `ProjectModule` and the automation caller.
4. Drain and join the writer before releasing the runtime. Preserve preview-only behavior
   and Maintenance checked replacement.

**Evidence.** Add `ConcurrentSaveRequestsPublishInSubmissionOrder` and
`FailedFinalSaveKeepsProjectAvailableForRetry`. Verify that explicit save waits for the
editor checkpoint. Hold the runtime while a save runs and prove its completion reaches
the original caller. Use the BS1 build and test targets below.

#### BS1 completion record (2026-12-12)

Implemented on `542f04034` from the upstream source revision above. This phase changes the
package and metadata services, the project lifecycle and Maintenance controllers, the existing
QML close dialogs, and the automation command handlers. The implementation and tests change
1,687 lines across 34 files. The standalone writer holds the queue and performs capture and
publication. The existing application host only wires the editor and Library work owners.

- One joined writer handles the runtime's immediate package requests in submission order.
  The database copy and its metadata are staged inside the locked workspace so a concurrent
  abandoned-workspace sweep cannot remove either while publication is in progress. Metadata
  row counts and ID ranges are read from the staged database. Streaming runs after the live
  database lock is released.
- Explicit Save waits for the editor checkpoint and already accepted Library writes. Project
  switch also waits for the departing mount worker before requesting publication. Final close
  preserves queued work and joins the writer before runtime retirement releases the workspace.
  Preview close leaves the package bytes unchanged. Maintenance retains checked replacement.

```text
Save Project or project.save
  → ProjectModule waits for the editor checkpoint and accepted Library writes
  → ProjectHandler queues ProjectPackageWriter
  → StorageMaintenance captures DuckDB and ProjectPackageService replaces the package
  → ProjectModule posts the result to the original Qt or automation caller

Project close or session.shutdown
  → ApplicationCloseCoordinator settles the editor and stops the mount worker
  → ProjectModule requests the final save through the writer
  → success permits runtime retirement or the shutdown reply

Capture or replacement failure
  → writer reports the failed step and error without replacing the previous package
  → failed switch or close keeps the project available and resumes mount scans
  → Retry publishes the pending data before retirement
```

| Behavior | Executed test |
| --- | --- |
| Requests publish in order and the result reopens with both writes | `ConcurrentSaveRequestsPublishInSubmissionOrder` |
| A locked package retains its bytes and a retry persists the pending edit | `FailedPublicationPreservesPackageAndAllowsRetry`, `FailedFinalSaveKeepsProjectAvailableForRetry` |
| Explicit Save waits for previously accepted work | `SaveWaitsForThePendingEditorCheckpoint`, `SaveWaitsForAnAcceptedLibraryWrite` |
| A failed switch keeps the entered project and a preview close leaves the package unchanged | `FailedDepartingSaveKeepsTheEnteredProject`, `PreviewCloseLeavesPackageBytesUnchanged` |
| Maintenance detects a newer package before replacing it | `ConflictingMarkSaveRequiresConfirmationToReloadNewerSave` |
| Save and shutdown deliver publication errors to the requesting automation caller | `SaveAndShutdownReportPublicationFailureAndKeepProject` |

The Windows Release build and targeted CTest runs used the existing build directory.

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release -DALCEDO_BUILD_TESTS=ON -DALCEDO_BUILD_UI_TESTS=ON -DALCEDO_REQUIRE_UPDATE_KEY=OFF
$storage = @('ProjectPackageWriterTest', 'ProjectPackageBackendTest', 'StorageMaintenanceTest')
$integration = @('ProjectModuleTest', 'ApplicationCloseCoordinatorTest', 'AutomationHeadlessSessionTest', 'AutomationProjectCommandsTest', 'AlbumBackendProjectTest', 'ProjectMaintenanceControllerTest', 'AlbumBackendFolderTest', 'AlbumBackendImageDeleteTest', 'AlbumBackendImportTest')
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 6 --target $storage
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 6 --target $integration
$storageTests = '^(ProjectPackageWriterTest|ProjectPackageBackendTest|StorageMaintenanceTest)\.'
$integrationTests = '^(ProjectModuleTest|ApplicationCloseCoordinatorTest|AutomationHeadlessSessionTest|AutomationProjectCommandsTest|AlbumBackendProjectTest|ProjectMaintenanceControllerTest)\.|(RenameAndMove_PersistAfterProjectReopen|AddToAlbumSurvivesReload|ImportIntoSubfolder_PersistsAcrossFreshProjectLoad)$'
ctest --test-dir build/release -N -R $storageTests
ctest --test-dir build/release -N -R $integrationTests
ctest --test-dir build/release --output-on-failure --timeout 180 -R $storageTests
ctest --test-dir build/release --output-on-failure --timeout 180 -R $integrationTests
ctest --test-dir build/release --output-on-failure --timeout 180 -R '^AutomationHeadlessSessionTest\.'
```

Storage, backend, and writer tests passed 16 of 16. The integration selection passed 88 of 91
across the initial run and the successful 7-of-7 headless rerun. Three `AlbumBackendProjectTest`
cases require an optional external packed project and were skipped to keep the run on test
fixtures. The storage run used a shorter `TEMP` and `TMP` path inside `build/tmp` to fit a deeply
nested fixture under the Windows path limit. Build and test logs were collected under
`build/tmp/background_save_scheduling/bs1/` during verification.

The existing Release dependencies required the installed CUDA runtime DLL at link staging.
The app and the headless startup check continued to use Vulkan. The reused build directory
also contained three obsolete Vulkan shader groups excluded from the current Ninja graph.
After removing those build artifacts, the Vulkan check passed. The headless suite reran
outside the filesystem sandbox because the child process needs to create a Windows named pipe.

The storage boundary and thread checks passed, and Qt parsed the three changed QML files.
Interactive UI verification was skipped by request. The paced rating benchmark belongs to BS6.

### BS2 — Exact base and durable replay

**Work and result.** Add the proposed `app/project_recovery_store.cpp` and
`include/app/project_recovery_store.hpp`. Let the loader pin and unpack the same verified
package. Let the package service report the checksum before replacement.

1. Create the per-user recovery entry and lock its active owner.
2. Add length, checksum, type, and version validation to each replay record.
3. Flush a record before acknowledging its edit. Capture the exact durable journal offset.
4. Compare the prepared and published records when reopening a project.
5. Offer recovery choices in the project launch flow when the on-disk package differs.
   Preserve the saved package and the recoverable work.

**Evidence.** Add `CrashAfterReplacementReplaysOnlyUnpublishedRecords`,
`RecoveryConflictKeepsExternalAndLocalWorkAvailable`, and
`JournalFlushFailureStopsCaptureUntilRetry`. Crash a child process at a real write boundary
and verify the recovered state in a new process. Use the BS2 targets below.

#### BS2 completion record (2026-12-12)

Implemented from BS1 revision `06bf2aa61`. `ProjectRecoveryStore` owns the local journal,
the active session lock, and the prepared and published checksum records. The loader copies the
package into a locked staging directory and unpacks and verifies those bytes before retaining
them as the immutable base. Sessions on the same checksum share that base. The store drops an
abandoned empty entry and removes its base when the last reference is gone.

The implementation, tests, and dialog guidance change 2,013 lines across 27 files. The existing
package backend exposes the pre-replacement checksum and owns exclusive package creation. The
separate store and loader own recovery record parsing, replay, and the lifetime of retained bases.

- The first record type carries a stable image ID and its committed rating. The store validates
  the record and flushes it to disk before returning success. A failed durable append keeps the
  pending bytes and blocks later journaled mutations and capture until retry.
- The writer captures the live database and the exact durable journal offset under the same
  recovery lock. It records the staged checksum and offset before replacement. On restart it
  checks the verified disk checksum against both prepared and published records before replay.
- A recovery conflict offers **Open Saved Project** and **Recover as Copy**. A recovered copy
  uses the pinned base and requires an unused `.alcd` destination. The original package stays
  available. A damaged journal reports an error and remains on disk if the user opens the saved
  package.

```text
Journaled edit → storage owner commits → local record write and durable flush → acknowledgement

Save → writer captures database and journal offset → writes prepared checksum and offset
  → replaces the package → records the published pair

Open after a process crash → verify the package → match its checksum → replay the journal suffix
  → enter the recovered runtime

Open with a differing package → offer saved package or separate recovery copy
  → replay the pinned base into a new package → verify the copy before retiring its local entry
```

| Behavior | Target and test |
| --- | --- |
| A crash after replacement replays only the journal suffix. A fresh child process verifies both ratings. | `ProjectRecoveryStoreTest.CrashAfterReplacementReplaysOnlyUnpublishedRecords` |
| A crash before replacement retains the earlier published offset. An interrupted append keeps earlier complete records. | `ProjectRecoveryStoreTest.PreparedPackageBeforeReplaceKeepsPublishedOffset`, `InterruptedAppendLeavesEarlierEditsRecoverable` |
| A journal I/O failure after the database update blocks capture and later journaled commits until retry. | `ProjectRecoveryStoreTest.JournalFlushFailureStopsCaptureUntilRetry` |
| Damage preserves local files and leaves the saved package available. Active sessions retain their lock. | `ProjectRecoveryStoreTest.DamagedJournalOffersSavedPackageAndPreservesLocalFiles`, `ActiveOwnerIsNotOfferedForRecovery` |
| An unused base is freed after its last abandoned empty entry retires. | `ProjectRecoveryStoreTest.AbandonedEmptyEntriesKeepTheBaseOnlyWhileItIsReferenced` |
| Both versions remain available, and the recovered rating is present when the copy reopens. | `ProjectLaunchCoordinatorTest.RecoveryConflictKeepsExternalAndLocalWorkAvailable` |
| A file created at the recovery destination after preparation survives the attempted publication. | `ProjectPackageBackendTest.CheckedCreationKeepsPackageThatAppearsAfterPreparation` |

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 6 --target ProjectRecoveryStoreTest ProjectPackageBackendTest ProjectPackageWriterTest ProjectLaunchCoordinatorTest ProjectModuleTest ApplicationCloseCoordinatorTest ProjectMaintenanceControllerTest AlbumBackendProjectTest AutomationProjectCommandsTest alcedo_main
$storage = '^(ProjectRecoveryStoreTest|ProjectPackageBackendTest|ProjectPackageWriterTest)\.'
$integration = '^(ProjectLaunchCoordinatorTest|ProjectModuleTest|ApplicationCloseCoordinatorTest|ProjectMaintenanceControllerTest|AlbumBackendProjectTest|AutomationProjectCommandsTest)\.'
ctest --test-dir build/release -N -R $storage
ctest --test-dir build/release -N -R $integration
ctest --test-dir build/release --output-on-failure --timeout 180 -R $storage
ctest --test-dir build/release --output-on-failure --timeout 180 -R $integration
```

The Windows Release application built successfully. Storage tests passed 17 of 17. The 85-case
integration selection passed 82 and skipped the three optional external-catalog cases. The
integration run used normal Windows filesystem access after the sandbox denied the rename into
the per-user recovery store. The tests used fixture projects and a short `TEMP` and `TMP` path
inside `build/tmp`. Logs were collected under `build/tmp/background_save_scheduling/bs2/`.

The storage boundary and thread checks passed. Qt parsed and compiled the recovery dialog.
Interactive UI verification was skipped by request. BS3 connects Library actions to the journal.
The paced rating benchmark belongs to BS6.

### BS3 — Library mutation owners

**Work and result.** Update `ImageController`, `LibraryMutationOperations`, and existing
image, folder, and deletion owners. Use one serial rating worker for single and batch
GUI actions. Keep package completion for commands that depend on it.

1. Commit a rating and its searchable value in one storage transaction.
2. Record the committed targets and values through the recovery owner.
3. Apply the newest admitted rating to the loaded model on the Qt thread.
4. Use owner-specific replay records for marks, image details, links, folder changes, and
   removal. Record only successful changes.
5. On storage failure, restore the last committed rating if there is no later pending edit.

**Evidence.** Add `FailedEarlierRatingKeepsLaterPendingValue`,
`RecoveredRatingMatchesStoredSearchValue`, and
`ReplayPreservesFolderLinksAndRemovals`. Reopen the package after explicit publication
and read the changed values through the storage owners. Use the BS3 targets below.

### BS4 — Editor checkpoints

**Work and result.** Update the editor checkpoint store and its pipeline and mask asset
owners. Keep normal slider input on the editor session path.

1. Record immutable edit history and referenced mask changes at the checkpoint boundary.
2. Preserve all reachable Versions and history on replay.
3. Complete the editor checkpoint when the live database and local replay record agree.
4. Keep Editor → Library and Editor Ctrl+S as editor checkpoints. Let BS6 schedule the
   portable refresh after a successful durable checkpoint.

**Evidence.** Add `EditorCheckpointRecoversHistoryAndMaskAssets` and
`FailedCheckpointPreventsExplicitSaveCompletion`. Verify history and assets after reopen.
Use the BS4 targets below.

### BS5 — Import, mounts, and semantic results

**Work and result.** Update import/export, folder mount, mount scan, and semantic completion
owners. Keep scans and imports on their current executors.

1. Record committed import and mount changes with the IDs assigned by their owners.
2. Wait for any import work that is between creating editor roots and linking photos
   before capturing a package.
3. Include semantic results after their storage operation succeeds.
4. Keep Project Maintenance on its verified backup and checked package replacement path.
   Make it wait for the writer before reading or replacing the package.

**Evidence.** Add `ImportInProgressDefersPackageCapture`,
`RecoveredMountKeepsAssignedPhotoIds`, and `RecoveredSemanticResultsMatchCommittedRows`.
Exercise a failing producer and verify that replay does not claim its incomplete work.
Use the BS5 targets below.

### BS6 — Timing defaults and status

**Work and result.** Add the timed request path to the proposed writer. Use the existing
project status and Background Tasks surfaces for feedback.

1. Observe the durable edit signal and maintain the quiet and maximum deadlines.
2. Add the failure suspension and retry behavior from the design.
3. Let eligible interactive and worker edits request timed publication.
4. Keep explicit Save, lifecycle flushes, and commands with saved-package completion
   semantics on the immediate path.
5. Record the timing comparison with the existing snapshot format on disposable copies.

**Evidence.** Add `LaterEditRestartsQuietButKeepsMaximumDeadline`,
`OverdueGroupStartsAfterActivePublication`,
`FailedTimedSaveSuspendsAttemptsUntilRetry`, and
`PacedRatingsPublishFewerPackagesAndReopenWithAllRatings`.
Use controlled time and worker barriers for unit tests. Use real elapsed time only for
the optional performance run. Use the BS6 targets below.

## Verification and completion evidence

Use the existing Windows Release preset and its dependencies. Run these commands from
the repository root in PowerShell. For each phase, assign its target names to
`$phaseTargets`. Set `$phaseRegex` to their registered CTest name prefixes.

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4 --target $phaseTargets
ctest --test-dir build/release -N -R $phaseRegex
ctest --test-dir build/release --output-on-failure -R $phaseRegex
```

Use the installed vcpkg runtime path for the selected build. Keep evidence in
`build/tmp/background_save_scheduling/`. Run the selected targets only.

| Phase | Build and test targets |
| --- | --- |
| BS1 | Proposed `ProjectPackageWriterTest`. Existing `ProjectPackageBackendTest`, `StorageMaintenanceTest`, `ProjectModuleTest`, `ApplicationCloseCoordinatorTest`, and `AutomationHeadlessSessionTest`. |
| BS2 | Proposed `ProjectRecoveryStoreTest`. Existing `ProjectPackageBackendTest` and `ProjectLaunchCoordinatorTest`. |
| BS3 | `AlbumBackendRatingTest`, `AlbumBackendLibraryMarksTest`, `AlbumBackendImageDetailsTest`, `AlbumBackendImageDeleteTest`, `AlbumBackendFolderTest`, and `AutomationHeadlessSessionTest`. |
| BS4 | `EditorSaveCheckpointServiceTest` and `EditorMiniGitMaterializerTest`. Add replay coverage to `ProjectRecoveryStoreTest`. |
| BS5 | `AlbumBackendImportTest`, `MountScanCoordinatorTest`, `FolderControllerMountTest`, `ProjectMaintenanceControllerTest`, and `ProjectMaintenanceApplyTest`. |
| BS6 | `ProjectPackageWriterTest`, `AlbumBackendRatingTest`, `ProjectModuleTest`, `ApplicationCloseCoordinatorTest`, and `AutomationHeadlessSessionTest`. |

Run automation session tests headlessly with Vulkan where available. Record unavailable
tests and their cause. Use C++ owner tests for completion ordering without GUI input.

Use the same catalog input, rating sequence, storage volume, and compression for the
400 ms / 3 s and 2 s / 15 s trials. Run at least three trials per setting. Record input
to model update, durable acknowledgement, storage lock hold time, completed saves,
write I/O bytes, portable-file freshness, and explicit Save duration. Verify every rating
in the reopened package. Use an unchanged source copy for every trial.

For acceptance, require at least a threefold reduction in median write I/O on the comparable
paced workload. Rating acknowledgement p95 must improve or stay the same. Verify both timer
boundaries with controlled time. Verify that an immediate save publishes all admitted work
before it reports success. Retain the measured package freshness in the phase report.

Add one completion entry per phase with these fields.

```text
Phase, date, and status
Source revision and changed modules
Implemented behavior and actual diff size
Primary success and failure call chains
Build commands, discovered tests, results, skips, and evidence paths
Measured performance and any unavailable verification
```

## Related plans

- [Storage Query Boundary](storage_query_boundary_plan.md) owns the DuckDB lock and copy.
- [Mounted Folder](mounted_folder_plan.md) owns scan completion and lifecycle coordination.
- [Project Maintenance](project_maintenance_plan.md) owns backup and checked replacement.
- [Background Tasks and Declarative UI State](../ui/background_tasks_ui_state_plan.md)
  owns the status surface. Apply the [QML design rules](../../../../alcedo_studio/src/ui/alcedo_main/DESIGN.md)
  when adapting it.
