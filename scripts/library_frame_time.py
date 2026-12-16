#!/usr/bin/env python3
#  Copyright 2026 Yurun Zi
#  SPDX-License-Identifier: Apache-2.0
"""Frame times of the Library: workspace switch, grid zoom, grid scroll, zoom to a larger tier.

Runs the Qt Quick Test LibraryFrameTimeQuickTest (alcedo_studio/tests/ui/
library_frame_time_quicktest.cpp and qml_library_frame_time/tst_library_frame_time.qml) once for
each run below, on copies of one project package, and prints the values of each operation. Each
run is one process with its own settings and its own thumbnail disk cache folder, so a run with a
cold disk cache starts with an empty folder.

The harness shows the production window of Alcedo Studio (1600 x 900 at most, on the screen of
--screen) without activating it, and drives it with synthesized Qt events of the TestCase input
functions: the pointer and the keyboard focus of the computer stay with the user.

Build the harness in the release tree (configured with -DALCEDO_BUILD_TESTS=ON); it is built next
to alcedo_main:
    cmd /c scripts\\msvc_env.cmd --build --preset win_release --target LibraryFrameTimeQuickTest
        --parallel 4

Examples:
    python scripts/library_frame_time.py --project D:/photos/library.alcd
    python scripts/library_frame_time.py --project D:/photos/library.alcd --runs zoom_classic
    python scripts/library_frame_time.py --project D:/photos/library.alcd --qml-profile
    python scripts/library_frame_time.py --report build/tmp/library_frame_time/<time>/results.jsonl

The runs thumbnails_classic, thumbnails_justified, and thumbnails_stacks are checks, not
measurements (#1553): they fail when a card on the screen shows no thumbnail after a return from
the Editor or after a replacement of the Library result, also during a zoom.
    python scripts/library_frame_time.py --project D:/photos/library.alcd --runs thumbnails_classic

The runs scroll_bar_drag_6 and scroll_bar_drag_14 are checks as well (#1552): they fail when a
drag of the scroll bar from the top to the end requests more thumbnails than the photos that the
grid pins at the stop position. A wheel scroll with a warm disk cache fails when a tile that enters
the view shows the loading mark, except a tile of a photo whose thumbnail request fails (a render
error or a missing source file): such a photo has no stored tier (#1579). The fill run lists these
photos beside its disk cache (failed_thumbnails.json) for the warm run. The scroll table counts
the loading marks of tiles whose photo page was not read yet, of tiles whose photo had no pin of
the tile layer yet, and of tiles whose thumbnail failed; the row of a warm run names the photos
of the other loading marks (loadingMarkWaitIds).

The zoom table also gives the zoom end of each step (#1555): the frames from the end of the pin
suspension, when the grid pins the tier of the new level, until the end of the step. The tile layer
calls are the queued calls to LibraryTileLayer in that time (its refresh): the first one changes
the pins of its tiles, the later ones take the delivered thumbnails. "GUI busy" is the own time
of the GUI-thread events in one frame interval: a frame over the budget with little GUI time
waited for the render thread, the GPU, or a processor, not for the GUI thread.

--qml-profile adds a run of the switch and of the classic zoom under qmlprofiler (Qt's QML
profiler; the harness is built with QT_QML_DEBUG) and prints the JavaScript functions, bindings,
and signal handlers with the most time. The profiler slows the run down: read frame times from the
runs without it.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree
from collections import defaultdict
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
HARNESS_NAME = "LibraryFrameTimeQuickTest.exe" if os.name == "nt" else "LibraryFrameTimeQuickTest"
TEST_CASE = "LibraryFrameTime"

# Zoom levels of the grid (ThumbnailGridView.zoomColumns).
ZOOM_COLUMNS = [2, 3, 4, 5, 6, 8, 11, 14]


def level_of(columns: int) -> int:
    return ZOOM_COLUMNS.index(columns)


def make_runs() -> list[dict]:
    """The runs, in order. `cache` names the disk cache folder of the run; runs that name the same
    folder share it (a warm run after the cold run of the same folder)."""
    runs: list[dict] = [
        {"name": "prepare_stacks", "function": "test_prepareStacks", "library": "stacks_source",
         "cache": "prepare"},
        {"name": "switch_flat", "function": "test_switch", "library": "flat", "cache": "flat"},
        {"name": "switch_stacks", "function": "test_switch", "library": "stacks",
         "cache": "stacks"},
        {"name": "zoom_classic", "function": "test_zoom", "library": "flat", "cache": "flat",
         "layout": "classic"},
        {"name": "zoom_justified", "function": "test_zoom", "library": "flat", "cache": "flat",
         "layout": "justified"},
        # Checks, not measurements: they fail when a card shows no thumbnail (#1553).
        {"name": "thumbnails_classic", "function": "test_thumbnailsAfterSwitch",
         "library": "flat", "cache": "flat", "layout": "classic"},
        {"name": "thumbnails_justified", "function": "test_thumbnailsAfterSwitch",
         "library": "flat", "cache": "flat", "layout": "justified"},
        {"name": "thumbnails_stacks", "function": "test_thumbnailsAfterSwitch",
         "library": "stacks", "cache": "stacks", "layout": "classic"},
    ]
    for columns in (2, 6, 14):
        for state in ("cold", "fill", "warm"):
            # "fill" is no measurement: it stores the photos of the scroll in the disk cache one
            # screen at a time, which the cold scroll does not (#1552), so the warm run is warm.
            runs.append({"name": f"scroll_{columns}_{state}",
                         "function": "test_fillScrollCache" if state == "fill" else "test_scroll",
                         "library": "flat", "cache": f"scroll_{columns}", "fresh": state == "cold",
                         "cache_state": state, "zoom_level": level_of(columns)})
    # A drag of the scroll bar from the top to the end (#1552): a check that fails when the drag
    # requests thumbnails of the rows that it passes.
    for columns in (6, 14):
        runs.append({"name": f"scroll_bar_drag_{columns}", "function": "test_scrollBarDrag",
                     "library": "flat", "cache": f"scroll_{columns}",
                     "zoom_level": level_of(columns)})
    # A smaller tier from a stored larger one (#1547): a scroll at 3 columns with an empty disk
    # cache stores the 1024 tier of the photos; a new process with that disk cache scrolls at 6
    # columns (the 512 tier).
    runs.append({"name": "scroll_3_store_larger_tier", "function": "test_scroll",
                 "library": "flat", "cache": "scroll_6_larger_tier", "fresh": True,
                 "cache_state": "cold", "zoom_level": level_of(3)})
    runs.append({"name": "scroll_6_larger_tier", "function": "test_scroll", "library": "flat",
                 "cache": "scroll_6_larger_tier", "cache_state": "larger tier",
                 "zoom_level": level_of(6)})
    for start, target in ((14, 6), (6, 3), (3, 2)):
        runs.append({"name": f"tier_{start}_to_{target}", "function": "test_tier",
                     "library": "flat", "cache": f"tier_{start}_{target}", "fresh": True,
                     "zoom_level": level_of(start), "target_level": level_of(target)})
    # The 1024 masters (#1548): the photos of the screen get their masters in idle time before
    # the zoom; the row records that idle time, its renders, and the disk space.
    for start, target in ((14, 6), (6, 3)):
        runs.append({"name": f"tier_{start}_to_{target}_idle_masters", "function": "test_tier",
                     "library": "flat", "cache": f"tier_{start}_{target}_idle_masters",
                     "fresh": True, "zoom_level": level_of(start),
                     "target_level": level_of(target), "idle_masters": True})
    return runs


def find_harness() -> Path | None:
    """The harness of the release tree; it is built next to alcedo_main."""
    path = REPO_ROOT / "build" / "release" / "alcedo_studio" / "src" / HARNESS_NAME
    return path if path.is_file() else None


def qt_bin_dir() -> Path | None:
    cache = REPO_ROOT / "build" / "release" / "CMakeCache.txt"
    if not cache.exists():
        return None
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("Qt6_DIR:PATH="):
            # <qt>/lib/cmake/Qt6
            return Path(line.split("=", 1)[1]).parent.parent.parent / "bin"
    return None


def run_harness(exe: Path, run: dict, work: Path, project: Path, screen: int,
                profile_output: Path | None, extra_env: dict[str, str]) -> int:
    run_dir = work / run["name"]
    cache = work / "caches" / run["cache"]
    if run.get("fresh") and cache.exists():
        shutil.rmtree(cache)
    cache.mkdir(parents=True, exist_ok=True)
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir(parents=True)

    env = dict(os.environ)
    env.update({
        "ALCEDO_FRAME_TIME_RUN": run["name"],
        "ALCEDO_FRAME_TIME_PROJECT": str(project),
        "ALCEDO_FRAME_TIME_WORK_DIR": str(run_dir),
        "ALCEDO_FRAME_TIME_CACHE_ROOT": str(cache),
        "ALCEDO_FRAME_TIME_RESULTS": str(work / "results.jsonl"),
        "ALCEDO_FRAME_TIME_SCREEN": str(screen),
        "ALCEDO_FRAME_TIME_LIBRARY": run["library"],
        "ALCEDO_FRAME_TIME_LAYOUT": run.get("layout", "classic"),
        "ALCEDO_FRAME_TIME_CACHE_STATE": run.get("cache_state", "warm"),
        "ALCEDO_FRAME_TIME_ZOOM_LEVEL": str(run.get("zoom_level", 4)),
        "ALCEDO_FRAME_TIME_TARGET_LEVEL": str(run.get("target_level", -1)),
        "ALCEDO_FRAME_TIME_IDLE_MASTERS": "1" if run.get("idle_masters") else "",
        "QTEST_FUNCTION_TIMEOUT": "3600000",
        # Qt writes its messages to the debugger output on Windows when stderr is not a console.
        "QT_FORCE_STDERR_LOGGING": "1",
    })
    env.update(extra_env)
    command = [str(exe), "-maxwarnings", "0", f"{TEST_CASE}::{run['function']}"]
    if profile_output is not None:
        qmlprofiler = shutil.which("qmlprofiler", path=str(qt_bin_dir() or ""))
        if qmlprofiler is None:
            print("qmlprofiler was not found next to the Qt of the build", file=sys.stderr)
            return 1
        command = [qmlprofiler, "--record", "on", "--include",
                   "javascript,binding,handlingsignal,creating,compiling,scenegraph,animations",
                   "--output", str(profile_output)] + command
    log = run_dir / "output.log"
    started = time.monotonic()
    with log.open("w", encoding="utf-8", errors="replace") as handle:
        result = subprocess.run(command, cwd=exe.parent, env=env, stdout=handle,
                                stderr=subprocess.STDOUT, check=False)
    print(f"  {run['name']}: exit {result.returncode}, {time.monotonic() - started:.0f} s, "
          f"log {log}")
    return result.returncode


# ── Report ──

def load_rows(path: Path) -> list[dict]:
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            rows.append(json.loads(line))
    return rows


def fmt(value, digits: int = 1) -> str:
    if value is None:
        return "-"
    if isinstance(value, float):
        return f"{value:.{digits}f}"
    return str(value)


def table(title: str, header: list[str], lines: list[list]) -> None:
    print(f"\n## {title}\n")
    print("| " + " | ".join(header) + " |")
    print("| " + " | ".join("---" for _ in header) + " |")
    for line in lines:
        print("| " + " | ".join(fmt(value) for value in line) + " |")


FRAME_HEADER = ["Longest frame (ms)", "Over budget", "Over 2 budgets", "p95 frame (ms)"]


def frame_cells(rows: list[dict]) -> list:
    """Over the rows: the longest GUI frame interval, the frames over the 60 Hz budget and over
    two budgets (count / all frames), and the largest p95 interval."""
    longest = max(row["guiFrames"].get("max", 0.0) for row in rows)
    over = sum(row["guiFrames"].get("overBudget", 0) for row in rows)
    over_two = sum(row["guiFrames"].get("overTwoBudgets", 0) for row in rows)
    frames = sum(row["guiFrames"].get("count", 0) for row in rows)
    p95 = max(row["guiFrames"].get("p95", 0.0) for row in rows)
    return [longest, f"{over} / {frames}", f"{over_two} / {frames}", p95]


def publish_max(rows: list[dict]):
    values = [value for row in rows for value in row.get("publishRefreshMs", [])]
    return (max(values), len(values)) if values else (None, 0)


def report(rows: list[dict]) -> None:
    limits = {(round(row["guiFrames"].get("refreshIntervalMs", 0), 2),
               round(row["guiFrames"].get("budgetMs", 0), 1),
               round(row["guiFrames"].get("twoBudgetsMs", 0), 1)) for row in rows}
    for refresh, budget, two_budgets in sorted(limits):
        print(f"Screen refresh interval {refresh} ms: budget {budget} ms, two budgets "
              f"{two_budgets} ms.")
    print("Longest frame: the longest interval between two GUI-thread frames of the operation. "
          "Over budget, over 2 budgets: the frames with a longer interval / all frames. The "
          "budget is 16.7 ms (60 Hz), on a 60 Hz screen 1.5 vertical blanks (25 ms), because its "
          "intervals come in steps of a blank with jitter.")

    idle_lines = []
    for row in rows:
        if row["operation"] == "idle":
            idle_lines.append([row["run"]] + frame_cells([row]) + [row["guiFrames"].get("p50")])
    if idle_lines:
        table("Idle (no operation, 2 s): the frame intervals of the screen and the render loop",
              ["Run"] + FRAME_HEADER + ["p50 frame (ms)"], idle_lines)

    groups = defaultdict(list)
    for row in rows:
        groups[(row["operation"], row.get("library"), row.get("layout"), row.get("fromColumns"),
                row.get("toColumns"), row.get("columns"), row.get("cache"))].append(row)

    switch_lines = []
    for (operation, library, *_), group in sorted(groups.items(), key=lambda item: str(item[0])):
        if not operation.startswith("switch_"):
            continue
        publish, publish_count = publish_max(group)
        switch_lines.append(
            [operation.removeprefix("switch_").replace("_to_", " -> "), library, len(group)]
            + frame_cells(group)
            + [max(row["clickHandlerMs"] for row in group), publish, publish_count]
            + ([statistics.median(row["thumbnailsShownMs"] for row in group),
                max(row.get("cardsWithoutThumbnail", 0) for row in group),
                max(row.get("gridContentY", -1) for row in group)]
               if operation.endswith("library") else [None, None, None])
            + [sum(row.get("pipelineRenders", 0) for row in group)])
    if switch_lines:
        table("Workspace switch (over all repeats; the grid 5 screens down before each switch "
              "to the Editor)",
              ["Switch", "Library", "Repeats"] + FRAME_HEADER
              + ["Click handler max (ms)", "PublishRefresh max (ms)", "PublishRefresh calls",
                 "Thumbnails shown (median ms, -1: not all)", "Cards without thumbnail (max)",
                 "Grid position after (max px)", "Renders"],
              switch_lines)

    zoom_lines = []
    for key, group in groups.items():
        operation, _, layout, from_columns, to_columns, *_ = key
        if operation != "zoom_step":
            continue
        row = group[0]
        zoom_end = row.get("phases", {}).get("zoomEnd", {})
        zoom_lines.append([layout, f"{from_columns} -> {to_columns}"] + frame_cells(group) + [
            zoom_end.get("max"),
            f"{zoom_end.get('overBudget', 0)} / {zoom_end.get('count', 0)}" if zoom_end else None,
            zoom_end.get("tileLayerCallMs", {}).get("first"),
            zoom_end.get("tileLayerCallMs", {}).get("max"),
            max((frame["guiBusyMs"] for frame in zoom_end.get("slowFrames", [])), default=None),
            row["wheelHandlerMs"], row["settledMs"], row["tierShownMs"], row["visiblePhotos"],
            row.get("sourceDecodes"), row.get("pipelineRenders"), row.get("tierScales")])
    zoom_lines.sort(key=lambda line: (line[0], ZOOM_COLUMNS.index(int(line[1].split()[0])),
                                      line[1]))
    if zoom_lines:
        table("Zoom step (Ctrl+wheel notch at the view centre)",
              ["Layout", "Columns"] + FRAME_HEADER
              + ["Zoom end longest frame (ms)", "Zoom end over budget",
                 "Zoom end first tile layer call (ms)", "Zoom end tile layer call max (ms)",
                 "Zoom end GUI busy in a frame over budget, max (ms)",
                 "Wheel handler (ms)", "Settled (ms)", "Tier shown (ms)", "Photos", "Decodes",
                 "Renders", "Scaled from a larger tier"], zoom_lines)

    scroll_lines = []
    for key, group in groups.items():
        operation, _, layout, _, _, columns, cache = key
        if operation != "scroll":
            continue
        row = group[0]
        scroll_lines.append([columns, cache, layout] + frame_cells(group) + [
            row["wheelHandlerMs"].get("max"), row["wheelHandlerMs"].get("p50"),
            row.get("screens"), row.get("scrollMs"), row.get("scrollPipelineRenders"),
            row.get("lastScreenShownMs"), row.get("waitingTiles"), row.get("loadingMarkTiles"),
            row.get("loadingMarkPageTiles"), row.get("loadingMarkUnpinnedTiles"),
            row.get("loadingMarkFailedTiles"),
            row.get("sourceDecodes"), row.get("pipelineRenders"), row.get("tierScales")])
    scroll_lines.sort(key=lambda line: (line[0], line[1]))
    if scroll_lines:
        table("Wheel scroll through 20 screens (a notch of 120 px every 33 ms), until the last "
              "screen shows its thumbnails",
              ["Columns", "Disk cache", "Layout"] + FRAME_HEADER
              + ["Wheel handler max (ms)", "Wheel handler p50 (ms)", "Screens", "Scroll (ms)",
                 "Renders while scrolling", "Last screen shown after (ms)",
                 "Tiles that entered without their photo", "Of them with the loading mark",
                 "Loading mark: photo page not read", "Loading mark: no pin yet",
                 "Loading mark: thumbnail failed",
                 "Decodes", "Renders", "Scaled from a larger tier"],
              scroll_lines)

    drag_lines = []
    for key, group in groups.items():
        if key[0] != "scroll_bar_drag":
            continue
        row = group[0]
        drag_lines.append([row.get("columns"), row.get("photos"), row.get("dragMs"),
                           row.get("requestsDuringDrag"), row.get("requests"),
                           row.get("pinnedAtStop"), row.get("visiblePhotos"),
                           row.get("stopShownMs"), row.get("sourceDecodes"),
                           row.get("pipelineRenders")] + frame_cells(group))
    drag_lines.sort(key=lambda line: line[0])
    if drag_lines:
        table("Scroll bar drag from the top to the end, until the stop position shows its "
              "thumbnails",
              ["Columns", "Photos", "Drag (ms)", "Requests during the drag", "Requests",
               "Pinned at the stop", "Photos in the view", "Stop shown after (ms)",
               "Decodes", "Renders"] + FRAME_HEADER, drag_lines)

    tier_lines = []
    for key, group in groups.items():
        if key[0] != "zoom_to_larger_tier":
            continue
        row = group[0]
        shown = row["photoTierShownMs"]
        disk_bytes = row.get("diskBytesBeforeZoom")
        tier_lines.append([f"{row['fromColumns']} -> {row['toColumns']}",
                           f"{row['fromEdge']} -> {row['toEdge']}",
                           row.get("cache", "smaller tier"), row["visiblePhotos"],
                           row.get("idleMasterRenders"), row.get("idleMs"),
                           row.get("diskEntriesBeforeZoom"),
                           None if disk_bytes is None else disk_bytes / (1 << 20),
                           row.get("sourceDecodes"), row.get("pipelineRenders"),
                           row.get("tierScales"), row.get("diskHits"), row.get("diskMisses"),
                           shown.get("min"), shown.get("p50"), shown.get("max"),
                           row["allShownMs"]]
                          + frame_cells(group))
    tier_lines.sort(key=lambda line: (line[0], line[2]))
    if tier_lines:
        table("Zoom to a larger tier (disk cache with the smaller tier, or after the idle master "
              "renders of the screen)",
              ["Columns", "Tier (px)", "Before the zoom", "Photos", "Idle master renders",
               "Idle (ms)", "Disk entries", "Disk (MiB)", "Decodes", "Renders",
               "Scaled from a larger tier", "Disk hits", "Disk misses", "First photo (ms)",
               "Median photo (ms)", "Last photo (ms)", "All shown (ms)"] + FRAME_HEADER,
              tier_lines)


# ── qmlprofiler trace ──

HARNESS_QML_FILES = ("tst_library_frame_time.qml", "TestCase.qml", "TestSchedule.qml",
                     "SignalSpy.qml")
# Functions of the operations, listed with their time even when they are not in the top rows.
PROFILE_FUNCTIONS = {"applyZoomTransition", "captureShownCards", "finishActiveZoomLayoutAnimations",
                     "finishZoomCommit", "resumeThumbnailBindings", "syncVisibleThumbnailBindings",
                     "applyChange", "captureChange", "applyJustifiedGeometry", "scrollBy",
                     "maybeLoadMoreThumbnails", "onDataChanged", "onModelReset"}

def report_profile(trace: Path, top: int = 20) -> None:
    """The events of a qmlprofiler trace (.qtd) with the most total time."""
    root = ElementTree.parse(trace).getroot()
    events = {}
    for event in root.iter("event"):
        index = int(event.get("index"))
        events[index] = {
            "type": (event.findtext("type") or event.findtext("rangeType") or "").strip(),
            "name": (event.findtext("displayname") or "").strip(),
            "details": (event.findtext("details") or "").strip(),
        }
    totals = defaultdict(lambda: [0, 0.0, 0.0])  # count, total ms, max ms
    for item in root.iter("range"):
        duration = item.get("duration")
        index = item.get("eventIndex")
        if duration is None or index is None:
            continue
        milliseconds = int(duration) / 1.0e6
        total = totals[int(index)]
        total[0] += 1
        total[1] += milliseconds
        total[2] = max(total[2], milliseconds)
    lines = []
    named = []
    for index, (count, total, longest) in totals.items():
        event = events.get(index, {})
        if event.get("type") not in ("Javascript", "JavaScript", "Binding", "HandlingSignal",
                                     "Creating", "Compiling"):
            continue
        location = event.get("name", "")
        # The test file and Qt Quick Test itself (the waits of the measurement).
        if location.startswith(HARNESS_QML_FILES):
            continue
        detail = event.get("details", "")
        line = [event.get("type"), location, detail[:60].replace("|", "/"), count, total,
                longest]
        lines.append(line)
        if detail in PROFILE_FUNCTIONS:
            named.append(line)
    lines.sort(key=lambda line: line[4], reverse=True)
    header = ["Type", "Location", "Details", "Count", "Total (ms)", "Longest (ms)"]
    table(f"qmlprofiler {trace.name}: app QML events with the most total time", header,
          lines[:top])
    if named:
        table(f"qmlprofiler {trace.name}: handlers of the operations", header,
              sorted(named, key=lambda line: line[4], reverse=True))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--project", type=Path, help="the .alcd package to measure (a copy is used)")
    parser.add_argument("--exe", type=Path,
                        help=f"{HARNESS_NAME} (default: the one beside alcedo_main in build/release)")
    parser.add_argument("--work", type=Path, help="output folder (default: build/tmp/"
                        "library_frame_time/<time>)")
    parser.add_argument("--runs", nargs="*", help="run names (default: all)")
    parser.add_argument("--screen", type=int, default=0, help="screen index of the window")
    parser.add_argument("--qml-profile", action="store_true",
                        help="add qmlprofiler runs of switch_flat and zoom_classic")
    parser.add_argument("--env", action="append", default=[], metavar="NAME=VALUE",
                        help="an environment variable of each run, for example "
                             "ALCEDO_VULKAN_VBLANK_UPDATES=0")
    parser.add_argument("--report", type=Path, help="print the tables of a results.jsonl only")
    args = parser.parse_args()

    if args.report:
        report(load_rows(args.report))
        for trace in sorted(args.report.parent.glob("*.qtd")):
            report_profile(trace)
        return 0
    if args.project is None or not args.project.is_file():
        parser.error("--project must name an .alcd package")
    exe = args.exe or find_harness()
    if exe is None or not exe.is_file():
        parser.error(f"{HARNESS_NAME} was not found; build it in build/release")
    work = args.work or (REPO_ROOT / "build" / "tmp" / "library_frame_time"
                         / time.strftime("%Y%m%d_%H%M%S"))
    work.mkdir(parents=True, exist_ok=True)
    work = work.resolve()
    project = args.project.resolve()
    stacked = work / "prepare_stacks" / "project" / project.name

    extra_env = dict(item.split("=", 1) for item in args.env)
    runs = make_runs()
    selected = set(args.runs or [run["name"] for run in runs])
    stacked_runs = {run["name"] for run in runs if run["library"] == "stacks"}
    if selected & stacked_runs and not stacked.exists():
        selected.add("prepare_stacks")
    print(f"Harness: {exe}\nProject: {project}\nOutput: {work}")
    failures = 0
    for run in runs:
        if run["name"] not in selected:
            continue
        source = stacked if run["library"] == "stacks" else project
        failures += run_harness(exe, run, work, source, args.screen, None, extra_env) != 0
    if args.qml_profile:
        results = work / "results.jsonl"
        for run in runs:
            if run["name"] in ("switch_flat", "zoom_classic"):
                profiled = dict(run, name=f"{run['name']}_qmlprofile")
                rows_before = results.read_text(encoding="utf-8") if results.exists() else ""
                failures += run_harness(exe, profiled, work, project, args.screen,
                                        work / f"{run['name']}.qtd", extra_env) != 0
                # The rows of a profiled run are slower than the runs without the profiler.
                results.write_text(rows_before, encoding="utf-8")

    results = work / "results.jsonl"
    if results.exists():
        report(load_rows(results))
    for trace in sorted(work.glob("*.qtd")):
        report_profile(trace)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
