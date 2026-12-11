# 图像管线：现状核查与演进路线

> 2026-12-11 · 简栏 · 基于 `src/` 实际代码核查，非文档推断。
> 结论先行：**调度层已到生产级，不构成瓶颈；真短板在成像层。**

---

## 一、核查结论

`ARCHITECTURE.md` 停留在 0.6.2 的描述，未覆盖已经落地的瓦片 / 金字塔 / RHI 那条线。按代码实际形态，管线分两段：

**调度层（读哪块、什么时候读、读多少）** —— 完备。

| 机制 | 位置 | 说明 |
|---|---|---|
| 瓦片源抽象 | `ITileSource.h` | 换源不改调用方；`PyramidEngine` 与 `TileStoreSource` 两个实现 |
| LOD 选层 | `PyramidMath::chooseLevel()` | `|log2(ratio)|` 打分，选「每层像素最接近 1 屏幕像素」的层 |
| 视口命中 | `PyramidMath::visibleTileSpan()` | 边界块必含、不越界 |
| 句柄池 | `PyramidEngine::m_readPool` | 每 worker 独占 `TIFF*`；池锁与 `m_ioMutex` 分离，借还不串行化并发读块 |
| 并发上限 | `PyramidEngine::maxReadHandles()` | `min(核数/2, 4)`，受独立 raster 缓冲约束 |
| 多车道 | `ImageCache.h` | 全图 FIFO 单飞 / 预览快车道 / 拖动通道 / 预读 / 缩略图两级 |
| 代次隔离 | `ImageCache::bumpGeneration()` | 连续翻页旧结果作废，A→B→A 可区分 |
| 取消检查点 | `ImageCache::m_cancelToken` | QtConcurrent 不可中断，worker 自埋检查点 |
| 全局预算 | `MemoryBudgetLedger` + `evictForBudget()` | 跨源淘汰，瓦片源可被 `trimTileCache()` 回收 |

**成像层（读到像素之后怎么变成屏幕上的颜色）** —— 有缺口。

---

## 二、短板分级

### P0（顺带修，非攻坚）

**`PyramidTileCache` 的 LRU 是 O(n) 线性操作。**

`ITileSource.h:219` 的 `m_lru` 是 `QVector<quint64>`，`find()` 走 `removeOne()`（线性扫描 + 整段搬移），`insert()` 淘汰走 `takeFirst()`（同类搬移）。

规模核实：`PyramidEngine.cpp:784` 的 `kCacheLimit = 96 MB`，约 **384 块** 256² RGBA。

按 384 元素、单帧命中约 20 块估算，每帧开销在**几十微秒**量级，占 16ms 帧预算不到千分之三。**不是瓶颈。**

但这是「免费的正确性」：改成 `QHash<key, QList<key>::iterator>` + `QList`，命中 O(1) 提尾，约 30 行，不触碰任何线程语义。有空再做，别为它停下手里的事。

### P1（真短板，值得排期）

**P1-1：tone mapping 只有全局单曲线。**

`ToneMap.cpp` 的实现质量不低：

- ACES 近似（Narkowicz 2015），系数正确
- **99.5% 分位白点自适应**，并把白点锚回 255（除以 `aces(1.0)`）——这一步是实战经验，不做的话暗调内容整体发灰
- 采样封顶 40 万点，避免白点统计自身成瓶颈
- 16bit 全量 LUT（65536 项），一次排序建表、逐像素查表
- 浮点格式先折 16bit；8bit SDR 一个像素不动

**但它是「一条曲线套全图」：所有像素共用同一张 LUT，零空间自适应。**

后果：高对比场景（窗外过曝 + 室内偏暗）只能二选一——保亮部则暗部糊死，保暗部则亮部压平。这正是 Luminance HDR 那批算子要解决的问题，也是 `ToneMap.cpp` 166 行装不下的部分。

**P1-2：ICC 与瓦片路径互斥。**

`docs/acceptance/S3a-20261130/` 里两张图已经是这个问题的自证：

- `icc-576mp-reject.png` —— 576MP 带 ICC，直接拒绝进瓦片路径
- `icc-72mp-fallback.png` —— 72MP 带 ICC，回退整图

代码侧对应 `PyramidMath::isEligibleInfo()` 的 `info.hasIcc` 判定与 `stripTileEligible()` 的 `hasIcc && !useIcc` 回落。

**代价：大图一旦要色彩正确，就必须付「6.8 秒 / 峰值 2.3GB」的全图代价。** 这不是性能问题，是能力缺口——用户开 ICC 就没大图，要大图就没色彩正确。

方向：瓦片在**落盘或首次读取时**就完成到 sRGB 的变换，让缓存里存的是已变换像素。`TileStore` 已经是磁盘持久化瓦片，这条路径是通的，但需要处理「ICC 开关切换导致缓存口径失效」——与 `Config` 里 `imageIcc` 的快照语义要对齐，`ImageCache::FrameMeta` 已有同类先例可参照。

---

## 三、tone mapping 算子选型

按「效果增益 / 实现代价 / 可瓦片化」排序，全部为公开论文，可独立实现。

**可瓦片化的定义**：算子在每个 tile 内可独立求值。需要邻域数据的，tile 必须带 halo（重叠边），halo 半径决定代价。

### 1. Drago 2003 —— 建议第一个做

> Drago et al., *Adaptive Logarithmic Mapping For Displaying High Contrast Scenes*, Computer Graphics Forum (Eurographics) 2003.

逐像素对数映射 + 自适应亮度参数。**零 halo，可直接嵌进现有瓦片路径**，`sampleLuma16()` 的全局统计可直接复用为输入。

效果相比 ACES：暗部细节保留明显更好，且高光滚降更自然。改动面最小，见效最快。

### 2. Reinhard 2002 全局版

> Reinhard et al., *Photographic Tone Reproduction for Digital Images*, SIGGRAPH 2002.

需要 log-average luminance（全局一次统计），之后每像素独立求值。**零 halo**。

比 Drago 更「摄影感」，但暗部不如 Drago 强。二者可共存为两个选项，让用户选。

### 3. Reinhard 2002 局部版（dodging & burning）/ Durand 2002

> Durand & Dorsey, *Fast Bilateral Filtering for the Display of High Dynamic Range Images*, SIGGRAPH 2002.

base/detail 分离：base 层做大尺度压缩，detail 层保留局部对比。这是「效果明显上一个台阶」的分界线。

**代价**：双边滤波 / 多尺度高斯都需要邻域，tile 要带 halo（半径由空间核尺寸决定）。halo 意味着边界 tile 要重复解码，缓存占用上升——需要重新测算 `kCacheLimit`。

### 4. Mantiuk 2008

> Mantiuk et al., *Display Adaptive Tone Mapping*, SIGGRAPH 2008.

感知模型 + 对比敏感度函数，效果最好的那一档，也是计算最重的。放最后。

### 不建议：Fattal 2002

> Fattal et al., *Gradient Domain High Dynamic Range Compression*, SIGGRAPH 2002.

需要**全局求解泊松方程**，与流式瓦片架构根本冲突——分块求解会引入块间接缝竖线，不仔细做迭代收敛就是一格一格的网格。除非整图路径专用，否则别碰。

---

## 四、外部参考物的红线

| 项目 | 许可 | 能不能用 |
|---|---|---|
| libvips | LGPL-2.1 | **动态链接可用**，不改其源码则无传染。但它是批处理/服务端模型，与交互式查看器取向相反；真正可借鉴的是「拉模型 + 按块计算 + 有界 LRU + access hint」这套骨架（本项目已具备其中大部分），不是它的 300 个算子 |
| Luminance HDR (qtpfsgui) | **GPL v2** | **代码零接触。** 连「参考着重写」都应规避到只看论文的程度。它的价值仅在两点：算子名单（= 论文地图）、color managed workflow 的流程思路 |

关于「抄架构」的边界：**架构思想不受著作权保护，具体表达受保护。** 读论文后独立实现合法；照着别人源码逐行改写，即使换语言换命名，也是衍生作品。

---

## 五、建议动手顺序

1. **Drago 2003** —— 零架构代价，直接在 `ToneMap.cpp` 旁加一个策略，先让用户能选曲线
2. **测一遍真实高对比样张** —— 找窗景、逆光、夜景，对比 ACES 与 Drago 的暗部表现，用数据决定是否需要继续
3. **ICC 下沉瓦片层** —— 需要处理缓存口径失效，比算子复杂，单独排期
4. **局部算子（Reinhard 局部 / Durand）** —— 需引入 halo，要连带重算 `kCacheLimit`，作为一次独立的架构演进
5. **`PyramidTileCache` 换 O(1) LRU** —— 顺手做，任何时候都行

前三步做完，"大图能看"就会变成"大图看得对"，这是当前管线唯一还缺的那一层。
