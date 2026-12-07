#!/usr/bin/env bash
# Builds the Linux x86_64 AppImage of Alcedo Studio: Vulkan compute with Qt Quick on Vulkan
# (preset linux_release). The AppImage has the Qt libraries, the QML modules, the Qt plugins, and
# the other shared libraries of the build computer; the Vulkan loader and the GPU driver come from
# the computer of the user.
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/.." && pwd)"

preset="linux_release"
build_dir="${repo_root}/build/linux-release"
package_out_dir="${repo_root}/build/linux-release/package"
tools_dir="${repo_root}/build/linux-release/appimage-tools"
vulkan_tools_dir="${ALCEDO_VULKAN_TOOLS_DIR:-}"
film_print_resource_dir="${ALCEDO_FILM_PRINT_RESOURCE_DIR:-}"
aria2c_binary="${ALCEDO_ARIA2C_BINARY:-}"
jobs="$(nproc)"
skip_build=0

usage() {
  cat <<USAGE
Usage: $0 [options]

Build and package the Linux Alcedo Studio AppImage.

Options:
  --build-dir PATH           Build directory (default: build/linux-release)
  --package-out-dir PATH     Output directory (default: build/linux-release/package)
  --tools-dir PATH           Folder for linuxdeploy and its Qt plugin
                             (default: build/linux-release/appimage-tools)
  --vulkan-tools-dir PATH    Folder of scripts/install_vulkan_tools_linux.sh
                             (or set ALCEDO_VULKAN_TOOLS_DIR)
  --film-print-resource-dir PATH
                             Film print resources (or set ALCEDO_FILM_PRINT_RESOURCE_DIR, or the
                             directory of the CMake cache of the build directory)
  --aria2c PATH              aria2c for the model downloads (or set ALCEDO_ARIA2C_BINARY;
                             default: aria2c of PATH)
  --jobs N                   Parallel build jobs (default: the processor count)
  --skip-build               Package the build directory as it is
  -h, --help                 Show this help
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir) build_dir="$2"; shift 2 ;;
    --package-out-dir) package_out_dir="$2"; shift 2 ;;
    --tools-dir) tools_dir="$2"; shift 2 ;;
    --vulkan-tools-dir) vulkan_tools_dir="$2"; shift 2 ;;
    --film-print-resource-dir) film_print_resource_dir="$2"; shift 2 ;;
    --aria2c) aria2c_binary="$2"; shift 2 ;;
    --jobs) jobs="$2"; shift 2 ;;
    --skip-build) skip_build=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

cache_value() {
  sed -n "s/^$1:[A-Z]*=\\(.*\\)\$/\\1/p" "${build_dir}/CMakeCache.txt" 2>/dev/null | head -n1
}
if [[ -z "$film_print_resource_dir" ]]; then
  film_print_resource_dir="$(cache_value ALCEDO_FILM_PRINT_RESOURCE_DIR)"
fi
if [[ -z "$film_print_resource_dir" ]]; then
  echo "Film print resources are required: pass --film-print-resource-dir DIR or set ALCEDO_FILM_PRINT_RESOURCE_DIR." >&2
  exit 2
fi
if [[ -z "$vulkan_tools_dir" ]]; then
  vulkan_tools_dir="$(cache_value ALCEDO_VULKAN_TOOLS_DIR)"
fi
# The application starts aria2c from its own folder for the model downloads. aria2 has no Linux
# release file, so the package takes aria2c of the build computer, and linuxdeploy copies its
# shared libraries.
if [[ -z "$aria2c_binary" ]]; then
  aria2c_binary="$(command -v aria2c || true)"
fi
if [[ -z "$aria2c_binary" || ! -x "$aria2c_binary" ]]; then
  echo "aria2c is required: install aria2, or pass --aria2c PATH or set ALCEDO_ARIA2C_BINARY." >&2
  exit 2
fi
aria2c_binary="$(readlink -f "$aria2c_binary")"
cmake "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${film_print_resource_dir}" \
  -P "${script_dir}/cmake/verify_film_print_resources.cmake"

packaged_commit="$(git -C "$repo_root" rev-parse HEAD)"
if [[ -n "$(git -C "$repo_root" status --porcelain)" ]]; then
  packaged_commit="${packaged_commit}-dirty"
fi

echo "========================================"
echo "  Alcedo Studio Linux AppImage Packager"
echo "========================================"

if [[ "$skip_build" -eq 0 ]]; then
  configure_args=(
    --preset "$preset"
    -B "$build_dir"
    "-DALCEDO_FILM_PRINT_RESOURCE_DIR=${film_print_resource_dir}"
    "-DALCEDO_ARIA2C_BINARY=${aria2c_binary}"
  )
  if [[ -n "$vulkan_tools_dir" ]]; then
    configure_args+=("-DALCEDO_VULKAN_TOOLS_DIR=${vulkan_tools_dir}")
  fi
  echo "Configuring CMake with preset '${preset}' ..."
  cmake "${configure_args[@]}"
  echo "Building ..."
  cmake --build "$build_dir" --parallel "$jobs"
fi

version="$(cache_value CMAKE_PROJECT_VERSION)"
if [[ -z "$version" ]]; then
  echo "Cannot read CMAKE_PROJECT_VERSION from ${build_dir}/CMakeCache.txt" >&2
  exit 1
fi

# The AppDir starts empty: files of an earlier package must not reach this one.
app_dir="${build_dir}/AppDir"
rm -rf "$app_dir"
echo "Installing into ${app_dir} ..."
cmake --install "$build_dir" --prefix "${app_dir}/usr" --component Unspecified

desktop_file="${app_dir}/usr/share/applications/alcedo-studio.desktop"
icon_file="${app_dir}/usr/share/icons/hicolor/512x512/apps/alcedo-studio.png"
mkdir -p "$(dirname "$desktop_file")" "$(dirname "$icon_file")"
cat >"$desktop_file" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Alcedo Studio
Comment=RAW photo editor and library
Exec=alcedo_main %F
Icon=alcedo-studio
Categories=Graphics;Photography;
Terminal=false
StartupWMClass=alcedo_main
DESKTOP
cp "${repo_root}/alcedo_studio/src/config/ICON/generated/icon.png" "$icon_file"

mkdir -p "$tools_dir"
fetch_tool() {
  local name="$1" url="$2"
  if [[ ! -x "${tools_dir}/${name}" ]]; then
    echo "Downloading ${name} ..."
    curl -fsSL --retry 3 -o "${tools_dir}/${name}.download" "$url"
    mv "${tools_dir}/${name}.download" "${tools_dir}/${name}"
    chmod +x "${tools_dir}/${name}"
  fi
}
fetch_tool linuxdeploy-x86_64.AppImage \
  https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
fetch_tool linuxdeploy-plugin-qt-x86_64.AppImage \
  https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage

mkdir -p "$package_out_dir"
package_name="AlcedoStudio-${version}-Linux-x86_64.AppImage"
package_file="${package_out_dir}/${package_name}"
rm -f "$package_file" "${package_file}.commit"

# linuxdeploy copies the shared libraries of each executable, and its Qt plugin copies the Qt
# plugins and the QML modules that the QML sources import. The tools are AppImages themselves;
# APPIMAGE_EXTRACT_AND_RUN runs them without FUSE (containers, WSL).
# AppRun starts the executable by its real path. Through a link named AppRun in the AppDir root,
# Qt takes the AppDir root as the application folder and does not find usr/bin/qt.conf, so no
# platform plugin loads.
apprun_file="${build_dir}/AppRun"
cat >"$apprun_file" <<'APPRUN'
#!/bin/sh
here="$(dirname "$(readlink -f "$0")")"
exec "${here}/usr/bin/alcedo_main" "$@"
APPRUN
chmod +x "$apprun_file"
deploy_args=(--appdir "$app_dir" --desktop-file "$desktop_file" --icon-file "$icon_file"
  --custom-apprun "$apprun_file" --plugin qt --output appimage)
for executable in alcedo_main alcedo-cli alcedo-gpu-check alcedo_mind alcedo_update_installer \
  aria2c; do
  if [[ -x "${app_dir}/usr/bin/${executable}" ]]; then
    deploy_args+=(--executable "${app_dir}/usr/bin/${executable}")
  fi
done
qmake_path="$(command -v qmake6 || command -v qmake)"
# The shared libraries that the build makes (lensfun) are in the build tree, not in a system
# folder: linuxdeploy finds them through LD_LIBRARY_PATH.
build_library_dirs="$(find "$build_dir" -path "$app_dir" -prune -o -type f -name 'lib*.so*' -print |
  xargs -r -n1 dirname | sort -u | paste -sd: -)"
echo "Running linuxdeploy ..."
(
  cd "$package_out_dir"
  export LD_LIBRARY_PATH="${build_library_dirs}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
  export APPIMAGE_EXTRACT_AND_RUN=1
  # The strip of linuxdeploy is older than the linker of a current distribution and stops on its
  # .relr.dyn sections. The release build has no debug information to remove.
  export NO_STRIP=1
  export PATH="${tools_dir}:${PATH}"
  export QMAKE="$qmake_path"
  export QML_SOURCES_PATHS="${repo_root}/alcedo_studio/src/ui/alcedo_main/qml"
  # xcb is the default of the Qt plugin. Wayland for Wayland sessions; offscreen for the package
  # verification, which opens no window.
  export EXTRA_PLATFORM_PLUGINS="libqwayland.so;libqoffscreen.so"
  export EXTRA_QT_MODULES="waylandcompositor"
  export LINUXDEPLOY_OUTPUT_VERSION="$version"
  export OUTPUT="$package_name"
  "${tools_dir}/linuxdeploy-x86_64.AppImage" "${deploy_args[@]}"
)
[[ -f "$package_file" ]] || { echo "Expected AppImage was not generated: ${package_file}" >&2; exit 1; }

echo "Verifying the AppImage ..."
"${script_dir}/verify_linux_appimage.sh" --appimage "$package_file"

if [[ "$(git -C "$repo_root" rev-parse HEAD)" != "${packaged_commit%-dirty}" ]]; then
  echo "HEAD changed while packaging from ${packaged_commit}; package again." >&2
  exit 1
fi
printf '%s\n' "$packaged_commit" > "${package_file}.commit"

echo
echo "========================================"
echo "  Packaging Complete"
echo "========================================"
ls -l "$package_file"
echo "Packaged commit: ${packaged_commit}"
