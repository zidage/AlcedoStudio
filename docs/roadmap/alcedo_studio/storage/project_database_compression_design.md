# Project Database Compression

- Date — 2026-12-11
- Status — Implemented and verified on Windows Release
- Source revision — `e75eb6b56a73ddfdde6ba36cf420a8131eae90ee` on upstream `main`

## Goal and evidence

Use DuckDB's native Zstandard compression for the catalog in a saved `.alcd` project. A regular
save converts an existing project. The same path applies to new projects. The catalog keeps its
rows, schema, and indexes. The project uses the existing save and reopen controls.

The measured project contains 9,685 photos and is 215.0 MiB. `PipelineRoot`, `ImageEditState`,
and `PipelineParam` account for 173.5 MiB. DuckDB stores those pipeline documents uncompressed
in the original project. The database has zero free blocks. The full path column uses about
117 KiB. [Issue #1166](https://github.com/zidage/AlcedoStudio/issues/1166) tracks repeated
pipeline documents. This design reduces their physical size and keeps their current ownership.

| DuckDB CLI and output storage format | Automatic | Forced Zstandard |
| --- | ---: | ---: |
| 1.5.6, v1.5.0 | 105.51 MiB | 25.76 MiB |
| 2.0.1, native v2.0 | 105.76 MiB | 25.76 MiB |

The previous default-format rewrite measured 214.5 MiB. Both forced runs produced the same
27,013,120-byte file size. All rows in 39 tables and all table and index definitions matched
the source. Five additional rewrites from a 214.8 MiB copy took 0.67–0.72 seconds. The median
was 0.69 seconds. These timings include CLI startup, copying, and checkpointing. Measure the
full Alcedo save separately. [DuckDB storage format and compression](https://duckdb.org/docs/2.0/internals/storage)

## Save and compatibility behavior

- Select `STORAGE_VERSION 'v1.5.0'` for the output database and force Zstandard for the copy.
  The bundled DuckDB 1.5.6 runtime can read this format. DuckDB uses its normal encodings
  for column types outside Zstandard's supported set.
- Keep the v7 `.alcd` header, metadata version, and XXH3 checksum procedure. The header stores
  the actual length of the compressed database. DuckDB reads and decompresses the catalog.
- Open supported older packages through the existing reader. Create the compressed database
  only when a save constructs a new package. A reader of the v1.5 storage format needs a
  compatible DuckDB runtime even when it supports the v7 package header. Qualify previous
  Alcedo builds with that runtime and document the minimum storage compatibility in the release
  notes. A runtime that lacks support stops at the existing database-open error.
- A failed copy, checkpoint, detach, or setting restore fails the package write. Preserve the
  existing package and report the DuckDB failure. Keep the existing handling of an unfinished
  save. A later normal save can try the same operation after the cause is resolved.

DuckDB 2.x, changes to live database policy, path normalization, and pipeline deduplication
are outside this design. Save scheduling remains the responsibility of the existing save callers.

## Current owners and changes

| Owner | Behavior on the audited revision | Design change |
| --- | --- | --- |
| [StorageMaintenance](../../../../alcedo_studio/src/storage/store/storage_maintenance.cpp) | `WriteSnapshot` holds the database lock, checkpoints the source, attaches a fresh file, copies the catalog, checkpoints the destination, and detaches it. It loads VSS when the catalog has an HNSW index. | Set the attached file's storage version and scope the compression override to the destination write. Keep the `WriteSnapshot(path)` API. |
| [Database](../../../../alcedo_studio/src/storage/store/database.cpp) and [ConnectionGuard](../../../../alcedo_studio/src/include/storage/store/store_types.hpp) | `Database::GetConnectionGuard()` opens a connection on the current database instance. `ConnectionGuard::Lock()` uses that instance's shared mutex. | Use the same connection and lock from the source checkpoint through cleanup. |
| [ProjectHandler](../../../../alcedo_studio/src/ui/alcedo_main/album_backend/project_handler.cpp) and [ProjectPackageService](../../../../alcedo_studio/src/app/project_package_service.cpp) | Normal save, save during retirement, and maintenance marks obtain a database snapshot through the same storage operation. The package service saves the result. | These paths receive the new snapshot through the existing API. |
| [Project package backend](../../../../alcedo_studio/src/app/project_package_backend.cpp) | `CreateLiveDbSnapshot` handles snapshot paths and errors. `WritePackedProjectImpl` checks ownership when required, streams the payload, and replaces the package after a successful write. `ReadPackedProject` validates and extracts the payload. | Keep the byte writer and reader independent of the DuckDB codec. |
| [ProjectMaintenancePackage](../../../../alcedo_studio/src/app/project_maintenance_package.cpp) | The verified backup comes from `CreateLiveDbSnapshot`. The result packages the checkpointed staging database directly. | Create a separate compressed result database from staged `Storage` after retained-row checks and summary refresh. Pass that file to the existing result writer and verifier. |

This design extends the size analysis in the [library search plan](library_search_and_project_size_plan.md).
It uses the SQL ownership rules in the [storage query plan](storage_query_boundary_plan.md).
For maintenance publication and restore, use the [project maintenance plan](project_maintenance_plan.md).

## Compression and failure handling

`force_compression` is a database-wide DuckDB setting. The DuckDB 1.5.6 CLI reports `GLOBAL`
scope and rejects `SET LOCAL`. Keep the temporary override inside `StorageMaintenance`.
All operations that use this database instance during the write must follow the existing guard.
Confirm this when implementing the change. Keep the source checkpoint ahead of the override.

1. Acquire the existing `ConnectionGuard` and its lock. Keep VSS loading and source checkpointing
   in their current order and under the caller's compression setting.
2. Read the prior `force_compression` value with `current_setting`. Attach the new destination
   with `STORAGE_VERSION 'v1.5.0'`. Use the existing identifier and path quoting.
3. Set `force_compression` to `zstd`. Copy the whole database with `COPY FROM DATABASE`.
   Checkpoint the destination and detach it before restoring the setting. Detach can flush writes.
4. Restore the exact prior setting before releasing the lock. Use a checked operation so a restore
   failure can reach the package caller. Keep this cleanup in the storage owner.
5. On failure after attachment, attempt detach and setting restoration independently under the
   lock. Report the initial failure and any cleanup failure. A returned failure blocks publication.
   A failed restore requires recovery of the database connection through the project lifecycle.
   Treat it as a database error and retain the underlying error text.
6. Use the package owner's cleanup for normal saves. In maintenance, enter `ResultWrite` after
   summary refresh and before creating the result snapshot. The existing maintenance workspace
   owns the staged source and compressed result files. Release them with that workspace.

The package snapshot is a point-in-time file of the complete catalog. `StorageMaintenance` writes
it under the database lock. The package caller reads the completed file and owns its temporary
lifetime. The maintenance result needs its own output because `COPY FROM DATABASE` writes to a
separate catalog. Its staged source remains available to the maintenance operation during the copy.

### Primary call chains

```text
Normal save, retirement, or maintenance marks
  -> ProjectPackageService::CreateLiveDbSnapshot
  -> StorageMaintenance::WriteSnapshot
  -> source checkpoint -> attach destination -> Zstandard copy -> destination checkpoint
  -> detach -> restore setting -> existing checked package write and publication

Maintenance result
  -> retained-row checks -> summary refresh -> staged StorageMaintenance::WriteSnapshot
  -> result package -> independent reopen and validation -> existing checked publication

Compression or snapshot failure
  -> detach and restore the prior setting while locked -> return DuckDB error
  -> package or maintenance workspace cleanup -> preserve existing published package
```

## Implementation phase

| Phase | Deliverable | Owners | Expected diff | Status |
| --- | --- | --- | ---: | --- |
| DC1 | Compressed saves and maintenance results with round-trip and error evidence | Storage maintenance and project package maintenance | 250–550 lines | Implemented, Windows Release verified |

Before implementing DC1, read `AGENTS.md` and the applicable skills again. Use the shipped
DuckDB runtime and matching extensions. Apply the storage change and the maintenance result
change together so each path uses one compression policy. Retain the existing full-catalog copy,
package lock, and publication order. Keep the package writer's bounded-memory streaming tests.

### Tests and completion criteria

| Coverage | Test or evidence | Observable requirement |
| --- | --- | --- |
| Physical encoding and row preservation | Add `SnapshotCompressesPipelineJsonAndPreservesCatalogRows` to [StorageMaintenanceTest](../../../../alcedo_studio/tests/storage/storage_maintenance_test.cpp). | A generated fixture with varied multi-kilobyte pipeline JSON uses `ZSTD` in `pragma_storage_info`. Reopen it and compare full values, keys, and index definitions. Include a BLOB and an empty table. |
| Setting isolation and failure | Extend `SnapshotFailureKeepsSourceDatabase` and add `SnapshotRestoresPreviousCompressionSetting`. | Use a second guard after the operation to read the exact prior setting on success and failure. Use the existing WAL-path obstruction to fail a real destination write. Check the source, the released attachment, the reported error, and the next save. |
| Existing package compatibility | Add `ExistingProjectSavesCompressedCatalogAndReopens` to [ProjectPackageBackendTest](../../../../alcedo_studio/tests/app/project_package_backend_test.cpp). | Open a project written with the prior DuckDB storage policy. Save through the existing service, validate the package header and checksum, and reopen through the same reader. Compare project identity and catalog contents. |
| Failure before publication | Extend `FailedSnapshotWriteDetachesSoNextSnapshotSucceeds`. | A failed snapshot leaves the original package bytes available and omits an incomplete snapshot from publication. A subsequent save succeeds after the obstruction is removed. |
| Maintenance package | Extend `SuccessfulMaintenancePreservesCompleteHistoryAndReopens` and `StagedWriteFailureLeavesOriginalPackageIntact` in [ProjectMaintenanceApplyTest](../../../../alcedo_studio/tests/app/project_maintenance_apply_test.cpp). | Verify the baseline and result packages, retained rows and removed IDs, and compressed result columns. Use the existing result-write observer to fail that stage and verify the original package bytes. The storage test covers a real destination WAL obstruction. |
| Extension data | Verify a disposable project with populated FTS data and a persisted HNSW index where supported by the existing snapshot path. | Run the same queries before and after the copy, with matching extensions loaded. Compare their results and catalog definitions. |
| Size and elapsed time | Repeat the Alcedo save on a disposable copy of the 9,685-photo reference catalog. | Target a package at or below 30 MiB and a median database snapshot time at or below 1 second on the reference workstation. Record at least five runs. Measure package publication and reopen separately. Keep this performance target outside CI assertions. |

Detect differences in snapshot data with value comparisons. On the reference catalog, compare
all persistent tables in both directions with `EXCEPT ALL` and compare table and index definitions.
Include pipeline document bytes, history IDs, mask data, and source fingerprints. Record package
size and DuckDB version for each run. Run the targeted suites on Windows, Linux, and macOS with
the runtime shipped on each platform. Record any unavailable run.

### Build and evidence

Run the following from the repository root in PowerShell on Windows. Add the local Qt prefix to
configure when the preset needs it. Check registered test names before running the tests.

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release -DALCEDO_BUILD_TESTS=ON
cmd /c scripts\msvc_env.cmd --build --preset win_release --target StorageMaintenanceTest ProjectPackageBackendTest ProjectMaintenanceApplyTest ProjectOpenBenchmark --parallel 4
ctest --test-dir build/release -N -R '^(StorageMaintenanceTest|ProjectPackageBackendTest|ProjectMaintenanceApplyTest)\.'
ctest --test-dir build/release --output-on-failure -R '^(StorageMaintenanceTest|ProjectPackageBackendTest|ProjectMaintenanceApplyTest)\.'
```

Add the Release dependency binaries to `PATH` if the local build needs them. For the performance
run, set `ALCEDO_PROJECT_OPEN_BENCH_FILE` to a disposable reference package. Set
`ALCEDO_PROJECT_SAVE_BENCH_DIR` to an empty directory under `build/tmp/database_compression/`.
Set `ALCEDO_PROJECT_OPEN_BENCH_RUNS=5`. Run `ProjectOpenBenchmark` with
`--gtest_filter=ProjectOpenBenchmark.SavesPackedProjectAndReopensCompressedCatalog`.
The benchmark reports metadata save, database snapshot, package publication, and reopen times.

On macOS, configure `macos_release` with `-DALCEDO_BUILD_TESTS=ON` and use the same test targets in
`build/macos-release`. On Linux, use the repository's release configuration with the shipped DuckDB
version. Store temporary evidence in `build/tmp/database_compression/`. Keep the run targeted.

Complete DC1 after the copy, failure recovery, compatibility, and package-size checks have
evidence. If the pinned library cannot produce or read the required format, report that exact
error. If the measured save exceeds the time target, record its source checkpoint, snapshot,
package publication, and reopen times before revising the design.

### DC1 completion record (2026-12-12)

The design commit is `354d307cf` on `design/database-compression`. Storage maintenance now
writes the compressed catalog. Project maintenance uses the same copy operation for its result
database. The package writer continues to stream the DuckDB file and publish it atomically.

```text
ProjectPackageService::CreateLiveDbSnapshot -> StorageMaintenance::WriteSnapshot
  -> source checkpoint -> attach v1.5 database -> set Zstandard -> copy -> checkpoint
  -> detach -> restore prior setting -> SaveProjectPackage -> replace package

ProjectMaintenancePackage::Apply -> staged retained-row and metadata checks
  -> StorageMaintenance::WriteSnapshot -> write result -> reopen and verify -> publish

Destination write failure -> detach -> restore prior setting under the database lock
  -> report DuckDB error -> remove failed snapshot -> preserve published package
```

| Windows Release evidence | Result |
| --- | --- |
| Focused codec, settings, extension, save, and maintenance tests | 8 passed |
| `StorageMaintenanceTest` | 10 passed |
| `ProjectPackageBackendTest` | 8 passed, including the bounded-memory test above 2 GiB |
| `ProjectMaintenanceApplyTest` | 13 passed |
| `ProjectOpenBenchmark.SavesPackedProjectAndReopensCompressedCatalog` | 1 passed, five save and reopen rounds |

The first Release run exposed two test queries that looked for `VARCHAR` segments. DuckDB labels
these segments `JSON`. The final assertions inspect the persistent payload blocks directly and
show that they use Zstandard. The final targeted CTest run passed all 31 discovered tests in
35.52 seconds. The benchmark ran the same production code before the assertion correction.

The December 5 reference package was unavailable. The benchmark used a disposable copy of the
compatible `Photos.alcd` with 9,685 photos. DuckDB 1.5.6 reduced all five output packages from
210.76 MiB to 21.76 MiB. The median metadata save took 9 ms, the median database snapshot took
741 ms, and the median package publication took 83 ms. Snapshot times ranged from 591 to 1,532 ms.
Median reopen took 114 ms. An independent DuckDB comparison found identical rows across all
36 tables and the same table and index definitions. The `.alcd` database payload matched the
compressed snapshot byte for byte.

The Release commands above completed with exit code 0. This workstation used the installed NASM,
the `CMAKE_POLICY_VERSION_MINIMUM=3.5` and `CMAKE_FIND_PACKAGE_TARGETS_GLOBAL=ON` configure options,
and the matching DuckDB 1.5.6 runtime DLL. Linux, macOS, and earlier Alcedo executables were
unavailable for verification. The targeted tests exercise an older storage policy through the
current reader. No full-suite or Debug run was performed.
