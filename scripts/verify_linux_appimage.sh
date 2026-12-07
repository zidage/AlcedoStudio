#!/usr/bin/env bash
# Verifies a Linux AppImage of Alcedo Studio from its extracted content: the required files, the
# shared library closure, the Vulkan kernels with the packaged kernel folder, the QML imports, and
# a headless alcedo-cli session. No window opens.
set -euo pipefail

appimage=""
keep=0

usage() {
  cat <<USAGE
Usage: $0 --appimage PATH [--keep]

Verify that the AppImage has the payload that a user computer needs.
  --keep   Keep the extracted folder and print its path.
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --appimage) appimage="$2"; shift 2 ;;
    --keep) keep=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done
[[ -n "$appimage" && -f "$appimage" ]] || { usage >&2; exit 2; }
appimage="$(cd "$(dirname "$appimage")" && pwd)/$(basename "$appimage")"

fail() {
  echo "[alcedo] Linux AppImage verification failed: $*" >&2
  exit 1
}

work_dir="$(mktemp -d "${TMPDIR:-/tmp}/alcedo_appimage_verify.XXXXXX")"
cleanup() {
  if [[ "$keep" -eq 0 ]]; then
    rm -rf "$work_dir"
  else
    echo "[alcedo] extracted AppImage kept in ${work_dir}"
  fi
}
trap cleanup EXIT

# --appimage-extract needs no FUSE: the runtime of the AppImage unpacks its own file system.
(cd "$work_dir" && "$appimage" --appimage-extract >/dev/null)
app_dir="${work_dir}/squashfs-root"
bin_dir="${app_dir}/usr/bin"
lib_dir="${app_dir}/usr/lib"
[[ -x "${app_dir}/AppRun" ]] || fail "no AppRun in the AppImage"

required_files=(
  "${bin_dir}/alcedo_main"
  "${bin_dir}/alcedo-cli"
  "${bin_dir}/alcedo-gpu-check"
  "${bin_dir}/aria2c"
  "${bin_dir}/fonts/main_Inter.ttf"
  "${bin_dir}/fonts/main_NotoSans_zh.ttf"
  "${bin_dir}/config/icc/rec709_gamma22.icc"
  "${bin_dir}/config/lens_calib/lens_catalog.json"
  "${bin_dir}/config/nikon_lens/id_map.json"
  "${bin_dir}/config/models/bayer.safetensors"
  "${bin_dir}/config/models/xtrans.safetensors"
  "${bin_dir}/vulkan/runtime-assets.sha256"
)
for file in "${required_files[@]}"; do
  [[ -f "$file" ]] || fail "missing required file: ${file#"$app_dir"/}"
done
compgen -G "${bin_dir}/vulkan/*.spv" >/dev/null || fail "no Vulkan kernel module in usr/bin/vulkan"
compgen -G "${bin_dir}/vulkan/*.kernels" >/dev/null || fail "no Vulkan kernel list in usr/bin/vulkan"
# Vulkan is the only backend (#1408): the build leaves out OpenCL since #1413.
[[ ! -e "${bin_dir}/opencl" ]] || fail "the OpenCL program sources are in the AppImage: usr/bin/opencl"
cmake "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${bin_dir}/config/film_print" \
  -P "$(dirname "${BASH_SOURCE[0]}")/cmake/verify_film_print_resources.cmake"

# The programs run with a clean environment: each one finds its libraries through its own run
# path (usr/lib of the AppImage) and the Qt folders through usr/bin/qt.conf.
run_in_appdir() {
  env -i HOME="$HOME" TMPDIR="${TMPDIR:-/tmp}" PATH=/usr/bin:/bin LANG=C.UTF-8 \
    XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp}" \
    ${ALCEDO_VERIFY_ENV:-} "$@"
}
# Each ELF file of usr/bin must resolve its libraries from the AppImage or from the libraries
# that every distribution has (the AppImage exclude list: glibc, libstdc++, the graphics stack).
missing_libraries=""
while IFS= read -r -d '' candidate; do
  if file -b "$candidate" | grep -q '^ELF'; then
    unresolved="$(env -i PATH=/usr/bin:/bin ldd "$candidate" 2>/dev/null | grep 'not found' || true)"
    if [[ -n "$unresolved" ]]; then
      missing_libraries+="${candidate#"$app_dir"/}: ${unresolved}"$'\n'
    fi
  fi
done < <(find "$bin_dir" -maxdepth 1 -type f -print0)
[[ -z "$missing_libraries" ]] || fail "unresolved shared libraries:"$'\n'"${missing_libraries}"

# The Vulkan kernels of the packaged folder, on the Vulkan driver of this computer. Set
# ALCEDO_VERIFY_ENV (for example "VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json") to name
# a driver.
vulkan_output="$(run_in_appdir "${bin_dir}/alcedo-gpu-check" --vulkan 2>&1)" ||
  fail "packaged Vulkan kernel check failed: ${vulkan_output}"
if ! grep -qF "kernels=${bin_dir}/vulkan" <<<"$vulkan_output"; then
  fail "the Vulkan kernel check did not use the packaged kernel folder: ${vulkan_output}"
fi
grep -E 'Vulkan device=|gpu.kernels.ok|gpu.start_check.ok' <<<"$vulkan_output" || true

# aria2c of the build computer must start with the libraries of the AppImage.
aria2c_output="$(run_in_appdir "${bin_dir}/aria2c" --version 2>&1)" ||
  fail "packaged aria2c does not start: ${aria2c_output}"

# Through AppRun, as a user starts the AppImage: the Qt plugins and the QML modules must load from
# the AppImage with no Qt path in the environment.
qml_output="$(run_in_appdir env QT_QPA_PLATFORM=offscreen "${app_dir}/AppRun" \
  --verify-qml-imports 2>&1)" || fail "packaged AppRun --verify-qml-imports failed: ${qml_output}"
grep -F -q "qml.imports.ok=QuickQanava" <<<"$qml_output" ||
  fail "packaged alcedo_main did not report a QuickQanava QML import: ${qml_output}"

cli_probe_dir="${work_dir}/cli_probe"
mkdir -p "${cli_probe_dir}/project"
cli_session_args=(--session-dir "${cli_probe_dir}/sessions" --session appimage_probe)
cli_help="$(run_in_appdir "${bin_dir}/alcedo-cli" help 2>&1)" || fail "alcedo-cli help failed: ${cli_help}"
grep -F -q "Usage: alcedo-cli" <<<"$cli_help" || fail "alcedo-cli help has no usage text: ${cli_help}"
cli_start="$(run_in_appdir "${bin_dir}/alcedo-cli" "${cli_session_args[@]}" session start --headless \
  --create "${cli_probe_dir}/project,appimage_probe" \
  --settings-dir "${cli_probe_dir}/settings" 2>&1)" ||
  fail "alcedo-cli could not start a headless session: ${cli_start}"
cli_film_status=0
cli_film="$(run_in_appdir "${bin_dir}/alcedo-cli" "${cli_session_args[@]}" --json call film.list 2>&1)" ||
  cli_film_status=$?
cli_stop="$(run_in_appdir "${bin_dir}/alcedo-cli" "${cli_session_args[@]}" session stop 2>&1)" ||
  fail "alcedo-cli could not stop the headless session: ${cli_stop}"
[[ "$cli_film_status" -eq 0 ]] || fail "film.list failed: ${cli_film}"
film_total="$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]); print(d["total"] if not d.get("warnings") else 0)' "$cli_film")"
[[ "$film_total" -gt 0 ]] || fail "film.list did not load the film resources: ${cli_film}"
echo "[alcedo] Packaged film resources loaded: ${film_total} catalog entries."

echo "[alcedo] Linux AppImage verification passed: ${appimage}"
