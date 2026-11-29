# 支持的图片格式

> 本页是 `src/DirectoryLoader.cpp` 中 `kImageGroups` 的镜像：目录扫描、文件对话框、压缩包内抽图都从那张表派生。
> 新增或移除格式请**先改代码里的表**，再同步本页；两处不一致以代码为准。
>
> 当前白名单 **109 个扩展名**（不含下方的「压缩包与文档容器」）。扩展名一律小写、不带点。

## 常用图片（14）

`png` `jpg` `jpeg` `jpe` `jif` `jfi` `jfif` `bmp` `dib` `rle` `gif` `webp` `tif` `tiff`

## 图标与光标（4）

`ico` `cur` `icns` `ani`

## 其他图片（46）

`tga` `mng` `wbmp` `ppm` `pgm` `pbm` `pnm` `xbm` `xpm` `psd` `psb` `svg` `svgz` `wmf` `emf` `qoi` `hdr` `pic` `dds` `jxr` `wdp` `hdp` `pcx` `sgi` `rgb` `rgba` `bw` `int` `inta` `pam` `pfm` `ras` `sun` `ff` `xwd` `dpx` `apng` `jp2` `j2k` `j2c` `jpf` `jpx` `jxl` `exr` `kra` `ora`

## 相机与无损（45）

`heic` `heif` `hif` `avif` `avifs` `heics` `dng` `nef` `cr2` `cr3` `crw` `arw` `sr2` `srf` `srw` `rw2` `orf` `raf` `pef` `raw` `nrw` `3fr` `fff` `iiq` `rwl` `x3f` `mrw` `dcr` `kdc` `erf` `mef` `mos` `k25` `mdc` `ptx` `pxn` `bay` `cap` `dcs` `drf` `eip` `gpr` `rwz` `sti` `ari`

## 压缩包与文档容器（17）

这些后缀本身不是图片，打开时自动抽出内嵌图片；定义在 `src/ArchiveKinds.h`。

`zip` `cbz` `docx` `docm` `dotx` `pptx` `pptm` `potx` `xlsx` `xlsm` `xltx` `odt` `ods` `odp` `epub` `apk` `jar`

## 能力备注

| 能力 | 覆盖格式 |
|---|---|
| 动图 / 多帧 | `gif` `webp` `apng` `ani` `mng` `jxl` `avif` `avifs` `heics` `heic`；多页 `tif` `tiff` 可逐帧 |
| 透明通道 | `png` `webp` `gif` `tif` `ico` `cur` `icns` `psd` `dds` `exr` `jxl` `avif` |
| 16bit / 浮点 / HDR | `hdr` `exr` `pfm` `tif` `psd` `dds` `jxl` |
| 专用解码器 | `psd` `psb` → `PsdLoader`；`svg` `svgz` → `SvgLoader`；RAW 与 `heic` 系 → libraw / libheif；`exr` / `hdr` → `HdrExrDecode` |
| 压缩包内**不可**直接读 | `psd` `psb` `svg` `svgz`、全部相机 RAW、`heic` `heif` `hif` `avif` `avifs` `heics`（拿不到文件路径，`isArchiveDecodableExt` 排除） |
| 超限门限 | 单边 30000 像素 / 总量 1 亿像素 / 单次分配 1024 MB，见 `src/DecodeLimits.h`；超限给「图片过大」专属文案，不崩溃 |

> **白名单不等于一定能解码**：实际能力取决于打包进安装包的 Qt `imageformats` 插件与 libraw / libheif / libjxl / libarchive 等扩展库。发布包缺插件时，表现为「格式头有效但读不出数据」，不会崩溃。

## 已知限制

- **`jp2` `j2k` `j2c` `jpf` `jpx` 在发布包里打不开**：`tools/package.sh` 的「[4/7] 剔除不支持的格式插件」段会删除 `qjp2.dll` 与 `libjasper.dll`（jasper 断言会让程序崩）。这些后缀仍会被目录扫描列出、也出现在文件对话框，但打开会落到「格式头有效但读不出数据」；只有开发构建（`build/imageformats/qjp2.dll` 还在）才可能打开。
- **本表是白名单，不是实测清单**：冷门格式（`int` `inta` `bw` `ff` `pic` `rgb` `rgba` `sgi` `pcx` `xwd` `dpx` `pfm` `ras` `sun` 等）与各厂商 RAW 尚未逐个实测能否打开。实测进度见 [Issue #46](https://github.com/xdsT2/soleview/issues/46)。

## 新增一个格式的步骤

1. 在 `src/DirectoryLoader.cpp` 对应数组里加扩展名（小写、不带点）。
2. 需要专用解码器的，在 `PsdLoader` / `SvgLoader` / `ExtraImageLoader` / `HdrExrDecode` 里接入，并在 `isArchiveDecodableExt()` 里决定是否允许包内读。
3. 加样本到 `tests/fixtures/format-samples/`，补对应单测或冒烟命令。
4. 同步本页；用户能感知的变化写进 `CHANGELOG.md`。

<!-- CI paths-ignore 验证占位（验证后回退） -->

