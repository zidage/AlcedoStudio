# AltRaw Porcelain: Triad 02, 三色 A × ⌥ × 光谱

选定稿为三色左腿、带中横的蓝钢 A 和右上光谱。三颗滤片从上到下为红、绿、蓝。程序、安装器和安装包直接引用本目录中的文件，见“接入”一节。Preview.png 左侧为 Windows 和通用图，右侧为传统 macOS 图，两组小图依次为 64、48、40、32、24、16 像素。

## 母版与 Qt

- Source/AltRaw-Porcelain.blend 是 Blender 4.3 的 Cycles 正交场景，使用 OptiX。Source/AltRaw.svg 为单色矢量版，Source/AltRaw-Color.svg 为平面彩色版。SVG 用渐变近似渲染光谱。
- PNG/AltRaw-2048.png 是 sRGB 渲染母版。16 到 32 像素采用加宽色块与间隔的高对比绘制。新尺寸请按用途选择，避免从小图放大。
- 本目录的文件由手工制作，没有生成脚本。旧的 scripts/build_app_icons.ps1 用 cargo tauri icon 从一张母版缩放出全部尺寸，会覆盖单独绘制的小尺寸和平台处理，已归档到 altraw/deprecated/ao_app_icon。更换图标时替换本目录中的文件，然后运行 scripts/check_app_icon_assets.py。
- 本目录的 Source、Preview、MSIX 和设计工程不打进应用。

## 接入

| 位置 | 使用的文件 | 引用处 |
| --- | --- | --- |
| Windows EXE 资源（资源管理器、开始菜单、桌面快捷方式） | Windows/AltRaw.ico | altraw/src/config/ICON/alcedo_main.rc，OBJECT_DEPENDS 在 altraw/src/ui/alcedo_main/CMakeLists.txt |
| Windows 和 Linux 的窗口、任务栏、Alt+Tab | PNG/AltRaw-16.png 到 AltRaw-256.png，共 19 档 | altraw/src/config/resource.qrc，altraw/src/ui/alcedo_main/main.cpp |
| 快捷方式图标文件 bin/altraw_porcelain.ico | Windows/AltRaw.ico | altraw/src/ui/alcedo_main/CMakeLists.txt 安装，根 CMakeLists.txt 的 NSIS 快捷方式 |
| NSIS 安装器、卸载器，WiX 产品图标 | Windows/AltRaw.ico | 根 CMakeLists.txt 的 CPACK_NSIS_MUI_ICON、CPACK_NSIS_MUI_UNIICON、CPACK_WIX_PRODUCT_ICON |
| macOS 26 及以后的 Finder、Dock、应用切换器 | macOS/26/AltRaw.icon，由 actool 编译为 Contents/Resources/Assets.car | Info.plist 的 CFBundleIconName = AltRaw，altraw/src/ui/alcedo_main/Info.plist.in |
| macOS CFBundleIconFile | macOS/Classic/AltRaw.icns，原样复制为 Contents/Resources/AltRaw.icns | Info.plist 的 CFBundleIconFile = AltRaw.icns |
| DMG 卷图标 | macOS/Classic/AltRaw.icns | 根 CMakeLists.txt 的 CPACK_PACKAGE_ICON |
| Linux AppImage | PNG/AltRaw-16.png 到 AltRaw-512.png，共 8 档 | scripts/package_linux_appimage.sh |

- scripts/verify_windows_exe_icon.ps1 在构建后核对 EXE 的 RT_ICON 与 ICO 逐帧一致。scripts/verify_windows_install_tree.ps1 另核对 bin/altraw_porcelain.ico 与 ICO 相同，且安装目录中没有旧图标文件。
- scripts/verify_macos_install_tree.sh 核对 CFBundleIconName、CFBundleIconFile、Classic ICNS 内容、Assets.car 中的分层图标和旧系统平面图，且包内没有旧图标文件。
- scripts/check_app_icon_assets.py 在 CI 中核对本目录：ICO 各帧与同尺寸 PNG 像素一致，ICNS 各块与 iconset 逐字节一致，iconset 与 AppIcon.appiconset 相同，icon.json 引用的图层与 Assets 一致。

## Windows

- Windows/AltRaw.ico 包含 18 档，从 16 到 128 为 32 位 DIB 与透明掩码，256 为 PNG。EXE 资源、安装器、卸载器和快捷方式使用同一 ICO。
- 运行中的窗口图标使用 PNG 组，与 ICO 各帧为相同像素。Qt 按系统请求的尺寸选用对应 PNG，不缩放大图。
- Windows/MSIX 是可选的包清单资源，包含目标像素、两类 unplated 以及 100、125、150、200、400 五档比例。清单按基本名引用，例如 Square44x44Logo.png。当前没有 MSIX 包，这些文件不参与构建。
- 本机 System.Drawing.Icon(path, 256, 256) 选中了 128 帧。需要确定的 256 位图时使用 PNG/AltRaw-256.png。
- 图标缓存：资源管理器按文件路径和序号缓存图标。每次换标都使用新的快捷方式图标文件名，此前为 alcedo_studio_ao.ico，现在为 altraw_porcelain.ico。用户把 AltRaw 固定到任务栏时，Windows 复制开始菜单快捷方式，固定项引用旧版本的图标文件，而旧版本的卸载器会删除该文件。安装器因此改写当前用户已固定的 AltRaw.lnk，再运行 ie4uinit.exe -show 并发送 SHChangeNotify(SHCNE_ASSOCCHANGED)。
- 2026-12-18 的核对结果：NSIS 3.12 安装器和卸载器的 RT_ICON 与 ICO 的 18 帧逐字节一致。固定项改写在临时目录中验证，图标位置从 alcedo_studio_ao.ico 改为 altraw_porcelain.ico。

## macOS 15 及更早版本

- macOS/Classic/AltRaw.icns 含 16、32、128、256、512 pt 的 1x 和 2x 图。AltRaw.iconset 和 Assets.xcassets/AppIcon.appiconset 提供相同 10 张源图。传统版本带透明边距和外阴影。
- 在 Mac 上可以用 iconutil -c icns AltRaw.iconset -o AltRaw.icns 重新生成。
- macOS 13 到 15 通过 CFBundleIconName 读取 Assets.car 中 actool 为旧系统生成的平面图，不显示 Classic 渲染图。Classic ICNS 是 CFBundleIconFile，系统不读取 Assets.car 时使用它，它也是 DMG 卷图标。以下为 actool 26.3 的实测结果：
  - .icon 与同名 .appiconset 一起编译时，appiconset 被丢弃，Assets.car 与只编译 .icon 时相同，与输入顺序无关。
  - 把 .icon 放进 .xcassets 时，actool 忽略 .icon，只编译 appiconset。
  - --minimum-deployment-target 26.0 仍然生成旧系统平面图。
  - 因此任何 actool 输入都无法同时为 macOS 26 提供分层图标、为 macOS 15 提供 Classic 图。
- 尚未在 macOS 15 实机上核对 Finder 和 Dock。

## macOS 26 及以后

- macOS/26/AltRaw.icon 是手工生成的 Icon Composer 源包。包含瓷白渐变背景、蓝钢 Fold.svg、光谱 Option.svg、Ruby.svg、Emerald.svg、Cobalt.svg 五个独立前景。使用完整 1024 方形画布，圆角、反光和阴影交给系统。实际效果随系统外观变化。
- 构建在配置时用 xcrun --find actool 查找 Xcode 26 或更高版本的 actool，编译 .icon，只取 Assets.car。actool 另外生成的 AltRaw.icns 只有 16 和 128 pt，不使用。找不到合适的 actool 时，构建给出警告，包内只有 Classic ICNS，verify_macos_install_tree.sh 会拒绝该包。
- 2026-12-18 在 macOS 27.0.1 与 Xcode 26.3 上构建 macos-release 的 alcedo_main 并核对：Info.plist 含 CFBundleIconName = AltRaw 和 CFBundleIconFile = AltRaw.icns，Resources 中只有 AltRaw.icns 与 Assets.car，旧的 alcedo_studio_ao.icns 已删除。Assets.car 含 Default、Dark、Tinted 三种 IconImageStack 和旧系统平面图。同一路径上的 0.3.9 构建原先显示 AO 图标，重建后 NSWorkspace 立即返回分层渲染的新图标。
- 尚未用 Icon Composer 检查 Default、Dark、Mono 外观，也未核对 Option.svg 的渐变和三色顺序。

## 平台参考

- [Apple Icon Composer](https://developer.apple.com/documentation/xcode/creating-your-app-icon-using-icon-composer)
- [Apple App icons](https://developer.apple.com/design/human-interface-guidelines/app-icons/)
- [Apple Icon Set](https://developer.apple.com/library/archive/documentation/Xcode/Reference/xcode_ref-Asset_Catalog_Format/IconSetType.html)
- [Microsoft Windows app icon construction](https://learn.microsoft.com/en-us/windows/apps/design/style/iconography/app-icon-construction)
