# ASan 构建状态记录（2026-11-29）

> 分支 `feat/tests-asan-20261129`；基线 `ffacd18`。第一轮结论不变：**本机 MSYS2 MinGW-w64 + GCC 工具链下 ASan 不可用**；本轮补齐仓库层、构建层、四步卡点与三个方向的放弃理由。

## 一、结论表

| 验证项 | 结论 |
|---|---|
| MinGW GCC `-fsanitize=address` 编译 | 前端接受标志，目标文件可生成 |
| MinGW GCC 链接 | **失败**：链接期缺 `-lasan`，工具链未随附 ASan 运行时 |
| 进程加载 / ASan 报告 | 未进入（第二步无 exe 产出，不伪造报告） |
| 独立 ASan 预设 | **不落**：连 CMake configure 都过不去，不写 `CMakePresets.json` |
| 替代：MSVC 2022 | 最小样本实测可出真实 ASan 报告；与本仓 MinGW + libstdc++ 的 Qt6 工具链/ABI 不兼容，未落任何 MSVC 预设 |

## 二、工具链体检

- 版本原文：`g++.exe (Rev5, Built by MSYS2 project) 16.2.0`；包 `mingw-w64-x86_64-gcc 16.2.0-5`、`binutils 2.47-4`、`crt 14.0.0.r426`、`winpthreads 14.0.0.r426`，前缀 `tools/msys64/mingw64`。
- `g++ -v` configure 行关键片段（原文节选）：`--enable-languages=c,c++,ada,fortran,lto,objc,obj-c++,jit ... --disable-libssp --disable-multilib ...`，通篇**没有** `--enable-libsanitizer` / `--disable-libsanitizer` 开关，即 libsanitizer 从未进入本次工具链构建。
- 本地文件清单：`pacman -Ql mingw-w64-x86_64-gcc` 无任何 asan / lsan / sanitizer 文件；gcc 包内 `.spec` 仅有 `libgomp.spec`，**无 `libsanitizer.spec`**。
- 三处候选库目录均无 `*asan*` / `*sanitizer*`：
  - `mingw64/lib/gcc/x86_64-w64-mingw32/16.2.0/`
  - `mingw64/x86_64-w64-mingw32/lib/`
  - `mingw64/lib/`
- 仓库索引：本机已装 **203** 包，包名/描述匹配 asan/sanitizer **0** 个；最新 mirror `mingw64.db`（954 包）包名与描述含 libasan/sanitizer **0** 个。仓库当前 gcc 为 `16.2.0-7`，同一打包配方，按本机 -5 清单判断同样不带运行时。**「补包」这条路在仓库层不存在**；本机 -5 升到 -7 属换版本，需单独批准后才可动。

## 三、四步验证（本轮复跑：命令 + 结果 + 报错原文 + 退出码）

| 步 | 命令 | 结果 | 报错原文 / 退出码 |
|---|---|---|---|
| 1 编译 | `g++ -fsanitize=address -g -c probe.cpp -o probe.o` | 通过 | 无输出；退出码 **0**，`probe.o` 生成 |
| 2 链接 | `g++ -fsanitize=address -g probe.cpp -o probe.exe` | 失败 | `ld.exe: cannot find -lasan: No such file or directory`；`collect2.exe: error: ld returned 1 exit status`；退出码 **1** |
| 3 进程加载 | — | **未进入此步** | 第二步无 exe 产出，无可加载镜像 |
| 4 运行报告 | — | **未进入此步** | 同上，无 ASan 报告可触发 |

附：上一轮在仓外独立缓存目录 configure 真实测试目标 `soleview-archivekinds-test`，CMake 编译器试编译即在同一链接环节失败（`cannot find -lasan`），configure 中止于 `CMakeLists.txt:2(project)`，与最小样本结论一致：失败在工具链层，与具体 target 无关。

## 四、三个附加实验

### A. 库文件缺失，还是搜索路径问题

- `-static-libasan` 尝试：

  ```
  g++.exe: fatal error: cannot read spec file 'libsanitizer.spec': No such file or directory
  compilation terminated.
  ```

  退出码 1。驱动自身连 libsanitizer 的 spec 文件都没有。
- 手动按文件名指定：`g++ -fsanitize=address -g probe.cpp -o probe-direct.exe -l:libasan.dll.a`：

  ```
  ld.exe: cannot find -l:libasan.dll.a: No such file or directory
  ld.exe: cannot find -lasan: No such file or directory
  collect2.exe: error: ld returned 1 exit status
  ```

  退出码 1。
- ld 搜索目录（`g++ -print-search-dirs`、`ld --verbose`）三处候选目录均无对应文件。**结论：是没有文件，不是路径问题。**

### B. 借 MSVC 的 ASan 运行时给 MinGW 链接（跨运行时旁证）

- MSVC 导入库 `clang_rt.asan_dynamic-x86_64.lib`（MSVC 14.44.35207，`lib\x64\`）导出 `__asan_init`、`__asan_report_store1`、`__asan_version_mismatch_check_v8`，与探针未定义符号一致。
- 链接命令：`g++ probe.o -o probe-b.exe <MSVC clang_rt.asan_dynamic-x86_64.lib>`，链接退出码 **0**；产物导入表含 `clang_rt.asan_dynamic-x86_64.dll`、`KERNEL32.dll`、`msvcrt.dll`，三个 `__asan_*` 符号解析进导入表。
- 运行（MSVC asan DLL 目录前置 PATH）：**启动即崩溃**，退出码 `0xC0000005`（-1073741819，访问违规），未打印任何 ASan 报告。
- 原因：该运行时面向 MSVC UCRT / VC 运行时的初始化与拦截模型；MinGW 进程走 `msvcrt.dll` + MinGW CRT，启动时序、分配器（malloc/free）拦截均不兼容。**结论：跨运行时借 DLL/导入库不可行，链接表能对上不代表运行时可用。**

### C. 自建 libsanitizer 的可行性判断

- **上游口径**：GCC 邮件列表 2026-03 RFC《Improving gcc on Windows targets》原文：*"Sanitizers are currently not supported on Windows. The plan is to implement support for at least the Undefined Behaviour and Address Sanitizer in the gcc source tree..."*。即截至 2026-03，Windows 目标的 ASan/UBSan 仍停留在提案阶段（计划 2026-06~07 提交补丁），未进入 GCC 16.2.0。来源：<https://gcc.gnu.org/pipermail/gcc/2026-March/247840.html>
- GCC 内置 libsanitizer 是 compiler-rt 的旧分叉，其 Windows 运行时围绕 MSVC 运行时 thunk 模型；MinGW 目标需要另做 SEH 异常拦截、CRT 分配器拦截、影子内存初始化与启动时序适配，属移植级工作，不是补一个 `.a` 文件。
- **耗时估算**：上游把这类工作定位为 350 小时量级的 GSoC 项目（含 LTO 等其他 Windows 修复）；单补 ASan 运行时接入也需先有 MinGW 目标可用的 runtime 源码、GCC bootstrap 环境与多轮回归。本机无 GCC 源码树、无 bootstrap 环境。
- **为什么 4 小时窗口内不做、为什么不装进发布前缀**：工作量以周/月计，窗口内不可能完成；发布前缀 `tools/msys64` 是 Release 回归共用工具链，塞入未评审的自建运行时或替换 GCC，会污染 Qt6 与全部第三方库的 ABI / 运行时行为，动摇回归基线。这属于发布工具链变更，须宝宝批准后另立项目，本单不动。

## 五、已放弃方向与理由

1. **补包 / 升级 gcc**：仓库索引 0 个 asan 包；-7 同配方不带运行时；升级属换版本，未获批准不动。
2. **借 MSVC ASan 运行时**：实验 B 证明链接表可对上但运行即崩，CRT / 初始化模型不兼容。
3. **Clang / MinGW（compiler-rt 运行时）**：MSYS2 clang64 仓库确有 `mingw-w64-clang-x86_64-compiler-rt-23.1.6-1`（clang 系 ASan 运行时），但本机未装 clang；clang64 工具链用 libc++，与本仓 GCC/MinGW + libstdc++ 构建的 Qt6 库 ABI 不兼容。按「不换发布工具链」原则放弃。

## 六、若要跑通 MinGW ASan，需要的前置条件（供决策）

1. **工具链层**：上游 GCC libsanitizer 落地 `x86_64-w64-mingw32` 目标支持；或整体改用带 compiler-rt ASan 运行时的 Clang/MinGW 工具链，并把 Qt6 及全部依赖在新工具链下重建（重大工具链决策）。
2. **运行时层**：获得与 MinGW CRT 配套的 ASan 运行时（初始化、malloc 拦截、SEH 拦截、符号 ABI），运行时 DLL 随 exe 同目录或在 PATH 上可用。
3. **验证层**：运行时就绪后再落独立 `asan-debug` 预设（`binaryDir=build/asan`，Debug + `-fsanitize=address -fno-omit-frame-pointer -g -O1`）；默认 Release 配置与现有命令行构建保持原样，ASan 不设为默认构建类型。

## 七、本轮改动面自检

- 未新建 `CMakePresets.json`；未改 `src/`、`tests/`、根 `CMakeLists.txt`；未在任何既有 target 上无条件加 sanitizer 标志。
- 既有 `build/` Release 回归缓存未触碰；探测编译 / 链接均在本 Agent 临时目录完成。
- 原始命令与输出归档：`E:\Agent\ByteDance\Doubao\Logs\asan-probe-20261129\`（`probe-1-compile.log`、`probe-2-configure.log`、`probe-3-msvc.log`、`probe-4-step1-compile.log`、`probe-5-step2-link.log`、`probe-6-static-libasan.log`、`probe-7-link-direct.log`、`probe-4-libinventory.log`、`probe-8-msvc-cross-link.log`）。
