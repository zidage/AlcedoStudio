#!/usr/bin/env bash
# Prepares an Ubuntu 22.04 computer (or WSL distribution, or container) for the build of the Linux
# AppImage. An AppImage starts on distributions whose glibc is the one of the build computer or a
# later one, so the release AppImage is built on Ubuntu 22.04 (glibc 2.35).
#
# Ubuntu 22.04 has no C++20 compiler with <format>, no Qt 6.9, and older versions of some
# libraries, so the script installs:
#
#   - GCC 13 from ppa:ubuntu-toolchain-r/test, CMake from PyPI, Rust from rustup
#   - the distribution packages that are new enough
#   - the Qt binaries of the Qt Company (aqtinstall) in <qt-dir>/<qt-version>/gcc_64
#   - the other libraries, built from source with the glibc of this computer, in <deps-prefix>
#     (libjpeg-turbo, libwebp, libtiff, LittleCMS, highway, Imath, OpenEXR, OpenColorIO,
#     OpenImageIO, OpenCV, the Vulkan headers, volk, spirv-val), the DuckDB release library,
#     and, for the build of the semantic sidecar, the protoc release program and the ONNX
#     Runtime release library
#   - Slang and VulkanMemoryAllocator (scripts/install_vulkan_tools_linux.sh) in <vulkan-tools-dir>
#   - <deps-prefix>/alcedo-build-env.sh, which names these folders for
#     scripts/package_linux_appimage.sh
#
# Each step writes a file in <deps-prefix>/.alcedo-setup when it is complete, and a second run
# does only the steps that are not complete. Run as root.
#
# Usage: scripts/setup_linux_appimage_build_ubuntu2204.sh [options]
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

deps_prefix="/opt/alcedo-deps"
qt_dir="/opt/Qt"
qt_version="6.9.3"
vulkan_tools_dir="/opt/alcedo-vulkan-tools"
work_dir="/var/tmp/alcedo-deps-build"
download_dir=""
jobs="$(nproc)"

usage() {
  cat <<USAGE
Usage: $0 [options]

Install the build environment of the Linux AppImage on Ubuntu 22.04.

Options:
  --deps-prefix PATH         Prefix of the libraries built from source (default: ${deps_prefix})
  --qt-dir PATH              Folder of the Qt binaries (default: ${qt_dir})
  --qt-version VERSION       Qt version (default: ${qt_version})
  --vulkan-tools-dir PATH    Folder for Slang and VulkanMemoryAllocator
                             (default: ${vulkan_tools_dir})
  --work-dir PATH            Folder for the source and build trees of the libraries
                             (default: ${work_dir})
  --download-dir PATH        Folder for the source archives; an archive that is there with the
                             expected SHA-256 is not downloaded again (default: <work-dir>/archives)
  --jobs N                   Parallel build jobs (default: the processor count)
  -h, --help                 Show this help
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deps-prefix) deps_prefix="$2"; shift 2 ;;
    --qt-dir) qt_dir="$2"; shift 2 ;;
    --qt-version) qt_version="$2"; shift 2 ;;
    --vulkan-tools-dir) vulkan_tools_dir="$2"; shift 2 ;;
    --work-dir) work_dir="$2"; shift 2 ;;
    --download-dir) download_dir="$2"; shift 2 ;;
    --jobs) jobs="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done
[[ -n "$download_dir" ]] || download_dir="${work_dir}/archives"

if [[ "$(id -u)" -ne 0 ]]; then
  echo "Run this script as root: it installs distribution packages." >&2
  exit 1
fi
if ! grep -q '^VERSION_ID="22.04"' /etc/os-release; then
  echo "This script is for Ubuntu 22.04; this computer is:" >&2
  grep '^PRETTY_NAME=' /etc/os-release >&2
  exit 1
fi
if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "This script installs the x86_64 build environment; this computer is $(uname -m)." >&2
  exit 1
fi

# Versions of the libraries built from source: the ones of the build that made the 0.3.8 preview
# AppImage. Each archive has its SHA-256.
libjpeg_turbo_version="3.2.1"
libjpeg_turbo_sha256="6f5819c51649bce2571a23b1b0cd41eae2f57fc3f8908c7ec9e7047efb65ca13"
libwebp_version="1.6.0"
libwebp_sha256="93a852c2b3efafee3723efd4636de855b46f9fe1efddd607e1f42f60fc8f2136"
libtiff_version="4.7.1"
libtiff_sha256="f698d94f3103da8ca7438d84e0344e453fe0ba3b7486e04c5bf7a9a3fabe9b69"
lcms2_version="2.20"
lcms2_sha256="18ff5504fa9cc8a2b1f3591180d90ead16c8a2ea78e530523b46eab70e1ca6b9"
highway_version="1.4.0"
highway_sha256="e72241ac9524bb653ae52ced768b508045d4438726a303f10181a38f764a453c"
imath_version="3.2.3"
imath_sha256="e10c12b3f21f45bf08e09d4215d9c7691368d747beebd840de0b6fefed2df9f8"
openexr_version="3.5.4"
openexr_sha256="cedafe3171176d20baea4e887ceacc74cbe3a5a06fbb30d9f0a394a4416e5f7b"
opencolorio_version="2.6.0"
opencolorio_sha256="784ac37bde5b9c6e5dc15f23d1235bd1452d376cdc03627d6d6dd310f375a735"
openimageio_version="3.2.1.2"
openimageio_sha256="3f4ccfbd9ef40098bcc81bbdcd7f9d4ed97724bb2f4de92daf2310885704404e"
opencv_version="5.1.0"
opencv_sha256="638c1dae7e37e45afea21aa217dc667ad7cf57acc66cdf652c074f1e0e5ad6d2"
vulkan_sdk_version="1.4.363.0"
vulkan_headers_sha256="4a078be12bef21cfebc09d878b77a63cff9d68f899254a0b00d0e37ef73e7f7e"
volk_sha256="1547d8d74395d4048fb3f4a6313da56db626e89b55db238d0d7e8944c8a645f3"
spirv_headers_sha256="5b3a0d099f5c7649e29c0938476c462e71d66ad89a0bde42fa1ba3eb476956c9"
spirv_tools_sha256="e6c83a215538fbfd265ccf398d3877985055df1273dbed73912bd05307664688"
# Rust of the semantic sidecar: the version that rust/puerh_mind/Cargo.toml names for the ort
# crate. With ORT_PREFER_DYNAMIC_LINK, ort-sys 2.0.0-rc.13 puts links to the ONNX Runtime library
# in the Cargo target folder; it finds that folder with the layout of Cargo 1.91, not with the
# layout of a later Cargo.
rust_version="1.91.1"
# protoc for the build of the semantic sidecar (Rust, prost): the release of the protobuf
# submodule.
protoc_version="31.0"
protoc_sha256="24e2ed32060b7c990d5eb00d642fde04869d7f77c6d443f609353f097799dd42"
# ONNX Runtime of the semantic sidecar: the version of the ort crate in rust/puerh_mind/Cargo.toml
# (ort-sys names it in build/download/dist.tsv).
onnxruntime_version="1.28.0"
onnxruntime_sha256="a3e1b79d7bb1bf09696ce675f49e4064e6c81f6202b8225624fff0e93f8d6407"
duckdb_version="1.5.6"
duckdb_library_sha256="b845005f5132a7d8180057c35e14a7626632258782f871a90861b19c1c03841b"
duckdb_cli_sha256="6e89deac1ebbc36eed0291caf8b567b030c7b86ac35998f71854e22b3c5d5e2f"

stamp_dir="${deps_prefix}/.alcedo-setup"
mkdir -p "$stamp_dir" "$work_dir" "$download_dir" "${deps_prefix}/bin" "${deps_prefix}/include" \
  "${deps_prefix}/lib"

step_done() { [[ -f "${stamp_dir}/$1" ]]; }
mark_done() { touch "${stamp_dir}/$1"; }

# fetch URL FILE SHA256: downloads into the download folder when the file with this SHA-256 is not
# there.
fetch() {
  local url="$1" file="${download_dir}/$2" sha256="$3"
  if [[ ! -f "$file" ]] || ! echo "${sha256}  ${file}" | sha256sum -c - >/dev/null 2>&1; then
    echo "Downloading $2 ..."
    curl -fsSL --retry 3 -o "${file}.download" "$url"
    mv "${file}.download" "$file"
  fi
  echo "${sha256}  ${file}" | sha256sum -c - >/dev/null
}

# unpack_source FILE NAME: a new source tree <work-dir>/NAME from a GitHub tag archive.
unpack_source() {
  local file="${download_dir}/$1" name="$2"
  rm -rf "${work_dir:?}/${name}" "${work_dir:?}/${name}-build"
  mkdir -p "${work_dir}/${name}"
  tar -xzf "$file" -C "${work_dir}/${name}" --strip-components=1
}

# build_cmake NAME [configure arguments]: a Release build of <work-dir>/NAME into the prefix.
build_cmake() {
  local name="$1"; shift
  cmake -S "${work_dir}/${name}" -B "${work_dir}/${name}-build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_INSTALL_PREFIX=${deps_prefix}" \
    "-DCMAKE_PREFIX_PATH=${deps_prefix}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    "$@"
  cmake --build "${work_dir}/${name}-build" --parallel "$jobs"
  cmake --install "${work_dir}/${name}-build"
  rm -rf "${work_dir:?}/${name}-build"
}

export DEBIAN_FRONTEND=noninteractive

if ! step_done apt-packages; then
  echo "== Distribution packages =="
  apt-get update
  apt-get install -y --no-install-recommends software-properties-common ca-certificates curl gnupg
  add-apt-repository -y ppa:ubuntu-toolchain-r/test
  apt-get update
  # The compiler and the build tools.
  apt-get install -y --no-install-recommends \
    gcc-13 g++-13 make ninja-build nasm pkg-config git git-lfs python3 python3-pip file binutils \
    patchelf
  # Libraries of Ubuntu 22.04 that the build uses as they are.
  apt-get install -y --no-install-recommends \
    libarchive-dev libxxhash-dev libeigen3-dev zlib1g-dev libglib2.0-dev \
    libpng-dev libdeflate-dev liblzma-dev libzstd-dev libssl-dev
  # Qt needs these to configure (OpenGL, xkbcommon, fontconfig) and linuxdeploy copies the
  # libraries of the Qt platform plugins (xcb, Wayland) from this computer.
  apt-get install -y --no-install-recommends \
    libgl1-mesa-dev libegl1-mesa-dev libxkbcommon-dev libxkbcommon-x11-0 libfontconfig1-dev \
    libfreetype-dev libdbus-1-3 libx11-xcb1 libxcb1 libxcb-cursor0 libxcb-glx0 libxcb-icccm4 \
    libxcb-image0 libxcb-keysyms1 libxcb-randr0 libxcb-render0 libxcb-render-util0 libxcb-shape0 \
    libxcb-shm0 libxcb-sync1 libxcb-util1 libxcb-xfixes0 libxcb-xinput0 libxcb-xkb1 \
    libwayland-client0 libwayland-cursor0 libwayland-egl1
  # aria2c goes into the AppImage. The Vulkan loader and lavapipe run the Vulkan kernel check of
  # the package verification on a computer without a GPU driver for Vulkan 1.3.
  apt-get install -y --no-install-recommends aria2 libvulkan1 mesa-vulkan-drivers vulkan-tools
  python3 -m pip install 'cmake>=3.31,<4' aqtinstall
  mark_done apt-packages
fi

export CC=gcc-13 CXX=g++-13
export PATH="${deps_prefix}/bin:${HOME}/.cargo/bin:${PATH}"

if ! step_done "rust-${rust_version}"; then
  echo "== Rust ${rust_version} =="
  if [[ ! -x "${HOME}/.cargo/bin/rustup" ]]; then
    curl -fsSL --retry 3 -o "${work_dir}/rustup-init.sh" https://sh.rustup.rs
    sh "${work_dir}/rustup-init.sh" -y --profile minimal --default-toolchain "$rust_version"
  fi
  rustup toolchain install "$rust_version" --profile minimal
  rustup default "$rust_version"
  cargo --version
  mark_done "rust-${rust_version}"
fi

qt_prefix="${qt_dir}/${qt_version}/gcc_64"
if ! step_done "qt-${qt_version}"; then
  echo "== Qt ${qt_version} =="
  python3 -m aqt install-qt linux desktop "$qt_version" linux_gcc_64 -O "$qt_dir" \
    -m qtshadertools qtimageformats qtwaylandcompositor
  "${qt_prefix}/bin/qmake" -query QT_VERSION
  mark_done "qt-${qt_version}"
fi

if ! step_done "libjpeg-turbo-${libjpeg_turbo_version}"; then
  echo "== libjpeg-turbo ${libjpeg_turbo_version} =="
  fetch "https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/${libjpeg_turbo_version}.tar.gz" \
    "libjpeg-turbo-${libjpeg_turbo_version}.tar.gz" "$libjpeg_turbo_sha256"
  unpack_source "libjpeg-turbo-${libjpeg_turbo_version}.tar.gz" libjpeg-turbo
  # The libjpeg v8 interface (libjpeg.so.8) is the one of libjpeg of Ubuntu: libtiff of Ubuntu
  # needs libjpeg.so.8, and a process must have one libjpeg only.
  build_cmake libjpeg-turbo -DWITH_JPEG8=ON -DENABLE_STATIC=OFF
  mark_done "libjpeg-turbo-${libjpeg_turbo_version}"
fi

if ! step_done "libwebp-${libwebp_version}"; then
  echo "== libwebp ${libwebp_version} =="
  fetch "https://github.com/webmproject/libwebp/archive/refs/tags/v${libwebp_version}.tar.gz" \
    "libwebp-${libwebp_version}.tar.gz" "$libwebp_sha256"
  unpack_source "libwebp-${libwebp_version}.tar.gz" libwebp
  build_cmake libwebp -DBUILD_SHARED_LIBS=ON -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF \
    -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF \
    -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF \
    -DWEBP_BUILD_EXTRAS=OFF
  mark_done "libwebp-${libwebp_version}"
fi

if ! step_done "libtiff-${libtiff_version}"; then
  echo "== libtiff ${libtiff_version} =="
  fetch "https://download.osgeo.org/libtiff/tiff-${libtiff_version}.tar.gz" \
    "tiff-${libtiff_version}.tar.gz" "$libtiff_sha256"
  unpack_source "tiff-${libtiff_version}.tar.gz" libtiff
  # libtiff of Ubuntu 22.04 is 4.3; OpenImageIO asks for 4.5 or later.
  build_cmake libtiff -DBUILD_SHARED_LIBS=ON -Dtiff-tools=OFF -Dtiff-tests=OFF \
    -Dtiff-contrib=OFF -Dtiff-docs=OFF -Dlerc=OFF -Djbig=OFF
  mark_done "libtiff-${libtiff_version}"
fi

if ! step_done "lcms2-${lcms2_version}"; then
  echo "== LittleCMS ${lcms2_version} =="
  fetch "https://github.com/mm2/Little-CMS/releases/download/lcms${lcms2_version}/lcms2-${lcms2_version}.tar.gz" \
    "lcms2-${lcms2_version}.tar.gz" "$lcms2_sha256"
  unpack_source "lcms2-${lcms2_version}.tar.gz" lcms2
  # LittleCMS of Ubuntu 22.04 is 2.12; the cicp tag that the application reads is in 2.14 and
  # later.
  (
    cd "${work_dir}/lcms2"
    ./configure "--prefix=${deps_prefix}" --libdir="${deps_prefix}/lib" --disable-static \
      --without-jpeg --without-tiff
    make -j "$jobs"
    make install
  )
  mark_done "lcms2-${lcms2_version}"
fi

if ! step_done "highway-${highway_version}"; then
  echo "== highway ${highway_version} =="
  fetch "https://github.com/google/highway/archive/refs/tags/${highway_version}.tar.gz" \
    "highway-${highway_version}.tar.gz" "$highway_sha256"
  unpack_source "highway-${highway_version}.tar.gz" highway
  build_cmake highway -DBUILD_SHARED_LIBS=ON -DBUILD_TESTING=OFF -DHWY_ENABLE_TESTS=OFF \
    -DHWY_ENABLE_EXAMPLES=OFF -DHWY_ENABLE_CONTRIB=OFF
  mark_done "highway-${highway_version}"
fi

if ! step_done "imath-${imath_version}"; then
  echo "== Imath ${imath_version} =="
  fetch "https://github.com/AcademySoftwareFoundation/Imath/archive/refs/tags/v${imath_version}.tar.gz" \
    "imath-${imath_version}.tar.gz" "$imath_sha256"
  unpack_source "imath-${imath_version}.tar.gz" imath
  build_cmake imath -DBUILD_SHARED_LIBS=ON -DBUILD_TESTING=OFF -DPYTHON=OFF
  mark_done "imath-${imath_version}"
fi

if ! step_done "openexr-${openexr_version}"; then
  echo "== OpenEXR ${openexr_version} =="
  fetch "https://github.com/AcademySoftwareFoundation/openexr/archive/refs/tags/v${openexr_version}.tar.gz" \
    "openexr-${openexr_version}.tar.gz" "$openexr_sha256"
  unpack_source "openexr-${openexr_version}.tar.gz" openexr
  build_cmake openexr -DBUILD_SHARED_LIBS=ON -DBUILD_TESTING=OFF -DOPENEXR_BUILD_TOOLS=OFF \
    -DOPENEXR_INSTALL_TOOLS=OFF -DOPENEXR_BUILD_EXAMPLES=OFF -DOPENEXR_INSTALL_DOCS=OFF \
    -DOPENEXR_BUILD_PYTHON=OFF
  mark_done "openexr-${openexr_version}"
fi

if ! step_done "opencolorio-${opencolorio_version}"; then
  echo "== OpenColorIO ${opencolorio_version} =="
  fetch "https://github.com/AcademySoftwareFoundation/OpenColorIO/archive/refs/tags/v${opencolorio_version}.tar.gz" \
    "opencolorio-${opencolorio_version}.tar.gz" "$opencolorio_sha256"
  unpack_source "opencolorio-${opencolorio_version}.tar.gz" opencolorio
  # OpenColorIO builds the small libraries that Ubuntu 22.04 has too old or not at all (expat,
  # yaml-cpp, pystring, minizip-ng) and links them statically.
  build_cmake opencolorio -DBUILD_SHARED_LIBS=ON -DOCIO_INSTALL_EXT_PACKAGES=MISSING \
    -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF \
    -DOCIO_BUILD_PYTHON=OFF -DOCIO_BUILD_DOCS=OFF -DOCIO_BUILD_OPENFX=OFF -DOCIO_BUILD_JAVA=OFF
  mark_done "opencolorio-${opencolorio_version}"
fi

if ! step_done "openimageio-${openimageio_version}"; then
  echo "== OpenImageIO ${openimageio_version} =="
  fetch "https://github.com/AcademySoftwareFoundation/OpenImageIO/archive/refs/tags/v${openimageio_version}.tar.gz" \
    "openimageio-${openimageio_version}.tar.gz" "$openimageio_sha256"
  unpack_source "openimageio-${openimageio_version}.tar.gz" openimageio
  # The application reads and writes JPEG, PNG, TIFF, OpenEXR, and WebP with OpenImageIO. The
  # other format libraries stay out of the build, and so out of the AppImage.
  build_cmake openimageio -DBUILD_SHARED_LIBS=ON -DOpenImageIO_BUILD_MISSING_DEPS=all \
    -DOIIO_BUILD_TOOLS=OFF -DOIIO_BUILD_TESTS=OFF -DBUILD_TESTING=OFF -DBUILD_DOCS=OFF \
    -DINSTALL_DOCS=OFF -DUSE_PYTHON=OFF -DUSE_QT=OFF -DENABLE_Qt5=OFF -DENABLE_Qt6=OFF \
    -DENABLE_OpenCV=OFF -DENABLE_FFmpeg=OFF -DENABLE_LibRaw=OFF -DENABLE_Libheif=OFF \
    -DENABLE_JXL=OFF -DENABLE_OpenJPEG=OFF -DENABLE_openjph=OFF -DENABLE_GIF=OFF \
    -DENABLE_Ptex=OFF -DENABLE_OpenVDB=OFF -DENABLE_DCMTK=OFF -DENABLE_Nuke=OFF \
    -DENABLE_TBB=OFF -DENABLE_Freetype=OFF -DENABLE_BZip2=OFF -DENABLE_libuhdr=OFF \
    -DENABLE_R3DSDK=OFF
  mark_done "openimageio-${openimageio_version}"
fi

if ! step_done "opencv-${opencv_version}"; then
  echo "== OpenCV ${opencv_version} =="
  fetch "https://github.com/opencv/opencv/archive/refs/tags/${opencv_version}.tar.gz" \
    "opencv-${opencv_version}.tar.gz" "$opencv_sha256"
  unpack_source "opencv-${opencv_version}.tar.gz" opencv
  # The application uses core, imgproc, and imgcodecs (JPEG, PNG, TIFF, and WebP).
  build_cmake opencv -DBUILD_SHARED_LIBS=ON -DBUILD_LIST=core,imgproc,imgcodecs \
    -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_opencv_apps=OFF \
    -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF -DBUILD_opencv_python2=OFF -DBUILD_DOCS=OFF \
    -DWITH_OPENCL=OFF -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_GTK=OFF -DWITH_QT=OFF \
    -DWITH_FFMPEG=OFF -DWITH_GSTREAMER=OFF -DWITH_V4L=OFF -DWITH_1394=OFF -DWITH_VA=OFF \
    -DWITH_PROTOBUF=OFF -DWITH_JASPER=OFF -DWITH_OPENJPEG=OFF -DWITH_GDAL=OFF \
    -DWITH_OPENEXR=OFF -DWITH_AVIF=OFF -DWITH_JPEGXL=OFF -DWITH_LAPACK=OFF -DWITH_EIGEN=OFF \
    -DWITH_JPEG=ON -DWITH_PNG=ON -DWITH_TIFF=ON -DWITH_WEBP=ON \
    -DBUILD_JPEG=OFF -DBUILD_PNG=OFF -DBUILD_TIFF=OFF -DBUILD_WEBP=OFF -DBUILD_ZLIB=OFF
  mark_done "opencv-${opencv_version}"
fi

if ! step_done "vulkan-${vulkan_sdk_version}"; then
  echo "== Vulkan headers, volk, and spirv-val ${vulkan_sdk_version} =="
  sdk_tag="vulkan-sdk-${vulkan_sdk_version}"
  fetch "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/${sdk_tag}.tar.gz" \
    "vulkan-headers-${vulkan_sdk_version}.tar.gz" "$vulkan_headers_sha256"
  fetch "https://github.com/zeux/volk/archive/refs/tags/${sdk_tag}.tar.gz" \
    "volk-${vulkan_sdk_version}.tar.gz" "$volk_sha256"
  fetch "https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/${sdk_tag}.tar.gz" \
    "spirv-headers-${vulkan_sdk_version}.tar.gz" "$spirv_headers_sha256"
  fetch "https://github.com/KhronosGroup/SPIRV-Tools/archive/refs/tags/${sdk_tag}.tar.gz" \
    "spirv-tools-${vulkan_sdk_version}.tar.gz" "$spirv_tools_sha256"
  unpack_source "vulkan-headers-${vulkan_sdk_version}.tar.gz" vulkan-headers
  build_cmake vulkan-headers -DVULKAN_HEADERS_ENABLE_MODULE=OFF -DVULKAN_HEADERS_ENABLE_TESTS=OFF
  # volk loads the Vulkan loader at run time. Its package file looks for the loader library, so
  # the prefix has the link name of the loader of Ubuntu.
  ln -sf /usr/lib/x86_64-linux-gnu/libvulkan.so.1 "${deps_prefix}/lib/libvulkan.so"
  unpack_source "volk-${vulkan_sdk_version}.tar.gz" volk
  build_cmake volk -DVOLK_INSTALL=ON -DVOLK_PULL_IN_VULKAN=ON \
    "-DVULKAN_HEADERS_INSTALL_DIR=${deps_prefix}"
  unpack_source "spirv-headers-${vulkan_sdk_version}.tar.gz" spirv-headers
  unpack_source "spirv-tools-${vulkan_sdk_version}.tar.gz" spirv-tools
  cmake -S "${work_dir}/spirv-tools" -B "${work_dir}/spirv-tools-build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release "-DSPIRV-Headers_SOURCE_DIR=${work_dir}/spirv-headers" \
    -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF -DBUILD_SHARED_LIBS=OFF
  cmake --build "${work_dir}/spirv-tools-build" --parallel "$jobs" --target spirv-val
  install -m 755 "${work_dir}/spirv-tools-build/tools/spirv-val" "${deps_prefix}/bin/spirv-val"
  rm -rf "${work_dir:?}/spirv-tools-build"
  "${deps_prefix}/bin/spirv-val" --version
  mark_done "vulkan-${vulkan_sdk_version}"
fi

if ! step_done "duckdb-${duckdb_version}"; then
  echo "== DuckDB ${duckdb_version} =="
  fetch "https://github.com/duckdb/duckdb/releases/download/v${duckdb_version}/libduckdb-linux-amd64.zip" \
    "libduckdb-${duckdb_version}-linux-amd64.zip" "$duckdb_library_sha256"
  fetch "https://github.com/duckdb/duckdb/releases/download/v${duckdb_version}/duckdb_cli-linux-amd64.zip" \
    "duckdb_cli-${duckdb_version}-linux-amd64.zip" "$duckdb_cli_sha256"
  rm -rf "${work_dir:?}/duckdb"
  mkdir -p "${work_dir}/duckdb"
  # Python reads the archives: a minimal distribution has no unzip.
  for archive in "libduckdb-${duckdb_version}-linux-amd64.zip" \
    "duckdb_cli-${duckdb_version}-linux-amd64.zip"; do
    python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' \
      "${download_dir}/${archive}" "${work_dir}/duckdb"
  done
  install -m 644 "${work_dir}/duckdb/duckdb.h" "${work_dir}/duckdb/duckdb.hpp" \
    "${deps_prefix}/include/"
  install -m 755 "${work_dir}/duckdb/libduckdb.so" "${deps_prefix}/lib/libduckdb.so"
  install -m 755 "${work_dir}/duckdb/duckdb" "${deps_prefix}/bin/duckdb"
  "${deps_prefix}/bin/duckdb" --version
  mark_done "duckdb-${duckdb_version}"
fi

if ! step_done "protoc-${protoc_version}"; then
  echo "== protoc ${protoc_version} =="
  fetch "https://github.com/protocolbuffers/protobuf/releases/download/v${protoc_version}/protoc-${protoc_version}-linux-x86_64.zip" \
    "protoc-${protoc_version}-linux-x86_64.zip" "$protoc_sha256"
  # protoc reads its .proto files from ../include of its own folder, so it has its own folder in
  # the prefix.
  rm -rf "${deps_prefix:?}/protoc"
  python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' \
    "${download_dir}/protoc-${protoc_version}-linux-x86_64.zip" "${deps_prefix}/protoc"
  chmod +x "${deps_prefix}/protoc/bin/protoc"
  "${deps_prefix}/protoc/bin/protoc" --version
  mark_done "protoc-${protoc_version}"
fi

if ! step_done "onnxruntime-${onnxruntime_version}"; then
  echo "== ONNX Runtime ${onnxruntime_version} =="
  # The ort crate downloads a static ONNX Runtime that needs glibc 2.38 (__isoc23_strtol), so the
  # sidecar links the release library of the same ONNX Runtime version, which needs glibc 2.28:
  # ORT_LIB_LOCATION and ORT_PREFER_DYNAMIC_LINK in alcedo-build-env.sh.
  fetch "https://github.com/microsoft/onnxruntime/releases/download/v${onnxruntime_version}/onnxruntime-linux-x64-${onnxruntime_version}.tgz" \
    "onnxruntime-linux-x64-${onnxruntime_version}.tgz" "$onnxruntime_sha256"
  rm -rf "${deps_prefix:?}/onnxruntime"
  mkdir -p "${deps_prefix}/onnxruntime"
  tar -xzf "${download_dir}/onnxruntime-linux-x64-${onnxruntime_version}.tgz" \
    -C "${deps_prefix}/onnxruntime" --strip-components=1
  # linuxdeploy finds the library of alcedo_mind in <deps-prefix>/lib.
  ln -sf "../onnxruntime/lib/libonnxruntime.so.${onnxruntime_version}" \
    "${deps_prefix}/lib/libonnxruntime.so.1"
  mark_done "onnxruntime-${onnxruntime_version}"
fi

if ! step_done vulkan-tools; then
  echo "== Slang and VulkanMemoryAllocator =="
  "${script_dir}/install_vulkan_tools_linux.sh" "$vulkan_tools_dir"
  mark_done vulkan-tools
fi

env_file="${deps_prefix}/alcedo-build-env.sh"
cat >"$env_file" <<ENV
# Written by scripts/setup_linux_appimage_build_ubuntu2204.sh. Read this file in the shell that
# runs scripts/package_linux_appimage.sh:  . ${env_file}
export CC=gcc-13
export CXX=g++-13
export PATH="${deps_prefix}/bin:\${HOME}/.cargo/bin:\${PATH}"
export ALCEDO_QT_PREFIX="${qt_prefix}"
export ALCEDO_DEPS_PREFIX="${deps_prefix}"
export ALCEDO_VULKAN_TOOLS_DIR="${vulkan_tools_dir}"
export PROTOC="${deps_prefix}/protoc/bin/protoc"
export ORT_LIB_LOCATION="${deps_prefix}/onnxruntime/lib"
export ORT_PREFER_DYNAMIC_LINK=1
ENV

echo
echo "The build environment is complete."
echo "  Qt:                 ${qt_prefix}"
echo "  Dependency prefix:  ${deps_prefix}"
echo "  Vulkan tools:       ${vulkan_tools_dir}"
echo "Read ${env_file} in the build shell, then run scripts/package_linux_appimage.sh."
