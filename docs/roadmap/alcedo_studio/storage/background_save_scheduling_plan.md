# Background project save scheduling

- Draft dated 2026-12-11.
- Implementation status. BS1 is complete. BS2 native recovery is implemented and verified on Windows.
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
cover package replacement and retry after a failed snapshot. The audited revision keeps the
working database and editor journals in a temporary workspace. Startup cleanup can remove that
workspace after an abnormal exit.

## Save timing

Use **2 seconds of quiet** and a **15-second maximum wait** as the proposed defaults. A
*durable edit* for the save schedule is a change whose owner has committed it to working DuckDB.
An editor checkpoint becomes eligible after it commits to DuckDB. The existing Mini-Git journal
protects earlier editor changes. Measure both timers from eligible commits with a monotonic clock.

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
| `ProjectRecoveryStore` | Track recoverable workspaces, ownership, and the checksums of known packages. Leave database recovery to DuckDB and editor history recovery to Mini-Git. |
| Proposed `ProjectPackageWriter` | Run one joined worker per entered project. Own the request queue, both deadlines, and the staged package files. Return the failed step and error through the request's completion callback. |
| `StorageMaintenance` and `ProjectPackageService` | Capture one immutable DuckDB copy under the existing storage lock. Use that copy to produce the package metadata. Release the storage lock before streaming the package. Publish with the current replacement API. |
| `ProjectHandler`, `ProjectModule`, and lifecycle coordinators | Own runtime lifetime and explicit save barriers. Drain admitted work before switch or close. Retain the open project for Retry or Keep Project Open after a failed final save. |
| Automation handlers | Preserve method names and result fields. Keep the existing single-photo `library.rate` reply and multi-photo task completion boundaries. Use queued completions for commands that wait for a package write. |

The writer takes a group under its queue lock and releases that lock before capture.
Storage captures consistent committed data under its existing lock. Package streaming uses the
captured database after that lock releases. A captured package can contain an edit that arrived
after the writer took its group. The later group retains its deadlines and completion.

Exercise this ordering through the production writer. Pause publication A after capture.
Commit edit B on the mutation worker and let B's deadline pass. Finish A. Verify that A
contains the data captured before B, that B starts immediately, and that B appears when its
package reopens. Also exercise B arriving before A obtains its storage lock. Verify that
A's completion leaves B's group scheduled even when A's capture includes B.

### Failure and recovery

Keep each entered session's working DuckDB database, its adjacent WAL when present, working
metadata, and its existing Mini-Git journal directory in a recoverable local workspace. DuckDB
recovers committed work when Alcedo reopens that same database. A checkpoint can move changes
into the database and remove the WAL. Keep the database in either case. Mini-Git restores editor
changes that have reached its journal and await an editor checkpoint. [DuckDB crash recovery](https://duckdb.org/docs/1.5/guides/troubleshooting/crashes)

The recovery manifest identifies the workspace and the original package path. It records the
project UUID and checksums for the last known package and the package prepared for replacement.
Write the prepared checksum before replacement and the published checksum after success. A
match to either known checksum permits recovery at the original path. Recover from the working
database in both cases, including any committed work newer than the package.

Keep ordinary concurrent saves last-writer-wins. If the package at the original path has
changed, offer **Open Saved Project** and **Recover as Copy**. The first opens the package on
disk and keeps local recovery available. The second publishes a separate `.alcd` at an unused
path and opens it. Offer the separate copy when the original package is missing and valid
local work remains. Leave both inputs available if recovery or publication fails. A failed
final save keeps the project open and offers **Retry** and **Keep Project Open**.

### Call chains

~~~text
Rating input → pending model value → serial DuckDB commit → rating acknowledgement
  → timed request → snapshot → package replacement

Crash → acquire retained workspace → open working DB with DuckDB WAL recovery
  → settle Mini-Git journals through the editor owner → resume or publish a separate copy

Save Project or normal leave → settle accepted work and editor checkpoint
  → immediate request → publication result → report save or complete leave

Snapshot or replacement fails → preserve the workspace and available package
  → report the failed step → Retry through the same writer
~~~

## Implementation phases

Before each phase, read `AGENTS.md` and all applicable skills again. Recheck the source
calls when applying work from the earlier prototype. The phase estimates count code, tests,
build registration, and documentation.

| Phase | Result | Modules | Depends on | Expected changed lines | Status |
| --- | --- | --- | --- | ---: | --- |
| BS1 | One package writer and asynchronous explicit save | App, project lifecycle, package service, automation | Audited main | 1,500–1,850 | Complete |
| BS2 | Native DuckDB and Mini-Git recovery with project-open choices | App, loader, editor recovery, package backend | BS1 | 1,200–1,900 | Complete |
| BS3 | Responsive rating input and committed Library changes | Library, image pool, image and folder stores | BS2 | 800–1,300 | Planned |
| BS4 | Editor checkpoint and asset recovery verification | Editor, pipeline history, mask storage | BS2 | 500–900 | Planned |
| BS5 | Recoverable import, mount, and semantic commits | Import, mounts, semantic results | BS2–BS4 | 750–1,300 | Planned |
| BS6 | Timed publication and paced verification | Writer, project status, rating and lifecycle tests | BS1–BS5 | 1,200–1,750 | Planned |

BS1–BS5 preserve each route's immediate publication or checkpoint behavior. Enable timed
publication after tests confirm the affected owners commit recoverable data. Keep each phase
independently testable. Estimate the revised BS2 diff against BS1.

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

### BS2 — Native DuckDB and Mini-Git recovery

**Work and result.** Reuse `ProjectRecoveryStore` for workspace registration and package
identity. The loader and `ProjectHandler` own the recoverable workspace. Use the existing
DuckDB open path and Mini-Git recovery owners. The writer keeps the package replacement
callbacks for checksum tracking. The operation-specific journal, replay offsets, and pinned
base belong to the superseded prototype described below.

1. Allocate a separate workspace for each open session in per-user application data. Keep
   the working `.db`, matching `.wal` when present, working metadata, and `editor-journal/`
   together. Unpack the saved package directly into the working workspace. Protect the
   workspace with the existing owner lock. Register it before enabling edits. A preview
   can use the same location before entry. Keep it provisional and eligible for cleanup
   until the user enters the project.
2. Maintain a small, atomically written manifest with the workspace identity, canonical
   original package path, project UUID, and known package checksums. Start with the verified
   checksum from open, or record the absence of a package for a new project. Record the prepared
   checksum under the existing package write lock before replacement. Record the new
   published checksum after success. A crash between these steps can leave either package
   on disk. Both checksums identify a package owned by the session. Keep workspace discovery
   and manifest changes separate from the storage commit path.
3. On startup and project open, exclude workspaces with a live owner. Keep registered
   workspaces out of the abandoned-temp sweep. Validate the workspace and metadata before
   recovery. Reopen the retained database through `ProjectService` and let DuckDB recover
   it. Use the stored IDs to restore allocator bounds and use database contents to
   regenerate diagnostics when needed. Preserve entries with unreadable or unsupported
   manifests for diagnosis. Report the actual recovery error and keep the saved package
   available to open.
4. Recover the image journals against that database through the existing editor owner.
   Mini-Git alignment can clear an already materialized journal. Where a journal contains
   pending changes, use the existing working-history and checkpoint path to materialize
   them. The alignment check alone can leave that work pending. Settle all recoverable
   journals before publishing a recovered package. Report a failed checkpoint and retain
   the recovery workspace.
5. If the verified saved package matches a known checksum, resume the recovered workspace
   at the original path. If the package changed, identify the on-disk saves and local work
   separately in the recovery prompt. Offer **Open Saved Project** and **Recover as Copy**.
   Keep recovery discoverable after opening the saved project. For a separate copy, ask for
   an unused `.alcd` path. Check it again under the package write lock, publish through the
   existing writer, and open the verified copy. Retire the old entry only after the copy
   opens successfully. Keep the original package and the recovery entry available on
   failure. Use the same copy flow for an unavailable original when local recovery is valid.
6. Release and remove working files after a successful final save, successful recovery as a
   copy, or explicit discard. Join the writer and close all database owners before removing
   the workspace. Keep a failed final save recoverable and leave the project open.

**Evidence.** Terminate a child process after a committed rating and during an uncommitted
transaction. Verify that a fresh process reads the committed value. Repeat after a database
checkpoint, with the WAL absent. Verify an editor journal with pending work and one whose
edit is already in DuckDB. Test crashes before and after package replacement. After another
session publishes to the same path, verify that the saved package and recovered copy each
retain their own changes. Also test that **Open Saved Project** retains the recovery entry,
a failed copy preserves the workspace, and startup skips workspaces with a live owner.

Proposed behavior tests include `CommittedRatingSurvivesProcessTermination`,
`CheckpointedRatingRecoversWithoutWal`, `RecoveryMaterializesPendingEditorJournals`,
`CrashAroundReplacementKeepsLaterWorkspaceChanges`,
`RecoveryConflictKeepsExternalAndLocalWorkAvailable`, and
`OpenSavedProjectLeavesRecoveryAvailable`. Use the BS2 targets below. The revised phase
requires these results before it is complete.

#### BS2 completion record (2026-12-18)

BS2 is complete on `feature/project-recovery-journal` after plan commit `3bafa8934`.
The implementation replaces the operation journal and pinned package with the existing working
database, DuckDB WAL when present, and Mini-Git journals. The manifest records the package
identity and checksums around replacement. Registered workspaces survive the temp sweep.
Prototype recovery data remains on disk in its original directories.

```text
Enter packed project → register locked working files → storage owners commit through DuckDB
Open after a crash → verify package identity → reopen retained DuckDB → restore Mini-Git edits
Changed package → offer saved project or copy → publish at unused path → verify and open copy
  → retire the abandoned workspace
Failed final save → leave the project and recovery workspace open → retry through the writer
```

The tests terminated a process before and after package replacement. They recovered committed
transactions with and without a WAL and rolled back an uncommitted deletion. The conflict test
reopened both packages and verified rating 2 in the externally saved original and rating 3 in
the recovered copy. The launch test also verified the original file stayed byte-for-byte intact
and that opening the saved project left recovery available. The Mini-Git test verified the
pending exposure edit and its checkpoint. The close test verified retry and workspace cleanup.

The code and tests changed 26 files, with 716 lines added and 1,019 removed.
The Windows Release run passed 46 tests in 19.11 seconds.
The focused targets passed as follows.

- `EditorMiniGitMaterializerTest` (18 passed)
- `ProjectLaunchCoordinatorTest` (4 passed)
- `ProjectModuleTest` (5 passed)
- `ProjectPackageBackendTest` (9 passed)
- `ProjectPackageWriterTest` (2 passed)
- `ProjectRecoveryStoreTest` (8 passed)

Build with `VCToolsVersion=14.44.35207` using `scripts/msvc_env.cmd --build --preset win_release`
and the targets above. Run `ctest --test-dir build/release --output-on-failure` with a filter for
those targets. Local evidence is under `build/tmp/bs2-native-recovery/`. The storage boundary
check also passed. Save latency and timed publication are measured in later phases.

#### Historical BS2 record — superseded journal prototype

This record describes the implementation reviewed in [PR #1590](https://github.com/zidage/AlcedoStudio/pull/1590). Its results apply to the prototype at `cb45240e4`. The native recovery design has its own acceptance tests above.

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
Interactive UI verification was skipped by request. The paced rating benchmark belongs to BS6.

### BS3 — Library mutation owners

**Work and result.** Update `ImageController`, `LibraryMutationOperations`, and existing
image, folder, and deletion owners. Use one serial rating worker for single and batch
GUI actions. Keep package completion for commands that depend on it.

1. Commit a rating and its searchable value in one storage transaction.
2. Acknowledge the rating after the storage commit. Confirm that the retained working database
   restores the rating and its searchable value after a crash.
3. Apply the newest admitted rating to the loaded model on the Qt thread.
4. Check the commit boundaries of marks, image details, links, folder changes, and removal.
   Verify their persisted results through native database recovery.
5. On storage failure, restore the last committed rating if there is no later pending edit.

**Evidence.** Add `FailedEarlierRatingKeepsLaterPendingValue`,
`RecoveredRatingMatchesStoredSearchValue`, and
`RecoveryPreservesCommittedFolderLinksAndRemovals`. Read the stored values through their
owners after native recovery and after explicit package publication. Use the BS3 targets below.

### BS4 — Editor checkpoints

**Work and result.** Update the editor checkpoint store and its pipeline and mask asset
owners. Keep normal slider input on the editor session path.

1. Commit editor history and referenced mask data through the current checkpoint owners.
2. Preserve all reachable versions and history across DuckDB open and Mini-Git recovery.
3. Clear a Mini-Git journal only after its edits are durably represented in DuckDB. Verify
   the crash interval between the database commit and journal cleanup.
4. Keep Editor → Library and Editor Ctrl+S as editor checkpoints. Let BS6 schedule the
   portable refresh after a successful durable checkpoint.

**Evidence.** Add `EditorCheckpointRecoversHistoryAndMaskAssets` and
`FailedCheckpointPreventsExplicitSaveCompletion`. Verify history and assets after reopen.
Use the BS4 targets below.

### BS5 — Import, mounts, and semantic results

**Work and result.** Update import/export, folder mount, mount scan, and semantic completion
owners. Keep scans and imports on their current executors.

1. Verify native recovery of the completed import and mount transactions, including the IDs
   assigned by their owners. Test an interrupted batch and the owner's restart behavior.
2. Wait for import work between creating editor roots and linking photos before capturing a
   package. Recovery preserves the transaction boundaries of the working database.
3. Verify that committed semantic results remain available after reopen with the model stopped.
4. Keep Project Maintenance on its verified backup and checked package replacement path.
   Make it wait for the writer before reading or replacing the package.

**Evidence.** Add `ImportInProgressDefersPackageCapture`,
`RecoveredMountKeepsAssignedPhotoIds`, and `RecoveredSemanticResultsMatchCommittedRows`.
Exercise a failing producer and verify that recovery reveals only the work it committed.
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
| BS2 | `ProjectRecoveryStoreTest`, `ProjectPackageBackendTest`, `ProjectLaunchCoordinatorTest`, `ProjectModuleTest`, and `EditorMiniGitMaterializerTest`. |
| BS3 | `AlbumBackendRatingTest`, `AlbumBackendLibraryMarksTest`, `AlbumBackendImageDetailsTest`, `AlbumBackendImageDeleteTest`, `AlbumBackendFolderTest`, and `AutomationHeadlessSessionTest`. |
| BS4 | `EditorSaveCheckpointServiceTest` and `EditorMiniGitMaterializerTest`. Extend the native recovery tests in `ProjectRecoveryStoreTest`. |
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
