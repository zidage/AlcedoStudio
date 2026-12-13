#!/usr/bin/env python3
"""Create Alcedo's Vulkan compute pipelines with AMD's Windows driver compiler, without an AMD GPU.

AMD's Windows Vulkan driver (amdvlk64.dll) creates null devices when AMDVLK_NULL_GPU is set, so
an Adrenalin driver package is enough to compile every kernel for RDNA2, RDNA3, RDNA4 and the
Ryzen iGPUs on any Windows machine. A null device runs the pipeline compiler of the driver and
cannot run a render, so this finds compiler crashes and pipeline errors, not wrong pixels.

The pipelines are made by alcedo-vulkan-pipeline-probe (CMake target alcedo_vulkan_pipeline_probe),
which uses the shader module registry, the pipeline cache and the kernel catalog of the product.

`fetch <version>` downloads the Adrenalin package to <repo>/.amd_opencl/installers/, and
`extract <version>` puts its Vulkan driver in <repo>/.amd_opencl/vulkan/<version>[-legacy]/
(both gitignored). Logs go to .amd_opencl/runs/vulkan/.

Typical use:
  python scripts/amd_opencl/amd_vulkan_check.py fetch 26.10.2
  python scripts/amd_opencl/amd_vulkan_check.py extract 26.10.2
  cmd /c scripts\\msvc_env.cmd --build build/release --target alcedo_vulkan_pipeline_probe
  python scripts/amd_opencl/amd_vulkan_check.py check
  python scripts/amd_opencl/amd_vulkan_check.py check --kernels build/install/bin/vulkan
  python scripts/amd_opencl/amd_vulkan_check.py check --device NAVI48 PHOENIX1
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
WORK = REPO / ".amd_opencl"
INSTALLERS = WORK / "installers"
# Adrenalin ships two driver branches. Display/ (<version>) serves RDNA2 and newer; Display2/
# (<version>-legacy) serves Polaris, Vega, the Vega iGPU of Ryzen APUs and RDNA1.
DRIVER_BRANCHES = {"": "Display", "-legacy": "Display2"}
BROWSER_UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/130 Safari/537.36"
VULKAN_DRIVERS = WORK / "vulkan"
RUNS = WORK / "runs" / "vulkan"
PROBE_NAME = "alcedo-vulkan-pipeline-probe.exe"
# AMDVLK_NULL_GPU=ALL lists the null devices with their names and empty properties. The full name
# of one device ("NAVI21:gfx1030") creates that device with its real properties. A driver branch
# also lists names of devices that it does not serve; vkCreateInstance then fails for that name.
LIST_NULL_GPUS = "ALL"
PROCESS_TIMEOUT_SECONDS = 3600


def _seven_zip() -> str:
    for candidate in (shutil.which("7z"), r"C:\Program Files\7-Zip\7z.exe"):
        if candidate and Path(candidate).exists():
            return candidate
    raise SystemExit("7-Zip (7z) is required to extract the driver package")


def fetch(version: str) -> None:
    installer = INSTALLERS / f"adrenalin-{version}.exe"
    if installer.exists():
        print(f"{installer} already present")
        return
    INSTALLERS.mkdir(parents=True, exist_ok=True)
    notes = f"https://www.amd.com/en/resources/support-articles/release-notes/RN-RAD-WIN-{version.replace('.', '-')}.html"
    request = urllib.request.Request(notes, headers={"User-Agent": BROWSER_UA})
    page = urllib.request.urlopen(request, timeout=120).read().decode("utf-8", "replace")
    links = sorted(set(re.findall(r"https://drivers\.amd\.com/[^\"' <>]+\.exe", page)))
    if not links:
        raise SystemExit(f"no driver download link on {notes}")
    print(f"downloading {links[0]} (about 1.6 GB)")
    request = urllib.request.Request(links[0], headers={"User-Agent": BROWSER_UA, "Referer": "https://www.amd.com/"})
    with urllib.request.urlopen(request, timeout=3600) as response, open(installer, "wb") as out:
        shutil.copyfileobj(response, out, length=8 << 20)


def extract(version: str) -> None:
    installer = INSTALLERS / f"adrenalin-{version}.exe"
    if not installer.exists():
        raise SystemExit(f"{installer} is absent; run: amd_vulkan_check.py fetch {version}")
    for suffix, folder in DRIVER_BRANCHES.items():
        target = VULKAN_DRIVERS / f"{version}{suffix}"
        if (target / "amdvlk64.dll").exists():
            print(f"{target} already present")
            continue
        temporary = WORK / "extract_vulkan_tmp"
        shutil.rmtree(temporary, ignore_errors=True)
        # The folder of the files differs between the two driver branches, so match the names.
        subprocess.run([_seven_zip(), "e", "-y", "-r", f"-o{temporary}", str(installer),
                        f"Packages/Drivers/{folder}/WT6A_INF/amdvlk64.dll",
                        f"Packages/Drivers/{folder}/WT6A_INF/amd-vulkan64.json"],
                       check=True, stdout=subprocess.DEVNULL)
        if not (temporary / "amdvlk64.dll").exists():
            raise SystemExit(f"amdvlk64.dll was not found under Packages/Drivers/{folder} of {installer}")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(temporary), str(target))
        print(f"extracted {target}")


def _find_probe(explicit: str | None) -> Path:
    candidates = [Path(explicit)] if explicit else [
        REPO / "build" / "release" / "alcedo_studio" / "src" / PROBE_NAME,
        REPO / "build" / "debug" / "alcedo_studio" / "src" / PROBE_NAME,
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate.resolve()
    raise SystemExit("alcedo-vulkan-pipeline-probe.exe is absent; build the target "
                     "alcedo_vulkan_pipeline_probe, or pass --probe")


def _environment(driver: Path, null_gpu: str) -> dict[str, str]:
    env = dict(os.environ)
    manifest = str(driver / "amd-vulkan64.json")
    env["VK_DRIVER_FILES"] = manifest
    env["VK_ICD_FILENAMES"] = manifest  # loaders older than 1.3.207
    env["VK_LOADER_LAYERS_DISABLE"] = "~all~"
    env["AMDVLK_NULL_GPU"] = null_gpu
    return env


def _devices(probe: Path, driver: Path) -> list[str]:
    result = subprocess.run([str(probe), "--list-devices"], env=_environment(driver, LIST_NULL_GPUS),
                            capture_output=True, text=True, errors="replace")
    names = re.findall(r'^probe\.available name="([^"]+)"', result.stdout, re.M)
    if not names:
        raise SystemExit(f"{driver.name}: the driver listed no null device\n{result.stdout}{result.stderr}")
    return names


def _is_served(probe: Path, driver: Path, device: str) -> bool:
    result = subprocess.run([str(probe), "--list-devices"], env=_environment(driver, device),
                            capture_output=True, text=True, errors="replace")
    return f'probe.available name="{device}" vendor=0x1002' in result.stdout


def _check_device(probe: Path, driver: Path, device: str, kernels: Path | None, log: Path) -> tuple[int, list[str]]:
    """Runs the probe until the catalog is done; a crash restarts it after the crashed kernel."""
    problems: list[str] = []
    ok = 0
    first = 0
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        while True:
            command = [str(probe), "--device", device, "--first", str(first)]
            if kernels:
                command += ["--kernels", str(kernels)]
            try:
                text = subprocess.run(command, env=_environment(driver, device), capture_output=True, text=True,
                                      errors="replace", timeout=PROCESS_TIMEOUT_SECONDS).stdout
                timed_out = False
            except subprocess.TimeoutExpired as expired:
                text = expired.stdout.decode("utf-8", "replace") if isinstance(expired.stdout, bytes) else (expired.stdout or "")
                timed_out = True
            out.write(text)
            ok += len(re.findall(r"^probe\.kernel\.ok ", text, re.M))
            problems += [f"error {kernel}: {message[:200]}" for kernel, message in
                         re.findall(r"^probe\.kernel\.error \d+ (\S+) (.*)$", text, re.M)]
            setup = re.search(r"^probe\.setup\.error (.*)$", text, re.M)
            if setup:
                problems.append(f"setup: {setup.group(1)[:300]}")
                return ok, problems
            if re.search(r"^probe\.done ", text, re.M):
                return ok, problems
            begun = re.findall(r"^probe\.kernel\.begin (\d+) (\S+)$", text, re.M)
            if not begun:
                problems.append("the probe ended before the first kernel")
                return ok, problems
            index, kernel = begun[-1]
            crash = re.search(r"^probe\.crash code=(\S+) module=.*?([^\\/]+) offset=(\S+)$", text, re.M)
            if timed_out:
                problems.append(f"no result after {PROCESS_TIMEOUT_SECONDS} s: {kernel}")
            elif crash:
                problems.append(f"CRASH {kernel}: {crash.group(1)} in {crash.group(2)}+{crash.group(3)}")
            else:
                problems.append(f"the probe ended without a result: {kernel}")
            first = int(index) + 1


def check(args: argparse.Namespace) -> int:
    probe = _find_probe(args.probe)
    drivers = sorted(p for p in VULKAN_DRIVERS.iterdir() if (p / "amdvlk64.dll").exists()) \
        if VULKAN_DRIVERS.exists() else []
    if args.driver:
        drivers = [d for d in drivers if d.name in args.driver]
    if not drivers:
        raise SystemExit("no driver under .amd_opencl/vulkan; run: amd_vulkan_check.py extract <version>")
    kernels = Path(args.kernels).resolve() if args.kernels else None
    RUNS.mkdir(parents=True, exist_ok=True)
    failures = 0
    for driver in drivers:
        available = _devices(probe, driver)
        selected = [name for name in available
                    if not args.device or any(part.lower() in name.lower() for part in args.device)]
        for device in selected:
            if not _is_served(probe, driver, device):
                print(f"{driver.name:16s} {device:24s} not served by this driver branch")
                continue
            log = RUNS / f"{driver.name}-{device.replace(':', '_')}.log"
            ok, problems = _check_device(probe, driver, device, kernels, log)
            print(f"{driver.name:16s} {device:24s} {ok} pipelines created"
                  + ("" if not problems else f", {len(problems)} problem(s)"), flush=True)
            for problem in problems:
                print(f"    {problem}")
            failures += len(problems)
    print("all pipelines created" if failures == 0 else f"{failures} problem(s)")
    return 0 if failures == 0 else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    fetch_parser = sub.add_parser("fetch", help="download an Adrenalin package")
    fetch_parser.add_argument("version", help="Adrenalin version, for example 26.10.2")
    extract_parser = sub.add_parser("extract", help="extract the Vulkan driver of a fetched Adrenalin package")
    extract_parser.add_argument("version", help="Adrenalin version, for example 26.10.2")
    check_parser = sub.add_parser("check", help="create every catalog pipeline on the null devices")
    check_parser.add_argument("--driver", nargs="*", help="driver folders (default: all extracted)")
    check_parser.add_argument("--device", nargs="*", help="parts of null device names (default: all devices)")
    check_parser.add_argument("--kernels", help="kernel folder, for example build/install/bin/vulkan "
                              "(default: the folder the probe finds)")
    check_parser.add_argument("--probe", help=f"path of {PROBE_NAME}")
    args = parser.parse_args()
    if args.command == "fetch":
        fetch(args.version)
        return 0
    if args.command == "extract":
        extract(args.version)
        return 0
    return check(args)


if __name__ == "__main__":
    sys.exit(main())
