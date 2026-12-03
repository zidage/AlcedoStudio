# Build from Source / 源码构建指南

This guide is synced with the current top-level `CMakeLists.txt` and `CMakePresets.json`.  
本指南已与当前顶层 `CMakeLists.txt` 和 `CMakePresets.json` 对齐。

## 1) Prerequisites / 前置要求

| English | 中文 |
| --- | --- |
| Windows 10/11 x64 (MSVC path) or macOS 13.3+ (Metal path). | Windows 10/11 x64（MSVC 路径）或 macOS 13.3+（Metal 路径）。 |
| CMake 3.21+ (preset minimum). | CMake 3.21+（preset 最低要求）。 |
| Ninja and Git. | Ninja 和 Git。 |
| Qt 6.3+ with deployment tools (`qt_generate_deploy_qml_app_script`). | Qt 6.3+，并且包含部署工具（`qt_generate_deploy_qml_app_script`）。 |
| Windows: Visual Studio 2022 (MSVC x64), optional CUDA Toolkit 12.8+. | Windows：Visual Studio 2022（MSVC x64），可选 CUDA Toolkit 12.8+。 |
| macOS: Xcode Command Line Tools and Homebrew dependencies. | macOS：Xcode Command Line Tools 和 Homebrew 依赖。 |

Required Qt components from CMake:
- `Core`, `LinguistTools`, `Svg`, `Widgets`, `Quick`, `Qml`, `QuickControls2`, `QuickDialogs2`, `QuickEffects`
- `Test` (when `ALCEDO_BUILD_TESTS=ON`)
- `ShaderTools`, `GuiPrivate` (when an accelerated editor backend is enabled)
- `OpenGL` (used by the Qt Quick OpenCL/OpenGL backend)

## 2) Initialize Submodules / 初始化子模块

These submodules are required by the current CMake layout:
- `alcedo_studio/src/third_party/lensfun`
- `alcedo_studio/src/third_party/libultrahdr`
- `alcedo_studio/src/third_party/metal-cpp`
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

Use the wrapper so MSVC/CUDA env vars are prepared first:
先使用封装脚本注入 MSVC/CUDA 环境变量：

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

## Linux (Wayland + OpenCL) / Linux（Wayland + OpenCL）

Linux uses the GPU processing pipeline. Install an OpenCL ICD for your GPU and
check `clinfo -l` before you start the app. A CPU-only OpenCL runtime is not a
supported processing backend. Startup reports an error if no usable GPU exists.

Install the development packages for Qt 6 (including private GUI headers and
ShaderTools), OpenCL, OpenGL, OpenCV, Eigen, Exiv2, OpenImageIO, OpenColorIO,
DuckDB, LittleCMS2, xxHash, highway, LibArchive, libjpeg-turbo, GLib, and OpenMP.
Use CMake, Ninja, and a C++20 compiler. The project builds Lensfun from its git
submodule and uses its modern C API. Do not install system Lensfun as a substitute.

Initialize the submodules, including QuickQanava without its nested submodules:

```bash
git submodule update --init alcedo_studio/src/third_party/lensfun alcedo_studio/src/third_party/QuickQanava
git submodule update --init --recursive alcedo_studio/src/third_party/libraw alcedo_studio/src/third_party/libultrahdr alcedo_studio/src/third_party/grpc alcedo_studio/src/third_party/protobuf
cmake --preset linux_opencl_debug
cmake --build --preset linux_opencl_debug_app
QT_QPA_PLATFORM=wayland ./build/linux-opencl-debug/alcedo_studio/src/ui/alcedo_main/alcedo_main --editor-backend=opencl
```

Both Linux build presets use four parallel jobs. For a DuckDB release archive
with a flat directory layout, append `-DDUCKDB_INC=/path/to/duckdb` and
`-DDUCKDB_LIB=/path/to/duckdb/libduckdb.so` to the configure command. For an
installed dependency prefix, use `-DCMAKE_PREFIX_PATH=/path/to/prefix`.

Wayland uses EGL for native graphics integration. Use `QT_QPA_PLATFORM=wayland`
to select the native Wayland Qt plugin. X11/GLX is also supported.

Frame transfer is selected automatically. The editor uses OpenCL/OpenGL sharing
when available through EGL or GLX. Otherwise, the GPU produces the final RGBA32F
image and mask coverage, then the editor reads these pixels back and uploads them
to Qt Quick textures. This transfer path has no user setting and does not enable
CPU image processing. The scope analyzer retains its GPU input.

To build and run the focused presentation tests:

```bash
cmake --preset linux_opencl_debug -DALCEDO_BUILD_TESTS=ON -DALCEDO_BUILD_TESTS_BY_DEFAULT=OFF
cmake --build --preset linux_opencl_debug --target OpenClGpuSelectionTest EditorViewportSuspensionTest GpuDagOpenClDrtProductTest MaskCoveragePresentationTest MaskCoverageHostUploadTest
./build/linux-opencl-debug/alcedo_studio/tests/OpenClGpuSelectionTest
QT_QPA_PLATFORM=offscreen ./build/linux-opencl-debug/alcedo_studio/tests/ui/EditorViewportSuspensionTest
ALCEDO_TEST_EDITOR_BACKEND=opencl QT_QPA_PLATFORM=wayland ./build/linux-opencl-debug/alcedo_studio/tests/ui/MaskCoveragePresentationTest
ALCEDO_TEST_EDITOR_BACKEND=opencl QT_QPA_PLATFORM=wayland ./build/linux-opencl-debug/alcedo_studio/tests/MaskCoverageHostUploadTest
./build/linux-opencl-debug/alcedo_studio/tests/edit/GpuDagOpenClDrtProductTest --gtest_filter='OpenClRendererFixture.*Present*:OpenClRendererFixture.OpenClScopeTap*'
```

## 4) macOS (Metal + presets) / macOS（Metal + 预设）

Install dependencies:
安装依赖：

```bash
brew install cmake ninja qt opencv opencolorio duckdb exiv2 glib libraw little-cms2 highway openimageio pkg-config xxhash eigen libomp libarchive
```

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

### 5.1 AMD OpenCL compile check (Windows) / AMD OpenCL 编译检查（Windows）

| English | 中文 |
| --- | --- |
| NVIDIA and Intel OpenCL accept kernels that crash AMD's Windows compiler (`amd_comgr_*.dll`). After changing a `.cl` file, build every registered OpenCL program with AMD's driver compiler. It uses offline devices, so no AMD GPU is needed. | NVIDIA 和 Intel 的 OpenCL 能编译通过的内核，可能让 AMD Windows 驱动的编译器（`amd_comgr_*.dll`）崩溃。修改 `.cl` 文件后，用 AMD 驱动编译器把所有已注册的 OpenCL 程序编译一遍。它使用离线设备，不需要 AMD 显卡。 |
| Driver packages, the extracted OpenCL runtime and the compiled harness go to `.amd_opencl/` at the repository root, which is gitignored. Needs 7-Zip and Visual Studio. | 驱动包、解出的 OpenCL 运行时和编译好的测试程序放在仓库根目录的 `.amd_opencl/` 下，该目录已加入 gitignore。需要 7-Zip 和 Visual Studio。 |

```powershell
python scripts\amd_opencl\amd_opencl_check.py fetch 26.6.2   # download an Adrenalin package once (~1.6 GB)
python scripts\amd_opencl\amd_opencl_check.py check          # all programs x all fetched drivers; RDNA2-4 (gfx1030/1100/1103/1201) and RDNA1 (gfx1010)
python scripts\amd_opencl\amd_opencl_check.py check --program edit_geometry_lens_calib --gbk   # one program, GBK code page
python scripts\amd_opencl\amd_opencl_check.py list           # programs read from the OpenClProgramDescriptor registrations
```

### 5.2 AMD Vulkan pipeline check (Windows) / AMD Vulkan 管线检查（Windows）

| English | 中文 |
| --- | --- |
| AMD's Windows Vulkan driver (`amdvlk64.dll`) creates null devices when `AMDVLK_NULL_GPU` is set. After changing a `.slang` kernel, and before a release, create the compute pipeline of each catalog kernel with the pipeline compiler of the AMD driver. No AMD GPU is needed. | 设置 `AMDVLK_NULL_GPU` 后，AMD 的 Windows Vulkan 驱动（`amdvlk64.dll`）会创建空设备。修改 `.slang` 内核后以及发布前，用 AMD 驱动的管线编译器为内核目录中的每个内核创建计算管线。不需要 AMD 显卡。 |
| A null device compiles pipelines and cannot run a render: the check finds compiler crashes and pipeline errors, not wrong pixels. `alcedo-vulkan-pipeline-probe` creates the pipelines with the shader module registry and the pipeline cache of the product. The script starts it again after a crash and reports the kernel. | 空设备可以编译管线，但不能渲染：这项检查能发现编译器崩溃和管线错误，不能发现像素错误。`alcedo-vulkan-pipeline-probe` 使用产品的着色器模块注册表和管线缓存创建管线。编译器崩溃后，脚本会重新启动它并报告出错的内核。 |
| The driver comes from the Adrenalin package of section 5.1 and goes to `.amd_opencl/vulkan/`. The package has two driver branches: `<version>` (RDNA3, RDNA4, current Ryzen iGPUs) and `<version>-legacy` (RDNA1, RDNA2, older Ryzen iGPUs). | 驱动取自 5.1 节下载的 Adrenalin 驱动包，解压到 `.amd_opencl/vulkan/`。驱动包含两个驱动分支：`<version>`（RDNA3、RDNA4、当前的 Ryzen 核显）和 `<version>-legacy`（RDNA1、RDNA2、较早的 Ryzen 核显）。 |

```powershell
python scripts\amd_opencl\amd_opencl_check.py fetch 26.10.2     # the package of section 5.1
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

The install tree must include DemosaicNet weights under `bin/config/models/`, OpenCL
shader sources under `bin/opencl/`, and (when OpenCL shared libraries are enabled)
`OpenClContext.dll` / `OpenClProgramLibrary.dll`. The Khronos `OpenCL.dll` ICD loader
is optional when the GPU driver already provides one.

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
| Metal libraries | `Contents/Resources/metallib/*.metallib` | Built with `xcrun metal` / `metallib` at build time (includes `demosaicnet_io.metallib`) |
| DuckDB extensions | `Contents/Resources/duckdb_extensions/` | `vss` + `fts` |
| Semantic sidecar | `Contents/MacOS/alcedo_mind` | Linked against system CoreML / Swift |
| aria2c | `Contents/MacOS/aria2c` | Optional model downloads (not DemosaicNet weights) |

Runtime resolution: Metal loads metallibs from the compile-time path first, then falls back to `Contents/Resources/metallib/` (see `ComputePipelineCache::ResolveMetallibPath`). DemosaicNet loads weights from `ALCEDO_DEMOASICNET_MODEL_DIR`, then `<exe>/config/models/`. Always re-run CMake configure after packaging-related CMake changes so install rules pick up new assets.

## 8) Frequently Used CMake Cache Options / 常用 CMake 缓存选项

| Option | English | 中文 |
| --- | --- | --- |
| `ALCEDO_ENABLE_CUDA` | Enable CUDA backend when toolkit is available. | 当工具链可用时启用 CUDA 后端。 |
| `ALCEDO_ENABLE_METAL` | Enable Metal backend on Apple platforms. | 在 Apple 平台启用 Metal 后端。 |
| `ALCEDO_BUILD_TESTS` | Build tests/demos. | 构建测试与示例。 |
| `ALCEDO_DEPLOY_SOFTWARE_OPENGL` | Bundle `opengl32sw.dll` during Windows deploy. | Windows 部署时打包 `opengl32sw.dll`。 |
| `ALCEDO_QT_DEPLOY_TOOL_OPTIONS` | Semicolon-separated options passed to Qt deploy tool. | 传递给 Qt 部署工具的分号分隔参数。 |
| `PUERHLAB_LENSFUN_GLIB2_BASE_DIR` | Override GLib2 base dir for bundled Lensfun build on Windows. | 覆盖 Windows 上内置 Lensfun 构建使用的 GLib2 根目录。 |
