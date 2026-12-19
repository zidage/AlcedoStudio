#!/usr/bin/env bash
set -euo pipefail

install_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/build/install"
bundle_name="AlcedoStudio"
app_name=""
skip_vulkan_assets=0
require_film_print_resources=0

usage() {
  cat <<USAGE
Usage: $0 [--install-dir PATH] [--bundle-name NAME] [--app-name NAME]
          [--skip-vulkan-asset-check] [--require-film-print-resources]

Verify that the macOS .app install tree contains the payload needed on a clean user Mac.

--bundle-name is the name of the main executable. --app-name is the file name of the .app
without the extension (default: the bundle name). The app in the DMG has the product name.
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --install-dir)
      install_dir="$2"
      shift 2
      ;;
    --bundle-name)
      bundle_name="$2"
      shift 2
      ;;
    --app-name)
      app_name="$2"
      shift 2
      ;;
    --skip-vulkan-asset-check)
      skip_vulkan_assets=1
      shift
      ;;
    --require-film-print-resources)
      require_film_print_resources=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

app_dir="${install_dir}/${app_name:-$bundle_name}.app"
contents_dir="${app_dir}/Contents"
macos_dir="${contents_dir}/MacOS"
resources_dir="${contents_dir}/Resources"
frameworks_dir="${contents_dir}/Frameworks"
plugins_dir="${contents_dir}/PlugIns"

fail() {
  echo "[alcedo] macOS install tree verification failed: $*" >&2
  exit 1
}

assert_file() {
  [[ -f "$1" ]] || fail "missing required file: $1"
}

assert_dir() {
  [[ -d "$1" ]] || fail "missing required directory: $1"
}

assert_executable() {
  assert_file "$1"
  [[ -x "$1" ]] || fail "required executable is not executable: $1"
}

# Reject Git LFS pointer stubs / truncated checkouts that would pass a bare
# existence check but break Neural Engine demosaic on user machines.
assert_min_size() {
  local path="$1"
  local min_bytes="$2"
  assert_file "$path"
  local size
  size="$(wc -c <"$path" | tr -d ' ')"
  if [[ "$size" -lt "$min_bytes" ]]; then
    fail "file too small (${size} < ${min_bytes} bytes), likely incomplete: $path"
  fi
}

assert_dir "$app_dir"
assert_dir "$macos_dir"
assert_dir "$resources_dir"
assert_dir "$frameworks_dir"
assert_dir "$plugins_dir"

main_exe="${macos_dir}/${bundle_name}"
mind_exe="${macos_dir}/alcedo_mind"
aria2c_exe="${macos_dir}/aria2c"
cli_exe="${macos_dir}/alcedo-cli"

assert_executable "$main_exe"
assert_executable "$mind_exe"
assert_executable "$aria2c_exe"
assert_executable "$cli_exe"

# Inspect all real files, including QML plugins, framework versions and the update helper.
# The previous dependency list did not cover every Mach-O location in the bundle.
declare -a macho_files=()
while IFS= read -r -d '' candidate; do
  if file -b "$candidate" | grep -q 'Mach-O'; then
    archs="$(lipo -archs "$candidate")" || fail "cannot read Mach-O architectures: $candidate"
    [[ " $archs " == *" arm64 "* ]] || fail "Mach-O has no arm64 slice ($archs): $candidate"
    macho_files+=("$candidate")
  fi
done < <(find "$app_dir" -type f -print0)

aria2_version="$(env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/sbin:/sbin \
  "$aria2c_exe" --version)" || fail "bundled aria2c cannot run with a clean PATH"
grep -F -q 'aria2 version 1.37.0' <<<"$aria2_version" || fail "bundled aria2c is not 1.37.0"
grep -F -q 'AppleTLS' <<<"$aria2_version" || fail "bundled aria2c does not use AppleTLS"
while IFS= read -r dep; do
  case "$dep" in
    /usr/lib/*|/System/Library/*) ;;
    *) fail "aria2c has a non-system dependency: $dep" ;;
  esac
done < <(otool -L "$aria2c_exe" | awk 'NR > 1 {print $1}')

required_files=(
  "${contents_dir}/Info.plist"
  "${resources_dir}/qt.conf"
  "${macos_dir}/fonts/main_Inter.ttf"
  "${macos_dir}/fonts/main_NotoSans_zh.ttf"
  "${macos_dir}/config/icc/rec709_gamma22.icc"
  "${macos_dir}/config/lens_calib/lens_catalog.json"
  "${macos_dir}/config/lens_calib/mil-sony.xml"
  "${macos_dir}/config/nikon_lens/id_map.json"
  "${contents_dir}/Helpers/alcedo_update_installer"
  "${resources_dir}/duckdb_extensions/vss.duckdb_extension"
  "${resources_dir}/duckdb_extensions/fts.duckdb_extension"
  "${frameworks_dir}/QtCore.framework/QtCore"
  "${frameworks_dir}/QtGui.framework/QtGui"
  "${frameworks_dir}/QtNetwork.framework/QtNetwork"
  "${frameworks_dir}/QtQml.framework/QtQml"
  "${frameworks_dir}/QtQuick.framework/QtQuick"
  "${frameworks_dir}/QtWidgets.framework/QtWidgets"
  "${frameworks_dir}/QtQuickShapes.framework/QtQuickShapes"
  "${frameworks_dir}/QtQuickEffects.framework/QtQuickEffects"
  "${resources_dir}/qml/QtQuick/Shapes/qmldir"
  "${resources_dir}/qml/QtQuick/Effects/qmldir"
  "${plugins_dir}/platforms/libqcocoa.dylib"
)

if [[ "$require_film_print_resources" -eq 1 ]]; then
  film_print_dir="${macos_dir}/config/film_print"
  cmake "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${film_print_dir}" \
    -P "$(dirname "${BASH_SOURCE[0]}")/cmake/verify_film_print_resources.cmake"
fi

for file in "${required_files[@]}"; do
  assert_file "$file"
done

# DemosaicNet weights: required for Neural Engine demosaic out of the box.
# Real bayer/xtrans safetensors are ~130–160 KiB; LFS pointers are ~130 bytes.
assert_min_size "${macos_dir}/config/models/bayer.safetensors" 10240
assert_min_size "${macos_dir}/config/models/xtrans.safetensors" 10240

# Vulkan is the only backend (#1408). The Metal compute backend is archived (#1416), so the bundle
# holds no metallib.
metallib_files="$(find "$app_dir" -name '*.metallib' -print)"
if [[ -e "${resources_dir}/metallib" || -n "$metallib_files" ]]; then
  fail "Metal compute files are in the bundle: ${resources_dir}/metallib ${metallib_files}"
fi
# The OpenCL backend is archived (#1414): no OpenCL program source and no OpenCL library.
opencl_files="$(find "$app_dir" \( -name '*.cl' -o -iname 'libOpenCL*' -o -iname '*opencl*.dylib' \) -print)"
if [[ -e "${macos_dir}/opencl" || -n "$opencl_files" ]]; then
  fail "OpenCL files are in the bundle: ${macos_dir}/opencl ${opencl_files}"
fi

if [[ "$skip_vulkan_assets" -eq 0 ]]; then
  # Vulkan through MoltenVK (#1036, VK24): the package ships MoltenVK and no Vulkan loader, and
  # the kernel folder sits next to the executable. Create every compute pipeline from the
  # packaged folder; a build computer also has the build folder, so the output must name it.
  vulkan_dir="${macos_dir}/vulkan"
  assert_file "${frameworks_dir}/libMoltenVK.dylib"
  assert_file "${vulkan_dir}/runtime-assets.sha256"
  compgen -G "${vulkan_dir}/*.spv" >/dev/null || fail "no Vulkan kernel module in ${vulkan_dir}"
  compgen -G "${vulkan_dir}/*.kernels" >/dev/null || fail "no Vulkan kernel list in ${vulkan_dir}"
  assert_executable "${macos_dir}/alcedo-gpu-check"
  vulkan_output="$(PATH=/usr/bin:/bin:/usr/sbin:/sbin "${macos_dir}/alcedo-gpu-check" --vulkan 2>&1)" ||
    fail "installed Vulkan kernel check failed: ${vulkan_output}"
  vulkan_dir_physical="$(cd "$vulkan_dir" && pwd -P)"
  if ! grep -qF "kernels=${vulkan_dir_physical}" <<<"$vulkan_output"; then
    fail "installed Vulkan kernel check did not use the packaged kernel folder: ${vulkan_output}"
  fi
  grep -E 'Vulkan device=|gpu.kernels.ok' <<<"$vulkan_output" || true
fi

# A run from the build tree writes the sidecar log next to alcedo_mind; logs must not be packaged.
if [[ -e "${macos_dir}/log" ]]; then
  fail "build-tree log directory is packaged: ${macos_dir}/log"
fi
packaged_logs="$(find "$app_dir" -type f -name '*.log*' -print -quit)"
if [[ -n "$packaged_logs" ]]; then
  fail "log file is packaged: ${packaged_logs}"
fi

if ! otool -L "$mind_exe" | grep -q '/System/Library/Frameworks/CoreML.framework/'; then
  fail "semantic sidecar is not linked against CoreML.framework: $mind_exe"
fi

if otool -L "$mind_exe" | grep -q '@rpath/libswift'; then
  if ! otool -l "$mind_exe" | grep -q 'path /usr/lib/swift (offset'; then
    fail "semantic sidecar has @rpath Swift dependencies but no /usr/lib/swift LC_RPATH"
  fi
fi

if command -v codesign >/dev/null 2>&1; then
  # A signed bundle must still validate after CPack copies it into a package staging tree.
  if codesign -dv "$app_dir" >/dev/null 2>&1; then
    if ! codesign_verify_out="$(codesign --verify --deep --strict "$app_dir" 2>&1)"; then
      fail "bundle code signature does not validate: ${codesign_verify_out}"
    fi
  fi
  main_codesign_details="$(codesign -dv --verbose=4 "$main_exe" 2>&1 || true)"
  if grep -q 'Signature=adhoc' <<<"$main_codesign_details" &&
     grep -q 'flags=.*runtime' <<<"$main_codesign_details"; then
    fail "main executable is ad-hoc signed with hardened runtime; this can fail at launch when loading bundled Qt/framework dylibs. Use empty ALCEDO_MACOS_CODESIGN_OPTIONS for ad-hoc builds, or sign the full bundle with a Developer ID identity."
  fi
fi

bad_deps=()
missing_deps=()
retired_backend_deps=()

has_swift_rpath() {
  otool -l "$1" 2>/dev/null | grep -q 'path /usr/lib/swift (offset'
}

verify_dep() {
  local owner="$1"
  local dep="$2"
  if [[ "$dep" = /* && -e "$dep" && "$dep" -ef "$owner" ]]; then
    return
  fi
  case "$dep" in
    /System/Library/Frameworks/OpenCL.framework/*)
      # The OpenCL backend is archived (#1414): no file of Alcedo links OpenCL. The OpenCV core
      # library of Homebrew links the system framework for its own OpenCL module, which is not a
      # part of the archived backend.
      if [[ "$(basename "$owner")" != libopencv_core.* ]]; then
        retired_backend_deps+=("${owner} -> ${dep}")
      fi
      return
      ;;
    /System/Library/*|/usr/lib/*)
      return
      ;;
    @rpath/*)
      local rel="${dep#@rpath/}"
      if [[ "$(basename "$owner")" == "$(basename "$rel")" ]]; then
        return
      fi
      if [[ -e "${frameworks_dir}/${rel}" || -e "${macos_dir}/${rel}" ]]; then
        return
      fi
      if [[ "$rel" == libswift*.dylib ]] && has_swift_rpath "$owner"; then
        return
      fi
      missing_deps+=("${owner} -> ${dep}")
      return
      ;;
    @executable_path/*)
      local rel="${dep#@executable_path/}"
      [[ -e "${macos_dir}/${rel}" ]] || missing_deps+=("${owner} -> ${dep}")
      return
      ;;
    @loader_path/*)
      local rel="${dep#@loader_path/}"
      local owner_dir
      owner_dir="$(dirname "$owner")"
      [[ -e "${owner_dir}/${rel}" ]] || missing_deps+=("${owner} -> ${dep}")
      return
      ;;
    /*)
      bad_deps+=("${owner} -> ${dep}")
      return
      ;;
  esac
}

for file in "${macho_files[@]}"; do
  [[ -f "$file" ]] || continue
  while IFS= read -r dep; do
    [[ -n "$dep" ]] || continue
    verify_dep "$file" "$dep"
  done < <(otool -L "$file" 2>/dev/null | awk 'NR > 1 {print $1}')
done

if [[ "${#retired_backend_deps[@]}" -gt 0 ]]; then
  printf '[alcedo] files of the bundle link the archived OpenCL backend:\n' >&2
  printf '  %s\n' "${retired_backend_deps[@]}" >&2
  exit 1
fi

if [[ "${#bad_deps[@]}" -gt 0 ]]; then
  printf '[alcedo] dependencies outside the bundle/system roots:\n' >&2
  printf '  %s\n' "${bad_deps[@]}" >&2
  exit 1
fi

if [[ "${#missing_deps[@]}" -gt 0 ]]; then
  printf '[alcedo] unresolved bundled dependencies:\n' >&2
  printf '  %s\n' "${missing_deps[@]}" >&2
  exit 1
fi

assert_file_contains() {
  local path="$1"
  local needle="$2"
  assert_file "$path"
  if ! grep -F -q -- "$needle" "$path"; then
    fail "required notice text is missing from $path: $needle"
  fi
}

# App icon (altraw/src/config/ICON/AltRaw-Porcelain): CFBundleIconName names the layered macOS 26
# icon that actool compiled into Assets.car, and CFBundleIconFile names the Classic ICNS, copied
# unchanged. A bundle without Assets.car comes from an actool older than Xcode 26.
classic_icns="$(dirname "${BASH_SOURCE[0]}")/../altraw/src/config/ICON/AltRaw-Porcelain/macOS/Classic/AltRaw.icns"
info_plist="${contents_dir}/Info.plist"
icon_file="$(plutil -extract CFBundleIconFile raw -o - "$info_plist" 2>/dev/null)" ||
  fail "Info.plist has no CFBundleIconFile"
icon_name="$(plutil -extract CFBundleIconName raw -o - "$info_plist" 2>/dev/null)" ||
  fail "Info.plist has no CFBundleIconName; build with the actool of Xcode 26 or later"
[[ "$icon_file" == "AltRaw.icns" ]] || fail "CFBundleIconFile is ${icon_file}, expected AltRaw.icns"
[[ "$icon_name" == "AltRaw" ]] || fail "CFBundleIconName is ${icon_name}, expected AltRaw"
cmp -s "${resources_dir}/AltRaw.icns" "$classic_icns" ||
  fail "${resources_dir}/AltRaw.icns is not the Classic ICNS of the Porcelain package"
assert_file "${resources_dir}/Assets.car"
car_info="$(xcrun assetutil --info "${resources_dir}/Assets.car")" ||
  fail "cannot read ${resources_dir}/Assets.car"
grep -F -q '"Name" : "AltRaw"' <<<"$car_info" || fail "Assets.car has no asset named AltRaw"
grep -F -q '"AssetType" : "IconImageStack"' <<<"$car_info" ||
  fail "Assets.car has no layered icon (IconImageStack) for macOS 26"
grep -F -q '"AssetType" : "MultiSized Image"' <<<"$car_info" ||
  fail "Assets.car has no flat icon images for macOS 15 and earlier"
for retired_icon in alcedo_icon.icns alcedo_studio_or.icns alcedo_studio_ao.icns; do
  [[ ! -e "${resources_dir}/${retired_icon}" ]] ||
    fail "a retired app icon is in the bundle: ${resources_dir}/${retired_icon}"
done

assert_file "${resources_dir}/LICENSE"
assert_file "${resources_dir}/NOTICE"
assert_file "${resources_dir}/THIRD_PARTY_NOTICE.txt"
assert_dir "${resources_dir}/third_party_licenses"
assert_file_contains "${resources_dir}/THIRD_PARTY_NOTICE.txt" "aria2 1.37.0"
assert_file_contains "${resources_dir}/third_party_licenses/aria2-COPYING.txt" "GNU GENERAL PUBLIC LICENSE"
assert_file_contains "${resources_dir}/third_party_licenses/c-ares-LICENSE.md" "Permission is hereby granted"
assert_file_contains "${resources_dir}/NOTICE" "QuickQanava"
assert_file_contains "${resources_dir}/THIRD_PARTY_NOTICE.txt" "QuickQanava"
assert_file_contains "${resources_dir}/THIRD_PARTY_NOTICE.txt" "bezier"
assert_file_contains \
  "${resources_dir}/third_party_licenses/QuickQanava-licence.txt" \
  "Redistributions in binary form must reproduce"
assert_file_contains \
  "${resources_dir}/third_party_licenses/QuickQanava-bezier-LICENSE.txt" \
  "MIT License"
assert_file_contains \
  "${resources_dir}/third_party_licenses/QuickQanava-bezier-LICENSE.txt" \
  "Permission is hereby granted"

assert_file_contains "${resources_dir}/NOTICE" "Tabler Icons"
assert_file_contains "${resources_dir}/THIRD_PARTY_NOTICE.txt" "Tabler Icons"
assert_file_contains "${resources_dir}/THIRD_PARTY_NOTICE.txt" "third_party_licenses/Tabler-Icons-LICENSE.txt"
assert_file_contains "${resources_dir}/third_party_licenses/Tabler-Icons-LICENSE.txt" "MIT License"
assert_file_contains \
  "${resources_dir}/third_party_licenses/Tabler-Icons-LICENSE.txt" \
  "Copyright (c) 2020-2026 Pawe"
assert_file_contains \
  "${resources_dir}/third_party_licenses/Tabler-Icons-LICENSE.txt" \
  "The above copyright notice and this permission notice shall be included"
assert_file_contains \
  "${resources_dir}/third_party_licenses/Tabler-Icons-LICENSE.txt" \
  'THE SOFTWARE IS PROVIDED "AS IS"'

qml_probe_out="$(mktemp "${TMPDIR:-/tmp}/alcedo_qml_import.XXXXXX")"
if ! "$main_exe" --verify-qml-imports >"$qml_probe_out" 2>&1; then
  fail "installed app --verify-qml-imports failed: $(cat "$qml_probe_out")"
fi
if ! grep -F -q "qml.imports.ok=QuickQanava" "$qml_probe_out"; then
  fail "installed app did not report a QuickQanava QML import: $(cat "$qml_probe_out")"
fi
rm -f "$qml_probe_out"

# alcedo-cli must run with only the system directories on PATH, and `session start` must find the
# bundle executable beside it and start a headless session.
cli_probe_dir="$(mktemp -d "${TMPDIR:-/tmp}/alcedo_cli_probe.XXXXXX")"
mkdir -p "${cli_probe_dir}/project"
cli_session_args=(--session-dir "${cli_probe_dir}/sessions" --session install_probe)
run_cli() {
  env -i HOME="$HOME" TMPDIR="${TMPDIR:-/tmp}" PATH=/usr/bin:/bin:/usr/sbin:/sbin "$cli_exe" "$@"
}
if ! cli_help="$(run_cli help 2>&1)" || ! grep -F -q "Usage: alcedo-cli" <<<"$cli_help"; then
  fail "installed alcedo-cli help failed with a clean PATH: ${cli_help}"
fi
if ! cli_start="$(run_cli "${cli_session_args[@]}" session start --headless \
    --create "${cli_probe_dir}/project,install_probe" \
    --settings-dir "${cli_probe_dir}/settings" 2>&1)"; then
  fail "installed alcedo-cli could not start a headless session: ${cli_start}"
fi
cli_film_status=0
if [[ "$require_film_print_resources" -eq 1 ]]; then
  cli_film="$(run_cli "${cli_session_args[@]}" --json call film.list 2>&1)" || cli_film_status=$?
fi
if ! cli_stop="$(run_cli "${cli_session_args[@]}" session stop 2>&1)"; then
  fail "installed alcedo-cli could not stop the headless session: ${cli_stop}"
fi
if [[ "$require_film_print_resources" -eq 1 ]]; then
  [[ "$cli_film_status" -eq 0 ]] || fail "installed film.list failed: ${cli_film}"
  # Parse the actual result, including warnings: film.list can return success when resources fail.
  printf '%s\n' "$cli_film" > "${cli_probe_dir}/films.json"
  film_total="$(plutil -extract total raw -o - "${cli_probe_dir}/films.json")"
  film_warnings="$(plutil -extract warnings json -o - "${cli_probe_dir}/films.json")"
  [[ "$film_total" -gt 0 && "$film_warnings" == '[]' ]] ||
    fail "installed film.list did not load the film resources: ${cli_film}"
  echo "[alcedo] Installed film resources loaded: ${film_total} catalog entries."
fi
rm -rf "$cli_probe_dir"

echo "[alcedo] macOS install tree verification passed: $app_dir"
