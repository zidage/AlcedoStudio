#!/usr/bin/env bash
# Builds the Linux x86_64 AppImage of AltRaw: Vulkan compute with Qt Quick on Vulkan
# (preset linux_release). The AppImage has the Qt libraries, the QML modules, the Qt plugins, and
# the other shared libraries of the build computer; the Vulkan loader and the GPU driver come from
# the computer of the user.
#
# The AppImage starts on distributions whose glibc is the one of the build computer or a later
# one. The release AppImage is built on Ubuntu 22.04 (glibc 2.35):
# scripts/setup_linux_appimage_build_ubuntu2204.sh prepares that build computer.
#
# The C++ runtime of the compiler (libstdc++, libgcc_s) is in usr/optional/gcc-runtime of the
# AppImage, a folder that no run path names. AppRun puts the folder on LD_LIBRARY_PATH only when
# its libstdc++ is newer than the one of the computer of the user: an older distribution gets the
# runtime that the programs need, and a newer distribution keeps its own runtime, which its
# Vulkan driver needs.
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/.." && pwd)"

preset="linux_release"
build_dir="${repo_root}/build/linux-release"
package_out_dir="${repo_root}/build/linux-release/package"
tools_dir="${repo_root}/build/linux-release/appimage-tools"
vulkan_tools_dir="${ALCEDO_VULKAN_TOOLS_DIR:-}"
qt_prefix="${ALCEDO_QT_PREFIX:-}"
deps_prefix="${ALCEDO_DEPS_PREFIX:-}"
max_glibc="${ALCEDO_APPIMAGE_MAX_GLIBC:-}"
film_print_resource_dir="${ALCEDO_FILM_PRINT_RESOURCE_DIR:-}"
aria2c_binary="${ALCEDO_ARIA2C_BINARY:-}"
jobs="$(nproc)"
skip_build=0

usage() {
  cat <<USAGE
Usage: $0 [options]

Build and package the Linux AltRaw AppImage.

Options:
  --build-dir PATH           Build directory (default: build/linux-release)
  --package-out-dir PATH     Output directory (default: build/linux-release/package)
  --tools-dir PATH           Folder for linuxdeploy and its Qt plugin
                             (default: build/linux-release/appimage-tools)
  --vulkan-tools-dir PATH    Folder of scripts/install_vulkan_tools_linux.sh
                             (or set ALCEDO_VULKAN_TOOLS_DIR)
  --qt-prefix PATH           Qt installation that the build and the package use, for example
                             /opt/Qt/6.9.3/gcc_64 (or set ALCEDO_QT_PREFIX; default: Qt of the
                             distribution)
  --deps-prefix PATH         Prefix of libraries built from source, searched before the
                             distribution packages (or set ALCEDO_DEPS_PREFIX)
  --max-glibc VERSION        Newest glibc version that a file of the AppImage can need, for
                             example 2.35 (or set ALCEDO_APPIMAGE_MAX_GLIBC; default: the glibc
                             version of this computer)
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
    --qt-prefix) qt_prefix="$2"; shift 2 ;;
    --deps-prefix) deps_prefix="$2"; shift 2 ;;
    --max-glibc) max_glibc="$2"; shift 2 ;;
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
for prefix in "$qt_prefix" "$deps_prefix"; do
  if [[ -n "$prefix" && ! -d "$prefix" ]]; then
    echo "The prefix does not exist: ${prefix}" >&2
    exit 2
  fi
done
if [[ -n "$qt_prefix" && ! -x "${qt_prefix}/bin/qmake" ]]; then
  echo "No bin/qmake in the Qt prefix: ${qt_prefix}" >&2
  exit 2
fi
if [[ -z "$max_glibc" ]]; then
  max_glibc="$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)"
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
echo "  AltRaw Linux AppImage Packager"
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
  # Qt first, then the libraries built from source, then the distribution packages.
  prefix_path="${qt_prefix}${qt_prefix:+${deps_prefix:+;}}${deps_prefix}"
  if [[ -n "$prefix_path" ]]; then
    configure_args+=("-DCMAKE_PREFIX_PATH=${prefix_path}")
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

# A link to a file outside the AppDir has no target on the computer of a user. The install step
# copies such links when a library of the semantic sidecar is a link in the Cargo target folder
# (ONNX Runtime with ORT_PREFER_DYNAMIC_LINK); linuxdeploy copies the library itself to usr/lib.
while IFS= read -r -d '' link; do
  echo "Removing the link to a file outside the AppDir: ${link#"$app_dir"/} -> $(readlink "$link")"
  rm "$link"
done < <(find "$app_dir" -type l -lname '/*' -print0)

desktop_file="${app_dir}/usr/share/applications/alcedo-studio.desktop"
mkdir -p "$(dirname "$desktop_file")"
cat >"$desktop_file" <<DESKTOP
[Desktop Entry]
Type=Application
Name=AltRaw
Comment=RAW photo editor and library
Exec=alcedo_main %F
Icon=alcedo-studio
Categories=Graphics;Photography;
Terminal=false
StartupWMClass=alcedo_main
DESKTOP
# The hand-made PNG of each size of the Porcelain package (16 to 32 px are drawn for their size),
# so desktops do not scale one large image down.
for icon_size in 16 24 32 48 64 128 256 512; do
  icon_dir="${app_dir}/usr/share/icons/hicolor/${icon_size}x${icon_size}/apps"
  mkdir -p "$icon_dir"
  cp "${repo_root}/altraw/src/config/ICON/AltRaw-Porcelain/PNG/AltRaw-${icon_size}.png" \
    "${icon_dir}/alcedo-studio.png"
done
# linuxdeploy takes the AppImage icon (.DirIcon) from this file.
icon_file="${app_dir}/usr/share/icons/hicolor/512x512/apps/alcedo-studio.png"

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
package_name="AltRaw-${version}-Linux-x86_64.AppImage"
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
# AppRun of the AltRaw AppImage (scripts/package_linux_appimage.sh).
here="$(dirname "$(readlink -f "$0")")"

# The C++ runtime of the build compiler is in usr/optional/gcc-runtime. It goes on
# LD_LIBRARY_PATH only when its libstdc++ is newer than the one of this computer. On a computer
# with a newer libstdc++ the programs use that one, as the Vulkan driver of the computer needs.
gcc_runtime_dir="${here}/usr/optional/gcc-runtime"
# newest_glibcxx FILE: the N of the newest GLIBCXX_3.4.N version in a libstdc++ file.
newest_glibcxx() {
  grep -ao 'GLIBCXX_3\.4\.[0-9]*' "$1" 2>/dev/null | cut -d. -f3 | sort -n | tail -n 1
}
system_libstdcxx="$( (/sbin/ldconfig -p || ldconfig -p) 2>/dev/null |
  sed -n 's/^[[:space:]]*libstdc++\.so\.6 (libc6,x86-64) => //p' | head -n 1)"
bundled_glibcxx="$(newest_glibcxx "${gcc_runtime_dir}/libstdc++.so.6")"
system_glibcxx=""
if [ -n "$system_libstdcxx" ]; then
  system_glibcxx="$(newest_glibcxx "$system_libstdcxx")"
fi
gcc_runtime=system
if [ -n "$bundled_glibcxx" ] && [ "${system_glibcxx:-0}" -lt "$bundled_glibcxx" ]; then
  gcc_runtime=bundled
  LD_LIBRARY_PATH="${gcc_runtime_dir}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
  export LD_LIBRARY_PATH
fi
# ALCEDO_APPRUN_REPORT=1 prints the selection and starts no program.
if [ -n "${ALCEDO_APPRUN_REPORT:-}" ]; then
  echo "gcc_runtime=${gcc_runtime} bundled_glibcxx=3.4.${bundled_glibcxx} system_glibcxx=3.4.${system_glibcxx:-unknown} system_libstdcxx=${system_libstdcxx:-unknown}"
  exit 0
fi

# The AppImage starts alcedo_main. Through a link with the name of a command line program
# (ln -s AltRaw.AppImage alcedo-cli), it starts that program. The AppImage runtime gives the
# name of the link in ARGV0.
program="$(basename "${ARGV0:-$0}")"
case "$program" in
  alcedo-cli|alcedo-gpu-check|aria2c) ;;
  *) program=alcedo_main ;;
esac
exec "${here}/usr/bin/${program}" "$@"
APPRUN
chmod +x "$apprun_file"

# The C++ runtime of the build compiler. linuxdeploy leaves libstdc++ and libgcc_s out of an
# AppImage, and usr/optional is not a folder that it reads.
cxx_compiler="$(cache_value CMAKE_CXX_COMPILER)"
gcc_runtime_dir="${app_dir}/usr/optional/gcc-runtime"
mkdir -p "$gcc_runtime_dir"
for runtime_library in libstdc++.so.6 libgcc_s.so.1; do
  runtime_library_file="$(readlink -f "$("$cxx_compiler" -print-file-name="$runtime_library")")"
  if [[ ! -f "$runtime_library_file" ]]; then
    echo "The compiler ${cxx_compiler} has no ${runtime_library}." >&2
    exit 1
  fi
  install -m 755 "$runtime_library_file" "${gcc_runtime_dir}/${runtime_library}"
done
deploy_args=(--appdir "$app_dir" --desktop-file "$desktop_file" --icon-file "$icon_file"
  --custom-apprun "$apprun_file" --plugin qt --output appimage)
for executable in alcedo_main alcedo-cli alcedo-gpu-check alcedo_mind alcedo_update_installer \
  aria2c; do
  if [[ -x "${app_dir}/usr/bin/${executable}" ]]; then
    deploy_args+=(--executable "${app_dir}/usr/bin/${executable}")
  fi
done
if [[ -n "$qt_prefix" ]]; then
  qmake_path="${qt_prefix}/bin/qmake"
else
  qmake_path="$(command -v qmake6 || command -v qmake)"
fi
qt_plugin_dir="$("$qmake_path" -query QT_INSTALL_PLUGINS)"
# xcb is the default of the Qt plugin of linuxdeploy. Wayland for Wayland sessions (one plugin
# file or more, by the Qt version); offscreen for the package verification, which opens no window.
extra_platform_plugins="libqoffscreen.so"
for wayland_plugin in "${qt_plugin_dir}"/platforms/libqwayland*.so; do
  [[ -f "$wayland_plugin" ]] || { echo "Qt has no Wayland platform plugin in ${qt_plugin_dir}/platforms." >&2; exit 1; }
  extra_platform_plugins+=";$(basename "$wayland_plugin")"
done
# Qt loads OpenSSL at run time for HTTPS when its TLS plugin does not link it (the Qt binaries of
# the Qt Company). A distribution with another OpenSSL major version has no file with the name
# that Qt loads, so the OpenSSL libraries of the build computer go into the AppImage.
openssl_backend="${qt_plugin_dir}/tls/libqopensslbackend.so"
if [[ -f "$openssl_backend" ]] && ! readelf -d "$openssl_backend" | grep -q 'NEEDED.*libssl'; then
  for openssl_library in libssl.so.3 libcrypto.so.3; do
    openssl_library_file="$(/sbin/ldconfig -p |
      sed -n "s/^[[:space:]]*${openssl_library} (libc6,x86-64) => //p" | head -n 1)"
    if [[ -z "$openssl_library_file" ]]; then
      echo "Qt loads OpenSSL 3 at run time, and this computer has no ${openssl_library}." >&2
      exit 1
    fi
    deploy_args+=(--library "$openssl_library_file")
  done
fi
# The shared libraries that the build makes (lensfun) are in the build tree, not in a system
# folder: linuxdeploy finds them through LD_LIBRARY_PATH.
build_library_dirs="$(find "$build_dir" -path "$app_dir" -prune -o -type f -name 'lib*.so*' -print |
  xargs -r -n1 dirname | sort -u | paste -sd: -)"
echo "Running linuxdeploy ..."
(
  cd "$package_out_dir"
  # The libraries of the Qt prefix and of the dependency prefix are found the same way.
  export LD_LIBRARY_PATH="${build_library_dirs}${qt_prefix:+:${qt_prefix}/lib}${deps_prefix:+:${deps_prefix}/lib}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
  export APPIMAGE_EXTRACT_AND_RUN=1
  # The strip of linuxdeploy is older than the linker of a current distribution and stops on its
  # .relr.dyn sections. The release build has no debug information to remove.
  export NO_STRIP=1
  export PATH="${tools_dir}:${PATH}"
  export QMAKE="$qmake_path"
  export QML_SOURCES_PATHS="${repo_root}/altraw/src/ui/alcedo_main/qml"
  export EXTRA_PLATFORM_PLUGINS="$extra_platform_plugins"
  # svg: the SVG icon engine. A linker with --as-needed (the default of Ubuntu) leaves libQt6Svg
  # out of the executables, and then the Qt plugin of linuxdeploy does not see the module.
  export EXTRA_QT_MODULES="svg;waylandcompositor"
  export LINUXDEPLOY_OUTPUT_VERSION="$version"
  export OUTPUT="$package_name"
  "${tools_dir}/linuxdeploy-x86_64.AppImage" "${deploy_args[@]}"
)
[[ -f "$package_file" ]] || { echo "Expected AppImage was not generated: ${package_file}" >&2; exit 1; }

echo "Verifying the AppImage ..."
"${script_dir}/verify_linux_appimage.sh" --appimage "$package_file" --max-glibc "$max_glibc"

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
