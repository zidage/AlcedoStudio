#!/usr/bin/env bash
# Installs the build tools of the Vulkan backend on Linux that distributions do not package in one
# form (#1036): Slang (slangc) and VulkanMemoryAllocator, in the layout that the root
# CMakeLists.txt reads through ALCEDO_VULKAN_TOOLS_DIR:
#
#   <dir>/slang/bin/slangc
#   <dir>/vma/include/vma/vk_mem_alloc.h
#   <dir>/vma/share/cmake/VulkanMemoryAllocator/VulkanMemoryAllocatorConfig.cmake
#
# The other tools come from the distribution: volk, the Vulkan headers, the Vulkan loader, and
# spirv-val (Arch: volk vulkan-headers vulkan-icd-loader spirv-tools).
#
# Usage: scripts/install_vulkan_tools_linux.sh <dir>
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 <dir>" >&2
  exit 2
fi
tools_dir="$1"

# Slang of VX1 (plan section 9.1), the x86_64 archive.
slang_version="2025.17.2"
slang_sha256="58cc665f00bb2f385fd8d8c513dc492e3d618edaefa295f47f19502b7443c986"
vma_version="3.3.0"
vma_sha256="c4f6bbe6b5a45c2eb610ca9d231158e313086d5b1a40c9922cb42b597419b14e"

if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "This script installs the x86_64 Slang release; this computer is $(uname -m)." >&2
  exit 1
fi

download_dir="$(mktemp -d)"
trap 'rm -rf "$download_dir"' EXIT

fetch() {
  local url="$1" file="$2" sha256="$3"
  curl -fsSL --retry 3 -o "${download_dir}/${file}" "$url"
  echo "${sha256}  ${download_dir}/${file}" | sha256sum -c - >/dev/null
}

fetch "https://github.com/shader-slang/slang/releases/download/v${slang_version}/slang-${slang_version}-linux-x86_64.zip" \
  slang.zip "$slang_sha256"
fetch "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v${vma_version}.tar.gz" \
  vma.tar.gz "$vma_sha256"

mkdir -p "$tools_dir"
rm -rf "${tools_dir}/slang" "${tools_dir}/vma"
# Python reads the archive: a minimal distribution has no unzip.
python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' \
  "${download_dir}/slang.zip" "${tools_dir}/slang"
chmod +x "${tools_dir}/slang/bin/"*

# The vcpkg layout of VMA, which the Windows build uses: <vma/vk_mem_alloc.h> and the target
# GPUOpen::VulkanMemoryAllocator.
tar -xzf "${download_dir}/vma.tar.gz" -C "$download_dir"
mkdir -p "${tools_dir}/vma/include/vma" "${tools_dir}/vma/share/cmake/VulkanMemoryAllocator"
cp "${download_dir}/VulkanMemoryAllocator-${vma_version}/include/vk_mem_alloc.h" \
  "${tools_dir}/vma/include/vma/vk_mem_alloc.h"
cp "${download_dir}/VulkanMemoryAllocator-${vma_version}/LICENSE.txt" "${tools_dir}/vma/LICENSE.txt"
cat >"${tools_dir}/vma/share/cmake/VulkanMemoryAllocator/VulkanMemoryAllocatorConfig.cmake" <<'CONFIG'
# VulkanMemoryAllocator (header only), written by scripts/install_vulkan_tools_linux.sh.
if(NOT TARGET GPUOpen::VulkanMemoryAllocator)
    get_filename_component(_vma_prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    add_library(GPUOpen::VulkanMemoryAllocator INTERFACE IMPORTED)
    set_target_properties(GPUOpen::VulkanMemoryAllocator PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_vma_prefix}/include")
    unset(_vma_prefix)
endif()
CONFIG
cat >"${tools_dir}/vma/share/cmake/VulkanMemoryAllocator/VulkanMemoryAllocatorConfigVersion.cmake" <<CONFIG
set(PACKAGE_VERSION "${vma_version}")
if(PACKAGE_FIND_VERSION VERSION_GREATER PACKAGE_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
endif()
CONFIG

"${tools_dir}/slang/bin/slangc" -v
echo "Vulkan tools in ${tools_dir}; configure with -DALCEDO_VULKAN_TOOLS_DIR=${tools_dir}"
