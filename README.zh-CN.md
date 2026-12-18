<p align="center">
  <img src="docs/header.png" alt="AltRaw" width="25%"/>
</p>

<p align="center">
  <a href="https://aoraw.org/zh-cn/">项目网站</a> | <a href="https://aoraw.org/">Project website</a> | <a href="https://zidage.github.io/AlcedoStudio_docs/docs/intro">文档</a> | <a href="https://github.com/zidage/AltRaw/releases/tag/v0.3.8">下载 v0.3.8</a>
</p>

<p align="right"><a href="./README.md">English</a> | <a href="./README.zh-CN.md"><strong>简体中文</strong></a></p>

![License](https://img.shields.io/badge/License-Apache--2.0-blue)
![C++](https://img.shields.io/badge/C++-20-blue)
![Platforms](https://img.shields.io/badge/Windows%20%7C%20macOS%20(Apple%20Silicon)%20%7C%20Linux%20(x86__64)-lightgrey)

**AltRaw** 是一款免费、开源的 RAW 编辑器与照片图库。

照片导入后，你可以在同一个项目里浏览、评分和搜索，再用全程 32 位浮点的 GPU 管线冲洗 RAW，高像素的中画幅文件也能流畅编辑。影集和每张照片的完整编辑历史都存在一个项目文件里，备份就是复制这个文件。

支持 Windows 10/11（x64）、搭载 Apple Silicon 的 Mac，从 0.3.8 起也支持 x86_64 Linux（实验性的 AppImage）。三个平台都用 Vulkan 在 GPU 上渲染。

<p align="center">
  <img src="docs/images/editor.jpg" alt="AltRaw 编辑器：草地上的羊群，左侧是检视卡片，右侧是色调和色调曲线面板" width="100%"/>
  <br/><sub>照片：zidage</sub>
</p>

<details>
<summary><strong>演示视频</strong>（两段短视频）</summary>

编辑器

https://github.com/user-attachments/assets/d70cd10d-2045-42f3-a67d-97ab3ef9874b

图库

https://github.com/user-attachments/assets/ae0d9773-220e-4901-90f6-1989f58b0462

</details>

## 0.3.8 更新内容

> [!WARNING]
> **更新之前，请备份所有项目文件（`.alcd`）。** 0.3.8 一打开项目就会修改项目文件，这个修改无法撤销。在 0.3.7 或更早版本中编辑过的照片，在 0.3.8 中观感会变化，因为 ALDRT 取代了 OpenDRT，LMMSE 取代了 RCD。如果已完成作品的观感必须保持不变，请先用 0.3.7 导出。全部改动见[更新说明](docs/changelog/0.3.8.zh-CN.txt)。

- **ALDRT** 是新的默认显示变换。在 RTX 3080 Laptop GPU 上，渲染一帧 4500 万像素的画面用时 5.15 ms，OpenDRT 需要 13.74 ms。
- **LMMSE** 是新的 Bayer 去马赛克算法。高反差边缘的伪色比 RCD 少，速度约为 RCD 的三倍。
- **检视卡片与取色**：照片旁最多同时显示三个示波器，指针下的像素会在每一个示波器上标出。
- **对比**：A 和 B 直接显示在编辑器视口中，对比时可以缩放和平移。
- **白平衡吸管、HSL 吸管**，以及八个命名色带，橙色有了独立的色带。
- **项目维护**：找出重复条目、丢失的源文件，以及导入后发生变化的源文件。由 ClearSights 贡献。
- **Vulkan 成为唯一的 GPU 后端。** 显卡没有 Vulkan 1.3 驱动时，请使用 [0.3.8 预览版](https://github.com/zidage/AltRaw/releases/tag/v0.3.8-preview)，它是最后一个带 CUDA、OpenCL 和 Metal 的版本。
- **Linux AppImage（实验性）。** Linux 移植由 steveyang137 开始。
- **Apache-2.0。** AltRaw 的许可证由 GPL-3.0 改为 Apache-2.0，见[许可证](#许可证)。

## 核心特性

- **场景参考的节点式色彩管线**  
  从解码到显示渲染变换，全链路以 32 位浮点保留 RAW 文件的完整动态范围。调色过程组织为直观的节点图：`Develop` 节点完成 RAW 解码与色彩空间转换，输出场景参考的 AP1 图像；后续可串联任意数量带独立蒙版的 `Color Grade` 节点，在 ACEScc（同一组场景值的对数编码）中调色。最终画面由 ALDRT（AltRaw 显示变换）或内置的 ACES 2.0 输出变换形成，也可以交给光谱胶片模拟 Film Print（胶片印片）。

- **基于 DAG 的 GPU 交互管线**  
  调色处理采用有向无环图（DAG）架构，在 Windows、Linux 和 macOS（通过 MoltenVK）上都以 Vulkan 做全程 32 位浮点计算。RAW 解码、几何变换、蒙版和阴影/高光的局部色调图都会缓存，因此调整 Color Grade 节点的滑块时，只重算各个 Color Grade 节点和显示变换，不会重新解码 RAW。拖动时预览即时更新，松开后呈现完整画质；放大查看时只计算屏幕上可见的区域，最高按 1:1 计算，打开大文件也不需要离线代理。

- **检视卡片与取色**  
  左侧面板顶部最多显示三张卡片，可从导航器、直方图、波形图、RGB 分量图和矢量示波器中选择。指针移到照片上，胶片条上方的一行显示该点的颜色数值，各个示波器和色调曲线同时标出这个点。按 P 可固定最多四个点。

- **风格化工具箱：光谱胶片模拟、胶片 LUT 与颗粒**  
  胶片印片以光谱方式模拟 30 款彩色负片和 5 款彩色反转片：场景光让各感光层曝光，显影形成染料，负片再印放到摄影相纸或电影印片胶片上，或经扫描反相后输出 SDR 或 HDR；反转片以灯箱观看方式呈现。颗粒随 16mm、35mm、70mm 片幅和各片种的颗粒度数据变化。另有 113 款胶片 LUT，并支持任意色彩空间的自定义 3D CUBE LUT。

- **AI 蒙版**  
  一键选择主体、背景、天空或人物，也可以通过点选、绘制路径或框选来选择任意物体。支持添加、减去选区，调整羽化和扩展，并可按明度和色相范围限制任意蒙版。模型在本机运行；已保存的蒙版存放在项目中，渲染时无需重新运行模型。

- **AI 降噪**  
  神经网络在编辑和导出时为 Bayer RAW 文件一步完成降噪与去马赛克。模型在本机运行，Windows 使用 DirectML，Apple Silicon 使用 Apple 神经网络引擎；在 RTX 3080 或 M4 Mac 上，一张 4500 万像素的照片约需半秒。

- **轻量本地图库（DuckDB + 本地 CLIP）**  
  图库是内嵌的 DuckDB 数据库，照片越来越多时筛选依然很快。本地运行的多语言 CLIP 模型在导入时为照片打上语义标签，用于自然语言搜索，全程不经过云端。照片可以导入项目，也可以挂载文件夹并跟随磁盘上的变化。层级影集、星级和编辑标记帮助整理图库，项目维护负责清理重复和丢失的条目。

- **类似 Git 的分支化历史**  
  每次修改都记录在非线性的版本树中，可随时从任意历史步骤切出新版本进行比对，所有操作均可永久撤销，并支持将 Look 局部或完整批量应用至其他照片。任意版本都可以保存为编辑预设，再应用到其他照片。

- **1:1 的命令行与智能体协同**  
  图形界面中的每个交互（从筛片、调滑块到分支管理）在 `alcedo-cli` 中均有对应命令。配合 [alcedo-skills](https://github.com/zidage/alcedo-skills)，Claude Code 或 Codex 等智能体可以在后台批量处理，或在当前窗口中协同调色，将静态预设转变为能理解画面内容的动态脚本。

## 功能一览

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/display-transform.jpg" alt="云下的山峰，显示变换面板选中 ALDRT，显示它的滑块和编码设置"/>
      <br/><b>ALDRT</b><br/>
      默认的显示变换。明亮的颜色平滑地过渡到白色，色相保持不变，就像 Kodak 2383 印片。七个滑块调整 SDR 和 HDR 的观感。<a href="docs/features.zh-CN.md#aldrt">详细</a>
      <br/><sub>照片：zidage</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/film-print.jpg" alt="沙漠中的岩石拱门，胶片印片面板打开胶片浏览器，列出 Kodak、Fujifilm 和 Agfa 的负片与电影胶片"/>
      <br/><b>胶片印片</b><br/>
      光谱胶片模拟，包含 30 款彩色负片和 5 款反转片，可印放到相纸或电影印片胶片上，也可以扫描后输出 SDR 或 HDR。<a href="docs/features.zh-CN.md#胶片印片">详细</a>
      <br/><sub>照片：LaurentFromSF 及其他 <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw 作者，CC BY-SA 4.0</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/inspect-cards.jpg" alt="RGB 分量图卡片上打开的卡片类型菜单，列出导航器、直方图、波形图、RGB 分量图和矢量示波器"/>
      <br/><b>检视卡片</b><br/>
      照片旁最多同时显示三个示波器，可从导航器、直方图、波形图、RGB 分量图和矢量示波器中选择。<a href="docs/features.zh-CN.md#检视卡片">详细</a>
      <br/><sub>照片：Ryan Breitkreutz，Signature Edits 免费 RAW 素材</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/color-probe.jpg" alt="一张人像上固定了三个取色点，矢量示波器、RGB 分量图和色调曲线上都标出了这三个点"/>
      <br/><b>取色</b><br/>
      指针下的像素会在每个示波器和色调曲线上标出。按 P 可固定最多四个点。<a href="docs/features.zh-CN.md#取色">详细</a>
      <br/><sub>照片：Ryan Breitkreutz，Signature Edits 免费 RAW 素材</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/comparison.jpg" alt="一张泳池航拍照片在编辑器视口中分为 A、B 两侧，右侧是对比设置"/>
      <br/><b>对比</b><br/>
      A 和 B 共用编辑器视口，对比时可以缩放和平移。<a href="docs/features.zh-CN.md#对比">详细</a>
      <br/><sub>照片：Ryan Breitkreutz，Signature Edits 免费 RAW 素材</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/masks.jpg" alt="海边悬崖上空的 AI 天空蒙版，以红色叠层显示，右侧是 AI 蒙版面板"/>
      <br/><b>AI 蒙版</b><br/>
      选择主体、背景、天空、人物，或你用点选、路径、框选标出的任意物体。模型在本机运行。<a href="docs/features.zh-CN.md#ai-蒙版">详细</a>
      <br/><sub>照片：Ryan Breitkreutz，Signature Edits 免费 RAW 素材</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/ai-denoise.jpg" alt="夜间的火舞表演，RAW 解码面板中开启了 AI 降噪"/>
      <br/><b>AI 降噪</b><br/>
      在编辑和导出时为 Bayer RAW 一步完成降噪与去马赛克，在 RTX 3080 或 M4 Mac 上处理一张 4500 万像素的照片约需半秒。<a href="docs/features.zh-CN.md#ai-降噪">详细</a>
      <br/><sub>照片：Gerd Mann，<a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw，CC BY-SA 4.0</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/presets.jpg" alt="编辑器中的古代遗迹照片，左侧是预设浏览器和版本列表"/>
      <br/><b>版本与预设</b><br/>
      每一次编辑都记录在可分支的历史中。把版本拖到预设区即可保存，把预设拖到版本区即可应用。<a href="docs/features.zh-CN.md#编辑预设">详细</a>
      <br/><sub>照片：SAAM 及其他 <a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw 作者，CC BY-SA 4.0</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/images/library.jpg" alt="挂载文件夹的图库网格，侧栏显示“磁盘”区域，相册检查器按拍摄日期分组"/>
      <br/><b>图库</b><br/>
      导入照片或挂载文件夹。项目维护找出重复条目，以及丢失或改动过的源文件。<a href="docs/features.zh-CN.md#图库">详细</a>
      <br/><sub>缩略图：<a href="https://discuss.pixls.us/c/processing/playraw/">pixls.us</a> Play Raw 的照片（CC BY-SA 4.0），作者包括 Acroniix、aka、Duecki1、Haematopus、LaurentFromSF、Pat David、Pberg、Popanz 和 Sean_Liu</sub>
    </td>
    <td width="50%" valign="top">
      <img src="docs/images/search.jpg" alt="搜索面板，显示搜索范围、自然语言搜索开关、一条命令和三张匹配的照片"/>
      <br/><b>搜索</b><br/>
      按文件名、EXIF 和 AI 标签搜索，也可以用自己的话描述照片。<a href="docs/features.zh-CN.md#搜索">详细</a>
      <br/><sub>照片：zidage</sub>
    </td>
  </tr>
</table>

RAW 解码、节点调色、LUT、导出和 alcedo-cli 的介绍见[功能详解](docs/features.zh-CN.md)。

## 系统要求

- **Windows** 10 或 11，x64，GPU 及其驱动需支持 Vulkan 1.3。
- **macOS** 13.3 或更高版本，Apple Silicon（M1 或更新）。Vulkan 通过应用内附带的 MoltenVK 运行。
- **Linux（实验性）**：x86_64，需要 Vulkan 1.3 驱动，可用于 Wayland 和 X11 会话。AppImage 在 Ubuntu 22.04 上构建，可以在 glibc 2.35 及以上的发行版上启动。它使用发行版自带的 Vulkan 加载器和 libOpenGL（Ubuntu 上是 `libvulkan1` 和 `libopengl0`）。目前只在软件 Vulkan 驱动上运行过，非常欢迎在真实 Linux 显卡上试用并反馈。Linux 上暂不支持所有 AI 功能。应用内更新覆盖 Windows 和 macOS；Linux 上请从发布页下载新的 AppImage。
- 0.3.8 预览版是最后一个带 CUDA、OpenCL 和 Metal 后端的版本。GPU 没有 Vulkan 1.3 驱动时，请使用 [AltRaw 0.3.8 预览版](https://github.com/zidage/AltRaw/releases/tag/v0.3.8-preview)。
- 内存至少 8 GB，大型图库建议 16 GB 或以上。

在 Linux 上启动 AppImage：

```sh
chmod +x AlcedoStudio-0.3.8-Linux-x86_64.AppImage
./AlcedoStudio-0.3.8-Linux-x86_64.AppImage
```

## 常见功能需求（FAF）

以下是用户最常提出的功能需求，每项都对应一个 issue。欢迎在 issue 中点 👍 或留言，说明你的使用场景。

| 功能 | Issue |
| --- | --- |
| 一键重置照片的全部调整 | [#1324](https://github.com/zidage/AltRaw/issues/1324) |
| 更多锐化与清晰度选项（半径、阈值、细节） | [#1327](https://github.com/zidage/AltRaw/issues/1327) |
| 绘制平行线进行几何校正 | [#1328](https://github.com/zidage/AltRaw/issues/1328) |

### 不予考虑的功能

- 算法镜头模糊
- 超分辨率
- 换天/换脸
- 生成式内容

我不会为了一些使用频率只有万分之一、且违背我心目中摄影本质的***技术奇观***而让我的软件变得臃肿。如果你喜欢以上的那些功能，你可以使用 CLI 连通你自己的处理脚本，并使用适合后续调整的格式（比如 32-bit EXR）来传递图像。

## 文档

用户指南和开发者说明请见[文档网站](https://zidage.github.io/AlcedoStudio_docs/docs/intro)，各项功能的详细介绍见[功能详解](docs/features.zh-CN.md)。从源码构建请参阅 [docs/build_from_source.md](docs/build_from_source.md)，各版本的更新说明位于 [docs/changelog/](docs/changelog/)。如需从终端、脚本或 AI 智能体控制 AltRaw，请参阅 [alcedo-cli 文档](https://github.com/zidage/alcedo-skills/blob/main/skills/alcedo/references/README.md)（英文）。该文档属于 [alcedo-skills](https://github.com/zidage/alcedo-skills) 仓库中的智能体技能。

## 致谢

AltRaw 基于许多开源项目及其作者的工作。

- 社区贡献：ClearSights 编写了项目维护（[#1236](https://github.com/zidage/AltRaw/pull/1236)）和导入时跳过重复文件（[#798](https://github.com/zidage/AltRaw/pull/798)）；steveyang137 开始了 Linux 移植（[#87](https://github.com/zidage/AltRaw/pull/87)）。
- 截图中的照片来自 Ryan Breitkreutz（Signature Edits 免费 RAW 素材）、[pixls.us](https://discuss.pixls.us/c/processing/playraw/) 的 Play Raw 社区（CC BY-SA 4.0）和 zidage，每张截图下方都写明了作者。
- 胶片模拟 LUT 来自 [JanLohse/spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) 和 [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm)。
- 胶片印片的光谱模拟受 [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm) 和 [DhaliwalX/fotufilm-engine](https://github.com/DhaliwalX/fotufilm-engine) 启发。胶片数据使用 [spectral_film_lut](https://github.com/JanLohse/spectral_film_lut) 数字化的数据手册，以及 fotufilm 的 Astia 100F 配置文件（CC BY-SA 4.0）。
- AI 蒙版使用 [SAM 2.1](https://github.com/facebookresearch/sam2)（Hiera tiny）完成点选、路径和框选，使用 [S3OD](https://github.com/KupynOrest/s3od)（[s3od-synth 权重](https://huggingface.co/okupyn/s3od-synth)，图像编码器为 [DINOv3](https://github.com/facebookresearch/dinov3)）完成主体抠图（matting）。
- AI 降噪使用在 [alcedo-denoise-lab](https://github.com/zidage/alcedo-denoise-lab) 中微调的 UtNet2 模型，起始权重为 Benoit Brummer 与 Christophe De Vleeschouwer 公开的 [RawNIND](https://github.com/trougnouf/rawnind_jddc) 权重（CC BY 4.0），训练数据为 [Raw Natural Image Noise Dataset](https://doi.org/10.14428/DVN/DEQCIM)。
- 部分相机色彩矩阵来自 [rawtoaces-data](https://github.com/AcademySoftwareFoundation/rawtoaces-data)。
- 神经网络去马赛克模型蒸馏自 [mgharbi/demosaicnet](https://github.com/mgharbi/demosaicnet)（[Gharbi 等，2016](https://groups.csail.mit.edu/graphics/demosaicnet/)）。
- LMMSE 去马赛克依据 Zhang 与 Wu，"Color demosaicking via directional linear minimum mean square-error estimation"（IEEE Transactions on Image Processing，2005）编写。
- 高光重建依据 [Zhang 与 Brainard，"Estimation of saturated pixel values in digital color imaging"](https://doi.org/10.1364/JOSAA.21.002301)（JOSA A，2004）编写。
- ALDRT（AltRaw 显示变换）依据公开发表的论文和规范编写：[Naka 与 Rushton](https://doi.org/10.1113/jphysiol.1966.sp008001)（1966）的色调曲线、[ITU-R BT.2390](https://www.itu.int/pub/R-REP-BT.2390) 和 [ITU-R BT.2408](https://www.itu.int/pub/R-REP-BT.2408)，以及 ACES Reference Gamut Compression。
- ACES 2.0 输出变换依据 [aces-aswf/aces-core](https://github.com/aces-aswf/aces-core) 实现。
- 胶片颗粒基于 [Realistic Film Grain Rendering](https://doi.org/10.5201/ipol.2017.192)（IPOL 2017）。
- RAW 解码使用 [LibRaw](https://www.libraw.org/)，镜头校正使用 [Lensfun](https://lensfun.github.io/)，图像读写使用 [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO) 和 [OpenCV](https://opencv.org/)，色彩管理使用 [OpenColorIO](https://opencolorio.org/)，图库使用 [DuckDB](https://duckdb.org/)，界面使用 [Qt](https://www.qt.io/) 和 [QuickQanava](https://github.com/cneben/QuickQanava)。

完整的第三方组件及其许可证列表请参阅 [THIRD_PARTY_NOTICE.txt](THIRD_PARTY_NOTICE.txt) 和 [third_party_licenses/](third_party_licenses/)。

ACES 是美国电影艺术与科学学院（A.M.P.A.S.）的商标。AltRaw 是独立项目，与 A.M.P.A.S.、Academy Software Foundation 以及上文提到的其他上游作者均无关联，也未获得其认证或背书。文中提及这些名称仅用于标明相应的技术。Kodak、Fujifilm 等胶片名称是其所有者的商标，在此仅用于标明胶片印片所模拟的胶片。

## 许可证

AltRaw 使用 Apache 许可证 2.0 版（Apache-2.0）。v0.1.2 至 v0.3.8-preview 版本使用 GPL-3.0-only 许可证。请参阅 [LICENSE](LICENSE) 和 [NOTICE](NOTICE)。
