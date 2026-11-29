# ASan 构建状态记录（2026-11-29，分支 feat/tests-asan-20261129，基线 7ed4c1b）

## 结论

本机 MSYS2 MinGW-w64 + GCC 工具链下 **AddressSanitizer 不可用**：编译前端接受 `-fsanitize=address`，但链接期缺少 ASan 运行时（`-lasan` 解析失败），任何 MinGW 目标都无法构建出 ASan 可执行文件。本仓因此**未新增** `CMakePresets.json`；根 `CMakeLists.txt`、`src/`、`tests/` 与既有 Release 构建命令均未改动，ASan 也未被设为默认构建类型。

## 工具链

- `g++ --version` 原文：`g++.exe (Rev5, Built by MSYS2 project) 16.2.0`；包 `mingw-w64-x86_64-gcc 16.2.0-5`、`mingw-w64-x86_64-binutils 2.47-4`，前缀 `tools/msys64/mingw64`（路径约定见 AGENTS.md §二.2）。
- 工具链目录内未找到 `libasan.a` / `libasan.dll.a` / `libasan.dll`；`mingw-w64-x86_64-gcc-16.2.0-5` 包清单中无任何 asan / lsan / sanitizer 文件；`mingw64\bin` 下无 ASan 运行时 DLL。

## 最小样本探测（故意堆越界写 + 故意泄漏）

编译命令：

```
g++ -fsanitize=address -fno-omit-frame-pointer -g -O1 probe.cpp -o probe.exe
```

链接报错（原文）：

```
E:/Agent/.../x86_64-w64-mingw32/bin/ld.exe: cannot find -lasan: No such file or directory
collect2.exe: error: ld returned 1 exit status
```

退出码 1。失败环节为**链接期**；程序未进入运行期，无法触发任何 ASan 报告。

## 真实测试目标路径

取纯测试目标 `soleview-archivekinds-test`，在仓库外的独立缓存目录 configure（`CMAKE_BUILD_TYPE=Debug`，`CMAKE_CXX_FLAGS=-fsanitize=address -fno-omit-frame-pointer -g -O1`，链接 flag `-fsanitize=address`，`CMAKE_PREFIX_PATH` 指向同一 MinGW 前缀）。CMake 自带编译器试编译即在同一链接环节失败：

```
ld.exe: cannot find -lasan: No such file or directory
collect2.exe: error: ld returned 1 exit status
ninja: build stopped: subcommand failed.
```

configure 在 `CMakeLists.txt:2(project)` 处中止。与最小样本结论一致：失败发生在工具链层，与具体 target 无关。

## 替代工具链探测（本机实测）

- **clang / clang-cl**：MSYS2 前缀、PATH、`C:\Program Files\LLVM` 均未安装。
- **MSVC（Visual Studio 2022 Community，`cl` 19.44.35227 / MSVC 14.44.35207）**：最小样本 `cl /std:c++17 /EHsc /Zi /Od /utf-8 /fsanitize=address` 链接通过，运行后打印完整 ASan 报告：
  - `ERROR: AddressSanitizer: heap-buffer-overflow ... WRITE of size 1 ... probe-msvc.cpp:6`
  - `SUMMARY: AddressSanitizer: heap-buffer-overflow ... main`
  - `==ABORTING`，退出码 1。
  - 运行时依赖：`clang_rt.asan_dynamic-x86_64.dll`，随 MSVC 安装于 `VC\Tools\MSVC\<ver>\bin\Hostx64\x64\`；链接器按 `/InferAsanLibs` 自动接入。若分发 ASan 构建，该 DLL 需与 exe 同目录或在 PATH 上。
  - 注意：本仓 Qt6 与全部第三方库都在 MinGW 前缀下构建，切换 MSVC 工具链属于独立的大型决策；本单未落任何 MSVC 构建预设。

## 后续可选路线

1. **坚持 MinGW 路线**：先核实上游完整 `mingw-w64-x86_64-gcc` 是否提供 libasan 运行时（本机这份快照未随附），补齐运行时后再评估独立 `asan-debug` 预设（`binaryDir=build/asan`，Debug + `-fsanitize=address -fno-omit-frame-pointer -g -O1`），且不改动默认 Release 配置。
2. **接受换工具链**：基于已实测可用的 MSVC + `/fsanitize=address` 另立构建方案；需同步评估 Qt6 / MSVC 依赖补齐成本。
