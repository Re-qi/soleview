cmake_minimum_required(VERSION 3.16)
project(SoleView VERSION 0.9.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Concurrent PrintSupport Network Svg)
# LinguistTools（lrelease）不是所有 Qt 发行渠道都随包提供：Qt 官方 linux_arm64
# 官方二进制包就不带它。这里降级为可选——有则用 qt_add_translations，无则用
# 系统 lrelease 手工产出 .qm 再打进同一套 :/i18n 资源，界面行为保持一致。
find_package(Qt6 QUIET COMPONENTS LinguistTools)

# PSD 图层解析：MolecularMatters/psd_sdk（BSD-2-Clause，与本项目 MIT 兼容）。
# 自带 miniz，覆盖 RAW/RLE/ZIP/ZIP+Prediction、8/16/32bit、分组/蒙版/智能对象。
# 只用它做二进制解析，渲染与可见性合成仍由本项目负责。
add_subdirectory(third_party/psd_sdk)

# 平台系统导入库（dwmapi/psapi/ole32/shell32/uuid/imm32/winmm/...）只在 Windows
# 存在。集中成变量，主程序与测试目标共用；Linux/macOS 上留空，不产生 -l 项目。
if(WIN32)
    set(SOLEVIEW_WIN_LIBS dwmapi psapi ole32 shell32 uuid imm32)
else()
    set(SOLEVIEW_WIN_LIBS "")
endif()

# 图标资源脚本（win32）：exe 里必须有 RT_GROUP_ICON，否则安装后快捷方式/任务栏全白板
if(WIN32)
    enable_language(RC)
endif()

# M1：RAW 解码用 libraw（pkg-config，MSYS2 自带）
# HEIC/AVIF 解码用 libheif（pkg-config，MSYS2 自带）
# EXIF：自研极简解析器（ExifParser），零依赖、MIT-clean（不用 GPL 的 libexiv2）
find_package(PkgConfig)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBRAW QUIET IMPORTED_TARGET libraw)
    pkg_check_modules(LIBHEIF QUIET IMPORTED_TARGET libheif)
    pkg_check_modules(LIBWEBPDEMUX QUIET IMPORTED_TARGET libwebpdemux libwebp)
    pkg_check_modules(LIBOPENJP2 QUIET IMPORTED_TARGET libopenjp2)
    pkg_check_modules(LIBJXL QUIET IMPORTED_TARGET libjxl libjxl_threads)
    pkg_check_modules(OPENEXR QUIET IMPORTED_TARGET OpenEXR)
    # S3a：直接挂安装包已随附的 libtiff-6.dll（qtiff 插件同源），零新增 DLL
    pkg_check_modules(LIBTIFF QUIET IMPORTED_TARGET libtiff-4)
    # D3-1 M2：超大 JPEG 流式建层。动态链接复用包内已有的 libjpeg-8.dll
    # （qjpeg/qtiff 已依赖），零新增 DLL、不改 NSI。
    pkg_check_modules(LIBJPEG QUIET IMPORTED_TARGET libjpeg)
    # RAR4/RAR5 直读（候选 #41）：libarchive 可选，缺失时 RarArchive 退化为明确拒绝。
    pkg_check_modules(LIBARCHIVE QUIET IMPORTED_TARGET libarchive)
    # 大图全览降采样（#73 / #25 阶段一）：libpng 逐行读，缺失时 RegionProvider
    # 全部返回空、回退原全量路径，不影响任何格式。
    pkg_check_modules(LIBPNG QUIET IMPORTED_TARGET libpng)
endif()

# ---------------------------------------------------------------------------
# #96 补充条款 1：zlib-ng（ZLIB_COMPAT=ON）独立静态库。
#
# 静态 libpng16.a 需要 classic zlib 符号（inflate/deflate/crc32 …）；MSYS2 里的
# libz.a 随发行版升级不可控，而 zlib-ng 原生 API 构建只导出 zng_*，与 libpng 不兼容。
# 这里从随仓源码（third_party/zlib-ng，2.3.3）以 compat 模式编一份静态库，只供
# 自研 libpng 路径使用：
#   * 不修改、不替换共享 msys64/mingw64/bin/zlib1.dll（发布包与其它 DLL 都不受影响）；
#   * 不新增运行时 DLL（静态链接进 exe）；
#   * 源码随仓，不硬编码任何绝对路径。
#
# BUILD_SHARED_LIBS / BUILD_TESTING / ZLIB_COMPAT 都以**普通变量**传给子目录
# （zlib-ng 自己 cmake_minimum_required 到 3.31，CMP0077 NEW 会尊重普通变量），
# 因此既不会给主工程开关测试、也不会去拉 gtest；父作用域的值原样恢复。
# ---------------------------------------------------------------------------
set(SOLEVIEW_ZLIB_COMPAT_TARGET "")
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-ng/CMakeLists.txt")
    enable_language(C)
    set(_sv_had_build_testing FALSE)
    if(DEFINED BUILD_TESTING)
        set(_sv_saved_build_testing "${BUILD_TESTING}")
        set(_sv_had_build_testing TRUE)
    endif()
    set(_sv_saved_shared_libs "${BUILD_SHARED_LIBS}")
    set(BUILD_TESTING OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(ZLIB_COMPAT ON)
    set(ZLIB_ENABLE_TESTS OFF)
    set(WITH_GTEST OFF)
    set(WITH_BENCHMARKS OFF)
    set(WITH_BENCHMARK_APPS OFF)
    set(WITH_FUZZERS OFF)
    add_subdirectory(third_party/zlib-ng "${CMAKE_CURRENT_BINARY_DIR}/zlib-ng"
                     EXCLUDE_FROM_ALL)
    set(SOLEVIEW_ZLIB_COMPAT_TARGET zlib-ng)
    set(BUILD_SHARED_LIBS "${_sv_saved_shared_libs}")
    if(_sv_had_build_testing)
        set(BUILD_TESTING "${_sv_saved_build_testing}")
    else()
        unset(BUILD_TESTING)
    endif()
    unset(_sv_saved_shared_libs)
    unset(_sv_saved_build_testing)
    unset(_sv_had_build_testing)
    message(STATUS "zlib-ng (ZLIB_COMPAT=ON, static): 由 third_party/zlib-ng 源码构建")
else()
    message(STATUS "zlib-ng 源码缺失：PNG 路径回退 MSYS2 libz.a")
endif()

# libpng 优先静态链接，避免发布包新增 libpng16.dll（pkg-config 的 -lpng16 会优先
# 选中 import lib libpng16.dll.a）。主程序与 imagecache 测试共用这两个变量。
set(SOLEVIEW_PNG_LIBS "")
set(SOLEVIEW_PNG_DEFS "")
if(LIBPNG_FOUND)
    find_library(PNG_STATIC_LIB NAMES libpng16.a libpng.a
                 PATHS ${LIBPNG_LIBRARY_DIRS} NO_DEFAULT_PATH)
    find_library(Z_STATIC_LIB NAMES libz.a
                 PATHS ${LIBPNG_LIBRARY_DIRS} NO_DEFAULT_PATH)
    if(PNG_STATIC_LIB AND SOLEVIEW_ZLIB_COMPAT_TARGET)
        # 静态 libpng + 自研 compat 静态 zlib-ng（优先，切断对 MSYS2 libz.a 的依赖）。
        set(SOLEVIEW_PNG_LIBS ${PNG_STATIC_LIB} ${SOLEVIEW_ZLIB_COMPAT_TARGET})
    elseif(PNG_STATIC_LIB AND Z_STATIC_LIB)
        set(SOLEVIEW_PNG_LIBS ${PNG_STATIC_LIB} ${Z_STATIC_LIB})
    else()
        set(SOLEVIEW_PNG_LIBS PkgConfig::LIBPNG)
    endif()
    set(SOLEVIEW_PNG_DEFS HAS_LIBPNG=1)
    message(STATUS "libpng overview: ${SOLEVIEW_PNG_LIBS}")
else()
    message(STATUS "libpng not found: 大图全览降采样不可用，回退全量解码")
endif()

# 完整性级别标签修正（2026-11-28 排查纯逻辑红测与 GUI 弹窗用例）：
# 本工作区根目录被安全策略打上 Low Mandatory Level 标签，目录内产物 exe 会继承该标签；
# Windows 在 CreateProcess 时若可执行文件完整性级别低于父进程，会把新进程降到与文件
# 相同的 Low 级别。Low 级别进程无法在 Medium 级别的 %TEMP% 下创建目录（QTemporaryDir
# ::isValid() 恒为 false），GUI 主程序在测试执行器的隐藏窗口站下也无法正常起窗。
# 这里在链接后显式把文件完整性标签重置回 Medium（桌面默认级别）；只改文件安全标签，
# 不改程序运行时权限与功能逻辑。
function(soleview_reset_integrity_label target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND icacls "$<TARGET_FILE:${target}>" /setintegritylevel medium
            VERBATIM)
    endif()
endfunction()

# 所有编译 ArchiveStore.cpp 的目标都要带同一套 RAR 后端；缺 libarchive 时
# 照常编 stub（open 返回 Unsupported），保证 ZIP 行为零回归。
function(soleview_enable_rar target)
    target_sources(${target} PRIVATE
        src/IArchive.h
        src/RarArchive.h
        src/RarArchive.cpp
    )
    if(LIBARCHIVE_FOUND)
        target_link_libraries(${target} PRIVATE PkgConfig::LIBARCHIVE)
        target_compile_definitions(${target} PRIVATE HAS_LIBARCHIVE=1)
    endif()
endfunction()

add_executable(soleview WIN32
    src/main.cpp
    src/Config.cpp
    # #50：删除文件异步化（后台回收站 + 防重复状态机）
    src/AsyncTrash.cpp
    src/AsyncTrash.h
    src/DockLayout.cpp
    src/Config.h
    src/ImageCanvas.cpp
    src/ImageCanvas.h
    # #16 首版：双图并排对比（同步缩放 / 平移）
    src/CompareWindow.cpp
    src/CompareWindow.h
    src/MinimapMath.h
    src/ZoomMotion.cpp
    src/ZoomMotion.h
    src/ImageCache.cpp
    # 大图全览降采样（#73 / #25 阶段一）
    src/RegionProvider.cpp
    src/RegionProvider.h
    # #25 M1：统一流式行源（PNG/JPEG/BMP/TIFF 共用出口）
    src/TileRowPump.cpp
    src/TileRowPump.h
    # #25 阶段二 D1：磁盘瓦片金字塔存储（第一刀仅 PNG 生产者使用）
    src/TileStore.cpp
    src/TileStore.h
    # #25 K2b：PNG 流式建层（一遍 inflate 同时出全览与多级瓦片）
    src/TileBuilder.cpp
    src/TileBuilder.h
    # K3 T1：瓦片数据源抽象接口 + 共享金字塔类型（TIFF/PNG 两实现共用）
    src/ITileSource.h
    # K3 T2：磁盘瓦片金字塔数据源（PNG 打开路径的 ITileSource 适配器）
    src/TileStoreSource.cpp
    src/TileStoreSource.h
    # S3a 原生分块 TIFF 瓦片引擎（Refs #60）：libtiff 客户端读取 + 独立瓦片项
    src/PyramidEngine.cpp
    src/PyramidEngine.h
    # #25 D3-1 M3：PyramidEngine 与 TiffStripRowPump 共用的 QFile/libtiff 客户端回调
    src/TiffClientIo.cpp
    src/TiffClientIo.h
    src/TiledImageItem.cpp
    src/TiledImageItem.h
    src/BootPreloader.cpp
    src/BootPreloader.h
    src/ImageCache.h
    src/DecodeQueue.cpp
    src/DecodeQueue.h
    # S2.5 调度大脑（Refs #60 第 3 项）：统一工作池 + 三车道配额 + 前台优先 + 内存账本
    src/DecodeService.cpp
    src/DecodeService.h
    src/MemoryBudgetLedger.cpp
    src/MemoryBudgetLedger.h
    # #96：四档性能预算与冷开整图直出闸门（纯函数）
    src/PerfBudget.cpp
    src/PerfBudget.h
    src/ImageProbe.cpp
    src/ImageProbe.h
    src/MappedFile.h
    src/PathNormalize.cpp
    src/DirectoryLoader.cpp
    src/DirectoryLoader.h
    src/PathNormalize.h
    src/RawJpgGroup.cpp
    src/RawJpgGroup.h
    src/ImageEffects.cpp
    src/ToneMap.cpp
    src/ToneMap.h
    src/ExifParser.cpp
    src/DisplayFrame.cpp
    src/DisplayFrame.h
    src/ImageEffects.h
    src/RawImageLoader.cpp
    src/RawImageLoader.h
    src/HeifLoader.cpp
    src/HeifLoader.h
    src/ExtraImageLoader.cpp
    src/ExtraImageLoader.h
    # 实况照片（B1 / Issue #12）：字节级探测与抽取在主程序内（零多媒体依赖，
    # .livp 静图直接走上面的静图解码链路）；视频播放与逐帧选存在独立进程
    # soleview-live（见下方 target），主包不引入任何视频解码器 DLL。
    src/LivePhotoMetadata.cpp
    src/LivePhotoMetadata.h
    src/LivePhotoExtension.cpp
    src/LivePhotoExtension.h
    src/LivePhotoChip.cpp
    src/LivePhotoChip.h
    # HDR/EXR 线性场景光 → SDR 预览（需求池 I3-2）：解码与曲线独立成文件，
    # 全景组件 soleview-pano 也编译这两个，保证平面与球面同一次色调映射。
    src/HdrPreview.cpp
    src/HdrPreview.h
    src/HdrExrDecode.cpp
    src/HdrExrDecode.h
    # 顶栏 HDR 浮层（H1-8）：三档显示模式 + 曝光 EV。
    src/HdrPanel.cpp
    src/HdrPanel.h
    src/MetadataPanel.cpp
    src/MetadataPanel.h
    # #67 性能页：把 PerfProbe 阶段时间戳收成 HUD 可直接消费的纯逻辑快照。
    src/ImagePerf.cpp
    src/ImagePerf.h
    src/FileMetaProbe.cpp
    src/FileMetaProbe.h
    src/NetworkIo.cpp
    src/NetworkIo.h
    src/DirWatchPolicy.h
    src/UncDirectoryWatcher.cpp
    src/UncDirectoryWatcher.h
    src/HudShell.cpp
    src/HudShell.h
    src/ExifParser.h
    src/RotateLossless.cpp
    src/RotateLossless.h
    src/Wallpaper.cpp
    src/Wallpaper.h
    src/BatchRename.cpp
    src/BatchRename.h
    src/RenameDialog.cpp
    src/RenameDialog.h
    src/PhotoFolderPanel.cpp
    src/PhotoFolderPanel.h
    # 压缩包直读（派单 2026-11-18）：自研中央目录解析 + 复用 psd_sdk 内置 miniz
    src/ZipArchive.cpp
    src/ZipArchive.h
    src/ArchiveStore.cpp
    src/ArchiveStore.h
    # 容器后缀唯一判定表（2026-11-28 I4-1）：header-only，纯函数，便于单测
    src/ArchiveKinds.h
    src/SettingsDialog.cpp
    src/SettingsDialog.h
    src/PillToggle.cpp
    src/PillToggle.h
    src/Chrome.cpp
    src/Chrome.h
    src/EdgeResizer.cpp
    src/EdgeResizer.h
    src/CtxMenu.cpp
    src/StyledMenu.cpp
    src/CtxMenu.h
    src/MenuIcons.cpp
    src/MenuIcons.h
    src/AppIcon.cpp
    src/AppIcon.h
    src/MenuCatalog.h
    src/AppMenuPreview.cpp
    src/AppMenuPreview.h
    src/BatchConvertDialog.cpp
    src/BatchConvertDialog.h
    src/DialogShell.h
    src/GammaDialog.cpp
    src/GammaDialog.h
    src/ThumbnailBrowser.cpp
    src/ThumbnailBrowser.h
    src/OverviewPanel.cpp
    src/OverviewPanel.h
    src/OpenPicker.cpp
    src/OpenPicker.h
    # 总览分组口径（2026-11-22 派单）：尺寸只读文件头、拍摄日期只读 EXIF
    src/ImageFacts.cpp
    src/ImageFacts.h
    src/FrameNavigator.cpp
    src/FrameNavigator.h
    src/Theme.h
    src/UiStyle.h
    # X-1 / #13：打印布局与统一渲染（纯计算 + PrintSupport），预览与直接打印共用
    src/PrintLayout.h
    src/PrintLayout.cpp
    src/PrintRender.h
    src/PrintRender.cpp
    src/PrintPreviewDialog.h
    src/PrintPreviewDialog.cpp
    src/MainWindow.cpp
    src/MainWindow.h
    # #52：另存为时把源文件 EXIF 写回新文件（方向归零、宽高改成实际尺寸）。
    src/SaveMetadata.h
    src/SaveMetadata.cpp
    src/UpdateChecker.cpp
    src/UpdateChecker.h
    # 360° 全景（派单 2026-11-20）：GPano 识别在主程序内（只读头部、零渲染），
    # 球形渲染与交互在独立进程 soleview-pano（见下方 target）。
    src/PanoMetadata.cpp
    src/PanoMetadata.h
    src/PanoExtension.cpp
    src/PanoExtension.h
    src/PanoChip.cpp
    src/PanoChip.h
    src/PsdLoader.cpp
    src/PsdLoader.h
    # 矢量 SVG 打开（派单 2026-11-18 格式扩展三件）：QSvgRenderer 栅格化，
    # 依赖上面已链的 Qt6::Svg；不依赖 imageformats/qsvg 插件
    src/SvgLoader.cpp
    src/SvgLoader.h
    src/LayerPanel.cpp
    src/LayerPanel.h
    resources/ui.qrc
)

target_include_directories(soleview PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)

# 版本号单一来源：CMakeLists 的 project(VERSION ...)。
# main.cpp 的 QApplication::setApplicationVersion 与「关于」对话框都读这个宏，
# 别再各写各的字面量。
target_compile_definitions(soleview PRIVATE SOLEVIEW_VERSION="${PROJECT_VERSION}")

# beta 独立通道（release/0.9.0-beta）：应用名 / 配置目录 / 单实例键 / AppUserModelID
# 与正式版隔离，允许与正式版并存。合入正式线前删除本块。

# 数字版本（四段纯数字）只给安装包与 PE 版本资源用：VIProductVersion / FILEVERSION
# 不接受 "0.4.0" 这种三段式，也不接受 -rc1 后缀。project(VERSION) 永远纯数字，
# 预发布后缀只允许出现在 git tag 与展示名里。
# beta 迭代走第四段（0.9.0 → 0.9.0.1 → 0.9.0.2）：三段时补 .0，四段时原样使用。
if(NOT "${PROJECT_VERSION_TWEAK}" STREQUAL "")
    set(SOLEVIEW_VERSION_RC "${PROJECT_VERSION}")
    set(SOLEVIEW_VERSION_BUILD "${PROJECT_VERSION_TWEAK}")
else()
    set(SOLEVIEW_VERSION_RC "${PROJECT_VERSION}.0")
    set(SOLEVIEW_VERSION_BUILD "0")
endif()
set(QUIKVIEW_VERSION_RC "${SOLEVIEW_VERSION_RC}")
message(STATUS "SoleView version ${PROJECT_VERSION} (installed as ${SOLEVIEW_VERSION_RC})")

# 翻译：.ts → .qm，嵌入资源 :/i18n
set(SOLEVIEW_TS_FILES
    translations/soleview_en_US.ts
    translations/soleview_ko_KR.ts
    translations/soleview_ja_JP.ts
    translations/soleview_fr_FR.ts
    translations/soleview_de_DE.ts
    translations/soleview_es_ES.ts
    translations/soleview_ru_RU.ts
    translations/soleview_zh_TW.ts)

if(Qt6LinguistTools_FOUND)
    qt_add_translations(soleview TS_FILES ${SOLEVIEW_TS_FILES})
else()
    # 兜底路径：.qm 二进制格式跨 Qt 版本稳定，系统的 lrelease 编 6.x 的 .ts 没问题。
    find_program(SOLEVIEW_LRELEASE NAMES lrelease6 lrelease
                 HINTS "${Qt6_DIR}/../../../bin" /usr/lib/qt6/bin /usr/lib/qt6/libexec)
    if(NOT SOLEVIEW_LRELEASE)
        message(WARNING "既没有 Qt6 LinguistTools，也没有系统 lrelease：翻译将不会打包")
    else()
        set(SOLEVIEW_QM_FILES "")
        set(SOLEVIEW_QM_DIR "${CMAKE_CURRENT_BINARY_DIR}/i18n")
        file(MAKE_DIRECTORY "${SOLEVIEW_QM_DIR}")
        foreach(_ts IN LISTS SOLEVIEW_TS_FILES)
            get_filename_component(_stem "${_ts}" NAME_WE)
            set(_qm "${SOLEVIEW_QM_DIR}/${_stem}.qm")
            add_custom_command(OUTPUT "${_qm}"
                COMMAND "${SOLEVIEW_LRELEASE}" "${CMAKE_CURRENT_SOURCE_DIR}/${_ts}" -qm "${_qm}"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${_ts}"
                COMMENT "lrelease ${_stem}.ts")
            list(APPEND SOLEVIEW_QM_FILES "${_qm}")
        endforeach()
        # LanguageRuntime 从 :/i18n/<name>.qm 装载，前缀与 qt_add_translations 一致。
        qt_add_resources(soleview soleview_i18n
            PREFIX "/i18n"
            BASE "${SOLEVIEW_QM_DIR}"
            FILES ${SOLEVIEW_QM_FILES})
        message(STATUS "翻译由系统 lrelease 生成：${SOLEVIEW_LRELEASE}")
    endif()
endif()

target_include_directories(soleview PRIVATE third_party/psd_sdk)
if(LIBPNG_FOUND)
    target_include_directories(soleview PRIVATE ${LIBPNG_INCLUDE_DIRS})
    target_compile_definitions(soleview PRIVATE ${SOLEVIEW_PNG_DEFS})
    target_link_libraries(soleview PRIVATE ${SOLEVIEW_PNG_LIBS})
endif()

target_link_libraries(soleview PRIVATE
    Qt6::Widgets
    Qt6::Concurrent
    Qt6::PrintSupport
    Qt6::Network
    # 图标统一派单 2026-11-18：菜单/工具栏/设置页图标走 Fluent SVG，
    # 唯一技术路线是 QSvgRenderer（派单 §4 方案 A），故显式依赖 Qt SVG。
    # 发布包必须带上 Qt6Svg.dll，windeployqt 会按 import 自动收；缺失时
    # AppIcon::available() 为 false，界面回退无图标（不黑块、不崩溃）。
    Qt6::Svg
    Psd
)

# Windows 系统导入库。非 Windows 平台没有这些库，必须按平台条件链接，
# 否则 Linux/macOS 会在链接阶段报「找不到 -ldwmapi」。
if(WIN32)
    target_link_libraries(soleview PRIVATE
        dwmapi
        # archreport 的进程峰值工作集（GetProcessMemoryInfo）走 psapi
        psapi
        # 原生 IFileOpenDialog / IFileDialogCustomize（2026-11-25 原生对话框替换单）
        ole32
        shell32
        uuid
        # 主窗口断开 IME（BUG-20261129-09 / #55）：ImmAssociateContext 在 imm32
        imm32
    )
endif()

soleview_reset_integrity_label(soleview)
soleview_enable_rar(soleview)

if(WIN32)
    find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
    target_sources(soleview PRIVATE src/RhiCanvas.cpp src/RhiCanvas.h)
    target_link_libraries(soleview PRIVATE Qt6::GuiPrivate)
    qt_add_resources(soleview soleview_rhi
        PREFIX "/rhi"
        BASE resources/rhi
        FILES resources/rhi/canvas.vert.qsb resources/rhi/canvas.frag.qsb
    )
endif()

if(LIBRAW_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBRAW)
    target_compile_definitions(soleview PRIVATE HAS_LIBRAW=1)
endif()

if(LIBHEIF_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBHEIF)
    target_compile_definitions(soleview PRIVATE HAS_LIBHEIF=1)
endif()

if(LIBWEBPDEMUX_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBWEBPDEMUX)
    target_compile_definitions(soleview PRIVATE HAS_LIBWEBPDEMUX=1)
endif()

if(LIBOPENJP2_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBOPENJP2)
    target_compile_definitions(soleview PRIVATE HAS_LIBOPENJP2=1)
endif()

if(LIBJXL_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBJXL)
    target_compile_definitions(soleview PRIVATE HAS_LIBJXL=1)
endif()

if(OPENEXR_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::OPENEXR)
    target_compile_definitions(soleview PRIVATE HAS_OPENEXR=1)
endif()

if(LIBTIFF_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBTIFF)
    target_compile_definitions(soleview PRIVATE HAS_LIBTIFF=1)
else()
    message(FATAL_ERROR "S3a requires libtiff-4 via pkg-config (MSYS2 mingw-w64-libtiff)")
endif()

if(LIBJPEG_FOUND)
    target_link_libraries(soleview PRIVATE PkgConfig::LIBJPEG)
    target_compile_definitions(soleview PRIVATE HAS_LIBJPEG=1)
else()
    message(FATAL_ERROR "D3-1 M2 requires libjpeg via pkg-config (MSYS2 mingw-w64-libjpeg-turbo)")
endif()

# Windows 需要子系统 GUI；Qt 应用建议加 high-DPI 属性
if(WIN32)
    set_target_properties(soleview PROPERTIES
        WIN32_EXECUTABLE TRUE
    )
    # 把图标编进 PE：ExtractIconW / 资源管理器 / 快捷方式默认图标都靠它
    target_sources(soleview PRIVATE resources/app.rc)
    # app.rc 的 VERSIONINFO 读这里生成的版本头；同样由 project(VERSION) 派生
    configure_file(resources/qv_version.h.in "${CMAKE_CURRENT_BINARY_DIR}/qv_version.h" @ONLY)
    set_source_files_properties(resources/app.rc PROPERTIES
        COMPILE_OPTIONS "--include-dir=${CMAKE_CURRENT_SOURCE_DIR}/resources;--include-dir=${CMAKE_CURRENT_BINARY_DIR}"
        OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/qv_version.h"
    )
    # WM_NCCALCSIZE 最大化修正用到 GetDpiForWindow / GetSystemMetricsForDpi（Win10 1607+）
    target_compile_definitions(soleview PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    # 翻页音效（pageturn_wav）走 winmm PlaySound（MainWindow.cpp 运行时合成 WAV）
    # WIC（.jxr/.wdp/.hdp/BC6H/BC7）走 windowscodecs，WMF/EMF 走 gdiplus
    target_link_libraries(soleview PRIVATE winmm shell32 ole32 windowscodecs gdiplus)

    # 开发构建也必须可直接运行：把 Qt 图像格式插件稳定部署到 exe 同级目录。
    # 发行 staging 仍由 tools/package.sh 负责完整依赖闭包；这里明确排除 qjp2，
    # 保持 jasper 崩溃规避策略一致。
    #
    # 位置必须是 <exe>/imageformats：Qt 6 在 Windows 上从 applicationDirPath
    # 直接找分类子目录（windeployqt 产出的也是这个布局）。放到
    # <exe>/plugins/imageformats 不会被加载，表现为「目录建立了但图像不上屏」。
    #
    # 来源分两处：官方 Qt 只带 jpeg/gif/ico，其余格式从同版本（6.11.2）MSYS2
    # Qt6 插件目录补齐 —— 两者 ABI 相同，实测可加载。
    get_filename_component(SOLEVIEW_QT_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
    get_filename_component(SOLEVIEW_COMPILER_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(SOLEVIEW_COMPILER_PREFIX "${SOLEVIEW_COMPILER_BIN}/.." ABSOLUTE)
    set(SOLEVIEW_IMAGEFORMAT_DIRS
        "${SOLEVIEW_QT_PREFIX}/plugins/imageformats"
        "${SOLEVIEW_QT_PREFIX}/share/qt6/plugins/imageformats"
        "${SOLEVIEW_COMPILER_PREFIX}/share/qt6/plugins/imageformats")
    if(DEFINED QUIKVIEW_REQUIRE_ALL_IMAGEFORMATS AND NOT DEFINED SOLEVIEW_REQUIRE_ALL_IMAGEFORMATS)
        set(SOLEVIEW_REQUIRE_ALL_IMAGEFORMATS "${QUIKVIEW_REQUIRE_ALL_IMAGEFORMATS}")
    endif()
    option(SOLEVIEW_REQUIRE_ALL_IMAGEFORMATS "Fail configure when optional Qt imageformat plugins are missing" ON)
    set(SOLEVIEW_IMAGEFORMAT_PLUGINS
        qjpeg.dll qgif.dll qico.dll qwebp.dll qtiff.dll
        qicns.dll qmng.dll qtga.dll qwbmp.dll)
    foreach(_plugin IN LISTS SOLEVIEW_IMAGEFORMAT_PLUGINS)
        unset(_plugin_source CACHE)
        find_file(_plugin_source NAMES "${_plugin}"
            PATHS ${SOLEVIEW_IMAGEFORMAT_DIRS} NO_DEFAULT_PATH)
        if(NOT _plugin_source)
            if(SOLEVIEW_REQUIRE_ALL_IMAGEFORMATS)
                message(FATAL_ERROR "Qt image format plugin missing: ${_plugin}; searched ${SOLEVIEW_IMAGEFORMAT_DIRS}")
            else()
                message(WARNING "Qt image format plugin missing (skipped): ${_plugin}; searched ${SOLEVIEW_IMAGEFORMAT_DIRS}")
                continue()
            endif()
        endif()
        add_custom_command(TARGET soleview POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:soleview>/imageformats"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_plugin_source}"
                    "$<TARGET_FILE_DIR:soleview>/imageformats/${_plugin}"
            VERBATIM)
    endforeach()

    # 插件自身的动态依赖也要跟着部署：MSYS2 的 qtiff 链接 libtiff-6.dll，
    # 只复制插件不复制依赖时，QImageReader 根本注册不上 TIFF handler，
    # 表现仍是「打不开」且没有任何提示。这些 DLL 不在 soleview.exe 的导入表
    # 里，现有构建目录的依赖闭包覆盖不到，所以单独列清单。
    # 缺文件时只告警：换一套不带这些插件的 Qt 时不该阻断整个构建。
    set(SOLEVIEW_IMAGEFORMAT_RUNTIME_DLLS
        libtiff-6.dll libjpeg-8.dll libwebp-7.dll libwebpdemux-2.dll libdeflate.dll
        libjbig-0.dll libLerc.dll liblzma-5.dll zlib1.dll libzstd.dll
        libopenjp2-7.dll libopenjph-0.32.dll
        libjxl.dll libjxl_threads.dll libjxl_cms.dll libhwy.dll libbrotlienc.dll
        libOpenEXR-3_4.dll libOpenEXRCore-3_4.dll libIex-3_4.dll libIlmThread-3_4.dll libImath-3_2.dll)
    foreach(_dll IN LISTS SOLEVIEW_IMAGEFORMAT_RUNTIME_DLLS)
        unset(_dll_source CACHE)
        find_file(_dll_source NAMES "${_dll}"
            PATHS "${SOLEVIEW_COMPILER_PREFIX}/bin" "${SOLEVIEW_QT_PREFIX}/bin"
            NO_DEFAULT_PATH)
        if(_dll_source)
            add_custom_command(TARGET soleview POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${_dll_source}"
                        "$<TARGET_FILE_DIR:soleview>/${_dll}"
                VERBATIM)
        else()
            message(WARNING "Qt image plugin runtime dependency missing: ${_dll}")
        endif()
    endforeach()
endif()

# ===========================================================================
# 360° 全景查看器（可选组件，派单 2026-11-20）
# ---------------------------------------------------------------------------
# 独立进程，故意不并入 soleview.exe：
#   · 可选安装，主程序不带它也能完整使用；
#   · 球形渲染把 CPU 吃满时不会卡住看图的主界面；
#   · 出问题只死扩展窗口，主窗口的原图与缩放状态原地保留。
# 与主程序同目录安装（复用同一套 Qt 运行时 DLL），版本口径同样取
# CMakeLists 的 project(VERSION)，不另写版本字面量。
add_executable(soleview-pano WIN32
    src/pano/main.cpp
    src/pano/PanoWindow.cpp
    src/pano/PanoWindow.h
    src/pano/PanoGlobe.cpp
    src/pano/PanoGlobe.h
    # 全景也要能打开 .hdr/.exr：与平面共用同一份解码 + 预览曲线（I3-2）。
    src/HdrPreview.cpp
    src/HdrPreview.h
    src/HdrExrDecode.cpp
    src/HdrExrDecode.h
)
target_include_directories(soleview-pano PRIVATE src)
target_compile_definitions(soleview-pano PRIVATE
    SOLEVIEW_PANO_VERSION="${PROJECT_VERSION}")
target_link_libraries(soleview-pano PRIVATE Qt6::Widgets Qt6::Network)
if(OPENEXR_FOUND)
    target_link_libraries(soleview-pano PRIVATE PkgConfig::OPENEXR)
    target_compile_definitions(soleview-pano PRIVATE HAS_OPENEXR=1)
endif()
set_target_properties(soleview-pano PROPERTIES
    OUTPUT_NAME "soleview-pano"
    WIN32_EXECUTABLE TRUE
)
if(WIN32)
    # 图标 + VERSIONINFO 必须编进 PE 本体：任务栏按钮、Alt+Tab、资源管理器
    # 「详细信息」读取的都是 exe 自己的 RT_GROUP_ICON / 版本资源，窗口内
    # setWindowIcon 覆盖不到这些位置（此前全景窗口在任务栏里是一个空白方块）。
    target_sources(soleview-pano PRIVATE resources/pano.rc resources/pano.qrc)
    set_source_files_properties(resources/pano.rc PROPERTIES
        COMPILE_OPTIONS "--include-dir=${CMAKE_CURRENT_SOURCE_DIR}/resources;--include-dir=${CMAKE_CURRENT_BINARY_DIR}"
        OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/qv_version.h"
    )
endif()
soleview_reset_integrity_label(soleview-pano)

# ===========================================================================
# 实况照片组件 soleview-live（B1 / Issue #12）
# ---------------------------------------------------------------------------
# 可选组件，与 soleview-pano 同一范式：独立进程、独立包、不进主包 STAGE。
# 主程序只做纯字节探测 / 抽取 / .livp 静图；视频解码放在这里，用 Windows 自带
# Media Foundation（mfplat/mfreadwrite/mfuuid，系统导入库，零新增 DLL），打不开
# 时退回 PATH 里的 ffmpeg.exe 逐帧兜底。
# ===========================================================================
add_executable(soleview-live WIN32
    src/live/main.cpp
    src/live/LiveWindow.cpp
    src/live/LiveWindow.h
    src/live/LiveVideoDecoder.cpp
    src/live/LiveVideoDecoder.h
    # 探测与抽取与主程序共用同一份实现：组件也用它复核来源、无损导出。
    src/LivePhotoMetadata.cpp
    src/LivePhotoMetadata.h
    src/ZipArchive.cpp
    src/IArchive.h
    src/ArchiveStore.h
)
target_include_directories(soleview-live PRIVATE src third_party/psd_sdk)
target_compile_definitions(soleview-live PRIVATE
    SOLEVIEW_LIVE_VERSION="${PROJECT_VERSION}")
target_link_libraries(soleview-live PRIVATE Qt6::Widgets Psd)
if(WIN32)
    # Media Foundation 是系统组件：导入库随 MinGW 工具链提供，运行时不需要
    # 附带任何解码 DLL（HEVC 是否可解取决于用户系统已装的视频扩展）。
    target_link_libraries(soleview-live PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
set_target_properties(soleview-live PROPERTIES
    OUTPUT_NAME "soleview-live"
    WIN32_EXECUTABLE TRUE
)
if(WIN32)
    target_sources(soleview-live PRIVATE resources/live.rc resources/live.qrc)
    set_source_files_properties(resources/live.rc PROPERTIES
        COMPILE_OPTIONS "--include-dir=${CMAKE_CURRENT_SOURCE_DIR}/resources;--include-dir=${CMAKE_CURRENT_BINARY_DIR}"
        OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/qv_version.h"
    )
endif()
soleview_reset_integrity_label(soleview-live)

# ===========================================================================
# 显隐回归（CTest）：弹出菜单与上下悬浮铬件的隔离
# ---------------------------------------------------------------------------
# 用例表在 tests/chrome_popup_cases.cmake；执行器在 tests/chrome_popup_isolation.cmake。
# 每个用例启动一次真实程序，用 --smoke 命令驱动显隐状态机，断言 report 落盘的
# dock / top / popup 等状态字段（不靠截图判定）。用例间工作目录、临时配置互相隔离。
include(CTest)
if(BUILD_TESTING)
    # OpenPicker 纯函数无窗口单测（筛选表构造 / 文件夹目标解析），不弹原生框。
    add_executable(soleview-openpicker-test tests/unit/openpicker_test.cpp src/OpenPicker.cpp)
    target_include_directories(soleview-openpicker-test PRIVATE src)
    target_link_libraries(soleview-openpicker-test PRIVATE Qt6::Core)
    if(WIN32)
        target_link_libraries(soleview-openpicker-test PRIVATE ole32 shell32 uuid)
    endif()
    add_test(NAME openpicker.pure COMMAND soleview-openpicker-test)
    soleview_reset_integrity_label(soleview-openpicker-test)

    add_executable(soleview-zoommotion-test tests/unit/zoom_motion_test.cpp src/ZoomMotion.cpp)
    target_include_directories(soleview-zoommotion-test PRIVATE src)
    add_test(NAME zoommotion.pure COMMAND soleview-zoommotion-test)
    soleview_reset_integrity_label(soleview-zoommotion-test)

    # #57 铬件字体族栈：按界面语言给族栈，并在真实字体库里核对「具/信」的出形字体。
    # 不建窗口（offscreen），只查族名与字形来源——截图看不出该信息。
    add_executable(soleview-uifont-test tests/unit/ui_font_test.cpp)
    target_include_directories(soleview-uifont-test PRIVATE src)
    target_link_libraries(soleview-uifont-test PRIVATE Qt6::Gui)
    add_test(NAME uifont.pure COMMAND soleview-uifont-test)
    soleview_reset_integrity_label(soleview-uifont-test)

    # D2-2：解码优先级队列纯逻辑（抢占/去重/上限收敛），不依赖线程与解码器。
    add_executable(soleview-decodequeue-test
        tests/unit/decode_queue_test.cpp
        src/DecodeQueue.cpp)
    target_include_directories(soleview-decodequeue-test PRIVATE src)
    target_link_libraries(soleview-decodequeue-test PRIVATE Qt6::Core)
    add_test(NAME decodequeue.pure COMMAND soleview-decodequeue-test)
    soleview_reset_integrity_label(soleview-decodequeue-test)

    # I4-1：容器后缀表纯逻辑（ArchiveKinds，header-only，只需 Qt6::Core 的 QString）。
    add_executable(soleview-archivekinds-test tests/unit/archive_kinds_test.cpp)
    target_include_directories(soleview-archivekinds-test PRIVATE src)
    target_link_libraries(soleview-archivekinds-test PRIVATE Qt6::Core)
    add_test(NAME archivekinds.pure COMMAND soleview-archivekinds-test)
    soleview_reset_integrity_label(soleview-archivekinds-test)

    add_executable(soleview-minimap-test tests/unit/minimap_math_test.cpp)
    target_include_directories(soleview-minimap-test PRIVATE src)
    target_link_libraries(soleview-minimap-test PRIVATE Qt6::Core)
    add_test(NAME minimap.pure COMMAND soleview-minimap-test)
    soleview_reset_integrity_label(soleview-minimap-test)

    # #86 / #97：底栏显隐时胶片栏锚点与鸟瞰图避让的唯一几何口径（header-only）。
    add_executable(soleview-chromelayout-test tests/unit/chrome_layout_math_test.cpp)
    target_include_directories(soleview-chromelayout-test PRIVATE src)
    target_link_libraries(soleview-chromelayout-test PRIVATE Qt6::Core)
    add_test(NAME chromelayout.pure COMMAND soleview-chromelayout-test)
    soleview_reset_integrity_label(soleview-chromelayout-test)

    # #86：胶片栏锚点同步。relocateBrowser() 改锚点后再触发
    # ThumbnailBrowser::updateGeometryAndScroll()，不得用过期 m_bottom 拽回旧位置。
    # ImageCache / Chrome 只给链接替身（thumbnail_browser_stubs.cpp），不拖解码链路。
    add_executable(soleview-thumbbrowser-anchor-test
        tests/unit/thumbnail_browser_anchor_test.cpp
        tests/unit/thumbnail_browser_stubs.cpp
        src/ThumbnailBrowser.cpp
        src/ImageCache.h)
    target_include_directories(soleview-thumbbrowser-anchor-test PRIVATE src)
    target_link_libraries(soleview-thumbbrowser-anchor-test PRIVATE Qt6::Widgets Qt6::Gui)
    add_test(NAME thumbbrowser-anchor.pure COMMAND soleview-thumbbrowser-anchor-test)
    set_tests_properties(thumbbrowser-anchor.pure PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    soleview_reset_integrity_label(soleview-thumbbrowser-anchor-test)

    # X-1 / #13：打印布局纯计算（横竖方向 / 1:1 物理尺寸 / DPI 回落 / 超边裁切 /
    # 页边距与硬边距 / PDF 零边距）。不建窗口，不接打印机。
    add_executable(soleview-printlayout-test
        tests/unit/print_layout_test.cpp
        src/PrintLayout.cpp)
    target_include_directories(soleview-printlayout-test PRIVATE src)
    target_link_libraries(soleview-printlayout-test PRIVATE Qt6::Core)
    add_test(NAME print-layout.pure COMMAND soleview-printlayout-test)
    soleview_reset_integrity_label(soleview-printlayout-test)

    # PDF 几何耗材生成器（手工验收用；不注册为 ctest，避免每次跑测试落盘）。
    add_executable(soleview-print-pdf-probe
        tests/tools/print_pdf_probe.cpp
        src/PrintLayout.cpp
        src/PrintRender.cpp)
    target_include_directories(soleview-print-pdf-probe PRIVATE src)
    target_link_libraries(soleview-print-pdf-probe PRIVATE
        Qt6::Core Qt6::Gui Qt6::PrintSupport)
    soleview_reset_integrity_label(soleview-print-pdf-probe)

    # BUG-20261127-02：全量解码门限纯逻辑（DecodeLimits，header-only，只需 QSize）。
    add_executable(soleview-decodelimits-test tests/unit/decode_limits_test.cpp)
    target_include_directories(soleview-decodelimits-test PRIVATE src)
    target_link_libraries(soleview-decodelimits-test PRIVATE Qt6::Core)
    add_test(NAME decodelimits.pure COMMAND soleview-decodelimits-test)
    soleview_reset_integrity_label(soleview-decodelimits-test)

    # #96：四档性能预算与冷开整图直出闸门（纯函数，只需 QSize）。
    add_executable(soleview-perfbudget-test
        tests/unit/perf_budget_test.cpp
        src/PerfBudget.cpp)
    target_include_directories(soleview-perfbudget-test PRIVATE src)
    target_link_libraries(soleview-perfbudget-test PRIVATE Qt6::Core)
    add_test(NAME perfbudget.pure COMMAND soleview-perfbudget-test)
    soleview_reset_integrity_label(soleview-perfbudget-test)

    # S2.5：MemoryBudgetLedger 三档内存账本纯逻辑（选档/预留/越界淘汰/释放）。
    add_executable(soleview-memorybudget-test
        tests/unit/memory_budget_ledger_test.cpp
        src/MemoryBudgetLedger.cpp)
    target_include_directories(soleview-memorybudget-test PRIVATE src)
    target_link_libraries(soleview-memorybudget-test PRIVATE Qt6::Core)
    add_test(NAME memorybudget.pure COMMAND soleview-memorybudget-test)
    soleview_reset_integrity_label(soleview-memorybudget-test)

    # #67 性能页：阶段时间戳 → 分段耗时/路径分类纯逻辑（不依赖窗口与操作系统读数）。
    add_executable(soleview-imageperf-test
        tests/unit/image_perf_test.cpp
        src/ImagePerf.cpp)
    target_include_directories(soleview-imageperf-test PRIVATE src)
    target_link_libraries(soleview-imageperf-test PRIVATE Qt6::Core)
    add_test(NAME imageperf.pure COMMAND soleview-imageperf-test)
    soleview_reset_integrity_label(soleview-imageperf-test)

    # #25 K2a：PNG 头部事实与瓦片资格（现造 PNG，验证只读头不误判）。
    add_executable(soleview-pngfacts-test
        tests/unit/png_facts_test.cpp
        src/RegionProvider.cpp
        src/TileRowPump.cpp)
    target_include_directories(soleview-pngfacts-test PRIVATE src)
    target_link_libraries(soleview-pngfacts-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-pngfacts-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-pngfacts-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-pngfacts-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-pngfacts-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-pngfacts-test PRIVATE HAS_LIBJPEG=1)
    endif()
    add_test(NAME pngfacts.pure COMMAND soleview-pngfacts-test)
    soleview_reset_integrity_label(soleview-pngfacts-test)

    # #25 K2b：流式建层端到端（小图），依赖 RegionProvider + TileStore + 账本。
    add_executable(soleview-tilebuild-test
        tests/unit/tile_builder_test.cpp
        src/ITileSource.h
        src/TileStoreSource.cpp
        src/TileStoreSource.h
        src/TileBuilder.cpp
        src/TileStore.cpp
        src/RegionProvider.cpp
        src/TileRowPump.cpp
        src/MemoryBudgetLedger.cpp
        src/DecodeService.cpp)
    target_include_directories(soleview-tilebuild-test PRIVATE src)
    target_link_libraries(soleview-tilebuild-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-tilebuild-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-tilebuild-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-tilebuild-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-tilebuild-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-tilebuild-test PRIVATE HAS_LIBJPEG=1)
    endif()
    add_test(NAME tilebuild.pure COMMAND soleview-tilebuild-test)
    soleview_reset_integrity_label(soleview-tilebuild-test)

    # #92：TileStoreSource 已落盘层读盘迁后台异步并发队列（GUI 线程零同步读盘）。
    add_executable(soleview-tilestore-async-test
        tests/unit/tile_store_source_async_test.cpp
        src/ITileSource.h
        src/TileStoreSource.cpp
        src/TileStoreSource.h
        src/TileBuilder.cpp
        src/TileStore.cpp
        src/RegionProvider.cpp
        src/TileRowPump.cpp
        src/MemoryBudgetLedger.cpp
        src/DecodeService.cpp)
    target_include_directories(soleview-tilestore-async-test PRIVATE src)
    target_link_libraries(soleview-tilestore-async-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-tilestore-async-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-tilestore-async-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-tilestore-async-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-tilestore-async-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-tilestore-async-test PRIVATE HAS_LIBJPEG=1)
    endif()
    add_test(NAME tilestore-async.pure COMMAND soleview-tilestore-async-test)
    soleview_reset_integrity_label(soleview-tilestore-async-test)

    # #25 D3-1 M2：JPEG/BMP 行源 + 逐带 ICC→sRGB 端到端（小图，字节级比对）。
    add_executable(soleview-tilerowpump-test
        tests/unit/tile_row_pump_test.cpp
        src/TileRowPump.cpp
        src/RegionProvider.cpp
        src/TileBuilder.cpp
        src/TileStore.cpp
        src/MemoryBudgetLedger.cpp
        src/DecodeService.cpp
        src/DisplayFrame.cpp
        src/ExifParser.cpp
        src/ToneMap.cpp)
    target_include_directories(soleview-tilerowpump-test PRIVATE src)
    target_link_libraries(soleview-tilerowpump-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-tilerowpump-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-tilerowpump-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-tilerowpump-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-tilerowpump-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-tilerowpump-test PRIVATE HAS_LIBJPEG=1)
    endif()
    add_test(NAME tilerowpump.pure COMMAND soleview-tilerowpump-test)
    soleview_reset_integrity_label(soleview-tilerowpump-test)

    # #25 D3-1 M3：条带 TIFF 流式建层 + PyramidEngine 分流资格（Small fixtures, byte-exact）。
    add_executable(soleview-tiffstriptile-test
        tests/unit/tiff_strip_tile_test.cpp
        src/ITileSource.h
        src/TileStoreSource.cpp
        src/TileStoreSource.h
        src/PyramidEngine.cpp
        src/PyramidEngine.h
        src/TiffClientIo.cpp
        src/TileRowPump.cpp
        src/RegionProvider.cpp
        src/TileBuilder.cpp
        src/TileStore.cpp
        src/MemoryBudgetLedger.cpp
        src/DecodeService.cpp
        src/DisplayFrame.cpp
        src/ExifParser.cpp
        src/ToneMap.cpp)
    target_include_directories(soleview-tiffstriptile-test PRIVATE src)
    target_link_libraries(soleview-tiffstriptile-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-tiffstriptile-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-tiffstriptile-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-tiffstriptile-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-tiffstriptile-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-tiffstriptile-test PRIVATE HAS_LIBJPEG=1)
    endif()
    if(LIBTIFF_FOUND)
        target_link_libraries(soleview-tiffstriptile-test PRIVATE PkgConfig::LIBTIFF)
        target_compile_definitions(soleview-tiffstriptile-test PRIVATE HAS_LIBTIFF=1)
    endif()
    add_test(NAME tiffstriptile.pure COMMAND soleview-tiffstriptile-test)
    soleview_reset_integrity_label(soleview-tiffstriptile-test)

    # 多核并发读块的线程安全与像素一致性：PyramidEngine 只读句柄池并发读块
    # 必须与单线程逐字节一致、越界块仍返回空图；TiffStripRowPump 阈值放宽后
    # MT 与单线程解码逐字节等价。TIFF 夹具写在 QTemporaryDir，测完即删。
    add_executable(soleview-tiled-parallel-test
        tests/unit/tiled_parallel_test.cpp
        src/ITileSource.h
        src/PyramidEngine.cpp
        src/PyramidEngine.h
        src/TiffClientIo.cpp
        src/TileRowPump.cpp
        src/RegionProvider.cpp
        src/MemoryBudgetLedger.cpp
        src/DecodeService.cpp
        src/ToneMap.cpp)
    target_include_directories(soleview-tiled-parallel-test PRIVATE src)
    target_link_libraries(soleview-tiled-parallel-test PRIVATE Qt6::Gui Qt6::Concurrent Qt6::Network)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-tiled-parallel-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-tiled-parallel-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-tiled-parallel-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-tiled-parallel-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-tiled-parallel-test PRIVATE HAS_LIBJPEG=1)
    endif()
    if(LIBTIFF_FOUND)
        target_link_libraries(soleview-tiled-parallel-test PRIVATE PkgConfig::LIBTIFF)
        target_compile_definitions(soleview-tiled-parallel-test PRIVATE HAS_LIBTIFF=1)
    endif()
    add_test(NAME tiled-parallel.pure COMMAND soleview-tiled-parallel-test)
    soleview_reset_integrity_label(soleview-tiled-parallel-test)

    # Batch 3：瓦片模式 ↔ D3D11 画布。纯几何 + collectVisibleTiles + 真实离屏
    # QRhi::D3D11 像素回读（无 skip）。复用主程序的 qsb，禁止新造着色器。
    if(WIN32)
        find_package(Qt6 REQUIRED COMPONENTS GuiPrivate Widgets)
        add_executable(soleview-rhitile-test
            tests/unit/rhi_tile_test.cpp
            src/RhiCanvas.cpp
            src/RhiCanvas.h
            src/RhiTileMath.h
            src/TiledImageItem.cpp
            src/TiledImageItem.h
            src/ITileSource.h
        )
        target_include_directories(soleview-rhitile-test PRIVATE src)
        target_link_libraries(soleview-rhitile-test PRIVATE Qt6::Gui Qt6::Widgets Qt6::GuiPrivate)
        qt_add_resources(soleview-rhitile-test soleview_rhitile_rhi
            PREFIX "/rhi"
            BASE resources/rhi
            FILES resources/rhi/canvas.vert.qsb resources/rhi/canvas.frag.qsb
        )
        add_test(NAME rhitile.pure COMMAND soleview-rhitile-test)
        set_tests_properties(rhitile.pure PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )
        # #96 补充条款 1：超限只软绘、不销毁画布。这一条要真的构造 QRhiWidget，
        # offscreen 平台没有 D3D11（构造即不可用），所以单开一个不带 offscreen 的
        # 入口；不带平台插件时 Qt 用真实 windows 平台，窗口不 show、不初始化 GPU。
        add_test(NAME rhitile.texturelimit COMMAND soleview-rhitile-test --texture-limit)
        set_tests_properties(rhitile.texturelimit PROPERTIES TIMEOUT 60)
        soleview_reset_integrity_label(soleview-rhitile-test)
    endif()

    # 条带 TIFF 冷开早帧状态回归：离屏、不注入鼠标、只写测试工作目录。
    # 用同仓 tiffstriptile 测试工具生成 9000×8000 LZW 夹具，按住全量遍 8s，
    # 分别断言「早帧已显示、瓦片未装源」和「瓦片源已装」两个窗口。
    add_test(NAME tiff-preview-state
        COMMAND ${CMAKE_COMMAND}
            -DSOLEVIEW_EXE=$<TARGET_FILE:soleview>
            -DSOLEVIEW_SOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DSOLEVIEW_WORK_ROOT=${CMAKE_BINARY_DIR}/ctest-tiff-preview
            -DSOLEVIEW_FIXTURE_TOOL=$<TARGET_FILE:soleview-tiffstriptile-test>
            -P ${CMAKE_SOURCE_DIR}/tests/tiff_preview_state.cmake)
    set_tests_properties(tiff-preview-state PROPERTIES TIMEOUT 120)

    # 复审 HOLD 补充：100% actual 后的切图/失败状态，不得留下上一张的预览/缩放待完成态。
    add_test(NAME tiff-preview-switch
        COMMAND ${CMAKE_COMMAND}
            -DSOLEVIEW_EXE=$<TARGET_FILE:soleview>
            -DSOLEVIEW_SOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DSOLEVIEW_WORK_ROOT=${CMAKE_BINARY_DIR}/ctest-tiff-preview
            -DSOLEVIEW_FIXTURE_TOOL=$<TARGET_FILE:soleview-tiffstriptile-test>
            -P ${CMAKE_SOURCE_DIR}/tests/tiff_preview_switch.cmake)
    set_tests_properties(tiff-preview-switch PROPERTIES TIMEOUT 180)

    # #96：设置页「性能预算」四档 + 缓存大小联动的离屏行为回归（实例化 SettingsDialog）。
    add_test(NAME perf-budget-settings
        COMMAND ${CMAKE_COMMAND}
            -DSOLEVIEW_EXE=$<TARGET_FILE:soleview>
            -DSOLEVIEW_SOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DSOLEVIEW_WORK_ROOT=${CMAKE_BINARY_DIR}/ctest-perfbudget
            -P ${CMAKE_SOURCE_DIR}/tests/perf_budget_settings.cmake)
    set_tests_properties(perf-budget-settings PROPERTIES TIMEOUT 180)

    # #50：异步删除纯逻辑（提示文案映射 / 防重复状态机 / 延迟 env），不依赖 COM。
    add_executable(soleview-async-trash-test
        tests/unit/async_trash_test.cpp
        src/AsyncTrash.cpp)
    target_include_directories(soleview-async-trash-test PRIVATE src)
    target_link_libraries(soleview-async-trash-test PRIVATE Qt6::Core Qt6::Concurrent)
    add_test(NAME async-trash.pure COMMAND soleview-async-trash-test)
    soleview_reset_integrity_label(soleview-async-trash-test)


    # #25 D1：TileStore 纯文件系统语义（键/目录/manifest/瓦片 CRC/LRU/版本清理），
    # 使用 QTemporaryDir 覆盖缓存根，不碰真实 %LOCALAPPDATA%。
    add_executable(soleview-tilestore-test
        tests/unit/tile_store_test.cpp
        src/TileStore.cpp)
    target_include_directories(soleview-tilestore-test PRIVATE src)
    target_link_libraries(soleview-tilestore-test PRIVATE Qt6::Gui Qt6::Concurrent)
    add_test(NAME tilestore.pure COMMAND soleview-tilestore-test)
    soleview_reset_integrity_label(soleview-tilestore-test)

    add_executable(soleview-decodeservice-test
        tests/unit/decode_service_test.cpp
        src/DecodeService.cpp src/MemoryBudgetLedger.cpp)
    target_include_directories(soleview-decodeservice-test PRIVATE src)
    target_link_libraries(soleview-decodeservice-test PRIVATE Qt6::Core)
    add_test(NAME decodeservice.pure COMMAND soleview-decodeservice-test)
    soleview_reset_integrity_label(soleview-decodeservice-test)

    # S3a 收尾：PyramidEngine 纯逻辑（层级选择/瓦片边界/资格/总览尺寸/LRU），
    # 不打开 TIFF，只依赖 Qt6::Gui 的 QImage。
    add_executable(soleview-pyramid-engine-test tests/unit/pyramid_engine_test.cpp src/ITileSource.h)
    target_include_directories(soleview-pyramid-engine-test PRIVATE src)
    target_link_libraries(soleview-pyramid-engine-test PRIVATE Qt6::Gui)
    add_test(NAME pyramid-engine.pure COMMAND soleview-pyramid-engine-test)
    soleview_reset_integrity_label(soleview-pyramid-engine-test)

    # HDR/EXR SDR 预览曲线纯逻辑单测（需求池 I3-2）：不依赖 Qt，只测曝光计量与曲线。
    add_executable(soleview-hdrpreview-test
        tests/unit/hdr_preview_test.cpp
        src/HdrPreview.cpp)
    target_include_directories(soleview-hdrpreview-test PRIVATE src)
    add_test(NAME hdrpreview.pure COMMAND soleview-hdrpreview-test)
    soleview_reset_integrity_label(soleview-hdrpreview-test)

    # HDR 分块 Meter 边界回归（Refs #71）：分块解码的白点/像素必须与单线程逐字节一致。
    add_executable(soleview-hdr-chunk-test
        tests/unit/hdr_exr_chunk_test.cpp
        src/HdrExrDecode.cpp
        src/HdrPreview.cpp)
    target_include_directories(soleview-hdr-chunk-test PRIVATE src)
    target_link_libraries(soleview-hdr-chunk-test PRIVATE Qt6::Gui)
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-hdr-chunk-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-hdr-chunk-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME hdr-chunk.pure COMMAND soleview-hdr-chunk-test)
    soleview_reset_integrity_label(soleview-hdr-chunk-test)

    add_executable(soleview-batchrename-test tests/unit/batch_rename_test.cpp src/BatchRename.cpp)
    target_include_directories(soleview-batchrename-test PRIVATE src)
    target_link_libraries(soleview-batchrename-test PRIVATE Qt6::Core)
    add_test(NAME batchrename.pure COMMAND soleview-batchrename-test)
    soleview_reset_integrity_label(soleview-batchrename-test)

    add_executable(soleview-photofolders-test tests/unit/photo_folders_test.cpp src/Config.cpp src/DockLayout.cpp)
    target_include_directories(soleview-photofolders-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-photofolders-test PRIVATE Qt6::Gui)
    add_test(NAME photofolders.pure COMMAND soleview-photofolders-test)
    soleview_reset_integrity_label(soleview-photofolders-test)

    add_executable(soleview-migration-test tests/unit/migration_test.cpp src/Config.cpp src/DockLayout.cpp)
    target_include_directories(soleview-migration-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-migration-test PRIVATE Qt6::Gui)
    add_test(NAME migration.pure COMMAND soleview-migration-test)
    soleview_reset_integrity_label(soleview-migration-test)

    # BUG-20261129-03（#49）：便携包标记与配置归属判定（纯函数，不碰真实 AppData）。
    add_executable(soleview-portable-config-test
        tests/unit/portable_config_test.cpp
        src/Config.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-portable-config-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-portable-config-test PRIVATE Qt6::Gui)
    add_test(NAME portable-config.pure COMMAND soleview-portable-config-test)
    soleview_reset_integrity_label(soleview-portable-config-test)

    # DOCK-2 底栏三档样式：映射回落 + 宽/窄档几何与轨道档位（离屏控件实测）。
    add_executable(soleview-dockstyle-test
        tests/unit/dock_style_test.cpp
        src/Chrome.cpp
        src/HudShell.cpp
        src/AppIcon.cpp
        src/Config.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-dockstyle-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-dockstyle-test PRIVATE Qt6::Widgets Qt6::Svg Qt6::Gui)
    add_test(NAME dockstyle.pure COMMAND soleview-dockstyle-test)
    soleview_reset_integrity_label(soleview-dockstyle-test)

    # #9 底栏自定义布局：出厂序 / 规范化 / 序列化往返 / 应用落点 / 三外壳 / 窄档折叠（离屏控件实测）。
    add_executable(soleview-dock-layout-test
        tests/unit/dock_layout_test.cpp
        src/Chrome.cpp
        src/HudShell.cpp
        src/AppIcon.cpp
        src/Config.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-dock-layout-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-dock-layout-test PRIVATE Qt6::Widgets Qt6::Svg Qt6::Gui)
    add_test(NAME docklayout.pure COMMAND soleview-dock-layout-test)
    soleview_reset_integrity_label(soleview-dock-layout-test)

    # 更新提示条几何：顶栏避让（0..38 之下）/ 水平居中 / 超长与极小锚点不出界。
    # 只编译 UpdateChecker 的几何真源，不联网、不弹窗口、不构造真实 Toast。
    add_executable(soleview-update-toast-test
        tests/unit/update_toast_test.cpp
        src/UpdateChecker.cpp
        src/Config.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-update-toast-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-update-toast-test PRIVATE Qt6::Widgets Qt6::Network)
    add_test(NAME update-toast.pure COMMAND soleview-update-toast-test)
    soleview_reset_integrity_label(soleview-update-toast-test)

    # #6 无损保存独立按钮：pending 态三样式 × 三档可见性 / 落位 / 命中区回归（离屏控件实测）。
    add_executable(soleview-dock-savepending-test
        tests/unit/dock_savepending_test.cpp
        src/Chrome.cpp
        src/HudShell.cpp
        src/AppIcon.cpp
        src/Config.cpp
        src/DockLayout.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-dock-savepending-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-dock-savepending-test PRIVATE Qt6::Widgets Qt6::Svg Qt6::Gui)
    add_test(NAME dock-savepending.pure COMMAND soleview-dock-savepending-test)
    soleview_reset_integrity_label(soleview-dock-savepending-test)

    # #88 升级版：右键菜单顶部快捷区（最多 5 项可自定义）。只测纯函数与配置层
    # （出厂五项 / 候选池 / 归一化 / 缺键与显式空串 / 恢复默认 / 正文去重规则），
    # 配置文件写进 QTemporaryDir，不碰真实 AppData。
    add_executable(soleview-ctxmenu-quick-test
        tests/unit/ctxmenu_quick_test.cpp
        src/Config.cpp
        src/DockLayout.cpp)
    target_include_directories(soleview-ctxmenu-quick-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-ctxmenu-quick-test PRIVATE Qt6::Gui)
    add_test(NAME ctxmenu-quick.pure COMMAND soleview-ctxmenu-quick-test)
    soleview_reset_integrity_label(soleview-ctxmenu-quick-test)

    # #85 回归：右键菜单**真实鼠标点击**（QMouseEvent press+release 走 CtxMenu 的
    # mousePressEvent/mouseReleaseEvent 全链路）必须能触发每一行，重点是底部
    # 「关闭窗口」「退出」两行。键盘回车走 setActiveAction 绕过 Qt 命中测试，
    # 因此旧用例测不出本缺陷；这里用真实鼠标事件把命中测试本身钉住。
    add_executable(soleview-ctxmenu-mouse-click-test
        tests/unit/ctxmenu_mouse_click_test.cpp
        src/CtxMenu.cpp
        src/StyledMenu.cpp
        src/MenuIcons.cpp
        src/AppIcon.cpp)
    target_include_directories(soleview-ctxmenu-mouse-click-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    # UiStyle::polishMenu 走 DwmSetWindowAttribute（磨砂材质），必须链 dwmapi。
    target_link_libraries(soleview-ctxmenu-mouse-click-test PRIVATE Qt6::Widgets Qt6::Svg Qt6::Gui ${SOLEVIEW_WIN_LIBS})
    add_test(NAME ctxmenu-mouse-click.pure COMMAND soleview-ctxmenu-mouse-click-test)
    soleview_reset_integrity_label(soleview-ctxmenu-mouse-click-test)

    # #98 / #99 回归：CtxMenu 自绘宽度口径。无快捷区时窗口不得窄于 Qt 的
    # QMenu::sizeHint()（否则右对齐快捷键被裁、子菜单与父菜单右缘露缝）；
    # 有快捷区时仍保持内容口径，单格快捷区不得被 Qt 算成双倍宽膨胀。
    add_executable(soleview-ctxmenu-width-test
        tests/unit/ctxmenu_width_test.cpp
        src/CtxMenu.cpp
        src/StyledMenu.cpp
        src/MenuIcons.cpp
        src/AppIcon.cpp)
    target_include_directories(soleview-ctxmenu-width-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-ctxmenu-width-test PRIVATE Qt6::Widgets Qt6::Svg Qt6::Gui ${SOLEVIEW_WIN_LIBS})
    add_test(NAME ctxmenu-width.pure COMMAND soleview-ctxmenu-width-test)
    soleview_reset_integrity_label(soleview-ctxmenu-width-test)

    # 机身有效画幅（LibRaw raw_inset_crops[0]）→ params.cropbox 换算与守卫。
    # 纯函数单测，不依赖 libraw：覆盖 Sony ARW 真实样本、Canon 带 margin 样本、
    # flip=5/6 样本、边界保护、非法 inset 与全幅 crop 不误裁。
    add_executable(soleview-raw-inset-crop-test
        tests/unit/raw_inset_crop_test.cpp
        src/RawImageLoader.cpp)
    target_include_directories(soleview-raw-inset-crop-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-raw-inset-crop-test PRIVATE Qt6::Gui)
    add_test(NAME raw-inset-crop.pure COMMAND soleview-raw-inset-crop-test)
    soleview_reset_integrity_label(soleview-raw-inset-crop-test)

    add_executable(soleview-rotate-save-migration-test tests/unit/rotate_save_migration_test.cpp src/Config.cpp src/DockLayout.cpp)
    target_include_directories(soleview-rotate-save-migration-test PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-rotate-save-migration-test PRIVATE Qt6::Gui)
    add_test(NAME rotate-save-migration.pure COMMAND soleview-rotate-save-migration-test)
    soleview_reset_integrity_label(soleview-rotate-save-migration-test)

    add_executable(soleview-rotate-lossless-test
        tests/unit/rotate_lossless_test.cpp
        src/PathNormalize.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
    )
    target_include_directories(soleview-rotate-lossless-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-rotate-lossless-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-rotate-lossless-test PRIVATE windowscodecs gdiplus)
    endif()
    add_test(NAME rotate-lossless.pure COMMAND soleview-rotate-lossless-test)
    soleview_reset_integrity_label(soleview-rotate-lossless-test)
    soleview_enable_rar(soleview-rotate-lossless-test)

    # issue #39：ExifParser 纯字节单测（方向标签 / 截断 / 越界偏移 / DPI 口径），仅依赖 Qt6::Core。
    add_executable(soleview-exif-test
        tests/unit/exif_parser_test.cpp
        src/ExifParser.cpp)
    target_include_directories(soleview-exif-test PRIVATE src)
    target_link_libraries(soleview-exif-test PRIVATE Qt6::Core)
    add_test(NAME exif.pure COMMAND soleview-exif-test)
    soleview_reset_integrity_label(soleview-exif-test)

    # issue #52：另存为元数据搬运纯字节单测（JPEG APP1 / PNG eXIf 注入与方向归零），
    # 仅依赖 Qt6::Core。
    add_executable(soleview-savemeta-test
        tests/unit/save_metadata_test.cpp
        src/SaveMetadata.cpp)
    target_include_directories(soleview-savemeta-test PRIVATE src)
    target_link_libraries(soleview-savemeta-test PRIVATE Qt6::Core)
    add_test(NAME savemeta.pure COMMAND soleview-savemeta-test)
    soleview_reset_integrity_label(soleview-savemeta-test)

    # issue #39：ZipArchive 纯字节单测（正常 store/deflate / 损坏包 / 加密 / 不支持方式）。
    add_executable(soleview-zip-test
        tests/unit/zip_archive_test.cpp
        src/ZipArchive.cpp)
    target_include_directories(soleview-zip-test PRIVATE src third_party/psd_sdk)
    target_compile_definitions(soleview-zip-test PRIVATE
        SOLEVIEW_FORMAT_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/format-samples")
    target_link_libraries(soleview-zip-test PRIVATE Qt6::Core Psd)
    add_test(NAME zip.pure COMMAND soleview-zip-test)
    soleview_reset_integrity_label(soleview-zip-test)

    # 候选 #41：RAR4/RAR5 纯字节单测（真实样本 + 加密/固实/分卷/损坏拒绝）。
    add_executable(soleview-rar-test
        tests/unit/rar_archive_test.cpp
        src/ZipArchive.cpp
    )
    target_include_directories(soleview-rar-test PRIVATE src third_party/psd_sdk)
    target_compile_definitions(soleview-rar-test PRIVATE
        SOLEVIEW_FORMAT_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/format-samples")
    target_link_libraries(soleview-rar-test PRIVATE Qt6::Core Psd)
    soleview_enable_rar(soleview-rar-test)
    add_test(NAME rar.pure COMMAND soleview-rar-test)
    soleview_reset_integrity_label(soleview-rar-test)

    # issue #39：PsdLoader 纯字节单测（正常合成段 / 损坏头与截断 / 扩展名边界）。
    add_executable(soleview-psd-test
        tests/unit/psd_loader_test.cpp
        src/PsdLoader.cpp)
    target_include_directories(soleview-psd-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-psd-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-psd-test PRIVATE windowscodecs gdiplus)
    endif()
    add_test(NAME psd.pure COMMAND soleview-psd-test)
    soleview_reset_integrity_label(soleview-psd-test)

    add_executable(soleview-formats-test
        tests/unit/extra_formats_test.cpp
        src/PathNormalize.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
    )
    target_include_directories(soleview-formats-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_compile_definitions(soleview-formats-test PRIVATE
        SOLEVIEW_FORMAT_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/format-samples")
    target_link_libraries(soleview-formats-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-formats-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBRAW_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::LIBRAW)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_LIBRAW=1)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBWEBPDEMUX_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::LIBWEBPDEMUX)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_LIBWEBPDEMUX=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-formats-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-formats-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME formats.pure COMMAND soleview-formats-test)
    soleview_reset_integrity_label(soleview-formats-test)
    soleview_enable_rar(soleview-formats-test)

    # B1 / Issue #12：实况照片字节级探测与抽取。素材全部运行时生成到 QTemporaryDir：
    # Google 新旧 XMP / Samsung 标记 / 同 stem 侧车 / ftyp 偏移纠偏 / .livp 容器 /
    # Apple 侧车，以及伪 XMP、损坏 ZIP、截断文件等负样本。
    # 带上 ExtraImageLoader 的最小依赖闭包：.livp 静图要真的走主程序解码链路。
    add_executable(soleview-livephoto-meta-test
        tests/unit/livephoto_meta_test.cpp
        src/LivePhotoMetadata.cpp
        src/PathNormalize.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/ToneMap.cpp
        src/DisplayFrame.cpp
        src/ExifParser.cpp
    )
    target_include_directories(soleview-livephoto-meta-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-livephoto-meta-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-livephoto-meta-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-livephoto-meta-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-livephoto-meta-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-livephoto-meta-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-livephoto-meta-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-livephoto-meta-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-livephoto-meta-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME livephoto-meta.pure COMMAND soleview-livephoto-meta-test)
    soleview_reset_integrity_label(soleview-livephoto-meta-test)

    # B1 / Issue #12：实况视频解码器（组件侧）。用系统 ffmpeg 生成 0.5s/64x64/10fps
    # 样本，验证 MF 打开与解帧，并断言 close() 之后源文件能立刻删除（零句柄泄漏）。
    add_executable(soleview-livephoto-decoder-test
        tests/unit/livephoto_decoder_test.cpp
        src/live/LiveVideoDecoder.cpp
    )
    target_include_directories(soleview-livephoto-decoder-test PRIVATE src src/live)
    target_link_libraries(soleview-livephoto-decoder-test PRIVATE Qt6::Gui)
    if(WIN32)
        target_link_libraries(soleview-livephoto-decoder-test PRIVATE mfplat mfreadwrite mfuuid ole32)
    endif()
    add_test(NAME livephoto-decoder.pure COMMAND soleview-livephoto-decoder-test)
    soleview_reset_integrity_label(soleview-livephoto-decoder-test)

    # Issue #56：SVG intrinsic size / 栅格硬上限 / 缩放落点防抖纯逻辑（无窗口）。
    add_executable(soleview-svg-intrinsic-test
        tests/unit/svg_intrinsic_test.cpp
        src/SvgLoader.cpp)
    target_include_directories(soleview-svg-intrinsic-test PRIVATE src third_party/psd_sdk)
    target_compile_definitions(soleview-svg-intrinsic-test PRIVATE
        SOLEVIEW_FORMAT_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/format-samples")
    target_link_libraries(soleview-svg-intrinsic-test PRIVATE Qt6::Gui Qt6::Svg Psd)
    add_test(NAME svg-intrinsic.pure COMMAND soleview-svg-intrinsic-test)
    soleview_reset_integrity_label(soleview-svg-intrinsic-test)

    add_executable(soleview-display-frame-test
        tests/unit/display_frame_test.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/PathNormalize.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
    )
    target_include_directories(soleview-display-frame-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_compile_definitions(soleview-display-frame-test PRIVATE
        SOLEVIEW_FORMAT_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/format-samples")
    target_link_libraries(soleview-display-frame-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-display-frame-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBRAW_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::LIBRAW)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_LIBRAW=1)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBWEBPDEMUX_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::LIBWEBPDEMUX)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_LIBWEBPDEMUX=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-display-frame-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-display-frame-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME display-frame.pure COMMAND soleview-display-frame-test)
    soleview_enable_rar(soleview-display-frame-test)

    # #48 短路径索引：PathNormalize 纯函数 + 真目录 8.3 短路径建索引回归。
    # 与 display-frame 共用同一套源码（DirectoryLoader 的依赖链一致），素材运行时
    # 生成到 QTemporaryDir，用完即删。
    add_executable(soleview-shortpath-test
        tests/unit/path_normalize_test.cpp
        src/PathNormalize.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
    )
    target_include_directories(soleview-shortpath-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-shortpath-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-shortpath-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBRAW_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::LIBRAW)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_LIBRAW=1)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBWEBPDEMUX_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::LIBWEBPDEMUX)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_LIBWEBPDEMUX=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-shortpath-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-shortpath-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME shortpath.pure COMMAND soleview-shortpath-test)
    soleview_enable_rar(soleview-shortpath-test)
    soleview_reset_integrity_label(soleview-shortpath-test)

    # #53：信息浮层的文件元数据读取（大小/时间/DPI/EXIF）。本地路径走它同步取，
    # UNC 路径把同一个 read() 投到后台——口径只有一份，这里用真文件钉住字段。
    add_executable(soleview-filemeta-test
        tests/unit/file_meta_probe_test.cpp
        src/FileMetaProbe.cpp
        src/ExifParser.cpp)
    target_include_directories(soleview-filemeta-test PRIVATE src)
    target_link_libraries(soleview-filemeta-test PRIVATE Qt6::Core Qt6::Gui)
    add_test(NAME filemeta.pure COMMAND soleview-filemeta-test)
    soleview_reset_integrity_label(soleview-filemeta-test)

    # #53：解码失败「无类别」兜底——UNC 不得凭路径推出网络错误，也不得再 open 探测。
    add_executable(soleview-load-error-test
        tests/unit/load_error_test.cpp
        src/PathNormalize.cpp)
    target_include_directories(soleview-load-error-test PRIVATE src)
    target_link_libraries(soleview-load-error-test PRIVATE Qt6::Core)
    add_test(NAME load-error.pure COMMAND soleview-load-error-test)
    soleview_reset_integrity_label(soleview-load-error-test)

    # #53：目录监视策略纯逻辑——首次挂载落点（本地直挂 / 网络异步 / 跳过）、
    # 代次准入与目录事件准入。零 I/O，不需要真实局域网。
    add_executable(soleview-dir-watch-test
        tests/unit/dir_watch_policy_test.cpp
        src/PathNormalize.cpp)
    target_include_directories(soleview-dir-watch-test PRIVATE src)
    target_link_libraries(soleview-dir-watch-test PRIVATE Qt6::Core)
    add_test(NAME dir-watch.pure COMMAND soleview-dir-watch-test)
    soleview_reset_integrity_label(soleview-dir-watch-test)

    # #53：UNC 目录监视的线程契约——挂载在独立线程完成、结果队列回投、
    # 旧代次结果与撤销后的事件一律丢弃。用本地临时目录，不依赖 SMB。
    add_executable(soleview-unc-watch-test
        tests/unit/unc_watch_test.cpp
        src/UncDirectoryWatcher.cpp
        src/PathNormalize.cpp)
    target_include_directories(soleview-unc-watch-test PRIVATE src)
    target_link_libraries(soleview-unc-watch-test PRIVATE Qt6::Core)
    add_test(NAME unc-watch.async COMMAND soleview-unc-watch-test)
    soleview_reset_integrity_label(soleview-unc-watch-test)

    # BUG-20261129-01：HEIC/AVIF 的 ICC 回填 + HEIF 路径识别（后缀与 ftyp 头）。
    # 样本是 64×64 的 Display P3 HEIC/AVIF（tests/fixtures/heif），只有几 KB。
    add_executable(soleview-heif-icc-test
        tests/unit/heif_icc_test.cpp
        src/HeifLoader.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/ToneMap.cpp)
    target_include_directories(soleview-heif-icc-test PRIVATE src)
    target_compile_definitions(soleview-heif-icc-test PRIVATE
        SOLEVIEW_HEIF_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/heif")
    target_link_libraries(soleview-heif-icc-test PRIVATE Qt6::Gui)
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-heif-icc-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-heif-icc-test PRIVATE HAS_LIBHEIF=1)
    endif()
    add_test(NAME heif-icc.pure COMMAND soleview-heif-icc-test)
    soleview_reset_integrity_label(soleview-heif-icc-test)
    # BUG-20261129-08：JXL 解码回填颜色描述（内嵌 ICC 优先，nclx 兜底）。
    # 样本是 64×64 的 Display P3 JXL/PNG 与无 ICC 的 sRGB JXL（tests/fixtures/jxl），共 1 KB。
    # 解码器只有全量一条链路，把 ExtraImageLoader 需要的最小依赖一起带上。
    add_executable(soleview-jxl-icc-test
        tests/unit/jxl_icc_test.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HeifLoader.cpp
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/ToneMap.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/ZipArchive.cpp)
    target_include_directories(soleview-jxl-icc-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_compile_definitions(soleview-jxl-icc-test PRIVATE
        SOLEVIEW_JXL_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/jxl")
    target_link_libraries(soleview-jxl-icc-test PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-jxl-icc-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-jxl-icc-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-jxl-icc-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-jxl-icc-test PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-jxl-icc-test PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-jxl-icc-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-jxl-icc-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-jxl-icc-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-jxl-icc-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME jxl-icc.pure COMMAND soleview-jxl-icc-test)
    soleview_reset_integrity_label(soleview-jxl-icc-test)
    # ImageCache 行为测试（issue #39）：缓存失效 / 旧结果丢弃 / 异步交付 / 淘汰边界。
    # 离屏事件循环驱动，不起真实窗口；素材运行时生成到 QTemporaryDir。
    add_executable(soleview-imagecache-test
        tests/unit/image_cache_test.cpp
        src/ImageCache.cpp
        src/BootPreloader.cpp
        src/BootPreloader.h
        src/DecodeQueue.cpp
        src/DecodeService.cpp
        src/MemoryBudgetLedger.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/PathNormalize.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
        # ImageCache 引用 RegionProvider（#73），测试目标同样要编进来
        src/RegionProvider.cpp
        src/RegionProvider.h
        src/TileRowPump.cpp
        src/TileRowPump.h
        # #25 P2-1：BootPreloader 的 TIFF 跳过条件用 TileRowPump 头/IFD 探测，
        # 测试目标同样要链上 libtiff 客户端读取层，口径与生产一致。
        src/TiffClientIo.cpp
        src/TiffClientIo.h
    )
    target_include_directories(soleview-imagecache-test PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-imagecache-test PRIVATE Qt6::Widgets Qt6::Concurrent Qt6::Svg Psd)
    if(LIBPNG_FOUND)
        target_include_directories(soleview-imagecache-test PRIVATE ${LIBPNG_INCLUDE_DIRS})
        target_compile_definitions(soleview-imagecache-test PRIVATE ${SOLEVIEW_PNG_DEFS})
        target_link_libraries(soleview-imagecache-test PRIVATE ${SOLEVIEW_PNG_LIBS})
    endif()
    if(LIBJPEG_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBJPEG)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBJPEG=1)
    endif()
    if(LIBTIFF_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBTIFF)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBTIFF=1)
    endif()
    if(WIN32)
        target_link_libraries(soleview-imagecache-test PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBRAW_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBRAW)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBRAW=1)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBWEBPDEMUX_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBWEBPDEMUX)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBWEBPDEMUX=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-imagecache-test PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-imagecache-test PRIVATE HAS_OPENEXR=1)
    endif()
    add_test(NAME imagecache.pure COMMAND soleview-imagecache-test)
    soleview_reset_integrity_label(soleview-imagecache-test)
    soleview_enable_rar(soleview-imagecache-test)
    # 可选大图样本目录（4000×3000 AdobeRGB / RGBA、两张实拍大图）；目录缺失时测试内部跳过。
    set(SOLEVIEW_EQ_BIG_DIR "E:/Agent/ByteDance/Doubao/Temp/display-frame-20261128/samples"
        CACHE PATH "等价校验大图样本目录")
    # 可选真 HDR 素材目录（EXR/RGBE；经现有 loader 折 8bit 后作为超大全景样本入等价）。
    # 指向 ASCII junction，避开中文路径在 CTest/运行时的编码风险；目录缺失时测试内部跳过。
    set(SOLEVIEW_EQ_HDR_DIR "E:/Agent/ByteDance/Doubao/Temp/hdr-samples"
        CACHE PATH "等价校验真 HDR 素材目录（解码层折 8bit）")
    set_tests_properties(display-frame.pure PROPERTIES
        ENVIRONMENT "SOLEVIEW_EQ_BIG_DIR=${SOLEVIEW_EQ_BIG_DIR};SOLEVIEW_EQ_HDR_DIR=${SOLEVIEW_EQ_HDR_DIR}")
    soleview_reset_integrity_label(soleview-display-frame-test)

    # 显示管线分段基准（离线 offscreen，不注册 ctest；由测量脚本手动调用）。
    add_executable(soleview-display-bench
        tests/bench/display_bench.cpp
        src/ExifParser.cpp
        src/DisplayFrame.cpp
        src/PathNormalize.cpp
        src/DirectoryLoader.cpp
        src/ArchiveStore.cpp
        src/ZipArchive.cpp
        src/PsdLoader.cpp
        src/SvgLoader.cpp
        src/RawImageLoader.cpp
        src/HeifLoader.cpp
        src/ExtraImageLoader.cpp
        src/LivePhotoMetadata.cpp
        src/LivePhotoMetadata.h
        src/HdrPreview.cpp
        src/HdrExrDecode.cpp
        src/FrameNavigator.cpp
        src/RawJpgGroup.cpp
        src/RotateLossless.cpp
        src/ToneMap.cpp
        src/Config.cpp
        src/DockLayout.cpp
    )
    target_include_directories(soleview-display-bench PRIVATE src third_party/psd_sdk ${CMAKE_CURRENT_SOURCE_DIR}/shared)
    target_link_libraries(soleview-display-bench PRIVATE Qt6::Widgets Qt6::Svg Psd)
    if(WIN32)
        target_link_libraries(soleview-display-bench PRIVATE windowscodecs gdiplus)
    endif()
    if(LIBRAW_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::LIBRAW)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_LIBRAW=1)
    endif()
    if(LIBHEIF_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::LIBHEIF)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_LIBHEIF=1)
    endif()
    if(LIBWEBPDEMUX_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::LIBWEBPDEMUX)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_LIBWEBPDEMUX=1)
    endif()
    if(LIBOPENJP2_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::LIBOPENJP2)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_LIBOPENJP2=1)
    endif()
    if(LIBJXL_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::LIBJXL)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_LIBJXL=1)
    endif()
    if(OPENEXR_FOUND)
        target_link_libraries(soleview-display-bench PRIVATE PkgConfig::OPENEXR)
        target_compile_definitions(soleview-display-bench PRIVATE HAS_OPENEXR=1)
    endif()
    soleview_reset_integrity_label(soleview-display-bench)
    soleview_enable_rar(soleview-display-bench)

    include("${CMAKE_CURRENT_SOURCE_DIR}/tests/chrome_popup_cases.cmake")
    foreach(_chrome_case IN LISTS SOLEVIEW_CHROME_CASES)
        add_test(NAME chrome_popup.${_chrome_case}
            COMMAND "${CMAKE_COMMAND}"
                    "-DSOLEVIEW_EXE=$<TARGET_FILE:soleview>"
                    "-DSOLEVIEW_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
                    "-DSOLEVIEW_WORK_ROOT=${CMAKE_CURRENT_BINARY_DIR}/ctest-chrome-popup"
                    "-DSOLEVIEW_CASE=${_chrome_case}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/chrome_popup_isolation.cmake")
        set_tests_properties(chrome_popup.${_chrome_case} PROPERTIES
            TIMEOUT 180
            RUN_SERIAL TRUE
            LABELS "chrome;popup;visibility")
    endforeach()
endif()
