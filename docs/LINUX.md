# Linux 平台支持（构建、桌面集成与已知差异）

本文记录在 **Ubuntu 24.04 / aarch64** 上把 SoleView 编译成原生 Linux 程序的过程、
改动清单与验收结果。原则是**最小侵入**：能用平台条件编译隔开的一律不改逻辑，
Windows 分支的行为保持原样。

## 1. 环境

| 项 | 实测取值 |
|---|---|
| 发行版 | Ubuntu 24.04.5 LTS (noble) |
| 架构 | aarch64（x86_64 同样适用，见下） |
| 编译器 / 构建 | GCC 13.3.0、CMake 3.28.3、Ninja 1.11.1 |
| Qt | 6.11.2 官方二进制包（`/opt/Qt/6.11.2/gcc_arm64`） |

项目按 Qt 6.11 开发（`QStyleHints::colorScheme`、`QColorSpace::TransferFunction::St2084/Hlg`、
`QList::indexOf(..., CaseSensitivity)` 等 6.5/6.7+ 接口）。Ubuntu 仓库只有 Qt 6.4.2，
直接编译会大面积报错，因此用 `aqtinstall` 取与项目一致的版本：

```bash
pip install --index-url https://pypi.org/simple aqtinstall
# arm64 主机
python3 -m aqt install-qt linux_arm64 desktop 6.11.2 linux_gcc_arm64 -O /opt/Qt -m qtimageformats
# x86_64 主机把主机名换成 linux、架构换成 linux_gcc_64
```

系统依赖（apt）：

```bash
# 编译链与解码库
build-essential cmake ninja-build pkg-config
libraw-dev libheif-dev libwebp-dev libopenjp2-7-dev libtiff-dev libjpeg-dev
libpng-dev zlib1g-dev libarchive-dev libjxl-dev libopenexr-dev
# Qt 运行期（xcb 平台插件、中文字体）
libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0
libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 libxkbcommon-x11-0
libgl1-mesa-dri libfontconfig1 fonts-noto-cjk
# .ts → .qm（官方 Linux 包不含 LinguistTools，见 §2）
qt6-l10n-tools
# HEIC/HEIF 实际解码能力：只有容器解析、缺插件时解不出像素
libheif-plugin-libde265 libheif-plugin-dav1d libheif-plugin-ffmpegdec
# 安装菜单项时需要（从 resources/soleview.ico 拆各尺寸 PNG）
imagemagick
```

实测链接进二进制的后端（`ldd` 可复核）：libraw（RAW）、libheif（HEIC/AVIF）、
libwebpdemux、libopenjp2（JPEG2000）、libjxl（JPEG XL）、OpenEXR、libtiff、
libjpeg、libarchive（ZIP/RAR 直读）、静态 libpng。

## 2. 构建与测试

```bash
tools/build-linux.sh                     # 装依赖 + 配置 + 编译
# 等价于手动：
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
      -DCMAKE_PREFIX_PATH=/opt/Qt/6.11.2/gcc_arm64
cmake --build build -j"$(nproc)"
```

产物：`build/soleview`（主程序，约 6.8 MB）、`build/soleview-pano`、
`build/soleview-live`，以及 85 个测试可执行文件。Qt 装在 `/opt` 时运行需带
`LD_LIBRARY_PATH=<Qt>/lib`（`install-desktop.sh` 生成的启动器已处理）。

测试：**85 个用例，79 通过（93%）**，6 个失败均源于平台/依赖版本语义差异，见 §5。
GUI 用例对运行环境有硬要求，务必按此跑：

```bash
Xvfb :9 -screen 0 1920x1080x24 &   # 屏幕必须 ≥ 1920×1080
DISPLAY=:9 openbox &               # 必须有窗口管理器（激活/焦点语义）
DISPLAY=:9 ctest --test-dir build -j1   # 必须串行，GUI 用例共用一块屏
```

## 3. 安装到应用菜单

```bash
sudo packaging/linux/install-desktop.sh              # 安装
sudo packaging/linux/install-desktop.sh --uninstall  # 卸载（只删这三样）
```

脚本做四件事：写薄启动器 `/usr/local/bin/soleview`、从 `resources/soleview.ico`
拆 16–256 px 共 9 档 PNG 到 hicolor 主题、写 `.desktop`（`Categories=Graphics;Viewer;Photography;`）、
刷新 `update-desktop-database` + `gtk-update-icon-cache`。

几个踩过的点（脚本已处理）：

- **`Exec`/`TryExec` 用绝对路径。** 桌面规范规定 `TryExec` 解析失败就隐藏整条入口。
  实测 `mate-panel` 的 `PATH` 不含 `/usr/local/bin`，写裸命令名会表现为「装了但菜单里看不到」。
- **`StartupWMClass=SoleView`。** 窗口 `WM_CLASS` 是 `soleview`/`SoleView`，
  不写这项从菜单启动后任务栏会多一个无图标窗口。
- **MIME 列表不能出现 `jpeg-image/x-jxl`。** 未注册类型会让 `desktop-file-validate` 报错。
- **图标按尺寸分目录。** 只装一张 256 px，菜单/任务栏各自动缩放，小尺寸下发虚。

设为默认看图程序：

```bash
for t in image/png image/jpeg image/gif image/bmp image/tiff image/webp \
         image/avif image/heic image/heif image/x-jxl image/x-exr image/x-icon \
         image/vnd.adobe.photoshop image/x-canon-cr2 image/x-canon-cr3 \
         image/x-nikon-nef image/x-sony-arw image/x-adobe-dng; do
  xdg-mime default soleview.desktop "$t"
done
```

未包含 `image/svg+xml`：SVG 常被浏览器/矢量工具接管，需要时单条加即可。

## 4. 改动清单

9 个已有文件 + 2 个新增文件。逐条说明见下表；每一项都只在非 Windows 生效，
或在 Windows 上保持等价行为。

| # | 文件 | 改动 |
|---|---|---|
| 1 | `CMakeLists.txt` | `LinguistTools` 由必需改为可选；缺失时用系统 `lrelease` 编 `.qm` 并 `qt_add_resources` 到同一 `:/i18n` 前缀 |
| 2 | `CMakeLists.txt` | 主目标与两个测试目标的 `dwmapi/psapi/ole32/shell32/uuid/imm32` 收进 `WIN32` 条件（集中为 `SOLEVIEW_WIN_LIBS`） |
| 3 | `src/HeifLoader.cpp` | `heif_sequences.h` / `heif_track_*` 按 `LIBHEIF_HAVE_VERSION(1,19,0)` 保护；低版本时动画 HEIC 返回「无动画」 |
| 4 | `src/HeifLoader.cpp` | `heif_image_get_plane_readonly2` 低版本回退到 `readonly`，并适配 `int*` 与 `size_t*` 两种 `out_stride` |
| 5 | `src/ExtraImageLoader.cpp` | libjxl 颜色查询接口按版本补 `JxlPixelFormat*` 参数（`< 0.9` 需要） |
| 6 | `src/RotateLossless.cpp` | `<io.h>/<windows.h>` 条件包含；`_commit()` → `fsync()`；`MoveFileExW(MOVEFILE_REPLACE_EXISTING)` → POSIX `rename()`（同样原子替换） |
| 7 | `src/SettingsDialog.cpp` | `<shobjidl.h>` 移入 `Q_OS_WIN` |
| 8 | `src/SettingsDialog.cpp` | `nativeEvent()` 的 `WM_GETMINMAXINFO` / `WM_NCHITTEST` 加平台保护，非 Windows 交回基类 |
| 9 | `src/SettingsDialog.cpp` | 修 `QComboBox[fluent="v2"]:open` 的令牌拼写 `@GenControlLine@` → `@GenCtrlLine@`（未定义令牌会让 Qt 丢弃整张 QSS 并报「Could not parse stylesheet」，**与平台无关**） |
| 10 | `src/SettingsDialog.cpp` | 「Windows 集成」页非 Windows 不注册，导航图标表同步少一项 |
| 11 | `src/SettingsDialog.cpp` | 「打开默认应用…」Linux 分支改为提示 `xdg-mime default ...` 命令 |
| 12 | `src/MainWindow.cpp` | 重构 `#ifdef Q_OS_WIN` 边界：`actualTopmost()` / `applyTopmost()` / `toggleFullscreen()` / `changeEvent()` 恢复跨平台编译，`nativeEvent()` / `applyNativeFrameStyles()` 补非 Windows 空实现。原代码把这四个**跨平台**函数圈在 Win32 块里，非 Windows 链接期 undefined reference；`changeEvent` 里还带着全屏几何/尺寸锁逻辑，缺了会退化 |
| 13 | `src/MainWindow.cpp` | `keypress:` 探针的 `VK_*` / `PostMessageW` 按平台分流，非 Windows 投递 `QKeyEvent`（该探针被 25 个界面回归用例复用） |
| 14 | `src/MainWindow.cpp` | `onOpen()` 非 Windows 走项目自带的 `makeOpenPickerDialog()`（Qt 选择器 + 「打开文件夹」按钮）取代 `IFileOpenDialog` |
| 15 | `src/Wallpaper.cpp` | 新增 Linux 壁纸后端：GNOME/Cinnamon/MATE 走 `gsettings`，Xfce 走 `xfconf-query`，都不可用时给可读报错 |
| 16 | `src/EdgeResizer.{h,cpp}`（新增） | 无边框窗口的边框缩放：自判命中（外沿 8px，四角＝同时命中两边）+ 覆盖光标 + 优先 `startSystemResize`、返回 false 才手动改几何 |
| 17 | `src/MainWindow.cpp`、`src/SettingsDialog.cpp` | 两处各挂一个 `EdgeResizer`（仅非 Windows 编译）：主窗口与设置页都是 `FramelessWindowHint`，原来靠 `WM_NCHITTEST` 缩放，非 Windows 没有这一层 |

### 4.1 无边框窗口的缩放

Windows 靠 `WS_THICKFRAME` + `WM_NCHITTEST` 由系统缩放。移植后第一版直接把命中
交给 `QWindow::startSystemResize(edges)`，实测无反应。原因是 **Qt 6 的 xcb 平台插件
没有实现该方法**：`QPlatformWindow::startSystemResize` 是基类的空实现（`return false`），
只有 Windows 与 Wayland 的插件覆写了它。X11 上必须自己算几何。

`EdgeResizer` 的做法：

1. 挂在 `qApp` 上做**应用级**事件过滤器，抢在顶栏/画布之前拦截（否则 press 被吃掉，边框拉不动）。
2. 命中带 8px；四个角天然是「同时命中两条边」，不需要单独判断角。
3. 按下 `grabMouse()`，拖动按增量 `setGeometry()`，并夹住 `minimumSize()`
   （主窗口 360×260、设置页 `kDlgMinW/MINH`）。
4. 释放 / `WindowDeactivate` / `Hide` 时释放抓取、撤掉光标，避免鼠标被窗口扣住。
5. 光标用 `QApplication::setOverrideCursor`，而不是 `setCursor`——画布与顶栏各自设过
   指针样式，逐个改回容易丢掉它们原本的样式。

一个坑：`qApp` 事件过滤器里收到的接收者**不一定是 `QWidget`**。鼠标落在画布空白处时
接收者是 `QWidgetWindow`（一个 `QWindow`），只有落在具体控件上才是 `QWidget`。
按「`qobject_cast<QWidget*>` 为空就跳过」写会让画布上的边角全部失效；现在的判定
同时认 `watched == this`、`watched == windowHandle()` 与 `isAncestorOf(w)`。

实测（1920×1080 + openbox，`wmctrl -lG` 读几何）：右边缘 +150 → 宽 1080→1230；
底边 +100 → 高 815→915；左上角 −100/−60 → 位置与尺寸同时变；向左极限拖宽度精确停在
360（`minimumSize`）；设置页右边缘 +110 → 1068→1178。

### 4.2 仍为 Windows 专有、Linux 上自动退化的模块

这些源码本身已有 `Q_OS_WIN` 保护，不影响编译与运行：DWM 亚克力/圆角/阴影、
`ImmAssociateContext` 关 IME、`SetWindowPos` 原生置顶切带、GPU RHI 画布
（`RhiCanvas` 仅 Windows 编译，Linux 走软件画布）、资源管理器壳扩展（`shell-ext/`）、
Media Foundation 视频解码（`soleview-live`）。

## 5. 测试结果与失败归因

**85 个用例，79 通过，6 失败。** 逐条归因如下，均不是移植缺陷：

| 用例 | 断言 | 归因 |
|---|---|---|
| `tilestore.pure` | 删除被占用的文件应失败 | Windows 文件锁语义。注释本来就写「Windows 上 DeleteFile 失败」；POSIX 允许删除已打开文件，故墓碑/回收断言不成立 |
| `hdr-chunk.pure` | 单线程与分块解码 `memcmp` 完全一致 | 测试自身的脆弱点：差异全在 `Format_RGB888` 行尾对齐填充（`1307×3=3921`，`bytesPerLine=3924`），填充字节来自未初始化堆内存。用探针逐字节分离后确认**像素字节差异 = 0**，仅 99~102 字节填充不同。Windows 新堆页通常是零页，故上游不暴露 |
| `rotate-lossless.pure` | 只读文件写入必须失败 | 以 uid 0 运行，只读权限位对 root 不生效。该用例其余 7 段全部通过 |
| `formats.pure` | 合成哈苏 3FR 必须 `isNull` + `CompressedRaw` | libraw 版本差异：Ubuntu 为 0.21.2，能打开该合成 TIFF 并出图，与「LibRaw 必然打不开」的假设冲突 |
| `shortpath.pure` | 8.3 短文件名折叠后锚点应为 1 | `GetLongPathNameW` 折叠短名是 Windows 专有语义 |
| `dir-watch.pure` | UNC 路径 `\\SERVER\Share\Pics` 应被接受 | UNC/网络盘目录监听是 Windows 专有语义 |

两项曾失败、靠补环境修好的，记录在此以免误判：

- `heif-icc.pure`：起初只装了 `libheif-plugin-aomdec`（AV1）缺 `libheif-plugin-libde265`（HEVC），装上后通过。
- `chrome_popup.dock_hotzone_hover`：虚拟屏只有 1280×720，窗口被压到 620 px 高，
  用例写死的 `hover:540:745` 落到窗口外。换 1920×1080 后 25 个界面用例全部通过。

## 6. 运行验收（实机）

- 单图打开、棋盘格透明底、状态栏 `800 × 600 · 330 KB · PNG`；
  JPEG/WebP/TIFF/GIF/BMP 五种解码尺寸与体积均正确。
- 图片总览网格、异步缩略图、页码；图片信息浮层（大小/位深/打印尺寸 + 直方图）；
  双页并排（状态栏合并尺寸 `2400 × 900`）。
- 底部悬停热区唤出控制胶囊（打开文件夹/总览/缩略图/缩放/全屏/翻页/滑块/壁纸）；
  右键菜单、HUD、批量转换与 Gamma 对话框均正常。
- 设置页 12 个导航项（Windows 集成页已隐藏）、深浅主题切换、开关控件、页脚按钮对齐正常。
- 删除到回收站：文件出现在 `~/.local/share/Trash/files/` 并生成 `.trashinfo`，
  目录索引自动前进（`AsyncTrash` 走 Qt 的 XDG 实现，`ComGuard` 在 Linux 上编译为空）。
- 设壁纸：`gsettings set org.gnome.desktop.background picture-uri ...` 写入成功并可读回。
- 25 个界面回归用例全绿。

## 7. 已知限制

1. **窗口材质**：DWM 亚克力/磨砂/圆角/原生阴影在 Linux 不存在，界面退化为纯色描边；
   「主题与材质」里的磨砂开关无视觉效果。若要原生观感，需要 WM 侧的合成器配合。
2. **置顶**：走 Qt flags 路径（`applyTopmost()`），少数 WM 下会有轻微重绘。
3. **输入法**：`ImmAssociateContext` 关 IME 是 Windows 专有；看图窗口仍会被输入法挂上，
   但没有文本输入控件，实际无影响。
4. **GPU 画布**：`RhiCanvas`（D3D11）仅 Windows 编译，Linux 用既有软件画布，
   超大图滚动弱于 Windows 版。若要补齐，对应实现是 QOpenGLWidget / QRhi 后端。
5. **组件**：`soleview-pano` 已编出；`soleview-live` 的视频解码依赖 Media Foundation，
   Linux 上只能靠 `PATH` 里的 `ffmpeg` 兜底，未实测（缺素材）。
6. **资源管理器集成**：`shell-ext/` 是纯 Win32 COM 壳扩展，Linux 无对应机制，
   相关设置页已隐藏或给出说明。
7. **翻译**：`.qm` 由系统 `lrelease`（Qt 6.4）编译，`.qm` 格式跨版本稳定；
   若要求与 Qt 6.11 完全同源，需装带 LinguistTools 的 Qt。
8. **菜单启动器指向构建目录**：`/usr/local/bin/soleview` 直接 `exec build/soleview`，
   好处是重编后菜单里立刻是新版本；代价是构建目录被清理后菜单项启动失败
   （`TryExec` 失效时桌面自动隐藏该条目）。长期固定安装可把二进制拷到 `/opt/soleview/`，
   再把启动器里的 `BIN` 指过去。
9. **本次只在 aarch64 上做了完整构建与手测**。x86_64 未实测：流程相同，只需把
   `QT_ARCH` 换成 `linux_gcc_64`；如果发行版的 libheif/libjxl/libraw 版本更新，
   §4 的版本宏会自动走新接口分支，理论上更省事，但没有跑过测试，不算已验证。
