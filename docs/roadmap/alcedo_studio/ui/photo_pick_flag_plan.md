# Photo Pick Flag

- Date 2026-11-29
- Status **Implemented and verified by targeted tests. Manual review pending.**
- Source revision `99af8b992` on upstream `main`
- User request [#486](https://github.com/zidage/AlcedoStudio/issues/486)
- Related work [Library marks #768](https://github.com/zidage/AlcedoStudio/issues/768) and
  [photo stacking PR #828](https://github.com/zidage/AlcedoStudio/pull/828)

## Goal and decisions

Give each photo a native **Picked** flag. A photographer can mark a keeper while reviewing a
burst, find all picks later, or use the flag to track which photos they have edited or exported.
The photographer sets the flag. Editing or exporting a photo does not set it.

The user approved these decisions on 2026-11-29.

| Decision | Approved behavior |
| --- | --- |
| Thumbnail placement | Put the Pick flag at the upper right, immediately left of the Edit mark when both are visible. |
| Flag states | Picked and Marked for Deletion are mutually exclusive. Either action replaces the other state. |
| Workspaces | Support marking with keyboard shortcuts in both Library and Editor. |
| Editor shortcut target | Mark the open photo, even if the filmstrip selection or focus is on another photo. |
| Navigation | Advance only with the Shift form of a marking shortcut. |

The design specifies the control labels, shortcut keys, filter layout, and project migration.
Lightroom Classic supplies the three-state interaction reference. Alcedo supplies the visual style.
[Adobe Lightroom Classic flag behavior](https://helpx.adobe.com/lightroom-classic/desktop/organize-photos-in-lightroom-classic/flag-label-rate-photos.html)

## Behavior before the Pick flag

| Area | Current owner and behavior |
| --- | --- |
| Photo marks | `Image` owns color labels and a Boolean `delete_mark`. `ImageMapper` and `Database` map the last columns of the `Image` table. Current project metadata is `0.15.0`. The package contains the database. |
| Mark writes | `LibraryMutationOperations` calls `ImageController::StartSetImageMarks`. `EditImageMarks` protects the batch. The current path publishes tentative rows, writes through `ImagePoolService`, saves the project, then restores view rows whose writes failed. |
| Read models | `ElementStore` reads the marks for album and search rows. `StatsEngine` provides the Deleted filter, and `AlbumThumbnailModel` supplies the roles used by the grid. `LibrarySelectionMarks` holds display counts for the Inspector selection. |
| Library thumbnails | `ThumbnailGridView.qml`, `JustifiedThumbnailTile.qml`, and `AlbumSectionView.qml` use `ThumbnailDeleteMark.qml`. It desaturates and darkens the image with a centered trash icon. The Edit mark sits at the top right. A source warning can use the rightmost space. |
| Editor filmstrip | `EditorFilmstrip.qml` uses the Library thumbnail model and `EditorFilmstripThumbnailCard.qml`. The open photo also has its own slot when it leaves the Library list. `ImageActionsController.qml` supplies that slot's photo IDs. |
| Inputs and filters | `LibraryMarksControl.qml` has a Delete row. `AlbumInspectorPanel.qml` offers a Deleted filter under By Custom Label. `ShortcutRegistry` owns configurable defaults and scopes. The shared `ImageContextMenu.qml` serves the Library and filmstrip. |
| CLI | `library.delete_mark` sets or clears the Boolean. `library.list` and `library.stats` accept `deleted`. `library.info` and `library.list` return `delete_mark`. `library.delete` is the operation that removes photos. |

See the [Visual Identity specification](../../../../alcedo_studio/src/ui/alcedo_main/DESIGN.md),
[per-component visual checks](../../../VI/README.md),
[Album Sorting, Grouping, and Import Time Plan](album_sort_group_and_import_time_plan.md), and
[Configurable Keyboard Shortcut Registry Plan](configurable_keyboard_shortcut_registry_plan.md).
This feature uses their existing query, visual, and keyboard mechanisms. Photo stacking is a
separate change. The Pick flag belongs to each photo, including a photo that becomes a stack cover.

## Product behavior

### Appearance

Use a filled monochrome flag as the Pick indicator. Use the existing thumbnail overlay fill and
compact sizing from the Edit mark. Use a distinct flag silhouette so it is legible in monochrome.
Place it on the painted image. Anchor to the photo area while the thumbnail is loading.

```text
Library or filmstrip                    Library only
┌─────────────────────────────┐         ┌─────────────────────────────┐
│        [flag] [edit] [warn]  │         │                    [edit]   │
│                             │         │        darkened photo       │
│          full color         │         │            [trash]          │
└─────────────────────────────┘         └─────────────────────────────┘
     Picked and edited                     Marked for deletion
```

- Show the Pick flag at rest. When the Edit mark and source warning are absent, give the flag the
  rightmost position. Preserve the existing warning and Edit mark hit areas. At narrow sizes use
  the compact metrics. If three icons exceed one row, keep the warning in place and put Pick and
  Edit together directly below it.
- An unflagged photo has no flag icon. The Pick flag adds no desaturation, full-photo overlay, or
  selection frame. Keep the present centered Delete treatment in Library.
- In the Editor filmstrip, show a small trash icon in the flag position for Marked for Deletion.
  Display the flag on the detached open-photo slot as well as normal tiles. Apply thumbnail marks
  only to thumbnails. The Editor viewport continues to show the image at full brightness and color.
- The indicator is display-only. Give it a translated accessible state and expose that state in
  the photo item's description. Keep one tab stop per photo. The existing photo hit area still
  selects or opens the photo.

### Controls, selection, and filters

- Replace the Inspector Delete row with a **Flag** row. Provide explicit actions **Pick**,
  **Clear Flag**, and **Mark for Deletion**. Use ordinary compact controls and show the common
  state as selected. For a mixed selection, show **Mixed** and no selected state. Disable actions
  when selection is empty or the existing mark policy refuses writes. Wrap controls at the
  minimum Inspector width if a translation needs more room.
- Put the same actions in the shared photo context menu. In Library, use the existing menu
  target rule. A click on a selected photo uses the selection. A click outside it uses that photo.
  In Editor, a flag action from the filmstrip menu names the clicked photo as its sole target.
  An Editor keyboard action names the open photo as its sole target.
- Add **By Flag** to the Album Inspector with plain selectable rows for **Picked**, **Unflagged**,
  and **Marked for Deletion**. Move the current Deleted filter into this section. Show a count
  for each state using the current match-set rules. Display zero counts. Use the same empty-result
  view as the other filters. Select one state at a time. Select it again to clear the filter.
  Combine the flag predicate with other active predicates using AND. Color label filters retain
  their own section.
- In Library, an action that changes the filter membership uses the existing list refresh and
  selection reconciliation. A photo that leaves the result also leaves the Library selection.
  Without a flag filter, update the visible roles and counts in place and keep the scroll position.
  In Editor, keep the open photo visible if it leaves the list. The detached slot shows its new flag.

### Keyboard and advance

| Action | Library | Library, then advance | Editor | Editor, then advance |
| --- | --- | --- | --- | --- |
| Pick | `P` | `Shift+P` | `K` | `Shift+K` |
| Mark for Deletion | `X` | `Shift+X` | `X` | `Shift+X` |
| Clear Flag | `U` | `Shift+U` | `U` | `Shift+U` |

Editor uses `P` and `Shift+P` for the color probe (#1388).

Register all six commands in the Keyboard settings. Use workspace scopes. Suppress the commands
while editing text, capturing a shortcut, or working in a modal dialog. Use a single action for each
key press. Preserve conflicting custom assignments and report proposed default conflicts through
the registry's existing rules.

In Library, plain commands act on the selection. With no selection, use the focused photo if it
is valid. The Shift commands require one target. In Editor, both forms use the open photo.

Resolve the next photo from the visible order when the Shift action starts. Remember its File ID.
After the mark saves, Library selects that photo. Editor opens it through its existing activation
path. If there is no next photo, save the flag and stay. If the original photo leaves a filtered
list after the write, use the saved successor ID to avoid skipping a row. If that successor has
also left the list, finish the mark without moving. The detached Editor slot has no list successor.

The mark worker posts a queued GUI completion. While the save runs, the user can open another
photo through `EditorFilmstrip::activateAdjacentImage` or navigate in Library. Compare the active
workspace, list context, and photo identity on the GUI thread before the completion advances.
Perform this check before the flag-triggered list refresh can prune the old selection. If the
context matches, select or open the saved successor in that completion and let the normal list
refresh reconcile it. If the user moved, apply the saved flag and skip advance. Drive this sequence
with a held worker completion and real navigation. Use the existing task result and navigation owners.

## Data ownership and compatibility

Use a single `PhotoFlag` value on `Image`. The stored codes are `0` for Unflagged, `1` for
Picked, and `2` for Marked for Deletion. A focused owner operation assigns one value. This makes the
transition from Picked to Delete indivisible. File and image identity resolution stays with the
existing Library owners. Two album links to the same photo show the same flag. A mounted photo uses
the same project metadata path. Rating, color labels, edit history, and source file bytes are
independent of this field. This design adds no XMP import or export.

Use one `Image.photo_flag UTINYINT` column in place of `delete_mark`. Migrate older databases with
the schema owner. Map `delete_mark=true` to `2` and `false` or historical `NULL` to `0`. A database
from before the marks migration starts with `0`. Read and validate the values through `ImageMapper`.
Verify the migration with the bundled DuckDB on a project with existing marks. The migration must
be transactional and repeatable. It must preserve image IDs, ratings, labels, and history. On a
migration error, report the storage error before opening the project. Write project metadata
`0.16.0`, with the existing supported floor. Keep the package header version. Older builds reject
metadata beyond their supported range before opening the database.

Treat the existing CLI representations as views of the flag. `library.delete_mark on=true` sets
Marked for Deletion. `on=false` clears that state only. A picked photo stays picked when the legacy
command clears Delete. `delete_mark` is true only for Marked for Deletion. `deleted=false` includes
Picked and Unflagged. The app removes photos through the separate delete action and its existing
confirmation rules. New CLI flag commands are outside this draft's UI scope.

## Implementation phases

Before implementation, reread `AGENTS.md`, `CONTRIBUTING.md`, `alcedo-qml-ui`, and the applicable
build skill. Implement the phases in order. The estimates include code, tests, and documentation.
Split a phase before implementing it if the expected diff can exceed 2,000 lines.

| Phase | Result | Main modules | Prerequisite | Expected diff |
| --- | --- | --- | --- | ---: |
| PF1 | Store and filter one flag, with legacy compatibility | Image, storage, Library owners, automation compatibility | Approved schema and migration | 1,150–1,750 lines |
| PF2 | Show and change the flag in Library and Editor | Library Inspector, thumbnails, filmstrip, photo menu | PF1 | 750–1,350 lines |
| PF3 | Assign scoped shortcuts and advance in order | Shortcut registry, workspace input, navigation | PF1 and PF2 | 500–950 lines |

### PF1 — Storage, write owner, and read models

1. Add the proposed `PhotoFlag` enum to the Image domain. Use `Image::SetPhotoFlag(PhotoFlag)` as
   the focused update. Preserve the dirty-state behavior for repeated assignments. Validate enum
   values at the mapper and QML boundaries.
2. Migrate in `Database`. Update `ImageMapper`, including column order, insert, update, and load.
   Replace the stored Boolean. Preserve task and package behavior by routing through the existing
   Image and project owners. Test migration failure before making the project visible.
3. Add `LibraryMutationOperations::SetPhotoFlagOfTargetsAsUser` and a corresponding
   `ImageController::StartSetImagePhotoFlag` operation using the existing mark policy,
   worker, and completion. Submit typed flag changes at the C++ boundary. Store the flag with
   existing Image synchronization. Reuse the task and owner result types where they can represent
   the outcome. Keep legacy Delete changes on the same owner path.
4. Extend `ElementStore`, `stats_dimension.cpp`, the filter factory, and `StatsEngine`. Use the
   same state values in predicates, match-set counts, and row results. Extend the existing
   `AlbumThumbnailModel` role and `LibrarySelectionMarks` aggregation. Read the affected rows
   through the owner at completion.
5. Update `automation/commands/library_commands.cpp` and historical project fixtures. Prove that
   the Boolean views and `deleted` predicates preserve the existing CLI behavior.

Success path `LibraryMutationOperations → ImageController mark worker → ImagePoolService →
ImageMapper/Database → project save → GUI completion → AlbumThumbnailModel / StatsEngine`.
The owner publishes complete flag values. It resolves each target once per batch and updates
affected rows without a model reset when membership stays the same.

The flag write uses a focused `ImageStore::SetPhotoFlag` update under the image pool lock.
`ImagePoolService` publishes the value to the live `Image` only after the database accepts it.
`ImageMapper` carries the same value on full-row reads and writes. This lets a failed flag write
leave the live and stored values intact, and keeps other pending image edits in the pool.

Failure path `policy or target rejection → reason, no write`. If storage rejects an image, report
the failed target and reload its stored flag through the owner. If a working database write succeeds
but package saving fails, carry the save error from `MakeSaveAndPackageJob` into the task result.
Keep the committed flag in the working database. The existing Save action can retry. The failed save
does not trigger advance. Report per-photo results for a partially successful batch.

| Test location | Proposed behavior test |
| --- | --- |
| `app/project_compatibility_test.cpp` | `LegacyDeleteMarksMapToFlagsAndPreserveOtherImageData` checks the historical true, false, and null values. The 0.10 fixture predates marks. |
| `ui/album_backend_library_marks_test.cpp` | `PhotoFlagTransitionsKeepRatingsAndLabels` checks all transitions through the owner. `FailedPhotoFlagWriteKeepsStoredValueAndReportsTarget` exercises failure with an existing storage failure fixture or a real write failure. |
| Same marks suite | `FlagFilterAndCountsTrackTheSameRows` checks All Photos, an album link, an active color label or search filter, and the absence of a model reset when membership is stable. |
| `automation/automation_library_commands_test.cpp` | `LegacyDeleteCommandsPreservePickedWhenClearingDelete` checks both values of `deleted` and the per-photo flags after clearing a legacy Delete mark. |

- [x] Migration and packed-project reopen tests cover all three values and retain the old marks.
- [x] Owner tests verify the reported result and retained state when a write or package save fails.
- [x] Marks, filter, and CLI compatibility suites pass.

#### PF1 implementation record (2026-11-29)

**Status** Complete. Windows Release compatibility, persistence, and CLI checks passed.

The schema owner migrates the existing column inside its transaction. The migration keeps the
column's position because `ImageMapper` reads it by position. Photos keep their IDs, ratings, color
labels, and edit history. The package header stays compatible and the project metadata version
advances to `0.16.0`. The synchronous and background mark operations share the same write path.

```text
Photo flag action → LibraryMutationOperations → ImageController mark worker
  → ImagePoolService::SetPhotoFlag → ImageStore → working database and pooled Image
  → MakeSaveAndPackageJob → ImageMarksFinished → album rows and flag counts
Storage refusal → failed File ID and storage error → previously stored flag remains visible
Package save failure → task reports error → working flag remains available for Save Project retry
```

The migration cases open 0.10, 0.11, and 0.15 projects. The marks suite reopens the packed project
in every flag state and exercises a storage constraint failure and an obstructed package save.
`AutomationLibraryCommandsTest` exercises a Picked photo through the real command handlers.
`AutomationLibraryE2ETest` also exercises the legacy Delete and color-label commands through the
CLI and the Release app. The project version-range test verifies refusal of future metadata.
The new domain header has 33 lines. The existing 2,537-line `ImageController` keeps the focused
mark operation in its mark section and delegates persistence to the image pool and storage.

### PF2 — Thumbnail display and workspace controls

1. Add a shared, display-only `ThumbnailPhotoFlag.qml` and a flag icon resource. Register them in
   `alcedo_main/CMakeLists.txt`. Use `thumbnailEditMarkFillColor` and the existing edit mark
   optical scale. Reuse painted-image geometry where possible. Record any extraction of common
   metrics in `AppTheme`, `DESIGN.md`, and `docs/VI/README.md`.
2. Bind the existing row role in `ThumbnailGridView.qml`, `JustifiedThumbnailTile.qml`,
   `AlbumSectionView.qml`, and the normal `EditorFilmstripThumbnailCard.qml` instance. Extend
   the existing `ImageActionsController.qml` out-of-list path through a scoped owner read for
   that File ID. Refresh it on a flag change for that same photo.
3. Add Flag controls to `LibraryMarksControl.qml` and `ImageContextMenu.qml`. Route both through
   `LibraryMutationOperations`. Connect the detached slot to its single-photo context menu.
4. Add the By Flag section in `AlbumInspectorPanel.qml`. Remove the Deleted chip from
   `ColorLabelFilterChips.qml`. Translate the filter, mark actions, state descriptions, and errors.

Success path `Inspector or photo menu → existing target resolution → PF1 write → row role update
→ shared indicator`. With an active flag filter, use the Library list refresh and selection
reconciliation. An open Editor photo that disappears from the list moves to its detached slot.

Failure path `owner refusal or task failure → existing status message`. Preserve current focus and
display the owner value. When no project or photo is available, show the existing empty view.

- [x] `LibraryInspectorActionsQmlTest` verifies `MixedSelectionHasNoCommonFlag` and the flags
  exposed by the Inspector controls. Use owner tests for failures and persisted state.
- [x] `EditorFilmstripQmlTest` verifies the flag on the detached open-photo slot in
  `OpenImageOutsideListHasItsOwnSlotUntilAnotherImageOpens`.
- [x] The compiled Simplified Chinese catalog provides the new flag labels.
- [ ] Check dark and light themes, the densest grid, portrait and landscape images, grouped and
  justified layouts, an active Editor card, and a card with Edit and a source warning in the app.

#### PF2 implementation record (2026-11-29)

**Status** Implemented. QML and translation checks passed. Manual appearance review is pending.

`ThumbnailPhotoFlag` uses the existing Edit mark's photo-relative geometry and reports the state
through the photo's accessible description. The Library keeps the full-thumbnail Delete overlay.
The filmstrip displays a compact Delete icon and reads the current flag for the detached slot.

```text
Inspector or photo menu → LibraryMutationOperations → ImageController
  → album row roles or detached photo read → ThumbnailPhotoFlag
Target refusal or write failure → existing task or status message → stored flag remains visible
```

The thumbnail indicator is 36 lines and is shared by the grid, grouped and justified layouts, and
the filmstrip. `ThumbnailGridView` is 2,323 lines and binds the indicator next to its Edit mark.
The catalog audit now expects all eight existing `AdjustmentTransferDialog` messages. The upstream
test expected seven, and that context's translations were already present before the Pick flag.

### PF3 — Keyboard commands and navigation

1. Add scoped bindings in `shortcut_registration.cpp` and the registry header. Route through
   `Main.qml` and the existing workspace `RegisteredShortcut` pattern. Use the Library selection
   owner in Library. In Editor, get the active File and image IDs from the editor session.
2. Use the existing Library and filmstrip navigation owners to resolve the next visible File ID.
   From the mark result, advance once when the save succeeds and the navigation context matches.
   Request the existing focus or Editor activation operation for the saved successor ID.
3. Test both shortcut scopes and the completion sequence. In manual burst review, use Shift to
   mark consecutive photos. Confirm that a refused input reports why and that no input is lost
   silently while a save is running. Record the delay from key press to the next photo at normal
   review speed in a real project.

Success path `registered shortcut → workspace target → PF1 write and save → current target check
→ existing select or open command`. A plain shortcut completes after the write and save.

Failure path `invalid input context, write refusal, failed save, or changed navigation context →
no automatic navigation`. Keep a successfully saved flag even when the user has already moved.

When the successor's page is outside the loaded thumbnails, use the existing ordered File ID
query before starting the mark. The mark completion identifies the request by its task ID.
The completion distinguishes a preexisting Library query replacement from the refresh it will
schedule for the committed flag.

- [x] `ShortcutRegistryTest` and `RegisteredShortcutQmlTest` verify the flag defaults, workspace
  scopes, and suppression during text input.
- [x] Owner and navigation tests cover `EditorFlagShortcutTargetsOpenPhotoInsteadOfSelectedTile`,
  `ShiftFlagAdvancesToOriginalSuccessorAfterFilterRemovesPhoto`, and
  `CompletedFlagWriteDoesNotAdvanceAfterManualNavigation`.
- [ ] Manual checks verify the last row, an out-of-list Editor photo, a multi-selection, shortcut
  capture, and interaction with a folded filmstrip. Record results for Library and Editor separately.

#### PF3 implementation record (2026-11-29)

**Status** Implemented. Shortcut and navigation checks passed. Manual burst review is pending.

Library registers `P`, `X`, and `U`. Editor registers `K`, `X`, and `U`. Both register the
Shift variants. A Shift command uses the File ID resolved before the write. When the successor
lies outside the loaded page, use
`RequestOrderedFileIds`. The completion applies navigation only while the original workspace,
photo, and list inputs still match.

```text
RegisteredShortcut → ImageActionsController → workspace target and optional ordered read
  → ImageController mark task → matching saved result → select or open the successor
Refused start, failed save, or changed browsing context → retain current navigation
```

The existing 882-line `ImageActionsController` owns shortcut target selection and the pending
navigation. The filmstrip and Library retain ownership of their list order and activation.

## Verification commands

Run Windows builds from a PowerShell at the repository root. Configure with the existing
`win_debug` preset and the local Qt prefix when needed. Build one target group at a time.

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target ProjectCompatibilityTest AlbumBackendLibraryMarksTest AutomationLibraryE2ETest
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4 --target alcedo_main LibraryInspectorActionsQmlTest EditorFilmstripQmlTest ShortcutRegistryTest RegisteredShortcutQmlTest SimplifiedChineseCatalogTest
$env:PATH = "$(Resolve-Path 'build/debug/vcpkg_installed/x64-windows/debug/bin');$env:PATH"
$pickTests = 'ProjectCompatibilityTest\..*(Marks|Flags)|LibraryMarksTests|AlbumBackendLibraryMarksTest|AutomationLibraryE2ETest\..*(Mark|Picked)|LibraryInspectorActionsQmlTest|EditorFilmstripQmlTest|ShortcutRegistryTest|RegisteredShortcutQmlTest|SimplifiedChineseCatalogTest'
ctest --test-dir build/debug -N -R $pickTests
ctest --test-dir build/debug -j 1 --output-on-failure -R $pickTests
```

Use the `macos_debug` preset with `-DALCEDO_BUILD_TESTS=ON` for an equivalent macOS target run.
Check discovered names before running. Use only the targeted suites. Keep temporary evidence under
`build/tmp/photo_pick_flag/`. Use the real application for keyboard, visual, and interaction
checks. Record unavailable platforms or manual checks as such.

### Windows Release verification

The verification build uses `win_release`, Qt 6.12, and the MSVC 14.44 toolset from the existing
Release configuration. The executable for manual review is `build/release/alcedo_studio/src/alcedo_main.exe`.

```powershell
$env:VCToolsVersion = '14.44.35207'
cmd /c scripts\msvc_env.cmd --preset win_release -DALCEDO_BUILD_TESTS=ON -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64/lib/cmake
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4 --target alcedo_main
$env:PATH = "$(Resolve-Path 'vcpkg/installed/x64-windows/bin');$(Resolve-Path 'build/release/alcedo_studio/src');$env:PATH"
$pickSuites = @(
    'ProjectCompatibilityTest\.', 'ProjectServiceTest\.', 'SleeveFilterFactoryTest\.',
    'StatsDimensionTest\.', 'AlbumQueryTest\.', 'LibraryReferenceModelTest\.',
    'AlbumBackendLibraryMarksTest\.', 'LibrarySelectionTest\.', 'LibraryInspectorActionsQmlTest\.',
    'EditorFilmstripQmlTest\.', 'EditorLibraryListSyncQmlTest\.',
    'AlbumSectionQmlTest\..*(ColorLabel|Mark|Flag)', 'ShortcutRegistryTest\.',
    'RegisteredShortcutQmlTest\.', 'SimplifiedChineseCatalogTest\.', 'AutomationLibraryCommandsTest\.',
    'AutomationLibraryE2ETest\..*(ColorLabel|Mark|RatingPersists)',
    'CommitGraphTest\.ProjectSchemaBoundaryTests\.',
    'EditorMiniGitMaterializerTest\..*CurrentProjectReopens',
    'PipelineEditBatchTest\..*TypedCommitAndChainIdentity',
    'PipelineDocumentCheckpointTest\.PipelineHistoryFormatTable\.'
)
$pickTests = '^(' + ($pickSuites -join '|') + ')'
ctest --test-dir build/release -N -R $pickTests
ctest --test-dir build/release -j 1 --output-on-failure -R $pickTests
```

The Release commands ran on `feature/photo-pick-flag` based on upstream `99af8b992`. The design
commit is `6a656862d`. Before the final run, 16 retained Qt 6.9 DLLs in the app output directory
were replaced with the configured Qt 6.12 DLLs. The hashes of all 35 Qt DLLs beside the executable
were checked against the kit.

The build and final CTest run exited with code `0`. CTest discovered 217 cases. Of those, 216 passed,
and `LargeLibraryPagesStayBoundedAndRecordTimings` skipped because `ALCEDO_ALBUM_QUERY_PROFILE` is
opt-in. The run took 156.43 seconds. The storage boundary and `std::jthread` source checks passed.
GUI appearance and burst review timing remain for manual review. macOS and the Brush source format
test were outside the configured Windows Release run.
