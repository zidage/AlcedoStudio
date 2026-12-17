# Build from Source / 源码构建指南

This guide is synced with the current top-level `CMakeLists.txt` and `CMakePresets.json`.  
本指南已与当前顶层 `CMakeLists.txt` 和 `CMakePresets.json` 对齐。

## 1) Prerequisites / 前置要求

| English | 中文 |
| --- | --- |
| Windows 10/11 x64 (MSVC), macOS 13.3+ on Apple Silicon, or Linux. Each platform builds the Vulkan backend, the only GPU backend. | Windows 10/11 x64（MSVC）、Apple Silicon 上的 macOS 13.3+ 或 Linux。每个平台都构建 Vulkan 后端，这是唯一的 GPU 后端。 |
| Vulkan tools: Slang (`slangc`), `spirv-val`, volk, and VulkanMemoryAllocator. Windows gets them from vcpkg; macOS and Linux from `scripts/install_vulkan_tools_macos.sh` or `scripts/install_vulkan_tools_linux.sh` and `ALCEDO_VULKAN_TOOLS_DIR`. | Vulkan 工具：Slang（`slangc`）、`spirv-val`、volk 和 VulkanMemoryAllocator。Windows 从 vcpkg 获取；macOS 和 Linux 使用 `scripts/install_vulkan_tools_macos.sh` 或 `scripts/install_vulkan_tools_linux.sh`，并设置 `ALCEDO_VULKAN_TOOLS_DIR`。 |
| Python 3. The kernel build checks each SPIR-V module with `scripts/vulkan/spirv_vendor_lint.py` (section 5.2). | Python 3。内核构建用 `scripts/vulkan/spirv_vendor_lint.py` 检查每个 SPIR-V 模块（见 5.2 节）。 |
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

Windows builds link the DuckDB release in `alcedo_studio/third_party/libduckdb-windows`. Install
the pinned release (v1.5.6, the same release as macOS CI and the Linux AppImage setup):
Windows 构建链接 `alcedo_studio/third_party/libduckdb-windows` 中的 DuckDB 发布版。安装固定版本
（v1.5.6，与 macOS CI 和 Linux AppImage 环境相同）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/install_duckdb_windows.ps1
```

The script checks the SHA-256 of the release archives. It installs `duckdb.dll`, `duckdb.lib`,
the headers, the `duckdb` CLI, and the FTS extension. The VSS extension is in Git. The script loads
both extensions with the pinned CLI. Run the script again after a change of the pinned version,
then rebuild. Project saves write DuckDB storage version v1.5.0, so configure stops when
`duckdb.hpp` reports a version earlier than 1.5.0.
脚本校验发布包的 SHA-256，安装 `duckdb.dll`、`duckdb.lib`、头文件、`duckdb` 命令行程序和 FTS 扩展。
VSS 扩展在 Git 中。脚本用固定版本的命令行程序加载这两个扩展。固定版本变更后重新运行脚本，然后重新构建。
项目保存写入 DuckDB 存储版本 v1.5.0，因此 `duckdb.hpp` 报告的版本低于 1.5.0 时，配置步骤停止。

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

DuckDB FTS is packaged from a local extension install, not from Git.
`scripts/install_duckdb_windows.ps1` (section 3.1) installs it. To use another install of the
same DuckDB version, pass its path explicitly:

```powershell
cmd /c scripts\msvc_env.cmd --preset win_release `
  -DALCEDO_DUCKDB_FTS_EXTENSION="$env:USERPROFILE\.duckdb\extensions\v1.5.6\windows_amd64\fts.duckdb_extension"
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
ShaderTools), OpenCV, Eigen, OpenImageIO, OpenColorIO, DuckDB, LittleCMS2,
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

### Linux AppImage on Ubuntu 22.04 / 在 Ubuntu 22.04 上构建 Linux AppImage

An AppImage starts on a distribution whose glibc is the one of the build computer
or a later one. The release AppImage is built on Ubuntu 22.04, so it starts on
glibc 2.35 and later. A WSL distribution, a container, or a computer with Ubuntu
22.04 can be the build computer.

AppImage 可以在 glibc 不低于构建机的发行版上启动。发布用的 AppImage 在 Ubuntu 22.04
上构建，因此可在 glibc 2.35 及更高版本上启动。构建机可以是 Ubuntu 22.04 的 WSL
发行版、容器或实体机。

`scripts/setup_linux_appimage_build_ubuntu2204.sh` prepares the build computer.
Run it as root. It installs GCC 13 (`ppa:ubuntu-toolchain-r/test`), CMake, Rust
1.91, and the Ubuntu packages that are new enough; the Qt 6.9.3 binaries of the Qt
Company (aqtinstall); and the libraries that Ubuntu 22.04 has too old or not at
all, built from source into one prefix: libjpeg-turbo, libwebp, libtiff,
LittleCMS, highway, Imath, OpenEXR, OpenColorIO, OpenImageIO, OpenCV, the Vulkan
headers, volk, and `spirv-val`. The prefix also gets three release files: the
DuckDB library, and `protoc` and the ONNX Runtime library for the semantic
sidecar. Each source archive and release file has its SHA-256 in the script. Each
step is recorded in the prefix, and a second run does only the steps that are not
complete. A first run takes about 30 minutes with 6 build jobs.

`scripts/setup_linux_appimage_build_ubuntu2204.sh` 用于准备构建机，需以 root 运行。
它安装 GCC 13（`ppa:ubuntu-toolchain-r/test`）、CMake、Rust 1.91 以及版本足够新的
Ubuntu 软件包；通过 aqtinstall 安装 Qt 官方的 Qt 6.9.3 二进制；并把 Ubuntu 22.04 中
版本过旧或没有的库从源码构建到同一个前缀中：libjpeg-turbo、libwebp、libtiff、
LittleCMS、highway、Imath、OpenEXR、OpenColorIO、OpenImageIO、OpenCV、Vulkan
头文件、volk 和 `spirv-val`。前缀中还会放入三个发布文件：DuckDB 库，以及语义
sidecar 使用的 `protoc` 和 ONNX Runtime 库。脚本为每个源码压缩包和发布文件记录了
SHA-256。每个步骤完成后都会记录在前缀中，再次运行时只执行尚未完成的步骤。使用 6 个
构建任务时，首次运行约需 30 分钟。

The semantic sidecar links the ONNX Runtime release library on this build
computer (`ORT_LIB_LOCATION` and `ORT_PREFER_DYNAMIC_LINK` in the environment
file): the static library that the `ort` crate downloads needs glibc 2.38. The
release library has the same ONNX Runtime version and needs glibc 2.28.

在这台构建机上，语义 sidecar 链接 ONNX Runtime 的发布库（环境文件中的
`ORT_LIB_LOCATION` 和 `ORT_PREFER_DYNAMIC_LINK`）：`ort` crate 下载的静态库需要
glibc 2.38。发布库的 ONNX Runtime 版本相同，只需要 glibc 2.28。

| Option of the setup script / 准备脚本的选项 | Default / 默认值 | English | 中文 |
| --- | --- | --- | --- |
| `--deps-prefix PATH` | `/opt/alcedo-deps` | Prefix of the libraries built from source. The script also writes `alcedo-build-env.sh` there. | 源码构建的库的安装前缀。脚本还会在其中写入 `alcedo-build-env.sh`。 |
| `--qt-dir PATH` | `/opt/Qt` | Folder of the Qt binaries. The Qt prefix is `<qt-dir>/<qt-version>/gcc_64`. | Qt 二进制所在目录。Qt 前缀为 `<qt-dir>/<qt-version>/gcc_64`。 |
| `--qt-version VERSION` | `6.9.3` | Qt version. | Qt 版本。 |
| `--vulkan-tools-dir PATH` | `/opt/alcedo-vulkan-tools` | Folder for Slang and VulkanMemoryAllocator (`scripts/install_vulkan_tools_linux.sh`). | Slang 和 VulkanMemoryAllocator 的目录（`scripts/install_vulkan_tools_linux.sh`）。 |
| `--work-dir PATH` | `/var/tmp/alcedo-deps-build` | Folder for the source and build trees of the libraries. | 各库的源码树和构建树所在目录。 |
| `--download-dir PATH` | `<work-dir>/archives` | Folder for the source archives. An archive that is there with the expected SHA-256 is used as it is. | 源码压缩包目录。其中 SHA-256 相符的压缩包会直接使用。 |
| `--jobs N` | processor count / 处理器数量 | Parallel build jobs. | 并行构建任务数。 |

Get the source with its submodules and the Git LFS files (the AI Denoise models in
`alcedo_studio/src/config/models/`), and the film print resources of the release
that `.github/workflows/cpp-ci.yml` names (`FILM_PRINT_RESOURCES_TAG`). Then read
the environment file and run the package script:

获取源码及其子模块和 Git LFS 文件（`alcedo_studio/src/config/models/` 中的 AI 降噪
模型），并下载 `.github/workflows/cpp-ci.yml` 中指定的发布版本
（`FILM_PRINT_RESOURCES_TAG`）的胶片印片资源。然后读取环境文件并运行打包脚本：

```bash
sudo scripts/setup_linux_appimage_build_ubuntu2204.sh
git lfs pull
. /opt/alcedo-deps/alcedo-build-env.sh
scripts/package_linux_appimage.sh --film-print-resource-dir /path/to/film_print \
  --max-glibc 2.35
```

The environment file sets `CC`, `CXX`, `PATH`, `ALCEDO_QT_PREFIX`,
`ALCEDO_DEPS_PREFIX`, `ALCEDO_VULKAN_TOOLS_DIR`, `PROTOC`, `ORT_LIB_LOCATION`,
and `ORT_PREFER_DYNAMIC_LINK`. The package script builds in
`build/linux-release`; a second run at another commit builds only what changed.

环境文件会设置 `CC`、`CXX`、`PATH`、`ALCEDO_QT_PREFIX`、`ALCEDO_DEPS_PREFIX`、
`ALCEDO_VULKAN_TOOLS_DIR`、`PROTOC`、`ORT_LIB_LOCATION` 和
`ORT_PREFER_DYNAMIC_LINK`。打包脚本在 `build/linux-release` 中构建；在另一个提交上
再次运行时只构建有变化的部分。

| Option of `package_linux_appimage.sh` / 选项 | Environment variable / 环境变量 | English | 中文 |
| --- | --- | --- | --- |
| `--qt-prefix PATH` | `ALCEDO_QT_PREFIX` | Qt installation for the build and the package, for example `/opt/Qt/6.9.3/gcc_64`. Default: Qt of the distribution. | 构建和打包使用的 Qt 安装，例如 `/opt/Qt/6.9.3/gcc_64`。默认使用发行版的 Qt。 |
| `--deps-prefix PATH` | `ALCEDO_DEPS_PREFIX` | Prefix of libraries built from source. The build searches it before the distribution packages. | 源码构建的库的前缀。构建时先于发行版软件包搜索该前缀。 |
| `--vulkan-tools-dir PATH` | `ALCEDO_VULKAN_TOOLS_DIR` | Folder of `scripts/install_vulkan_tools_linux.sh`. | `scripts/install_vulkan_tools_linux.sh` 的安装目录。 |
| `--film-print-resource-dir PATH` | `ALCEDO_FILM_PRINT_RESOURCE_DIR` | Film print resources with the schema of the source. | 与源码 schema 相符的胶片印片资源。 |
| `--aria2c PATH` | `ALCEDO_ARIA2C_BINARY` | aria2c that goes into the AppImage. Default: aria2c of `PATH`. | 打包进 AppImage 的 aria2c。默认使用 `PATH` 中的 aria2c。 |
| `--max-glibc VERSION` | `ALCEDO_APPIMAGE_MAX_GLIBC` | Newest glibc version that a file of the AppImage can need. The verification fails above it. Default: the glibc version of the build computer. | AppImage 中的文件可以依赖的最高 glibc 版本，超过时校验失败。默认为构建机的 glibc 版本。 |
| `--build-dir PATH` | | Build directory. Default: `build/linux-release`. | 构建目录。默认为 `build/linux-release`。 |
| `--package-out-dir PATH` | | Output directory. Default: `build/linux-release/package`. | 输出目录。默认为 `build/linux-release/package`。 |
| `--jobs N` | | Parallel build jobs. Default: the processor count. | 并行构建任务数。默认为处理器数量。 |
| `--skip-build` | | Package the build directory as it is. | 直接打包现有的构建目录。 |

The C++ runtime of GCC 13 (`libstdc++.so.6`, `libgcc_s.so.1`) is newer than the
one of Ubuntu 22.04. The package script puts it in `usr/optional/gcc-runtime` of
the AppImage, a folder that no run path names. `AppRun` compares the newest
`GLIBCXX` version of that libstdc++ with the one of the computer and puts the
folder on `LD_LIBRARY_PATH` only when the packaged libstdc++ is newer. A computer
with a newer libstdc++ keeps its own, which its Vulkan driver needs.
`ALCEDO_APPRUN_REPORT=1 ./AlcedoStudio-<version>-Linux-x86_64.AppImage` prints the
selection and starts no program.

GCC 13 的 C++ 运行库（`libstdc++.so.6`、`libgcc_s.so.1`）比 Ubuntu 22.04 自带的新。
打包脚本把它放在 AppImage 的 `usr/optional/gcc-runtime` 中，任何运行路径都不指向该目录。
`AppRun` 比较其中 libstdc++ 的最高 `GLIBCXX` 版本与本机的版本，仅当包内的 libstdc++
更新时才把该目录加入 `LD_LIBRARY_PATH`。libstdc++ 更新的电脑继续使用自己的运行库，
其 Vulkan 驱动需要它。运行
`ALCEDO_APPRUN_REPORT=1 ./AlcedoStudio-<version>-Linux-x86_64.AppImage`
会输出所选的运行库，不启动任何程序。

The AppImage starts `alcedo_main`. Through a link with the name `alcedo-cli` or
`alcedo-gpu-check` (`ln -s AlcedoStudio-<version>-Linux-x86_64.AppImage alcedo-cli`)
it starts that program with the same C++ runtime selection.

AppImage 默认启动 `alcedo_main`。通过名为 `alcedo-cli` 或 `alcedo-gpu-check` 的链接
（`ln -s AlcedoStudio-<version>-Linux-x86_64.AppImage alcedo-cli`）启动时，它会用同样的
C++ 运行库选择启动对应的程序。

`scripts/verify_linux_appimage.sh --appimage FILE` checks an AppImage on any
computer; the package script runs it at its end. It needs `file`, `readelf`,
`cmake`, and `python3`.

`scripts/verify_linux_appimage.sh --appimage FILE` 可以在任意电脑上校验 AppImage；
打包脚本在结束时会运行它。它需要 `file`、`readelf`、`cmake` 和 `python3`。

| Option of `verify_linux_appimage.sh` / 选项 | English | 中文 |
| --- | --- | --- |
| `--appimage PATH` | The AppImage file. | AppImage 文件。 |
| `--max-glibc VERSION` | Fail when a file of the AppImage needs a glibc symbol version above `VERSION`. The script always prints the newest glibc and libstdc++ symbol versions that the files need. | 当 AppImage 中的文件依赖高于 `VERSION` 的 glibc 符号版本时失败。脚本总会输出各文件依赖的最高 glibc 和 libstdc++ 符号版本。 |
| `--keep` | Keep the extracted folder and print its path. | 保留解包目录并输出其路径。 |
| `ALCEDO_VERIFY_ENV` (environment / 环境变量) | Environment variables for the programs of the AppImage, for example `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json` to run the Vulkan kernel check on lavapipe. | 传给 AppImage 中程序的环境变量，例如用 `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json` 让 Vulkan 内核检查在 lavapipe 上运行。 |

## 4) macOS (Vulkan through MoltenVK + presets) / macOS（经 MoltenVK 运行的 Vulkan + 预设）

Install dependencies:
安装依赖：

```bash
brew install cmake ninja qt opencv opencolorio duckdb glib libraw little-cms2 highway openimageio pkg-config xxhash eigen libomp libarchive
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
| `fetch` downloads an Adrenalin driver package (about 1.6 GB) to `.amd_opencl/installers/`, and `extract` puts its Vulkan driver in `.amd_opencl/vulkan/`. The folder is at the repository root and is gitignored. Needs 7-Zip and Visual Studio. The package has two driver branches: `<version>` (RDNA3, RDNA4, current Ryzen iGPUs) and `<version>-legacy` (RDNA1, RDNA2, older Ryzen iGPUs). Since 26.12.1 the Polaris and Vega GPUs (GCN, also the Vega iGPUs of Ryzen APUs) have a package of their own (about 650 MB): `fetch <version>-pv` and `extract <version>-pv` put its driver in `.amd_opencl/vulkan/<version>-pv/`, and `check` then covers the null devices `POLARIS*`, `VEGA*`, `RAVEN*`, and `RENOIR`. | `fetch` 把 Adrenalin 驱动包（约 1.6 GB）下载到 `.amd_opencl/installers/`，`extract` 把其中的 Vulkan 驱动解压到 `.amd_opencl/vulkan/`。该目录位于仓库根目录，已加入 gitignore。需要 7-Zip 和 Visual Studio。驱动包含两个驱动分支：`<version>`（RDNA3、RDNA4、当前的 Ryzen 核显）和 `<version>-legacy`（RDNA1、RDNA2、较早的 Ryzen 核显）。自 26.12.1 起，Polaris 和 Vega 显卡（GCN，包括 Ryzen APU 的 Vega 核显）使用单独的驱动包（约 650 MB）：`fetch <version>-pv` 和 `extract <version>-pv` 把其中的驱动放到 `.amd_opencl/vulkan/<version>-pv/`，之后 `check` 会检查空设备 `POLARIS*`、`VEGA*`、`RAVEN*` 和 `RENOIR`。 |

```powershell
python scripts\amd_opencl\amd_vulkan_check.py fetch 26.10.2     # download an Adrenalin package once
python scripts\amd_opencl\amd_vulkan_check.py extract 26.10.2   # amdvlk64.dll of both driver branches
python scripts\amd_opencl\amd_vulkan_check.py fetch 26.12.1-pv   # the Polaris/Vega package
python scripts\amd_opencl\amd_vulkan_check.py extract 26.12.1-pv
cmd /c scripts\msvc_env.cmd --build build/release --target alcedo_vulkan_pipeline_probe
python scripts\amd_opencl\amd_vulkan_check.py check             # each null device x each catalog kernel
python scripts\amd_opencl\amd_vulkan_check.py check --kernels build\install\bin\vulkan   # the installed kernel folder
python scripts\amd_opencl\amd_vulkan_check.py check --device NAVI48 PHOENIX1              # some devices only
```

### 5.2 Vendor compiler linter of the kernels / 内核的厂商编译器检查

| English | 中文 |
| --- | --- |
| Some vendor Vulkan compilers miscompile valid SPIR-V. `scripts/vulkan/spirv_vendor_lint.py` finds these forms in the kernel modules. Each rule has the SPIR-V form, its safe form, the affected driver, and the record (issue). The safe form is valid on every GPU, so a kernel uses it everywhere. | 一些厂商的 Vulkan 编译器会把有效的 SPIR-V 编译错。`scripts/vulkan/spirv_vendor_lint.py` 在内核模块中查找这些形式。每条规则包含 SPIR-V 形式、安全形式、受影响的驱动和记录（issue）。安全形式在所有显卡上都有效，因此内核在所有平台上都使用安全形式。 |
| The kernel build runs the linter on each module after `spirv-val`. A finding stops the build, and the module stays out of the kernel folder. CI runs the unit test of the linter and checks the kernel folder of the macOS build. | 内核构建在 `spirv-val` 之后对每个模块运行该检查。发现问题时构建停止，模块也不会进入内核目录。CI 运行该检查的单元测试，并检查 macOS 构建的内核目录。 |
| The rule table is `RULES` in the script. A new driver defect adds a rule and its check. A module that needs the form of a rule gets an entry in the `exceptions` of that rule, with the reason. | 规则表是脚本中的 `RULES`。新的驱动缺陷对应新增一条规则及其检查。确实需要某条规则所述形式的模块，在该规则的 `exceptions` 中登记，并写明原因。 |

```powershell
python scripts\vulkan\spirv_vendor_lint.py --rules                     # the rule table
python scripts\vulkan\spirv_vendor_lint.py build\debug\shaders\vulkan   # every module of a kernel folder
python -m unittest scripts/tests/spirv_vendor_lint_test.py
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
