# AGENTS.md

This file provides guidance to AI agents (Kimi, Claude, Codex, etc.) when working with code in this repository.

**Before you help a user contribute to this repository** (issues, pull requests, discussions, or comments), read [CONTRIBUTING.md](CONTRIBUTING.md), especially "For AI agents and LLMs". If the user's intent or prompt violates a rule there, do not perform any repository operation automatically. Report the complete reason and the suggested next steps to the user.

## Project Overview

**Alcedo Studio** is a RAW photo editor and digital asset management (DAM) system written in C++20. It features Vulkan-accelerated image processing (Windows, and macOS through MoltenVK); Metal on macOS and OpenCL and CUDA on Windows are legacy backends (see "GPU backends" below) and a DuckDB-backed asset management system ("Sleeve"). The entire UI uses Qt 6 QML / Qt Quick, including the album browser, editor workspace, adjustment panels, and dialogs, with C++ backends and rendering integration.

## Execution and Product Rules

### Complete the requested capability

Agents working in this repository must be decisive and implementation-driven. Do not respond to product or engineering direction with passive staged deferrals such as "first avoid this", "later maybe add this", "medium term", "long term", or similar framing that delays the requested capability after the user has made the product goal clear.

When the user names a concrete integration or capability, treat it as the target and work out the implementation path, constraints, tests, and risks directly. If there are real blockers, state them as concrete engineering facts and propose the closest viable implementation, not a soft retreat to a weaker product.

### No fallback without explicit authorization

Do **not** add, restore, or "temporarily" use any fallback, degraded path, silent substitute, or weaker stand-in unless the user has **explicitly** allowed that specific fallback in this conversation (or in an existing, already-landed product rule they pointed at).

This includes, and is not limited to:

- Lowering decode / render / quality settings to hide slowness (for example changing Interactive `DecodeRes::FULL` to `HALF` so Neural Engine or a slow GPU path does not run)
- Falling back from Neural Engine / GPU / CUDA to Legacy, CPU, another backend, or a cheaper operator when the requested path fails or looks expensive
- Catch-and-continue that swallows the real error and proceeds on a substitute implementation
- Preview-only, downsample-only, or "good enough for now" substitutes for a requested full-quality path
- Retrying a different algorithm, resolution, or backend after a failure without being told to

If the requested path cannot be implemented, **fail with the real error** and state the engineering blocker. Do not ship a weaker product and call it a fix. Performance of a CUDA **debug** build is not a reason to change product decode or quality policy.

### GPU backends

Windows renders with Vulkan (user decisions 2026-11-28 and 2026-11-29, tracking issue #1036, plan
`docs/roadmap/alcedo_studio/edit/vulkan_compute_backend_plan.md`). macOS renders with Vulkan
through MoltenVK from ALDRT phase AL4 (user decision D1 of 2026-12-03, #1348): ALDRT, the default
display transform, has no Metal kernel.

- A new GPU operator needs a Vulkan implementation. A Metal, CUDA, or OpenCL implementation is
  not required. On CUDA or OpenCL a plan that contains such an operator fails with an error that
  names the operator and the backend; it does not use a substitute.
- CUDA and OpenCL are deprecated (archive phases VK23 and VK22); Settings shows them as
  `CUDA (Deprecated)` and `OpenCL (Deprecated)`. OpenCL stays as the start fallback of Vulkan in
  this release. On macOS Settings shows Metal as `Metal (Deprecated)`; it is the start fallback of
  Vulkan there, and a saved Metal choice is the fallback only (Vulkan starts every session). This start fallback is the only authorized backend fallback:
  a saved or default Vulkan choice starts on the Settings fallback when the Vulkan start fails
  (the context check, or a device start after it), and on the other fallback backend of the build
  when that one cannot start either (#1301). `--editor-backend=vulkan` and every render failure
  report the real error.
- The only authorized render retry: a Vulkan render that fails out of device memory releases the
  GPU caches of its renderer and runs one more time with the same request (#1301). Its second
  failure reports the real error.
- A backend error record opens the backend error dialog (#1299, #1300). Its "Use <backend> and
  Restart" is the user's choice, not a fallback: it writes the Vulkan start override, and the
  starts without `--editor-backend` use the Settings fallback until the GPU driver or the
  application version changes, or until "Try Vulkan Again" in Settings > Acceleration.
- The Vulkan start check (#1302) is part of the start fallback: before the first Vulkan start of a
  GPU driver and application version, `alcedo-gpu-check --vulkan` runs in a child process. A
  crash, the 30 s time limit, or a failed test writes the Vulkan start override with the category
  `start_check_failed` and starts on the fallback backend; no second fallback path exists.
- The Vulkan session marker (#1303) is part of the start fallback: a GUI start on Vulkan writes
  it before the Vulkan context, and the first editor frame or a clean exit without a photo removes
  it. A start that finds it writes the Vulkan start override with the category
  `previous_session_crashed` and starts on the fallback backend. The headless host and
  `alcedo-cli` sessions write no marker.
- ALDRT has a Vulkan implementation only (plan `aldrt_display_transform_plan.md`, #1343). On
  Metal, OpenCL, and CUDA a plan with ALDRT (method ALDRT, and the Negative Scan form of Film
  Print, which shows through ALDRT) fails before any GPU start with the error
  `ALDRT is not implemented on <backend>.`; it does not render ACES 2.0 or another substitute.
- `AcceleratorBackendPreference::TestDefault` (formerly `Auto`) is not application logic: it is
  the value of an executor or a service that a test creates without a backend (OpenCL, then CUDA
  on Windows). The application always passes the backend of the start. It is to be removed (#488);
  do not build new code or tests on it. A test that renders a default document (ALDRT) uses
  `test::kDefaultDocumentRenderBackend` (Vulkan) from `tests/support/default_document_render_backend.hpp`;
  a test of a backend without ALDRT renders a document from
  `test::CreateDefaultPipelineDocumentWithMethod` (`tests/support/default_document_with_method.hpp`).

### Make implementation decisions; do not leave "open decisions"

Do not end an implementation with a list of "open decisions", "follow-up decisions", or similar
items for the user. Two kinds of decisions come up during implementation, and the implementer makes
both:

- **A better approach found during the work.** If a better approach than the plan appears after
  part of the work is done, change to it, complete it, and record the change and its reason in the
  plan section of the phase.
- **Detail that the plan does not specify.** If the plan is not detailed enough for the code, choose
  the detail that agrees with the approved decisions, the source, and these rules. Record it in the
  plan section of the phase.

Ask the user only when a decision changes an approved product decision, a persisted format, or the
user-visible behavior that the plan states. Ask before or during the work, not in the final report.
Before implementation starts, a plan can list the user decisions that it needs. Each of these must
be closed before the phase is complete.

### Report problems as GitHub issues

When you find a problem during the work, open a GitHub issue for it. Do not report it only at the
end of a long final report. This includes a defect in existing code, a test failure that the change
did not cause, a missing owner API, a plan error, and a blocker that stops the work.

- Follow the issue rules of [CONTRIBUTING.md](CONTRIBUTING.md): the title type, the labels, and the
  project status. Search the open issues first and comment on an existing issue instead of opening
  a duplicate.
- Write one issue for each problem. Give the facts that the user needs to act: the behavior, the
  evidence (command, test name, log path), and the cause when it is known. Link the plan section.
- Keep the final report of the task short. List the issue numbers that you opened instead of
  repeating their content.

## Code Style and Data Updates

These rules apply to all project-authored code, including tests and tooling. They are project-wide
requirements and do not depend on a task-specific skill being activated.

### Language, formatting, and member names

- Use C++20 and the repository's clang-format configuration (Google style, 100-column limit).
- Follow the repository's clang-tidy rules. Private members use a trailing `_`; public and
  protected members do not.
- Name types, functions, variables, and tests after the data they represent or the operation they
  perform. Apply the terminology rules below to identifiers as well as prose.
- Use `std::thread` with an explicit join, and `std::atomic<bool>` for a stop request. Apple
  libc++ does not declare `std::jthread` or `std::stop_token` under `-std=c++20`;
  `scripts/check_std_jthread.py` fails CI on a use.

### Include the defining header; do not forward-declare by default

Do **not** add a `class` / `struct` / `enum` forward declaration to skip an include. Include the
header that defines the type.

A forward declaration is allowed only when every condition below is true:

- The type is used solely as a pointer or reference in that header (no members, `sizeof`,
  `std::optional`/`std::vector`/`std::unique_ptr` destruction, or inline method bodies that need
  a complete type).
- Including the defining header would create a real include cycle, or the header is a PIMPL / ABI
  boundary that must keep the type incomplete.
- The corresponding `.cpp` includes the defining header.

Compile-time savings, shorter includes, or "it only appears in a signature" is not enough. Qt and
other framework headers may already forward-declare their own types; do not copy that pattern into
Alcedo-owned headers.

### Include only the required OpenCV modules

Do **not** include the OpenCV umbrella header `<opencv2/opencv.hpp>` in project-authored code.
Include the header that defines each used API, such as `<opencv2/core/mat.hpp>`,
`<opencv2/imgproc.hpp>`, or `<opencv2/imgcodecs.hpp>`.

The umbrella header loads unrelated modules, including stitching headers whose `NO` enumerators
conflict with the Apple Objective-C `NO` macro in macOS Metal and Objective-C++ builds. When you
remove an umbrella include, add any required C++ standard-library headers and OpenCV module headers
at their direct use sites. Do not depend on transitive includes.

### Update existing data through its owner

**Do not create snapshots, mirror structs, or temporary copies of existing data structures just
to read, pass, or update their state.** Renaming a copy to `State`, `Context`, or `Payload` does not
make it acceptable. The rule concerns duplicated state, not the spelling of `snapshot`.

Use this order when implementing a read or update:

1. Identify the existing data structure and the service or component that owns it.
2. Read through the owner's API or a const reference/view with a valid lifetime and appropriate
   synchronization. Do not expose mutable internals or retain references beyond their safe lifetime.
3. Apply changes through a focused operation on that owner. Pass the fields or change description
   needed for the operation instead of copying the entire object, editing the copy, and writing it back.
4. Validate inputs before mutation and preserve the owner's invariants. Publish notifications only
   after the complete update is visible.

An **atomic operation** here means one logically indivisible update: observers cannot see partial
state, and concurrent changes cannot be silently overwritten. Use the existing transaction, lock,
or owning-thread mechanism as appropriate. This does not require `std::atomic` for every field and
does not authorize unsynchronized in-place writes. Keep failure behavior explicit; a failed update
must not leave partially applied state.

### Require an executable interleaving before adding consistency mechanisms

Do not add a version, generation, epoch, token, cancellation protocol, stale-result guard, or
similar consistency mechanism for a race that is only theoretically possible. Before adding one,
identify all of the following in the current production call chain:

1. The exact two operations that can execute concurrently, including their owners, threads, or
   executors.
2. The exact two events that can be observed out of order, including the queue or callback boundary
   that permits the reordering.
3. An executable interleaving that reaches an incorrect state, together with a reproduction or test
   that drives that real path.

If no such interleaving exists, do not add the mechanism. Sequential state changes, possible future
parallelism, defensive programming, and tests that inject values production cannot produce are not
evidence of a race. This rule does not prohibit external-protocol identifiers, persisted format
versions, user-requested cancellation, or mechanisms backed by a documented executable
interleaving.

### Necessary copies and snapshots

A snapshot is allowed only when a concrete requirement needs independent state, such as a
consistent point-in-time package export. Before introducing one:

- Explain why an owner operation, scoped read, or minimal change description cannot satisfy the
  requirement. Convenience, avoiding an API change, or a generic claim of thread safety is insufficient.
- Document the purpose, captured fields, owner, lifetime, and consistency mechanism at the defining
  type or creation site. Copy only the data the requirement needs.
- Define whether the captured state is immutable or independently editable, and how it is released.
  Do not write an old copy back over live state without explicit conflict handling.
- Reuse an existing representation that meets the requirement rather than adding another parallel
  representation. An existing snapshot API is not permission to introduce more snapshots.

Ordinary scalar/value parameters and results are not prohibited. Review copies that duplicate an
existing object's state, especially whole objects, containers, and image buffers. Required algorithm
output buffers are not snapshots merely because they use separate storage.

## Naming and Terminology

### Scope and exceptions

The table below defines the scope of each restriction. Matching is case-insensitive and includes
compound identifiers and derived forms where applicable. Use names that state the actual operation,
artifact, comparison, or guarantee; replacing one vague label with another does not satisfy the rule.

Current LLMs often use `gate`, `contract`, `golden`, `smoke`, and `envelope` as jargon in code and in text about code. These five terms are prohibited everywhere in the repository in their jargon sense. Only their ordinary, literal sense is allowed, and only when the text really means that sense. The table states the prohibited sense and the allowed literal sense of each term. Existing matches are renamed when their file is touched.

Exact external API/framework/model identifiers are allowed where interoperability requires their
spelling. Keep that spelling at the integration site; do not propagate it into Alcedo-owned names or
surrounding prose. These rules may quote prohibited terms to define or explain the prohibition.

### Prohibited terms and concrete replacements

| Term | Scope | Required wording or behavior |
| --- | --- | --- |
| `hydration`, `hydrate`, and derived forms | Project-authored identifiers, tests, comments, documentation, plans, and user-facing text | Name the operation: read, load, populate, restore, or apply. |
| `gesture` and derived forms | Project-authored identifiers, tests, comments, documentation, plans, and user-facing text | Name the actual input: drag, pinch, input sequence, pointer release, or settled edit. |
| `golden` | Everything in the repository: identifiers, test and target names, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "the trusted expected output" (golden file, golden test, golden image). State what is stored or verified: expected pixel values, serialized output, a reference image comparison with a stated tolerance, or a specific rendering result. The literal sense (the color gold, the Golden Gate Bridge) is allowed. |
| `smoke` | Everything in the repository: identifiers, test and target names, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a quick check that something runs" (smoke test, smoke run). State the behavior and expected result. A name that only means "something ran" is insufficient. The literal sense (smoke from a fire) is allowed. |
| `contract`, `contracts` | Everything in the repository: identifiers, tests, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "an agreement between software parts". Name the exact item: function signature, interface, API specification, schema, protocol, invariant, precondition, postcondition, acceptance criterion, compatibility requirement, or performance target. The literal senses (a legal contract, the verb "to contract", contraction) are allowed. |
| `seed` used as a verb for a non-random operation | Project-authored code identifiers, tests, and comments | Use populate, insert, initialize, restore, copy, or apply. Conventional inputs to random-number generators, cryptographic primitives, and deterministic fuzz runs remain allowed. |
| `gate`, `gates`, `gated`, `gating`, and compound identifiers such as `InFlightGate` | Everything in the repository: identifiers, tests, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a checkpoint that admits or blocks something". Name the exact item: acceptance criteria, completion criteria, blocking item, requirement, precondition, standard, checklist, check, limit, lock, admission rule, or concurrency limit. The literal sense (a physical gate, an open gate, the Golden Gate Bridge) is allowed. Existing matches are renamed when their file is touched. |
| `envelope`, `envelop`, and derived forms | Everything in the repository: identifiers, tests, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a wrapper" or "a bounding range" (message envelope, performance envelope). Name the object or operation: `PipelineEditBatch::Make`/`Validate`/`CanonicalJSON`/`FromJSON`, `EncodePipelineRootState`/`DecodePipelineRootState`, `EncodePipelineDocumentCheckpoint`/`DecodePipelineDocumentCheckpoint`, queued `EditorSessionCommand`, worker `EditorSessionCompletion`, peak or sustained FP32/Tensor Core throughput, or the provider JSON fields actually parsed. The literal sense (a paper envelope for mail) is allowed. |

### Test and reference-data names

Every test must state the behavior, regression, invariant, or property it verifies. Unit,
integration, regression, property, and benchmark are useful categories, but each still needs an
explicit assertion goal.

Examples of concrete names:

- `NeuralEngineDemosaicsRealBayerRawPatchToValidRgb`
- `LoadFailureReportsErrorAndKeepsCacheCold`
- `RenderedPixelsMatchReferenceWithinTolerance`
- `SerializedEditHistoryMatchesExpectedJson`

For stored expected results, name the actual contents and purpose, such as
`expected_edit_history.json` or `exposure_plus_one_expected_pixels.exr`. A file comparison alone
does not explain the behavior being checked: the test must identify the output, comparison rule,
and tolerance where relevant. Do not mechanically replace `golden` with `baseline` or `reference`
without making those details clear.

### Checks before completing relevant edits

- Search first-party source, tests, docs, and plans for prohibited project-wide terminology. Review
  matches against the scope and external-identifier exception above.
- Replace prohibited names in touched code and update their callers, test registrations, and links
  together. When touching a non-conventional `seed` verb, rename it in the same change.
- For roadmap edits, search the entire `docs/roadmap/` tree, including filenames. Rename violating
  linked files and update their references.
- Review added copies and snapshot types against the data-update rules above; verify that each
  exception has a concrete need and a defined consistency mechanism.
- Review new `class` / `struct` / `enum` forward declarations in touched first-party headers.
  Replace them with the defining include unless the cycle / PIMPL exception above applies.

## Workspace and Branches

### Branch names

Branch names must describe the feature, fix, refactor, or other engineering purpose of the work.
Do not include `codex` in a branch name. Use a functional name such as
`fix/neighbor-operator-ping-pong` or `feature/opencl-program-cache`.

### Commit and pull request requests

When the user explicitly asks you to commit or to create a pull request, do only that. Do not run
a build or any test suite as part of the request. Report the verification that already exists,
and state what was not built or tested.

### Issue links and stacked pull requests

- A pull request that resolves an issue has one line `Closes #<number>` (or `Fixes #<number>`)
  for each issue. GitHub reads only the closing keywords. `Issue: #<number>`,
  `Tracking issue: #<number>`, `Part of #<number>`, and `Stacked on #<number>` close nothing.
- A tracking issue shows its progress through its sub-issues. Do not keep a list of phases with
  check boxes in its body. A phase pull request does not name the tracking issue with a closing
  keyword; close the tracking issue after its last sub-issue.
- Open a pull request from `main` when it does not need the code of another open pull request.
  Stack only pull requests that depend on each other.
- Make a dependent chain a GitHub stack: `gh stack init`, `gh stack add`, and `gh stack submit`,
  or `gh stack link <bottom> ... <top>` for pull requests that are already open. Merge the stack
  with `gh stack merge <top pull request> --merge --yes`. The pull requests land on `main` in one
  operation.
- Do not merge an upper pull request of a chain with `gh pr merge`: it merges into the branch
  below, not into `main`. Merge a chain that is not a GitHub stack from the bottom up, and set
  the base of each pull request to `main` before its merge (`gh pr edit <number> --base main`).
- The workflow `close-merged-issues.yml` runs on each push to `main`. It closes the open issues
  that the merged pull requests of the pushed commits name with a closing keyword, also when the
  pull request merged into another branch. It does not read `Issue: #<number>`.

### Temporary files and local state

Do **not** create temporary directories or ad-hoc dump files at the repository root
(for example `/tmp`, `tmp/`, root-level `*.log`, harness dumps, one-off scripts, or
phase review JSON/CSV dumps).

**Always use `build/tmp/`** (create it if needed). This covers:

- configure/build/test logs
- CMake/`ctest` manifest captures and review evidence
- temporary scripts and intermediate tooling output
- any other short-lived working files that must not be committed

`build/` is gitignored. Prefer paths such as `build/tmp/<task_name>/...` so tasks
do not overwrite each other. Do not commit contents of `build/tmp/`.

Agent tool local state (`.uv-cache/`, `.uv-python/`, `.scratch/`, `skills-lock.json`)
is also gitignored. Shared repository skills are canonical under `.agents/skills/` and remain
trackable. Do not copy them into `.claude/skills/` or `.codex/skills/`; those tool directories are
reserved for local state and ignored through their nested `.gitignore` files.

## Build Commands

### Windows (MSVC + CUDA)

**Build time allowance:** Start Windows configure/build/link timeout budgets at **10–20 minutes**
per invocation (at least 10 minutes; prefer 20 minutes for CUDA builds, broad target sets, or
relinking the application). Increase the budget for a clean build or when compiler/linker progress
continues; 20 minutes is a starting allowance, not a hard upper limit. Do not terminate or restart
a healthy build merely because a short tool wait returned no output. Keep the same process/session
and poll it in short intervals so progress updates remain possible. Tool polling/yield intervals
are separate from the build's total timeout. Treat a build as failed only on an actual error,
process exit, or evidence of a stalled process, and put its logs under `build/tmp/`.

```bash
# Configure (debug)
cmd /c scripts\msvc_env.cmd --preset win_debug -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"

# Build (debug)
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4

# Configure + build (release)
cmd /c scripts\msvc_env.cmd --preset win_release -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4

# Install + package (using convenience script; auto-detects WiX/NSIS)
powershell -ExecutionPolicy Bypass -File scripts/package_windows.ps1 -BuildDir build/release -Preset win_release

# Or manually:
cmd /c scripts\msvc_env.cmd --install build/release --prefix build/install
cpack --config build/release/CPackConfig.cmake
```

### macOS

```bash
cmake --preset macos_debug
cmake --build --preset macos_debug --target alcedo_main

cmake --preset macos_release
cmake --build --preset macos_release
cmake --install build/macos-release
cd build/macos-release && cpack -G DragNDrop
```

### Formatting & Static Analysis

```bash
cmake --build build/debug --target format   # clang-format (Google style, 100-col)
cmake --build build/debug --target tidy     # clang-tidy with auto-fixes
```

### Tests

```bash
# Run all tests
ctest --test-dir build/debug --output-on-failure

# Run a single test binary (example)
./build/debug/tests/test_exposure_op
```

Test names and reference-data files must follow **Naming and Terminology** above.

**Only the user can start a full test suite run.** An agent must never run the full `ctest`
suite on its own decision, even when a plan, a skill, or an exit criterion asks for it. A full run
takes several hours and includes GPU, QML, thumbnail, and export suites that fail or time out for
reasons unrelated to most changes. Run the test binaries that exercise the code you changed, plus
the suites of their direct callers, with `ctest -R '<pattern>'` or by running the binary directly.
When a plan asks for a full-suite record, run the targeted suites and report the full-suite item as
not run. When the user explicitly asks for a full run, compare failures against a clean `HEAD`
before reporting any of them as regressions.

**Qt UI/QML tests:** do not burn effort chasing failures in `WorkspaceShellTest` and similar
offscreen QML/synthetic-input harnesses. These suites are unreliable — offscreen key, focus, and
pointer delivery often does not reach QML handlers, which can trap an agent in test-only puzzles
rather than product bugs. `WorkspaceShellTest` in particular may be disabled entirely for now;
its contents are suspect. Verify behavior through the C++ owner/service tests instead, and report
the skipped UI coverage honestly instead of weakening tests to make them pass.

WebGPU RAW tests must heap-allocate `LibRaw` raw processors (for example with
`std::make_unique<LibRaw>()`). Do not stack-allocate `LibRaw` in WebGPU-related tests; Dawn +
LibRaw test paths have hit stack overflows in this repository.

## Development Environment

These rules come from the Windows development machine. They apply to every agent session.

### Line endings

- Use LF line endings only. Do not write CRLF into any file.
- Some existing files still use CRLF. When you must change one, convert the whole file to LF in a
  separate commit before the content change, so that the content diff stays readable.
- Git Bash `sed -i` and some edit tools change line endings without a message. After a bulk edit,
  run `git diff --stat` and look for files where the whole file changed.
- To detect line endings, read the bytes (for example Python `open(path, 'rb')` or `od -c`). In the
  Git Bash tool, `grep` and `sed` hide the carriage-return character and give wrong results.

### Shells

- Run every MSVC configure, build, and install command (`cmd /c scripts\msvc_env.cmd ...`) through
  the PowerShell tool. Through the Bash tool, the same command runs the root `Makefile` (the
  `format` target) instead of CMake, and the output shows no error.
- The Bash tool and the PowerShell tool share one working directory. A `cd` in one changes the
  other. Start PowerShell build commands with `Set-Location` to the repository root.
- The sandbox can refuse `Remove-Item` inside `build/tmp/`. Write to a new folder under
  `build/tmp/` instead of deleting the old one.
- Exclude `third_party/` from recursive searches. `third_party/grpc` is very large, and a search of
  the whole repository times out.

### Build presets and build directories

- Use only these presets: `win_debug` and `win_release` on Windows, `macos_debug` and
  `macos_release` on macOS. Each has one fixed build directory (`build/debug`, `build/release`,
  `build/macos-debug`, `build/macos-release`). Build there, and rebuild incrementally.
- Do not use `win_release_test`, `macos_debug_tests`, `macos_arm_metal_ci`, or a new preset or
  build directory without a good reason (for example, the user asks for it). A new build directory
  builds the whole tree again. On Windows this includes gRPC, about 3000 extra steps.
- Sanitizer runs use `win_debug_asan` (`build/debug-asan`, MSVC AddressSanitizer) and
  `macos_debug_tsan` (`build/macos-debug-tsan`, ThreadSanitizer). They instrument the first-party
  code only (`ALCEDO_SANITIZER`). Build only the test targets that the run needs there, for
  example `LibraryConcurrentAccessTest`.
- `macos_debug` sets `ALCEDO_BUILD_TESTS=OFF`. To build tests on macOS, configure `macos_debug`
  with `-DALCEDO_BUILD_TESTS=ON` (and `-DALCEDO_BUILD_CI_TESTS=ON` for the CI source checks) in
  `build/macos-debug`.
- `build/tmp/` holds logs, evidence, and experiment output only. Do not put a build tree in it.
- For a baseline at another commit, check out that commit in the same working tree and rebuild
  only the needed targets in the same build directory, then check out the branch again. Do not
  create a second build directory or a worktree build.
- Remove the logs and files that a task put in `build/tmp/` when the task is complete.

### Builds, file locks, and formatting

- Run one build at a time in a build directory. Do not run `ctest` while a build links test
  executables or copies DLLs. Parallel runs fail with errors such as `Permission denied` on a DLL
  copy.
- Windows locks every file that a running compiler, linker, or test has open. A tool that writes
  many files (`git clang-format`, `git checkout`, bulk scripts) can stop partway on a locked file and
  leave some files written and some not. Run such tools only when no build or test runs, and check
  `git status` after them.
- Most existing files do not follow the clang-format style completely. Do not run `clang-format` on
  a whole existing file; it adds unrelated changes. Format new files completely. For existing files,
  format only the changed lines (`git clang-format`), and then review the diff for unrelated
  realignment.
- Some test targets exist only when a CMake option is on (for example `CudaImageGeometryOpsTest`
  needs `ALCEDO_ENABLE_CUDA_IMAGE_GEOMETRY_OPS_TEST`). Check the test `CMakeLists.txt` before you
  name a target on the build command line.

### Windows test runtime

- Before `ctest` or a direct test run, add the vcpkg debug `bin` directory
  (`build/debug/vcpkg_installed/x64-windows/debug/bin`) to `PATH`. Qt is linked statically. Without
  the path, `gtest_discover_tests` reports `_NOT_BUILT`.
- Each Windows test executable runs from its own `<Target>_runtime/` folder that holds copies of the
  first-party DLLs. The copies refresh only when that executable links again. A change that alters
  only the contents of a DLL (for example a compile definition) does not relink the test, so the
  test can load an old DLL. When a test failure names an old path or shows old behavior, compare the
  DLL in the `_runtime/` folder with the one in `build/debug/alcedo_studio/src/<domain>/` before you
  debug the code. Copy the current DLL into the folder, or relink the test.
- Run GPU tests with `ctest -j 1`.

## Architecture

The codebase follows a strict layered architecture. Higher layers depend only on the layer directly below them.

### Layer 1 — Core Data Structures (`image/`, `include/image/`)
- **Image / ImageBuffer**: Core image representation with embedded metadata
- **ImagePool**: 3-tier LRU cache (metadata → thumbnail → full-res) coordinating memory across the app

### Layer 2 — Image Processing Pipeline (`edit/`)
- **EditPipeline**: Orchestrates ~30 edit operators with CPU / CUDA / Metal execution paths
- **Operators** (`edit/operators/`): One file per operation (exposure, contrast, curves, color temp, LUT, lens calibration, crop/rotate, ACES output, etc.)
- **GPU kernels**: CUDA sources in `edit/operators/GPU_kernels/cuda/`; Metal shaders in `edit/operators/GPU_kernels/metal_shader/` compiled to `.metallib` at build time
- **EditHistory / Version**: Git-like version tree with unlimited undo/redo and branching

### Layer 3 — Application Services (`app/`, `include/app/`)
These façade services are the **only** API surface the UI layer may call. They insulate the UI from all infrastructure changes:
- `ProjectService`, `ImportService`, `ThumbnailService`, `ExportService`
- `EditHistoryMgmtService`, `PipelineMgmtService`
- `SleeveFilterService`, `FSService`, `SleeveManager`

### Layer 4 — Asset Management / "Sleeve" (`sleeve/`, `storage/`)
- **SleeveFS**: DuckDB-backed virtual filesystem with inode-like abstraction
- **SleeveFile / SleeveFolder**: Hierarchy nodes with metadata bindings
- **Storage**: DuckDB ORM layer with mappers and controllers (`storage/`)

### Layer 5 — UI (`ui/`)

- **alcedo_main**: Application entry point and unified QML / Qt Quick shell
- **alcedo_main/qml/**: Album browser, editor workspace, adjustment panels, version/history views, scopes, and dialogs
- **alcedo_main/album_backend/**: C++ models and controllers exposed to QML for library and editor operations
- **editor_rhi/**: `EditorViewportItem` and rendering integration for the Qt Quick editor viewport

## Key Technical Notes

- **Qt path is hardcoded** in `CMakeLists.txt` (~line 142) to `D:/misc/Qt/6.9.3/msvc2022_64`. Override with `-DCMAKE_PREFIX_PATH`.
- **Submodules** (`third_party/lensfun`, `third_party/libultrahdr`, `third_party/QuickQanava`) must be initialized before configuring: `git submodule update --init --recursive` for lensfun/libultrahdr, and `git submodule update --init alcedo_studio/src/third_party/QuickQanava` (no nested checkout).
- **Windows packages** are resolved via vcpkg; macOS via Homebrew.
- **CUDA** requires Toolkit 12.8 and compute capability ≥ 6.0. CUDA files have their own compile database entry.
- **SIMD**: The C++ build uses AVX/AVX2 SIMD flags.
- **32-bit float pipeline**: All internal image processing operates in 32-bit float; output rendering uses ACES 2.0 with optional CUBE LUT.
- **DuckDB ownership rule**: DuckDB connections must be requested from `DBController` at the operation boundary. Storage controllers must not own long-lived `duckdb_connection` / `ConnectionGuard` instances, including `SemanticStorageController`; this keeps connection lifetime, transaction scope, and cross-controller serialization explicit.

## Skills

Skills are reusable, composable capabilities that enhance agent abilities. Each skill is a self-contained directory with a `SKILL.md` file.
The canonical, complete catalog is `.agents/skills/`; the summaries below are highlights and are not
an exhaustive list. Agents should read the matching canonical `SKILL.md` before using a skill.

### alcedo-create-pr
Use when opening an Alcedo Studio GitHub pull request, or when the user runs
`/alcedo-create-pr`. Canonical path: `.agents/skills/alcedo-create-pr/SKILL.md`.
Write the title and body in English with ASD-STE100 wording. Use Why, Changes,
and Verification. Do not put a phase id in the title.

### alcedo-create-plan
Use when creating or revising an Alcedo Studio roadmap, implementation plan,
design specification, or phase plan. Canonical path:
`.agents/skills/alcedo-create-plan/SKILL.md`.

Write the plan in English with ASD-STE100 wording. Do not include an STE wording
change record. Read the current `AGENTS.md`, source, tests, design rules, parent
plan, and relevant prior plans before writing. Include the complete product
specification, exact module scope, owner boundaries, call chains, tests, and
completion evidence. Split any phase whose expected diff can exceed 2000 lines.

### alcedo-msvc-cmake
Use when working on alcedo with CMake on Windows/MSVC, especially when the user mentions MSVC, Windows, presets, Ninja, CUDA, or `scripts/msvc_env.cmd`, or when an agent would otherwise run bare cmake commands in this repository.

**Workflow:**
- Run commands from the repository root.
- Prefer the presets in `CMakePresets.json`: `win_debug` and `win_release`.
- Do not invoke bare `cmake` directly for configure/build/install when `scripts/msvc_env.cmd` is available.
- Use `cmd /c scripts\msvc_env.cmd ...` so Visual Studio, MSVC, and CUDA environment variables are initialized first.

**Command Templates:**
- Configure debug: `cmd /c scripts\msvc_env.cmd --preset win_debug`
- Configure release: `cmd /c scripts\msvc_env.cmd --preset win_release`
- Build debug: `cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4`
- Build release: `cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4`
- Install release: `cmd /c scripts\msvc_env.cmd --install build/release --prefix build/install`
- Run tests after a debug build: `ctest --test-dir build/debug --output-on-failure`

**Rules:**
- Append user-provided `-D...` cache entries to the configure command after the preset.
- If the user asks for a `cmake --build build/...` style command, translate it to the wrapper form instead of changing the build intent.

### alcedo-qml-ui
Use when adding or editing Alcedo QML under `alcedo_main` (workspace, editor adjustment panels, LUT/Tone/Look, AppTheme / DESIGN.md VI, toolbar SVGs, snapshot restore). Canonical path: `.agents/skills/alcedo-qml-ui/SKILL.md`.

**Rules (summary — full skill is authoritative):**
- Production style is **Basic**, never Material for dense editor chrome.
- All colors/spaces/radii/type/icon sizes come from `appTheme` + `DESIGN.md`; new values go into AppTheme and DESIGN in the same change.
- Prefer `IconActionButton` over Material/Controls Button for structural SVGs.
- Each adjustment panel owns `loadFromSnapshot`; bind selection via a panel-level `selectedPath` (or equivalent) property so workspace re-entry restores highlight.
- Do not rebuild lists or force `ListView.Contain` on click selection (contentY jumps).
- Register new QML in `ALCEDO_MAIN_QML_FILES`; panel keys must be accepted by `NormalizeAdjustmentPanel`.
- If the wrapper fails before reaching CMake, inspect `scripts/msvc_env.cmd` before changing presets or toolchain arguments.

### raw-processor-module
Use when modifying the RAW Processor module in alcedo, shared Metal GPU utilities, or Metal RAW shaders and their CMake wiring.

**Workflow:**
- Keep RAW pipeline entrypoint changes in `alcedo_studio/src/decoders/processor/raw_processor.cpp`.
- Keep RAW GPU operator code under `alcedo_studio/src/decoders/processor/operators/gpu/`.
- For Metal implementations in the RAW Processor module, place shader sources in `alcedo_studio/src/decoders/processor/operators/gpu/metal_shader/`.
- When adding or renaming a RAW Processor Metal shader, update `alcedo_studio/src/CMakeLists.txt` so the `.metal` file is compiled to `.air`, linked to `.metallib`, added to `RawProcessorOpMetalShaders`, and exposed to the matching C++ source via `target_compile_definitions(...)`.
- Keep shared Metal image geometry helpers such as crop, resize, and warp outside `edit/operators/`; place them under `alcedo_studio/src/metal/metal_utils/` with a dedicated utility name such as `geometry_utils`, and keep operators focused on orchestration.

**Rules:**
- Match RAW Metal operator behavior to the corresponding CPU or CUDA implementation before changing pipeline flow.
- Prefer adding dedicated RAW operator entrypoints instead of putting Metal shader dispatch directly into `raw_processor.cpp`.
- If a RAW Metal operator changes output format or dimensions, update the RAW Processor integration and any RAW-stage tests in the same change.
- Do not create Metal compute pipelines on every operator invocation. Shared Metal utilities must retrieve immutable pipeline states through `ComputePipelineCache` (or an equivalent centralized cache) so they are safely reused across concurrent command buffers.

### gpt-taste
Elite UX/UI & Advanced GSAP Motion Engineer. Enforces Python-driven true randomization for layout variance, strict AIDA page structure, wide editorial typography (bans 6-line wraps), gapless bento grids, strict GSAP ScrollTriggers (pinning, stacking, scrubbing), inline micro-images, and massive section spacing.

Key directives:
- Simulate Python RNG before writing UI code to select Hero Architecture, Typography Stack, Component Architectures, and GSAP Paradigms.
- Follow AIDA structure: Attention (Hero), Interest (Bento), Desire (GSAP Scroll/Media), Action (Footer/Pricing).
- Hero H1 must never exceed 2-3 lines; use ultra-wide containers (`max-w-5xl`, `max-w-6xl`).
- Use `grid-flow-dense` on every Bento Grid; mathematically verify zero empty spaces.
- All motion must use real GSAP (`@gsap/react`, `ScrollTrigger`).
- Ban meta-labels like "SECTION 01", "QUESTION 05", etc.
- No emojis in code, comments, or output.

### high-end-visual-design
Teaches the AI to design like a high-end agency. Defines the exact fonts, spacing, shadows, card structures, and animations that make a website feel expensive. Blocks all common defaults that make AI designs look cheap or generic.

Key directives:
- Banned fonts: Inter, Roboto, Arial, Open Sans, Helvetica. Use premium fonts like `Geist`, `Clash Display`, `PP Editorial New`, or `Plus Jakarta Sans`.
- Banned icons: Standard thick-stroked Lucide, FontAwesome, or Material Icons. Use ultra-light, precise lines (e.g., Phosphor Light, Remix Line).
- Banned borders & shadows: Generic 1px solid gray borders, harsh dark drop shadows.
- Banned layouts: Edge-to-edge sticky navbars, symmetrical boring 3-column Bootstrap-style grids.
- Banned motion: Standard `linear` or `ease-in-out` transitions.
- Use "Double-Bezel" nested architecture for cards (outer shell + inner core).
- Use custom cubic-bezier curves for all transitions.
- Scroll entry animations via `IntersectionObserver` or Framer Motion's `whileInView`.
- GPU-safe animation: only `transform` and `opacity`.

### minimalist-ui
Clean editorial-style interfaces. Warm monochrome palette, typographic contrast, flat bento grids, muted pastels. No gradients, no heavy shadows.

Key directives:
- Banned fonts: Inter, Roboto, Open Sans. Use `SF Pro Display`, `Geist Sans`, `Helvetica Neue`, `Switzer`, or editorial serifs like `Lyon Text`, `Newsreader`, `Playfair Display`, `Instrument Serif`.
- Banned icons: Lucide, Feather, standard Heroicons. Use Phosphor Icons (Bold or Fill) or Radix UI Icons.
- Canvas: Pure White `#FFFFFF` or Warm Bone `#F7F6F3` / `#FBFBFA`.
- Structural borders: Ultra-light gray `#EAEAEA` or `rgba(0,0,0,0.06)`.
- Accents: Highly desaturated pastels only (Pale Red `#FDEBEC`, Pale Blue `#E1F3FE`, Pale Green `#EDF3EC`, Pale Yellow `#FBF3DB`).
- No gradients, neon colors, or 3D glassmorphism.
- No `rounded-full` for large containers, cards, or primary buttons.
- No emojis anywhere.
- Motion: quiet sophistication — fade-up on scroll (`translateY(12px)` + `opacity: 0`, 600ms, `cubic-bezier(0.16, 1, 0.3, 1)`).

### redesign-existing-projects
Upgrades existing websites and apps to premium quality. Audits current design, identifies generic AI patterns, and applies high-end design standards without breaking functionality. Works with any CSS framework or vanilla CSS.

Key workflow:
1. **Scan** — Read the codebase. Identify framework, styling method, and current design patterns.
2. **Diagnose** — List every generic pattern, weak point, and missing state.
3. **Fix** — Apply targeted upgrades working with the existing stack. Do not rewrite from scratch.

Audit areas: Typography, Color and Surfaces, Layout, Interactivity and States, Content, Component Patterns, Iconography, Code Quality.

Fix priority order:
1. Font swap
2. Color palette cleanup
3. Hover and active states
4. Layout and spacing
5. Replace generic components
6. Add loading, empty, and error states
7. Polish typography scale and spacing

Rules:
- Work with the existing tech stack. Do not migrate frameworks or styling libraries.
- Do not break existing functionality. Test after every change.
- Before importing any new library, check the project's dependency file first.
- If the project uses Tailwind, check the version (v3 vs v4) before modifying config.
- If the project has no framework, use vanilla CSS.
- Keep changes reviewable and focused. Small, targeted improvements over big rewrites.
