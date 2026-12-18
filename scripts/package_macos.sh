#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/.." && pwd)"

preset="macos_release"
build_dir="${repo_root}/build/macos-release"
install_dir="${repo_root}/build/install"
package_out_dir="${repo_root}/build/macos-release/package"
bundle_name="AlcedoStudio"
product_name="AltRaw"
jobs="8"
qt_prefix=""
require_vulkan_assets=1
codesign_identity="-"
codesign_options=""
codesign_options_set=0
codesign_timestamp="OFF"
codesign_timestamp_set=0
channel="stable"
build_number=""
duckdb_dir=""
film_print_resource_dir="${ALCEDO_FILM_PRINT_RESOURCE_DIR:-}"

usage() {
  cat <<USAGE
Usage: $0 [options]

Build and package the macOS AltRaw .app, DMG, and ZIP.

Options:
  --preset NAME              CMake configure/build preset (default: macos_release)
  --build-dir PATH           Build directory (default: build/macos-release)
  --install-dir PATH         CMake install prefix (default: build/install)
  --package-out-dir PATH     CPack output directory (default: build/macos-release/package)
  --bundle-name NAME         Name of the main executable and of the app in the update ZIP
                             (default: AlcedoStudio). The update helpers of 0.3.8 and earlier
                             install a ZIP only when its app has the name of the installed app.
  --product-name NAME        Name of the packages, the DMG volume, and the app in the DMG
                             (default: AltRaw)
  --qt-prefix PATH           Qt prefix containing bin/, lib/cmake/Qt6, plugins/, qml/
  --codesign-identity ID     macOS signing identity (default: '-' for ad-hoc; empty disables signing)
  --codesign-options VALUE   Semicolon-separated codesign options (default: empty for ad-hoc)
  --codesign-timestamp       Request a trusted timestamp when signing
  --no-codesign              Disable bundle signing
  --jobs N                   Parallel build jobs (default: 8)
  --skip-vulkan-asset-check  Do not require MoltenVK and the Vulkan kernels in verification
  --channel stable|beta      Update channel the build checks (default: stable). Use beta for test builds.
  --build-number N           Override the automatically incremented build number.
  --duckdb-dir PATH          Build with the DuckDB release of this directory (made by
                             scripts/install_duckdb_macos.sh) and use its duckdb CLI for the
                             extensions. Default: the DuckDB of the CMake cache, then the
                             DuckDB that CMake finds. The duckdb CLI in PATH must be 1.5.0 or
                             later: project saves write DuckDB storage version v1.5.0.
  --film-print-resource-dir PATH
                             Ship the film print resources of this directory, and require them in
                             each verification. Default: ALCEDO_FILM_PRINT_RESOURCE_DIR, then the
                             directory in the CMake cache of the build directory.
                             Made by build_product_resources.py of alcedo-film-lab.
  -h, --help                 Show this help
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --preset)
      preset="$2"
      shift 2
      ;;
    --build-dir)
      build_dir="$2"
      shift 2
      ;;
    --install-dir)
      install_dir="$2"
      shift 2
      ;;
    --package-out-dir)
      package_out_dir="$2"
      shift 2
      ;;
    --bundle-name)
      bundle_name="$2"
      shift 2
      ;;
    --product-name)
      product_name="$2"
      shift 2
      ;;
    --qt-prefix)
      qt_prefix="$2"
      shift 2
      ;;
    --codesign-identity)
      codesign_identity="$2"
      shift 2
      ;;
    --codesign-options)
      codesign_options="$2"
      codesign_options_set=1
      shift 2
      ;;
    --codesign-timestamp)
      codesign_timestamp="ON"
      codesign_timestamp_set=1
      shift
      ;;
    --no-codesign)
      codesign_identity=""
      shift
      ;;
    --jobs)
      jobs="$2"
      shift 2
      ;;
    --skip-vulkan-asset-check)
      require_vulkan_assets=0
      shift
      ;;
    --film-print-resource-dir)
      film_print_resource_dir="$2"
      shift 2
      ;;
    --duckdb-dir)
      duckdb_dir="$2"
      shift 2
      ;;
    --channel)
      channel="$2"
      if [[ "$channel" != "stable" && "$channel" != "beta" ]]; then
        echo "--channel must be 'stable' or 'beta', got: $channel" >&2
        exit 2
      fi
      shift 2
      ;;
    --build-number)
      build_number="$2"
      if [[ ! "$build_number" =~ ^[1-9][0-9]*$ ]]; then
        echo "--build-number must be a positive integer, got: $build_number" >&2
        exit 2
      fi
      shift 2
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

if [[ -z "$film_print_resource_dir" && -f "${build_dir}/CMakeCache.txt" ]]; then
  # The directory of the last configure of this build tree. The verification below reads its
  # schema, so an outdated directory stops the script.
  film_print_resource_dir="$(sed -n 's/^ALCEDO_FILM_PRINT_RESOURCE_DIR:[A-Z]*=\(.*\)$/\1/p' \
    "${build_dir}/CMakeCache.txt" | head -n1)"
  if [[ -n "$film_print_resource_dir" ]]; then
    echo "Film print resources of the CMake cache of ${build_dir}: ${film_print_resource_dir}"
  fi
fi
if [[ -z "$film_print_resource_dir" ]]; then
  echo "Film print resources are required: pass --film-print-resource-dir DIR or set ALCEDO_FILM_PRINT_RESOURCE_DIR." >&2
  exit 2
fi

cmake "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${film_print_resource_dir}" \
  -P "${script_dir}/cmake/verify_film_print_resources.cmake"

# publish_update.py refuses a package whose recorded commit differs from the manifest commit,
# so a package from another checkout or from uncommitted changes cannot be published.
packaged_commit="$(git -C "$repo_root" rev-parse HEAD)"
if [[ -n "$(git -C "$repo_root" status --porcelain)" ]]; then
  packaged_commit="${packaged_commit}-dirty"
fi

build_number_state_script="${repo_root}/scripts/update/build_number_state.cmake"
cmake \
  "-DALCEDO_BUILD_NUMBER_MODE=resolve" \
  "-DALCEDO_REPO_ROOT=${repo_root}" \
  "-DALCEDO_BUILD_DIR=${build_dir}" \
  "-DALCEDO_BUILD_PLATFORM=macos" \
  "-DALCEDO_BUILD_NUMBER_OVERRIDE=${build_number}" \
  -P "$build_number_state_script"
pending_build_number_file="${repo_root}/build/tmp/update-build-number/macos.pending.txt"
resolved_build_number="$(tr -d '[:space:]' < "$pending_build_number_file")"
if [[ ! "$resolved_build_number" =~ ^[1-9][0-9]*$ ]]; then
  echo "Resolved macOS package build number is invalid: ${resolved_build_number}" >&2
  exit 1
fi

if [[ -n "$codesign_identity" && "$codesign_identity" != "-" ]]; then
  if [[ "$codesign_options_set" -eq 0 ]]; then
    codesign_options="--options;runtime"
  fi
  if [[ "$codesign_timestamp_set" -eq 0 ]]; then
    codesign_timestamp="ON"
  fi
fi

if [[ -n "$duckdb_dir" ]]; then
  duckdb_dir="$(cd "$duckdb_dir" && pwd)"
  for duckdb_file in duckdb duckdb.h duckdb.hpp libduckdb.dylib; do
    if [[ ! -f "${duckdb_dir}/${duckdb_file}" ]]; then
      echo "--duckdb-dir has no ${duckdb_file}: ${duckdb_dir}" >&2
      echo "  Run scripts/install_duckdb_macos.sh ${duckdb_dir}" >&2
      exit 1
    fi
  done
  export PATH="${duckdb_dir}:${PATH}"
fi

# Project saves write DuckDB storage version v1.5.0. An older DuckDB builds, and then each save
# fails, so stop before the long build. The duckdb CLI comes from the same install as the library.
if command -v duckdb >/dev/null 2>&1; then
  duckdb_cli_version="$(duckdb --version | awk '{print $1}')"
  if [[ "$duckdb_cli_version" =~ ^v([0-9]+)\.([0-9]+)\. ]]; then
    if (( BASH_REMATCH[1] < 1 || (BASH_REMATCH[1] == 1 && BASH_REMATCH[2] < 5) )); then
      echo "DuckDB ${duckdb_cli_version} is older than v1.5.0: $(command -v duckdb)" >&2
      echo "  Run scripts/install_duckdb_macos.sh DIR and pass --duckdb-dir DIR." >&2
      exit 1
    fi
  fi
fi

duckdb_extensions_dir="${build_dir}/duckdb_extensions"

resolve_duckdb_extension() {
  local extension_name="$1"
  local env_name="$2"
  local extension_file_name="$3"
  local configured_path="${!env_name:-}"

  if [[ -n "$configured_path" ]]; then
    if [[ ! -f "$configured_path" ]]; then
      echo "${env_name} points to a missing file: ${configured_path}" >&2
      exit 1
    fi
    printf '%s' "$configured_path"
    return
  fi

  if ! command -v duckdb >/dev/null 2>&1; then
    echo "duckdb CLI is required to prepare ${extension_name}; install Homebrew duckdb or set ${env_name}." >&2
    exit 1
  fi

  mkdir -p "$duckdb_extensions_dir"
  duckdb -c "SET extension_directory='${duckdb_extensions_dir}'; INSTALL ${extension_name};" >/dev/null

  # DuckDB installs into a folder named after its version. Read only that folder: the build tree
  # can still hold the extensions of an earlier DuckDB, and the runtime loads its own version only.
  local search_dir="$duckdb_extensions_dir"
  local cli_version
  cli_version="$(duckdb --version | awk '{print $1}')"
  if [[ -d "${duckdb_extensions_dir}/${cli_version}" ]]; then
    search_dir="${duckdb_extensions_dir}/${cli_version}"
  fi
  local resolved_path
  resolved_path="$(find "$search_dir" -name "${extension_file_name}" -type f | head -n1)"
  if [[ -z "$resolved_path" ]]; then
    echo "Failed to locate installed ${extension_file_name} under ${duckdb_extensions_dir}" >&2
    find "$duckdb_extensions_dir" -type f >&2 || true
    exit 1
  fi

  printf '%s' "$resolved_path"
}

alcedo_duckdb_vss_extension="$(resolve_duckdb_extension vss ALCEDO_DUCKDB_VSS_EXTENSION vss.duckdb_extension)"
alcedo_duckdb_fts_extension="$(resolve_duckdb_extension fts ALCEDO_DUCKDB_FTS_EXTENSION fts.duckdb_extension)"
export ALCEDO_DUCKDB_VSS_EXTENSION="$alcedo_duckdb_vss_extension"
export ALCEDO_DUCKDB_FTS_EXTENSION="$alcedo_duckdb_fts_extension"

# Fail fast before a long configure/build if Neural Engine weights are missing.
demosaicnet_models_dir="${repo_root}/altraw/src/config/models"
for model in bayer.safetensors xtrans.safetensors; do
  model_path="${demosaicnet_models_dir}/${model}"
  if [[ ! -f "$model_path" ]]; then
    echo "Required DemosaicNet weight missing: ${model_path}" >&2
    echo "  These must be present so packaged apps can demosaic without a source tree." >&2
    exit 1
  fi
  model_size="$(wc -c <"$model_path" | tr -d ' ')"
  if [[ "$model_size" -lt 10240 ]]; then
    echo "DemosaicNet weight looks incomplete (${model_size} bytes): ${model_path}" >&2
    echo "  Restore the real safetensors blob before packaging." >&2
    exit 1
  fi
done

echo "========================================"
echo "  AltRaw macOS Packager"
echo "========================================"
echo
echo "DuckDB VSS extension: ${ALCEDO_DUCKDB_VSS_EXTENSION}"
echo "DuckDB FTS extension: ${ALCEDO_DUCKDB_FTS_EXTENSION}"
echo "Update build number: ${resolved_build_number}"
echo

configure_args=(
  --preset "$preset"
  -B "$build_dir"
  "-DCMAKE_INSTALL_PREFIX=${install_dir}"
  "-DALCEDO_MACOS_BUNDLE=ON"
  "-DALCEDO_MACOS_BUNDLE_NAME=${bundle_name}"
  "-DALCEDO_MACOS_PRODUCT_NAME=${product_name}"
  "-DALCEDO_MACOS_CODESIGN_IDENTITY=${codesign_identity}"
  "-DALCEDO_MACOS_CODESIGN_OPTIONS=${codesign_options}"
  "-DALCEDO_MACOS_CODESIGN_TIMESTAMP=${codesign_timestamp}"
  "-DALCEDO_DUCKDB_VSS_EXTENSION=${ALCEDO_DUCKDB_VSS_EXTENSION}"
  "-DALCEDO_DUCKDB_FTS_EXTENSION=${ALCEDO_DUCKDB_FTS_EXTENSION}"
  "-DALCEDO_UPDATE_ALLOW_INSTALL=ON"
  "-DALCEDO_UPDATE_CHANNEL=${channel}"
  "-DALCEDO_BUILD_NUMBER=${resolved_build_number}"
  "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${film_print_resource_dir}"
)
if [[ -n "$qt_prefix" ]]; then
  configure_args+=("-DALCEDO_QT_PREFIX=${qt_prefix}")
fi
if [[ -n "$duckdb_dir" ]]; then
  configure_args+=(
    "-DDUCKDB_INC=${duckdb_dir}"
    "-DDUCKDB_LIB=${duckdb_dir}/libduckdb.dylib"
  )
fi
film_print_verify_args=(--require-film-print-resources)

echo "Configuring CMake with preset '${preset}' ..."
printf '> cmake'
printf ' %q' "${configure_args[@]}"
printf '\n'
cmake "${configure_args[@]}"

echo
echo "Building ..."
build_args=(--build "$build_dir" --parallel "$jobs")
printf '> cmake'
printf ' %q' "${build_args[@]}"
printf '\n'
cmake "${build_args[@]}"

# CPack packages this installed bundle as-is (CPACK_INSTALLED_DIRECTORIES), so start from an
# empty bundle: files left by an earlier install must not reach the packages.
echo
echo "Installing ${bundle_name}.app ..."
echo "Note: Qt deployment uses macdeployqt and can take 10+ minutes on release builds."
rm -rf "${install_dir:?}/${bundle_name}.app"
install_args=(--install "$build_dir" --component Unspecified)
printf '> cmake'
printf ' %q' "${install_args[@]}"
printf '\n'
cmake "${install_args[@]}"

echo
echo "Verifying install tree ..."
verify_args=(
  --install-dir "$install_dir"
  --bundle-name "$bundle_name"
  ${film_print_verify_args[@]+"${film_print_verify_args[@]}"}
)
if [[ "$require_vulkan_assets" -eq 0 ]]; then
  verify_args+=(--skip-vulkan-asset-check)
fi
"${script_dir}/verify_macos_install_tree.sh" "${verify_args[@]}"

echo
echo "Running CPack ..."
package_file_name="$(sed -n 's/^set(CPACK_PACKAGE_FILE_NAME "\(.*\)")$/\1/p' \
  "${build_dir}/CPackConfig.cmake")"
package_dmg="${package_out_dir}/${package_file_name}.dmg"
package_zip="${package_out_dir}/${package_file_name}.zip"
package_commit_file="${package_zip}.commit"

mkdir -p "$package_out_dir"
rm -rf "${package_out_dir}/_CPack_Packages"
rm -f "$package_commit_file"
cpack_args=(--config "${build_dir}/CPackConfig.cmake" -B "$package_out_dir")
printf '> cpack'
printf ' %q' "${cpack_args[@]}"
printf '\n'
cpack "${cpack_args[@]}"

staging_root="${package_out_dir}/_CPack_Packages"
if [[ -d "$staging_root" ]]; then
  echo
  echo "Verifying CPack staging apps ..."
  staged_app_count=0
  while IFS= read -r -d '' staged_app; do
    staged_install_dir="$(dirname "$staged_app")"
    staged_verify_args=(
      --install-dir "$staged_install_dir"
      --bundle-name "$bundle_name"
      --app-name "$product_name"
      ${film_print_verify_args[@]+"${film_print_verify_args[@]}"}
    )
    if [[ "$require_vulkan_assets" -eq 0 ]]; then
      staged_verify_args+=(--skip-vulkan-asset-check)
    fi
    "${script_dir}/verify_macos_install_tree.sh" "${staged_verify_args[@]}"
    staged_app_count=$((staged_app_count + 1))
  done < <(find "$staging_root" -name "${product_name}.app" -type d -print0)
  if [[ "$staged_app_count" -eq 0 ]]; then
    echo "CPack staged no ${product_name}.app under ${staging_root}" >&2
    exit 1
  fi
fi

[[ -f "$package_dmg" ]] || { echo "Expected DMG was not generated: ${package_dmg}" >&2; exit 1; }
[[ -f "$package_zip" ]] || { echo "Expected ZIP was not generated: ${package_zip}" >&2; exit 1; }

package_verify_dir="${package_out_dir}/_package_verify"
rm -rf "$package_verify_dir"
mkdir -p "${package_verify_dir}/zip" "${package_verify_dir}/dmg"
package_verify_args=(--bundle-name "$bundle_name" ${film_print_verify_args[@]+"${film_print_verify_args[@]}"})
if [[ "$require_vulkan_assets" -eq 0 ]]; then
  package_verify_args+=(--skip-vulkan-asset-check)
fi

echo
# The update helpers of 0.3.8 and earlier need ${bundle_name}.app in the ZIP; the verify script
# stops when the ZIP has another app name.
echo "Verifying update ZIP as extracted by the in-app updater ..."
ditto -x -k --sequesterRsrc "$package_zip" "${package_verify_dir}/zip"
"${script_dir}/verify_macos_install_tree.sh" --install-dir "${package_verify_dir}/zip" \
  "${package_verify_args[@]}"

echo
echo "Verifying DMG ..."
hdiutil attach -nobrowse -readonly -mountpoint "${package_verify_dir}/dmg" "$package_dmg" >/dev/null
dmg_verify_status=0
"${script_dir}/verify_macos_install_tree.sh" --install-dir "${package_verify_dir}/dmg" \
  --app-name "$product_name" "${package_verify_args[@]}" || dmg_verify_status=$?
# The verify script runs the app from the DMG. macOS can hold the volume for a few seconds after
# that process exits, and a detach then fails with "Resource busy" (exit 16). Retry, then force.
dmg_detached=0
for _ in {1..10}; do
  if hdiutil detach -quiet "${package_verify_dir}/dmg"; then
    dmg_detached=1
    break
  fi
  sleep 2
done
if [[ "$dmg_detached" -eq 0 ]]; then
  echo "DMG volume is still busy; forcing the detach." >&2
  hdiutil detach -quiet -force "${package_verify_dir}/dmg"
fi
[[ "$dmg_verify_status" -eq 0 ]] || exit "$dmg_verify_status"
rm -rf "$package_verify_dir"

if [[ "$(git -C "$repo_root" rev-parse HEAD)" != "${packaged_commit%-dirty}" ]]; then
  echo "HEAD changed while packaging from ${packaged_commit}; package again." >&2
  exit 1
fi
printf '%s\n' "$packaged_commit" > "$package_commit_file"

echo
echo "========================================"
echo "  Packaging Complete"
echo "========================================"
printf '%s\n' "$package_dmg" "$package_zip"
echo "Packaged commit: ${packaged_commit}"
if [[ "$packaged_commit" == *-dirty ]]; then
  echo "WARNING: the worktree had uncommitted changes. publish_update.py will refuse this package." >&2
fi

# Consume the number only after every packaging and verification step passed.
# A failed run retains the pending value so the retry uses the same identity.
cmake \
  "-DALCEDO_BUILD_NUMBER_MODE=commit" \
  "-DALCEDO_REPO_ROOT=${repo_root}" \
  "-DALCEDO_BUILD_DIR=${build_dir}" \
  "-DALCEDO_BUILD_PLATFORM=macos" \
  -P "$build_number_state_script"
echo
