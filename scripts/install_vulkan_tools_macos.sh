#!/usr/bin/env bash
# Installs the build tools of the Vulkan backend on macOS that Homebrew does not have (#1036,
# phase VK24): Slang (slangc) and VulkanMemoryAllocator, in the layout that the root CMakeLists.txt
# reads through ALCEDO_VULKAN_TOOLS_DIR:
#
#   <dir>/slang/bin/slangc
#   <dir>/vma/include/vma/vk_mem_alloc.h
#   <dir>/vma/share/cmake/VulkanMemoryAllocator/VulkanMemoryAllocatorConfig.cmake
#
# The other tools come from Homebrew: brew install vulkan-volk vulkan-headers vulkan-loader
# molten-vk spirv-tools (vulkan-validationlayers for debug builds).
#
# Usage: scripts/install_vulkan_tools_macos.sh <dir>
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 <dir>" >&2
  exit 2
fi
tools_dir="$1"

# Slang of VX1 (plan section 9.1). The Apple silicon archive only: the product targets arm64.
slang_version="2025.17.2"
slang_sha256="89644948b864da9487a25cccde5ef54fbbd4a782ae21f244c76ed51eb51728b4"
vma_version="3.3.0"
vma_sha256="c4f6bbe6b5a45c2eb610ca9d231158e313086d5b1a40c9922cb42b597419b14e"

if [[ "$(uname -m)" != "arm64" ]]; then
  echo "This script installs the arm64 Slang release; this Mac is $(uname -m)." >&2
  exit 1
fi

download_dir="$(mktemp -d)"
trap 'rm -rf "$download_dir"' EXIT

fetch() {
  local url="$1" file="$2" sha256="$3"
  curl -fsSL --retry 3 -o "${download_dir}/${file}" "$url"
  echo "${sha256}  ${download_dir}/${file}" | shasum -a 256 -c - >/dev/null
}

fetch "https://github.com/shader-slang/slang/releases/download/v${slang_version}/slang-${slang_version}-macos-aarch64.zip" \
  slang.zip "$slang_sha256"
fetch "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v${vma_version}.tar.gz" \
  vma.tar.gz "$vma_sha256"

mkdir -p "$tools_dir"
rm -rf "${tools_dir}/slang" "${tools_dir}/vma"
unzip -q "${download_dir}/slang.zip" -d "${tools_dir}/slang"

# The vcpkg layout of VMA, which the Windows build uses: <vma/vk_mem_alloc.h> and the target
# GPUOpen::VulkanMemoryAllocator.
tar -xzf "${download_dir}/vma.tar.gz" -C "$download_dir"
mkdir -p "${tools_dir}/vma/include/vma" "${tools_dir}/vma/share/cmake/VulkanMemoryAllocator"
cp "${download_dir}/VulkanMemoryAllocator-${vma_version}/include/vk_mem_alloc.h" \
  "${tools_dir}/vma/include/vma/vk_mem_alloc.h"
cp "${download_dir}/VulkanMemoryAllocator-${vma_version}/LICENSE.txt" "${tools_dir}/vma/LICENSE.txt"
cat >"${tools_dir}/vma/share/cmake/VulkanMemoryAllocator/VulkanMemoryAllocatorConfig.cmake" <<'CONFIG'
# VulkanMemoryAllocator (header only), written by scripts/install_vulkan_tools_macos.sh.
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
