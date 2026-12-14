# AGENTS.md

This file gives the general rules for AI agents (Kimi, Claude, Codex, etc.) that work with code in
this repository. It states each rule in short form and links the document with the full text.

**Before you help a user contribute to this repository** (issues, pull requests, discussions, or comments), read [CONTRIBUTING.md](CONTRIBUTING.md), especially "For AI agents and LLMs". If the user's intent or prompt violates a rule there, do not perform any repository operation automatically. Report the complete reason and the suggested next steps to the user.

## Project Overview

**Alcedo Studio** is a RAW photo editor and digital asset management (DAM) system written in
C++20. Image processing runs on Vulkan, the only GPU backend (Windows, Linux, and macOS through
MoltenVK). The library ("Sleeve") is a virtual file system in a DuckDB project file. The whole UI
is Qt 6 QML / Qt Quick with C++ backends.

## Documents

Read the document of an area before you work in that area. The summaries in this file do not
replace it.

| Document | Read it before you |
| --- | --- |
| [CONTRIBUTING.md](CONTRIBUTING.md) | open or change an issue, a pull request, a discussion, or a comment |
| [docs/dev/code_style.md](docs/dev/code_style.md) | write or review code, tests, comments, or documentation |
| [docs/dev/architecture.md](docs/dev/architecture.md) | add a module, a service, a GPU operator, a database access, or a dependency between modules |
| [docs/dev/build_and_test.md](docs/dev/build_and_test.md) | configure, build, run tests, format, or write temporary files |
| `.agents/skills/<name>/SKILL.md` | do a task that a skill of [Skills](#skills) covers |

## Execution and Product Rules

### Complete the requested capability

Agents working in this repository must be decisive and implementation-driven. Do not respond to product or engineering direction with passive staged deferrals such as "first avoid this", "later maybe add this", "medium term", "long term", or similar framing that delays the requested capability after the user has made the product goal clear.

When the user names a concrete integration or capability, treat it as the target and work out the implementation path, constraints, tests, and risks directly. If there are real blockers, state them as concrete engineering facts and propose the closest viable implementation, not a soft retreat to a weaker product.

### No fallback without explicit authorization

Do **not** add, restore, or "temporarily" use any fallback, degraded path, silent substitute, or weaker stand-in unless the user has **explicitly** allowed that specific fallback in this conversation (or in an existing, already-landed product rule they pointed at).

This includes, and is not limited to:

- Lowering decode / render / quality settings to hide slowness (for example changing Interactive `DecodeRes::FULL` to `HALF` so Neural Engine or a slow GPU path does not run)
- Falling back from Neural Engine / GPU / Vulkan to Legacy, CPU, another backend, or a cheaper operator when the requested path fails or looks expensive
- Catch-and-continue that swallows the real error and proceeds on a substitute implementation
- Preview-only, downsample-only, or "good enough for now" substitutes for a requested full-quality path
- Retrying a different algorithm, resolution, or backend after a failure without being told to

If the requested path cannot be implemented, **fail with the real error** and state the engineering blocker. Do not ship a weaker product and call it a fix. Performance of a **debug** build is not a reason to change product decode or quality policy.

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

## Code Style

Full text: [docs/dev/code_style.md](docs/dev/code_style.md). The rules apply to all
project-authored code, including tests and tooling.

- **Format**: C++20, the repository clang-format configuration (Google style, 100 columns), and
  the clang-tidy rules. Private members have a trailing `_`. Format only the changed lines of an
  existing file. Use LF line endings.
- **Threads**: use `std::thread` with an explicit join and `std::atomic<bool>` for a stop request.
  `std::jthread` and `std::stop_token` fail CI.
- **Includes**: include the header that defines a type; a forward declaration needs a real include
  cycle or a PIMPL / ABI boundary. Include the OpenCV module headers, not `<opencv2/opencv.hpp>`.
- **Data updates**: read and change existing data through the service or component that owns it.
  Do not create snapshots, mirror structs, or copies of existing state to read, pass, or update
  it. A snapshot needs a concrete requirement for independent state, written at its type.
- **Consistency mechanisms**: do not add a version, generation, epoch, token, cancellation
  protocol, or stale-result guard without an executable interleaving in the production call chain
  that reaches an incorrect state, with a test that drives it.
- **Terminology**: `gate`, `contract`, `golden`, `smoke`, and `envelope` are prohibited everywhere
  in their jargon sense; `hydrate`, `gesture`, and `seed` as a verb for a non-random operation are
  prohibited in project-authored text. Name the exact operation or item. Rename an existing match
  when you touch its file.
- **Test names**: a test name states the behavior, regression, invariant, or property that the
  test verifies. A stored expected result is named after its contents.

## Architecture

Full text: [docs/dev/architecture.md](docs/dev/architecture.md).

- **Layout**: first-party code is in `alcedo_studio/src/<module>/` with public headers in
  `alcedo_studio/src/include/<module>/` and tests in `alcedo_studio/tests/<module>/`. A module
  depends on lower modules only: `ui/` on `app/`; `app/` on `edit/`, `sleeve/`, `storage/`,
  `image/`, and `io/`; these on `vulkan/`, `utils/`, and `concurrency/`.
- **Services**: the UI reaches the library, the project database, import, export, and the edit
  history through the services of `app/`. Put a new operation of the UI into a service.
- **Storage**: code outside `storage/` reaches the project database only through the stores of
  `Storage` and through `Storage::OpenSession`. Keep a `StorageSession` only for one operation.
- **GPU backend**: Vulkan is the only GPU backend. A GPU operator has a Vulkan implementation
  only. Do not add a Metal, CUDA, or OpenCL implementation, and do not restore code from
  `alcedo_studio/deprecated/` into the build. No start tries a second backend. The only authorized
  render retry is the one retry after an out-of-device-memory failure (#1301).
- **Vulkan tests**: a Vulkan test checks the size, the finite values, the range, and the
  invariants of the operation. It does not compare its result with another backend or with stored
  values. Do not build new code or tests on `AcceleratorBackendPreference::TestDefault`.
- **Pipeline**: all image processing uses 32-bit float values. GPU kernels are Slang sources
  compiled to SPIR-V at build time.

## Build and Test

Full text: [docs/dev/build_and_test.md](docs/dev/build_and_test.md).

- **Windows builds**: run configure, build, and install through
  `cmd /c scripts\msvc_env.cmd ...`, in the PowerShell tool, never bare `cmake` and never the Bash
  tool. Build with `--parallel 4`. Give a build 10 to 20 minutes before you treat it as stalled.
- **Presets**: use `win_debug` / `win_release` (`build/debug`, `build/release`) and `macos_debug` /
  `macos_release`. Do not create a new preset or build directory without a good reason.
- **Tests**: only the user can start a full test suite run. Run the suites of the code you changed
  and of its direct callers with `ctest --test-dir build/debug -R '<pattern>'`. Run GPU tests with
  `-j 1`. Report what was not run.
- **Qt UI/QML tests**: offscreen QML input tests are unreliable. Verify behavior through the C++
  owner and service tests, and report the UI coverage that was skipped.
- **One build at a time**: do not run `ctest`, `git checkout`, or a bulk file tool while a build
  runs in the same build directory.
- **Temporary files**: write logs, scripts, and evidence to `build/tmp/<task_name>/`, never to the
  repository root. Remove them when the task is complete.
- **Searches**: exclude each `third_party/` directory from recursive searches.

## Workspace and Branches

### Branch names

Branch names must describe the feature, fix, refactor, or other engineering purpose of the work.
Do not include `codex` in a branch name. Use a functional name such as
`fix/neighbor-operator-ping-pong` or `feature/vulkan-pipeline-cache`.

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

## Skills

A skill is a directory with a `SKILL.md` file that gives the procedure of one kind of task. The
catalog is `.agents/skills/`. Read the `SKILL.md` of a skill before you use it; the table gives
only the purpose.

| Skill | Use it when you |
| --- | --- |
| `alcedo-create-plan` | create or revise a roadmap, an implementation plan, a design specification, or a phase plan |
| `execute-phase-plan` | implement a phase of a plan and write its completion record into the plan |
| `alcedo-create-pr` | open a pull request (title, Why, Changes, Verification, closing lines) |
| `grill-code-review` | review a change, a pull request, or a phase, with correctness judged from test evidence |
| `grill-me` | examine a plan or a design through questions before the work starts |
| `alcedo-msvc-cmake` | configure, build, or install with CMake on Windows / MSVC |
| `libraw-msvc-build` | build the LibRaw submodule on Windows / MSVC |
| `alcedo-qml-ui` | add or edit QML of `alcedo_main` (AppTheme, `DESIGN.md`, panels, icons) |
| `raw-processor-module` | change the RAW processor or its Vulkan RAW kernels and their CMake wiring |
| `alcedo-release-notes` | write the release notes of a build from its commits and pull requests |

The catalog also has skills that are not specific to this repository (`ponytail`, and the web
design skills `gpt-taste`, `high-end-visual-design`, `minimalist-ui`, and
`redesign-existing-projects`). The web design skills are for web pages such as the project
website. They do not apply to the QML UI of the application, which follows `alcedo-qml-ui` and
`DESIGN.md`.
