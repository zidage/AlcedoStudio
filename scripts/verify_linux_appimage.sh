#!/usr/bin/env bash
# Verifies a Linux AppImage of Alcedo Studio from its extracted content: the required files, the
# files that must not be there, the glibc and libstdc++ versions that its programs need, the shared
# library closure, the Vulkan kernels with the packaged kernel folder, the QML imports, and a
# headless alcedo-cli session. No window opens.
#
# The script needs file, readelf (binutils), cmake, and python3.
set -euo pipefail

appimage=""
keep=0
max_glibc=""

usage() {
  cat <<USAGE
Usage: $0 --appimage PATH [--max-glibc VERSION] [--keep]

Verify that the AppImage has the payload that a user computer needs.
  --max-glibc VERSION  Fail when a file of the AppImage needs a glibc symbol version above
                       VERSION, for example 2.35. Without the option the script prints the
                       newest version only.
  --keep               Keep the extracted folder and print its path.

Set ALCEDO_VERIFY_ENV to pass environment variables to the programs of the AppImage, for example
ALCEDO_VERIFY_ENV="VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json" to name a Vulkan driver.
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --appimage) appimage="$2"; shift 2 ;;
    --max-glibc) max_glibc="$2"; shift 2 ;;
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
for tool in file readelf cmake python3; do
  command -v "$tool" >/dev/null || fail "the verification needs ${tool} on PATH"
done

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
gcc_runtime_dir="${app_dir}/usr/optional/gcc-runtime"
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
  "${gcc_runtime_dir}/libstdc++.so.6"
  "${gcc_runtime_dir}/libgcc_s.so.1"
)
for file in "${required_files[@]}"; do
  [[ -f "$file" ]] || fail "missing required file: ${file#"$app_dir"/}"
done
compgen -G "${bin_dir}/vulkan/*.spv" >/dev/null || fail "no Vulkan kernel module in usr/bin/vulkan"
compgen -G "${bin_dir}/vulkan/*.kernels" >/dev/null || fail "no Vulkan kernel list in usr/bin/vulkan"
# The model files are Git LFS files. A checkout without Git LFS has a text pointer of some hundred
# bytes in the place of each file.
for model in bayer xtrans; do
  model_size="$(stat -c %s "${bin_dir}/config/models/${model}.safetensors")"
  [[ "$model_size" -gt 65536 ]] ||
    fail "config/models/${model}.safetensors has ${model_size} bytes: it is a Git LFS pointer, not the model"
done
# A link with an absolute target names a file of the build computer.
absolute_links="$(cd "$app_dir" && find . -type l -lname '/*' -print)"
[[ -z "$absolute_links" ]] ||
  fail "links to files outside the AppImage:"$'\n'"${absolute_links}"
# Vulkan is the only backend (#1408). No file of the archived OpenCL, CUDA, and Metal backends
# can be in the AppImage: their kernel sources, their kernel folders, and their runtime
# libraries.
[[ ! -e "${bin_dir}/opencl" ]] || fail "the OpenCL program sources are in the AppImage: usr/bin/opencl"
archived_backend_files="$(cd "$app_dir" && find . \( -iname 'libOpenCL*' -o -iname 'libcuda*' \
  -o -iname 'libcudart*' -o -iname 'libnvrtc*' -o -iname 'libnppi*' -o -iname 'libnppc*' \
  -o -name '*.cl' -o -name '*.cu' -o -name '*.ptx' -o -name '*.metal' -o -name '*.metallib' \) \
  -print)"
[[ -z "$archived_backend_files" ]] ||
  fail "files of the archived OpenCL, CUDA, or Metal backends are in the AppImage:"$'\n'"${archived_backend_files}"
cmake "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${bin_dir}/config/film_print" \
  -P "$(dirname "${BASH_SOURCE[0]}")/cmake/verify_film_print_resources.cmake"

# The glibc and libstdc++ symbol versions that the ELF files of the AppImage need. The newest
# GLIBC version is the oldest glibc on which the AppImage starts. The newest GLIBCXX version must
# be one that the libstdc++ of usr/optional/gcc-runtime defines: AppRun uses that libstdc++ on a
# computer with an older one.
needed_versions_file="${work_dir}/needed_symbol_versions.txt"
while IFS= read -r -d '' candidate; do
  magic=""
  IFS= read -r -N 4 magic <"$candidate" 2>/dev/null || true
  [[ "$magic" == $'\x7fELF' ]] || continue
  readelf -W --version-info "$candidate" 2>/dev/null |
    awk -v elf_file="${candidate#"$app_dir"/}" '
      /^Version needs section/ { needs = 1; next }
      /^Version (definition|symbols) section/ { needs = 0; next }
      needs && match($0, /Name: (GLIBC|GLIBCXX)_[0-9.]+/) {
        print substr($0, RSTART + 6, RLENGTH - 6), elf_file
      }'
done < <(find "$app_dir" -type f -print0) >"$needed_versions_file"
# newest_needed PREFIX: "<PREFIX>_<version> <file>" of the newest version that a file needs.
newest_needed() {
  grep "^$1_[0-9]" "$needed_versions_file" | sort -k1,1V | tail -n 1 || true
}
# version_at_most A B: true when version A is B or older.
version_at_most() {
  [[ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -n 1)" == "$2" ]]
}
newest_glibc="$(newest_needed GLIBC)"
newest_glibcxx="$(newest_needed GLIBCXX)"
[[ -n "$newest_glibc" ]] || fail "no ELF file of the AppImage names a GLIBC symbol version"
echo "[alcedo] Newest glibc symbol version needed: ${newest_glibc}"
echo "[alcedo] Newest libstdc++ symbol version needed: ${newest_glibcxx:-none}"
newest_glibc_version="${newest_glibc%% *}"
newest_glibc_version="${newest_glibc_version#GLIBC_}"
if [[ -n "$max_glibc" ]] && ! version_at_most "$newest_glibc_version" "$max_glibc"; then
  too_new="$(grep '^GLIBC_[0-9]' "$needed_versions_file" |
    sort -u -k1,1V | while read -r version elf_file; do
      version_at_most "${version#GLIBC_}" "$max_glibc" || echo "${version} ${elf_file}"
    done | head -n 20)"
  fail "the AppImage needs glibc ${newest_glibc_version}, above the limit ${max_glibc}:"$'\n'"${too_new}"
fi
bundled_glibcxx="$(grep -ao 'GLIBCXX_3\.4\.[0-9]*' "${gcc_runtime_dir}/libstdc++.so.6" |
  sort -u -V | tail -n 1)"
echo "[alcedo] Newest libstdc++ symbol version of usr/optional/gcc-runtime: ${bundled_glibcxx}"
if [[ -n "$newest_glibcxx" ]] &&
  ! version_at_most "${newest_glibcxx%% *}" "$bundled_glibcxx"; then
  fail "a file needs ${newest_glibcxx}, and the libstdc++ of usr/optional/gcc-runtime has ${bundled_glibcxx} only"
fi

# The programs run with a clean environment: each one finds its libraries through its own run
# path (usr/lib of the AppImage) and the Qt folders through usr/bin/qt.conf.
run_in_appdir() {
  env -i HOME="$HOME" TMPDIR="${TMPDIR:-/tmp}" PATH=/usr/bin:/bin LANG=C.UTF-8 \
    XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp}" \
    ${ALCEDO_VERIFY_ENV:-} "$@"
}
# Each program starts through AppRun, as on the computer of a user: AppRun selects the C++ runtime
# and starts the program that has the name of the link.
launch_dir="${work_dir}/launch"
mkdir -p "$launch_dir"
for program in alcedo-cli alcedo-gpu-check aria2c; do
  ln -s "${app_dir}/AppRun" "${launch_dir}/${program}"
done
gcc_runtime_report="$(run_in_appdir env ALCEDO_APPRUN_REPORT=1 "${app_dir}/AppRun")" ||
  fail "AppRun did not report its C++ runtime selection"
echo "[alcedo] AppRun on this computer: ${gcc_runtime_report}"
ldd_library_path=""
case "$gcc_runtime_report" in
  gcc_runtime=bundled\ *) ldd_library_path="$gcc_runtime_dir" ;;
  gcc_runtime=system\ *) ;;
  *) fail "AppRun reported an unknown C++ runtime selection: ${gcc_runtime_report}" ;;
esac

# Each ELF file of usr/bin must resolve its libraries, with the symbol versions that it needs,
# from the AppImage or from the libraries that every distribution has (the AppImage exclude list:
# glibc, the graphics stack), with the C++ runtime that AppRun selects.
missing_libraries=""
while IFS= read -r -d '' candidate; do
  if file -b "$candidate" | grep -q '^ELF'; then
    unresolved="$(env -i PATH=/usr/bin:/bin LD_LIBRARY_PATH="$ldd_library_path" \
      ldd "$candidate" 2>&1 | grep 'not found' || true)"
    if [[ -n "$unresolved" ]]; then
      missing_libraries+="${candidate#"$app_dir"/}: ${unresolved}"$'\n'
    fi
  fi
done < <(find "$bin_dir" -maxdepth 1 -type f -print0)
[[ -z "$missing_libraries" ]] || fail "unresolved shared libraries:"$'\n'"${missing_libraries}"

# Qt loads OpenSSL at run time for HTTPS. When its TLS plugin does not link OpenSSL, the OpenSSL
# libraries must be in usr/lib: a distribution with another OpenSSL major version has no file
# with the name that Qt loads.
openssl_backend="${app_dir}/usr/plugins/tls/libqopensslbackend.so"
if [[ -f "$openssl_backend" ]] && ! readelf -d "$openssl_backend" | grep -q 'NEEDED.*libssl'; then
  compgen -G "${lib_dir}/libssl.so.*" >/dev/null && compgen -G "${lib_dir}/libcrypto.so.*" >/dev/null ||
    fail "the Qt TLS plugin loads OpenSSL at run time, and usr/lib has no libssl and libcrypto"
fi

# The Vulkan kernels of the packaged folder, on the Vulkan driver of this computer. Set
# ALCEDO_VERIFY_ENV (for example "VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json") to name
# a driver.
vulkan_output="$(run_in_appdir "${launch_dir}/alcedo-gpu-check" --vulkan 2>&1)" ||
  fail "packaged Vulkan kernel check failed: ${vulkan_output}"
if ! grep -qF "kernels=${bin_dir}/vulkan" <<<"$vulkan_output"; then
  fail "the Vulkan kernel check did not use the packaged kernel folder: ${vulkan_output}"
fi
grep -E 'Vulkan device=|gpu.kernels.ok|gpu.start_check.ok' <<<"$vulkan_output" || true

# aria2c of the build computer must start with the libraries of the AppImage.
aria2c_output="$(run_in_appdir "${launch_dir}/aria2c" --version 2>&1)" ||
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
cli_help="$(run_in_appdir "${launch_dir}/alcedo-cli" help 2>&1)" || fail "alcedo-cli help failed: ${cli_help}"
grep -F -q "Usage: alcedo-cli" <<<"$cli_help" || fail "alcedo-cli help has no usage text: ${cli_help}"
cli_start="$(run_in_appdir "${launch_dir}/alcedo-cli" "${cli_session_args[@]}" session start --headless \
  --create "${cli_probe_dir}/project,appimage_probe" \
  --settings-dir "${cli_probe_dir}/settings" 2>&1)" ||
  fail "alcedo-cli could not start a headless session: ${cli_start}"
cli_film_status=0
cli_film="$(run_in_appdir "${launch_dir}/alcedo-cli" "${cli_session_args[@]}" --json call film.list 2>&1)" ||
  cli_film_status=$?
cli_stop="$(run_in_appdir "${launch_dir}/alcedo-cli" "${cli_session_args[@]}" session stop 2>&1)" ||
  fail "alcedo-cli could not stop the headless session: ${cli_stop}"
[[ "$cli_film_status" -eq 0 ]] || fail "film.list failed: ${cli_film}"
film_total="$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]); print(d["total"] if not d.get("warnings") else 0)' "$cli_film")"
[[ "$film_total" -gt 0 ]] || fail "film.list did not load the film resources: ${cli_film}"
echo "[alcedo] Packaged film resources loaded: ${film_total} catalog entries."

echo "[alcedo] Linux AppImage verification passed: ${appimage}"
