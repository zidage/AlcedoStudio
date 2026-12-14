# Build, Test, and Development Environment

This document gives the build commands, the test rules, and the rules of the development
environment. [AGENTS.md](../../AGENTS.md) gives the summary; this document is the full text.
[docs/build_from_source.md](../build_from_source.md) is the build guide for each platform
(prerequisites, vcpkg, Linux, packaging, CMake cache options).

Contents:

- [Before the first configure](#before-the-first-configure)
- [Build commands](#build-commands)
- [Build presets and build directories](#build-presets-and-build-directories)
- [Tests](#tests)
- [Windows test runtime](#windows-test-runtime)
- [Shells](#shells)
- [Builds, file locks, and formatting](#builds-file-locks-and-formatting)
- [Line endings](#line-endings)
- [Temporary files and local state](#temporary-files-and-local-state)

## Before the first configure

- **Submodules**: initialize the submodules of `alcedo_studio/src/third_party/` with the commands
  of section 2 of [docs/build_from_source.md](../build_from_source.md). QuickQanava is initialized
  without its nested submodules.
- **Qt path on Windows**: the root `CMakeLists.txt` adds the fixed path
  `D:/misc/Qt/6.9.3/msvc2022_64/lib/cmake` to `CMAKE_PREFIX_PATH`. For another Qt location, pass
  `-DCMAKE_PREFIX_PATH=<Qt>/lib/cmake` to the configure command.
- **Packages**: Windows packages come from vcpkg; macOS packages come from Homebrew.

## Build commands

### Windows (MSVC)

Run each configure, build, and install command through `scripts\msvc_env.cmd`, which sets the
Visual Studio and MSVC environment first. Do not run bare `cmake` for these steps. When a request
gives a `cmake --build build/...` command, change it to the wrapper form with the same build
intent. Run the commands from the repository root, through the PowerShell tool (see
[Shells](#shells)). The skill `alcedo-msvc-cmake` has the same rules.

```powershell
# Configure (debug). Add -D... cache entries after the preset.
cmd /c scripts\msvc_env.cmd --preset win_debug -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"

# Build (debug)
cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 4

# Configure + build (release)
cmd /c scripts\msvc_env.cmd --preset win_release -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"
cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4

# Install + package (the script finds WiX or NSIS)
powershell -ExecutionPolicy Bypass -File scripts/package_windows.ps1 -BuildDir build/release -Preset win_release

# Or manually:
cmd /c scripts\msvc_env.cmd --install build/release --prefix build/install
cpack --config build/release/CPackConfig.cmake
```

If the wrapper fails before it reaches CMake, read `scripts/msvc_env.cmd` before you change
presets or toolchain arguments.

**Build time allowance:** Start Windows configure/build/link timeout budgets at **10–20 minutes**
per invocation (at least 10 minutes; prefer 20 minutes for broad target sets, or
relinking the application). Increase the budget for a clean build or when compiler/linker progress
continues; 20 minutes is a starting allowance, not a hard upper limit. Do not terminate or restart
a healthy build merely because a short tool wait returned no output. Keep the same process/session
and poll it in short intervals so progress updates remain possible. Tool polling/yield intervals
are separate from the build's total timeout. Treat a build as failed only on an actual error,
process exit, or evidence of a stalled process, and put its logs under `build/tmp/`.

### macOS

```bash
cmake --preset macos_debug
cmake --build --preset macos_debug --target alcedo_main

cmake --preset macos_release
cmake --build --preset macos_release
cmake --install build/macos-release
cd build/macos-release && cpack -G DragNDrop
```

### Linux

See "Linux (Vulkan)" in [docs/build_from_source.md](../build_from_source.md).

### Formatting and static analysis

```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target format   # clang-format (Google style, 100-col)
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target tidy     # clang-tidy with auto-fixes
```

On macOS, use `cmake --build --preset macos_debug --target format` (or `tidy`). The `format`
target formats whole files. For an existing file, format only the changed lines: see
[Builds, file locks, and formatting](#builds-file-locks-and-formatting).

## Build presets and build directories

- Use only these presets: `win_debug` and `win_release` on Windows, `macos_debug` and
  `macos_release` on macOS. Each has one fixed build directory (`build/debug`, `build/release`,
  `build/macos-debug`, `build/macos-release`). Build there, and rebuild incrementally.
- Do not use `win_release_test`, `macos_debug_tests`, `macos_arm_vulkan_ci`, or a new preset or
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

## Tests

```powershell
# Run the suites that match a pattern
ctest --test-dir build/debug -R '<pattern>' --output-on-failure
```

Test names and reference-data files follow "Test and reference-data names" in
[code_style.md](code_style.md).

**Only the user can start a full test suite run.** An agent must never run the full `ctest`
suite on its own decision, even when a plan, a skill, or an exit criterion asks for it. A full run
takes several hours and includes GPU, QML, thumbnail, and export suites that fail or time out for
reasons unrelated to most changes. Run the test binaries that exercise the code you changed, plus
the suites of their direct callers, with `ctest -R '<pattern>'` or by running the binary directly.
When a plan asks for a full-suite record, run the targeted suites and report the full-suite item as
not run. When the user explicitly asks for a full run (`ctest --test-dir build/debug
--output-on-failure`), compare failures against a clean `HEAD` before reporting any of them as
regressions.

**Qt UI/QML tests:** do not burn effort chasing failures in `WorkspaceShellTest` and similar
offscreen QML/synthetic-input harnesses. These suites are unreliable: offscreen key, focus, and
pointer delivery often does not reach QML handlers, which can trap an agent in test-only puzzles
rather than product bugs. `WorkspaceShellTest` in particular may be disabled entirely for now;
its contents are suspect. Verify behavior through the C++ owner/service tests instead, and report
the skipped UI coverage honestly instead of weakening tests to make them pass.

**GPU tests:** run GPU tests with `ctest -j 1`. For the rules of Vulkan tests, see "GPU backend"
in [architecture.md](architecture.md).

**Test targets:** some test targets exist only when a CMake option is on (for example the CI
targets need `ALCEDO_BUILD_CI_TESTS`). Check the test `CMakeLists.txt` before you name a target on
the build command line.

## Windows test runtime

- Before `ctest` or a direct test run, add the vcpkg debug `bin` directory
  (`build/debug/vcpkg_installed/x64-windows/debug/bin`) to `PATH`. Qt is linked statically. Without
  the path, `gtest_discover_tests` reports `_NOT_BUILT`.
- Each Windows test executable runs from its own `<Target>_runtime/` folder that holds copies of the
  first-party DLLs. The copies refresh only when that executable links again. A change that alters
  only the contents of a DLL (for example a compile definition) does not relink the test, so the
  test can load an old DLL. When a test failure names an old path or shows old behavior, compare the
  DLL in the `_runtime/` folder with the one in `build/debug/alcedo_studio/src/<domain>/` before you
  debug the code. Copy the current DLL into the folder, or relink the test.

## Shells

These rules come from the Windows development machine. They apply to every agent session.

- Run every MSVC configure, build, and install command (`cmd /c scripts\msvc_env.cmd ...`) through
  the PowerShell tool. Through the Bash tool, the same command runs the root `Makefile` (the
  `format` target) instead of CMake, and the output shows no error.
- The Bash tool and the PowerShell tool share one working directory. A `cd` in one changes the
  other. Start PowerShell build commands with `Set-Location` to the repository root.
- The sandbox can refuse `Remove-Item` inside `build/tmp/`. Write to a new folder under
  `build/tmp/` instead of deleting the old one.
- Exclude each `third_party/` directory from recursive searches.
  `alcedo_studio/src/third_party/grpc` is very large, and a search of the whole repository times
  out.

## Builds, file locks, and formatting

- Run one build at a time in a build directory. Do not run `ctest` while a build links test
  executables or copies DLLs. Parallel runs fail with errors such as `Permission denied` on a DLL
  copy.
- Windows locks every file that a running compiler, linker, or test has open. A tool that writes
  many files (`git clang-format`, `git checkout`, bulk scripts) can stop partway on a locked file and
  leave some files written and some not. Run such tools only when no build or test runs, and check
  `git status` after them.
- Format new files completely. For an existing file, format only the changed lines
  (`git clang-format`): see "Language, formatting, and member names" in
  [code_style.md](code_style.md).

## Line endings

- Use LF line endings only. Do not write CRLF into any file.
- Some existing files still use CRLF. When you must change one, convert the whole file to LF in a
  separate commit before the content change, so that the content diff stays readable.
- Git Bash `sed -i` and some edit tools change line endings without a message. After a bulk edit,
  run `git diff --stat` and look for files where the whole file changed.
- To detect line endings, read the bytes (for example Python `open(path, 'rb')` or `od -c`). In the
  Git Bash tool, `grep` and `sed` hide the carriage-return character and give wrong results.

## Temporary files and local state

Do **not** create temporary directories or ad-hoc dump files at the repository root
(for example `/tmp`, `tmp/`, root-level `*.log`, harness dumps, one-off scripts, or
phase review JSON/CSV dumps).

**Always use `build/tmp/`** (create it if needed). This covers:

- configure/build/test logs
- CMake/`ctest` manifest captures and review evidence
- temporary scripts and intermediate tooling output
- any other short-lived working files that must not be committed

`build/` is gitignored. Prefer paths such as `build/tmp/<task_name>/...` so tasks
do not overwrite each other. Do not commit contents of `build/tmp/`. Remove the logs and files
that a task put in `build/tmp/` when the task is complete.

Agent tool local state (`.uv-cache/`, `.uv-python/`, `.scratch/`, `skills-lock.json`)
is also gitignored. Shared repository skills are canonical under `.agents/skills/` and remain
trackable. Do not copy them into `.claude/skills/` or `.codex/skills/`; those tool directories are
reserved for local state and ignored through their nested `.gitignore` files.
