# Build from Source / 源码构建指南

This guide is synced with the current top-level `CMakeLists.txt` and `CMakePresets.json`.  
本指南已与当前顶层 `CMakeLists.txt` 和 `CMakePresets.json` 对齐。

## 1) Prerequisites / 前置要求

| English | 中文 |
| --- | --- |
| Windows 10/11 x64 (MSVC), macOS 13.3+ on Apple Silicon, or Linux. Each platform builds the Vulkan backend, the only GPU backend. | Windows 10/11 x64（MSVC）、Apple Silicon 上的 macOS 13.3+ 或 Linux。每个平台都构建 Vulkan 后端，这是唯一的 GPU 后端。 |
| Vulkan tools: Slang (`slangc`), `spirv-val`, volk, and VulkanMemoryAllocator. Windows gets them from vcpkg; macOS and Linux from `scripts/install_vulkan_tools_macos.sh` or `scripts/install_vulkan_tools_linux.sh` and `ALCEDO_VULKAN_TOOLS_DIR`. | Vulkan 工具：Slang（`slangc`）、`spirv-val`、volk 和 VulkanMemoryAllocator。Windows 从 vcpkg 获取；macOS 和 Linux 使用 `scripts/install_vulkan_tools_macos.sh` 或 `scripts/install_vulkan_tools_linux.sh`，并设置 `ALCEDO_VULKAN_TOOLS_DIR`。 |
| CMake 3.21+ (preset minimum). | CMake 3.21+（preset 最低要求）。 |
| Ninja and Git. | Ninja 和 Git。 |
| Qt 6.3+ with deployment tools (`qt_generate_deploy_qml_app_script`). | Qt 6.3+，并且包含部署工具（`qt_generate_deploy_qml_app_script`）。 |
| Windows: Visual Studio 2022 (MSVC x64). | Windows：Visual Studio 2022（MSVC x64）。 |
| macOS: Xcode Command Line Tools and Homebrew dependencies. | macOS：Xcode Command Line Tools 和 Homebrew 依赖。 |

Required Qt components from CMake:
- `Core`, `LinguistTools`, `Svg`, `Widgets`, `Quick`, `Qml`, `QuickControls2`, `QuickDialogs2`, `QuickEffects`
- `Test` (when `ALCEDO_BUILD_TESTS=ON`)
- `ShaderTools`, `GuiPrivate` (the editor viewport)
- `OpenGL` (linked by the editor viewport targets)

## 2) Initialize Submodules / 初始化子模块

These submodules are required by the current CMake layout:
- `alcedo_studio/src/third_party/lensfun`
- `alcedo_studio/src/third_party/libultrahdr`
- `alcedo_studio/src/third_party/metal-cpp` (macOS: the Metal display of the Vulkan frames)
- `alcedo_studio/src/third_party/QuickQanava`

```powershell
git submodule update --init --recursive `
  alcedo_studio/src/third_party/lensfun `
  alcedo_studio/src/third_party/libultrahdr `
  alcedo_studio/src/third_party/metal-cpp
git submodule update --init alcedo_studio/src/third_party/QuickQanava
```

macOS / Unix:

```bash
git submodule update --init --recursive \
  alcedo_studio/src/third_party/lensfun \
  alcedo_studio/src/third_party/libultrahdr \
  alcedo_studio/src/third_party/metal-cpp
git submodule update --init alcedo_studio/src/third_party/QuickQanava
```

## 3) Windows (MSVC + presets) / Windows（MSVC + 预设）

Use the wrapper so MSVC env vars are prepared first:
先使用封装脚本注入 MSVC 环境变量：

```powershell
cmd /c scripts\msvc_env.cmd ...
```

### 3.1 Bootstrap vcpkg / 初始化 vcpkg

```powershell
.\vcpkg\bootstrap-vcpkg.bat
```

LUT package extraction links libarchive with LZMA (7z) support. The classic-mode vcpkg tree
must contain it:
LUT 包解压依赖带 LZMA（7z）支持的 libarchive，经典模式 vcpkg 需要安装：

```powershell
.\vcpkg\vcpkg.exe install "libarchive[lzma]:x64-windows"
```

### 3.2 Debug build (`win_debug`) / 调试构建（`win_debug`）

```powershell
cmd /c scripts\msvc_env.cmd --preset win_debug `
  -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"

cmd /c scripts\msvc_env.cmd --build --preset win_debug --parallel 8
```

### 3.3 Release build (`win_release`) / 发布构建（`win_release`）

`win_release` currently sets `ALCEDO_BUILD_TESTS=OFF`.
`win_release` 当前默认 `ALCEDO_BUILD_TESTS=OFF`。

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release `
  -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"

cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 8
cmd /c scripts\msvc_env.cmd --install build/release --prefix build/install
```

DuckDB FTS is packaged from a local extension install, not from Git. If CMake
cannot find `fts.duckdb_extension`, install it locally with:

```powershell
duckdb -c "INSTALL fts;"
```

Then either reconfigure, or pass the matching extension path explicitly:

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release `
  -DALCEDO_DUCKDB_FTS_EXTENSION="$env:USERPROFILE\.duckdb\extensions\v1.2.1\windows_amd64\fts.duckdb_extension"
```

The Windows packaging script can prepare the extension automatically when the
`duckdb` CLI is available.

### 3.4 Release tests preset (`win_release_test`) / 发布测试预设（`win_release_test`）

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release_test `
  -DCMAKE_PREFIX_PATH="D:/Qt/6.9.3/msvc2022_64/lib/cmake"

cmd /c scripts\msvc_env.cmd --build --preset win_release_test --parallel 8
ctest --preset win_release_test
```

## Linux (Vulkan) / Linux（Vulkan）

Linux renders with Vulkan and shows the editor with Qt Quick on Vulkan. The GPU
driver must give Vulkan 1.3; check `vulkaninfo --summary` before you start the
app. A start without a usable Vulkan device ends with an error dialog.

Install the development packages for Qt 6 (including private GUI headers and
ShaderTools), OpenCV, Eigen, Exiv2, OpenImageIO, OpenColorIO, DuckDB, LittleCMS2,
xxHash, highway, LibArchive, libjpeg-turbo, GLib, and OpenMP, and the Vulkan
packages of the distribution: volk, the Vulkan headers, the Vulkan loader, and
spirv-tools. Use CMake, Ninja, and a C++20 compiler. The project builds Lensfun
from its git submodule and uses its modern C API. Do not install system Lensfun
as a substitute.

`scripts/install_vulkan_tools_linux.sh` installs Slang and VulkanMemoryAllocator
into one folder; `ALCEDO_VULKAN_TOOLS_DIR` names that folder for the configure.

Initialize the submodules, including QuickQanava without its nested submodules:

```bash
git submodule update --init alcedo_studio/src/third_party/lensfun alcedo_studio/src/third_party/QuickQanava
git submodule update --init --recursive alcedo_studio/src/third_party/libraw alcedo_studio/src/third_party/libultrahdr alcedo_studio/src/third_party/grpc alcedo_studio/src/third_party/protobuf
scripts/install_vulkan_tools_linux.sh "$HOME/vulkan_tools"
export ALCEDO_VULKAN_TOOLS_DIR="$HOME/vulkan_tools"
cmake --preset linux_release
cmake --build --preset linux_release --target alcedo_main
QT_QPA_PLATFORM=wayland ./build/linux-release/alcedo_studio/src/ui/alcedo_main/alcedo_main
```

For a DuckDB release archive with a flat directory layout, append
`-DDUCKDB_INC=/path/to/duckdb` and `-DDUCKDB_LIB=/path/to/duckdb/libduckdb.so`
to the configure command. For an installed dependency prefix, use
`-DCMAKE_PREFIX_PATH=/path/to/prefix`.

`scripts/package_linux_appimage.sh` builds the AppImage from the same preset, and
`scripts/verify_linux_appimage.sh` checks it.

## 4) macOS (Vulkan through MoltenVK + presets) / macOS（经 MoltenVK 运行的 Vulkan + 预设）

Install dependencies:
安装依赖：

```bash
brew install cmake ninja qt opencv opencolorio duckdb exiv2 glib libraw little-cms2 highway openimageio pkg-config xxhash eigen libomp libarchive
brew install vulkan-volk molten-vk spirv-tools
scripts/install_vulkan_tools_macos.sh "$HOME/vulkan_tools"   # Slang and VulkanMemoryAllocator
export ALCEDO_VULKAN_TOOLS_DIR="$HOME/vulkan_tools"
```

The Vulkan pipeline runs on MoltenVK, and Qt Quick shows its frames with Metal through metal-cpp.
The app bundle holds `libMoltenVK.dylib`.
Vulkan 管线运行在 MoltenVK 上，Qt Quick 通过 metal-cpp 用 Metal 显示其帧。应用包内含 `libMoltenVK.dylib`。

Debug app build (`macos_debug`):
调试构建（`macos_debug`）：

```bash
cmake --preset macos_debug
cmake --build --preset macos_debug --target alcedo_main
```

Release + package (`macos_release` + `macos_package`):
发布构建与打包（`macos_release` + `macos_package`）：

```bash
cmake --preset macos_release
cmake --build --preset macos_release
cmake --build --preset macos_package
```

If your Qt path differs from the preset default, override `ALCEDO_QT_PREFIX`:
若本地 Qt 路径与 preset 默认值不同，可覆盖 `ALCEDO_QT_PREFIX`：

```bash
cmake --preset macos_release -DALCEDO_QT_PREFIX=/path/to/Qt/6.x/macos
```

## 5) Tests / 测试

| English | 中文 |
| --- | --- |
| Build with tests enabled (`win_debug`, `win_release_test`, or `macos_debug_tests`). | 使用启用测试的预设构建（`win_debug`、`win_release_test` 或 `macos_debug_tests`）。 |
| Run preset-based tests: `ctest --preset win_release_test` or `ctest --preset macos_debug_tests`. | 使用 preset 运行测试：`ctest --preset win_release_test` 或 `ctest --preset macos_debug_tests`。 |
| Traditional debug test command also works: `ctest --test-dir build/debug --output-on-failure`. | 传统命令同样可用：`ctest --test-dir build/debug --output-on-failure`。 |

### 5.1 AMD Vulkan pipeline check (Windows) / AMD Vulkan 管线检查（Windows）

| English | 中文 |
| --- | --- |
| AMD's Windows Vulkan driver (`amdvlk64.dll`) creates null devices when `AMDVLK_NULL_GPU` is set. After changing a `.slang` kernel, and before a release, create the compute pipeline of each catalog kernel with the pipeline compiler of the AMD driver. No AMD GPU is needed. | 设置 `AMDVLK_NULL_GPU` 后，AMD 的 Windows Vulkan 驱动（`amdvlk64.dll`）会创建空设备。修改 `.slang` 内核后以及发布前，用 AMD 驱动的管线编译器为内核目录中的每个内核创建计算管线。不需要 AMD 显卡。 |
| A null device compiles pipelines and cannot run a render: the check finds compiler crashes and pipeline errors, not wrong pixels. `alcedo-vulkan-pipeline-probe` creates the pipelines with the shader module registry and the pipeline cache of the product. The script starts it again after a crash and reports the kernel. | 空设备可以编译管线，但不能渲染：这项检查能发现编译器崩溃和管线错误，不能发现像素错误。`alcedo-vulkan-pipeline-probe` 使用产品的着色器模块注册表和管线缓存创建管线。编译器崩溃后，脚本会重新启动它并报告出错的内核。 |
| `fetch` downloads an Adrenalin driver package (about 1.6 GB) to `.amd_opencl/installers/`, and `extract` puts its Vulkan driver in `.amd_opencl/vulkan/`. The folder is at the repository root and is gitignored. Needs 7-Zip and Visual Studio. The package has two driver branches: `<version>` (RDNA3, RDNA4, current Ryzen iGPUs) and `<version>-legacy` (RDNA1, RDNA2, older Ryzen iGPUs). | `fetch` 把 Adrenalin 驱动包（约 1.6 GB）下载到 `.amd_opencl/installers/`，`extract` 把其中的 Vulkan 驱动解压到 `.amd_opencl/vulkan/`。该目录位于仓库根目录，已加入 gitignore。需要 7-Zip 和 Visual Studio。驱动包含两个驱动分支：`<version>`（RDNA3、RDNA4、当前的 Ryzen 核显）和 `<version>-legacy`（RDNA1、RDNA2、较早的 Ryzen 核显）。 |

```powershell
python scripts\amd_opencl\amd_vulkan_check.py fetch 26.10.2     # download an Adrenalin package once
python scripts\amd_opencl\amd_vulkan_check.py extract 26.10.2   # amdvlk64.dll of both driver branches
cmd /c scripts\msvc_env.cmd --build build/release --target alcedo_vulkan_pipeline_probe
python scripts\amd_opencl\amd_vulkan_check.py check             # each null device x each catalog kernel
python scripts\amd_opencl\amd_vulkan_check.py check --kernels build\install\bin\vulkan   # the installed kernel folder
python scripts\amd_opencl\amd_vulkan_check.py check --device NAVI48 PHOENIX1              # some devices only
```

## 6) Formatting and Tidy / 格式化与静态检查

Windows:
```powershell
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target format
cmd /c scripts\msvc_env.cmd --build --preset win_debug --target tidy
```

macOS/Linux:
```bash
cmake --build --preset macos_debug --target format
cmake --build --preset macos_debug --target tidy
```

## 7) Packaging / 打包

Windows:
```powershell
powershell -ExecutionPolicy Bypass -File scripts/package_windows.ps1 -BuildDir build/release -Preset win_release
```

The Windows and macOS package scripts allocate the update build number
automatically. They record a number only after successful packaging, so a
failed run retries the same number. Use `-BuildNumber N` or `--build-number N`
only to reproduce an exact build. VS Code provides separate stable and beta
package tasks for each platform.

Fallback manual packaging:
```powershell
cmd /c scripts\msvc_env.cmd --install build/release --prefix build/install
powershell -ExecutionPolicy Bypass -File scripts/verify_windows_install_tree.ps1 -InstallDir build/install
cpack --config build/release/CPackConfig.cmake
```

The install tree must include DemosaicNet weights under `bin/config/models/`,
`VulkanContext.dll`, and the Vulkan kernels under `bin/vulkan/` (SPIR-V modules, their
inventories, and `runtime-assets.sha256`). The Vulkan loader `vulkan-1.dll` comes with the
GPU driver; the package does not hold it. `verify_windows_install_tree.ps1` fails when the
install tree holds a file of the archived CUDA or OpenCL backend.

The film print resources (28 MB: reflectance table, stock bundle, and print setup) are not in Git.
`build_product_resources.py` of [alcedo-film-lab](https://github.com/zidage/alcedo-film-lab) makes
them. The package scripts require them: pass `-FilmPrintResourceDir DIR` to `package_windows.ps1` or
`--film-print-resource-dir DIR` to `package_macos.sh`, or set the environment variable
`ALCEDO_FILM_PRINT_RESOURCE_DIR`. The installer holds an unchanged copy under `config/film_print/`,
and the install tree check compares each file with the SHA-256 of the manifest. To use the film print
in a development build, configure with `-DALCEDO_FILM_PRINT_RESOURCE_DIR=DIR`; the build copies the
files next to `alcedo_main`.

macOS:
```bash
# Preferred full pipeline (configure + install + verify + CPack DMG/ZIP):
bash scripts/package_macos.sh
# Or, after an existing macos_release configure:
cmake --build --preset macos_package
```

The macOS `.app` must be self-contained for a clean Apple Silicon Mac:

| Payload | Bundle path | Notes |
| --- | --- | --- |
| DemosaicNet weights | `Contents/MacOS/config/models/{bayer,xtrans}.safetensors` | Required for Neural Engine demosaic; checked by `scripts/verify_macos_install_tree.sh` |
| Vulkan kernels | `Contents/MacOS/vulkan/` | SPIR-V modules and their inventories, with `runtime-assets.sha256` |
| MoltenVK | `Contents/Frameworks/libMoltenVK.dylib` | The Vulkan driver of the bundle |
| DuckDB extensions | `Contents/Resources/duckdb_extensions/` | `vss` + `fts` |
| Semantic sidecar | `Contents/MacOS/alcedo_mind` | Linked against system CoreML / Swift |
| aria2c | `Contents/MacOS/aria2c` | Optional model downloads (not DemosaicNet weights) |

Runtime resolution: Vulkan reads the kernel folder next to the executable when it holds `runtime-assets.sha256`, and the build kernel folder otherwise. The bundle holds no `metallib` folder: the Metal compute backend is archived (#1416). DemosaicNet loads weights from `ALCEDO_DEMOASICNET_MODEL_DIR`, then `<exe>/config/models/`. Always re-run CMake configure after packaging-related CMake changes so install rules pick up new assets.

## 8) Frequently Used CMake Cache Options / 常用 CMake 缓存选项

| Option | English | 中文 |
| --- | --- | --- |
| `ALCEDO_ENABLE_VULKAN` | Vulkan backend, the only product backend. Default ON. | Vulkan 后端，唯一的产品后端。默认 ON。 |
| `ALCEDO_BUILD_TESTS` | Build tests/demos. | 构建测试与示例。 |
| `ALCEDO_DEPLOY_SOFTWARE_OPENGL` | Bundle `opengl32sw.dll` during Windows deploy. | Windows 部署时打包 `opengl32sw.dll`。 |
| `ALCEDO_QT_DEPLOY_TOOL_OPTIONS` | Semicolon-separated options passed to Qt deploy tool. | 传递给 Qt 部署工具的分号分隔参数。 |
| `PUERHLAB_LENSFUN_GLIB2_BASE_DIR` | Override GLib2 base dir for bundled Lensfun build on Windows. | 覆盖 Windows 上内置 Lensfun 构建使用的 GLib2 根目录。 |
