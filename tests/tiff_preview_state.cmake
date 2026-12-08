# 条带 TIFF 冷开早帧状态回归（离屏、不注入鼠标、不碰真实素材）
#
# 步骤：
#   1) 用同仓测试工具生成 9000×8000 LZW 条带 TIFF（wantsOverview=true，走瓦片冷 miss）；
#   2) 启动正式 exe（QT_QPA_PLATFORM=offscreen，独立 config/tile root），
#      在 TileBuilder 早帧后按住全量遍 8s，让两条 previewstate 分别落在
#      「早帧已显示、瓦片源未装」和「瓦片源已装」两个确定窗口；
#   3) 断言早帧窗口 pending/previewOnly/guarded=1 且 m_sourceImage/m_currentImage
#      不是预览像素；高清后 pending/previewOnly/guarded=0、tile=1。
#
# 本用例不移动真实鼠标，也不对真实源图做写操作。

cmake_minimum_required(VERSION 3.16)

foreach(_required SOLEVIEW_EXE SOLEVIEW_SOURCE_DIR SOLEVIEW_WORK_ROOT SOLEVIEW_FIXTURE_TOOL)
    if(NOT ${_required})
        message(FATAL_ERROR "缺少 -D${_required}=...")
    endif()
endforeach()

set(_case_dir "${SOLEVIEW_WORK_ROOT}/tiff-preview-state")
file(REMOVE_RECURSE "${_case_dir}")
file(MAKE_DIRECTORY "${_case_dir}/images" "${_case_dir}/Temp")

set(_fixture "${_case_dir}/images/preview-fixture.tif")
file(TO_NATIVE_PATH "${_fixture}" _fixture_native)
file(TO_NATIVE_PATH "${_case_dir}" _case_native)
file(TO_NATIVE_PATH "${_case_dir}/shot.png" _shot_native)

# 生成夹具（测试工具同仓、libtiff 写出；只写本用例目录）。
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "QT_QPA_PLATFORM=offscreen"
            "${SOLEVIEW_FIXTURE_TOOL}" --make-preview-fixture "${_fixture_native}"
    RESULT_VARIABLE _fixture_result
    OUTPUT_VARIABLE _fixture_out
    ERROR_VARIABLE _fixture_err
    TIMEOUT 120)
if(NOT _fixture_result EQUAL 0 OR NOT EXISTS "${_fixture}")
    message(FATAL_ERROR "夹具生成失败 rc=${_fixture_result}\n${_fixture_out}\n${_fixture_err}")
endif()

get_filename_component(_exe_dir "${SOLEVIEW_EXE}" DIRECTORY)
if(CMAKE_HOST_WIN32)
    set(_path_sep ";")
else()
    set(_path_sep ":")
endif()

# 第一条在 2.8s（早帧后、hold 内），第二条在 5.4s（actual=100% 后、仍 hold 内），
# 第三条在 18.4s（hold + 全量建层/装源之后），第四条在 19.7s（#92 之后再多给异步读盘一轮）。
set(_smoke "noop,previewstate,actual,previewstate")
foreach(_i RANGE 1 9)
    string(APPEND _smoke ",noop")
endforeach()
string(APPEND _smoke ",previewstate")
string(APPEND _smoke ",noop,previewstate")   # #92：探针只入队，下一轮才命中 LRU

set(_state "${_case_dir}/Temp/preview-state.txt")
set(_perf "${_case_dir}/perf.csv")
file(REMOVE "${_state}" "${_perf}" "${_case_dir}/memory.csv")
set(ENV{PATH} "${_exe_dir}${_path_sep}$ENV{PATH}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=offscreen"
            "SOLEVIEW_CONFIG_PATH=${_case_native}/soleview-test.ini"
            "SOLEVIEW_TILE_ROOT=${_case_native}/tiles"
            "SOLEVIEW_TILE_TEST_HOLD_AFTER_PREVIEW_MS=8000"
            "SOLEVIEW_PERF_LOG=${_perf}"
            "SOLEVIEW_MEMORY_PROBE=${_case_native}/memory.csv"
            "${SOLEVIEW_EXE}" "${_fixture_native}"
            --smoke "${_smoke}"
            --screenshot "${_shot_native}"
            --shot-delay 24000
    WORKING_DIRECTORY "${_case_native}"
    RESULT_VARIABLE _app_result
    OUTPUT_VARIABLE _app_out
    ERROR_VARIABLE _app_err
    TIMEOUT 90)

if(NOT _app_result EQUAL 0)
    message(FATAL_ERROR "候选 exe 退出码 ${_app_result}\n${_app_out}\n${_app_err}")
endif()
if(NOT EXISTS "${_state}")
    message(FATAL_ERROR "preview-state 未生成\n${_app_out}\n${_app_err}")
endif()

file(READ "${_state}" _state_text)
string(REPLACE "\r\n" "\n" _state_text "${_state_text}")
string(REPLACE "\n" ";" _lines "${_state_text}")
list(LENGTH _lines _line_count)
if(_line_count LESS 4)
    message(FATAL_ERROR "preview-state 行数不足（${_line_count}）：\n${_state_text}")
endif()
list(GET _lines 0 _line1)
list(GET _lines 1 _line2)
list(GET _lines 2 _line3)
list(GET _lines 3 _line4)

function(pv_check_line line pairs tag)
    foreach(_pair IN LISTS pairs)
        string(REPLACE "=" ";" _kv "${_pair}")
        list(LENGTH _kv _kv_len)
        if(NOT _kv_len EQUAL 2)
            message(FATAL_ERROR "${tag}: 用例表格式错误 '${_pair}'")
        endif()
        list(GET _kv 0 _key)
        list(GET _kv 1 _want)
        set(_hay " ${line}")
        string(REGEX MATCH " ${_key}=([^ ]+)" _match "${_hay}")
        if(NOT _match)
            message(FATAL_ERROR "${tag}: 缺少字段 ${_key}；实际：${line}")
        endif()
        if(NOT "${CMAKE_MATCH_1}" STREQUAL "${_want}")
            message(FATAL_ERROR "${tag}: ${_key}=${CMAKE_MATCH_1}，期望 ${_want}；实际：${line}")
        endif()
    endforeach()
endfunction()

# 早帧窗口：显式预览态、瓦片源未装、动作被 guard；源尺寸/当前像素不得等于预览像素。
pv_check_line("${_line1}"
    "pending=1;previewOnly=1;tile=0;guarded=1;srcsize=9000x8000;srcw=0;curw=0"
    "early")
string(REGEX MATCH " lastw=([^ ]+)" _m "${_line1}")
set(_preview_w "${CMAKE_MATCH_1}")
if(_preview_w STREQUAL "" OR _preview_w STREQUAL "0")
    message(FATAL_ERROR "早帧窗口没有记录到预览像素尺寸：${_line1}")
endif()

# actual=100% 后、仍在 hold 内：只更新缩放意图，不得触发 req-full/整图解码。
pv_check_line("${_line2}"
    "pending=1;previewOnly=1;tile=0;guarded=1;zoommode=0;zoom=1.000;srcsize=9000x8000;srcw=0;curw=0;l0tile=0"
    "actual-hold")

# 高清装源后：预览态与 guard 自动解除，瓦片源已生效；100% 保持。
# #92：已落盘层的读盘改为后台异步并发队列，GUI 线程零同步读盘——本探针这一次
# 只把 L0(0,0) 入队并立即拿到空图（l0tile=0），命中要到回投落地之后。
pv_check_line("${_line3}"
    "pending=0;previewOnly=0;tile=1;guarded=0;zoommode=0;zoom=1.000;srcsize=0x0;l0tile=0"
    "hd")
string(REGEX MATCH " srcw=([^ ]+)" _m "${_line3}")
set(_hd_src_w "${CMAKE_MATCH_1}")
if(_hd_src_w STREQUAL "" OR _hd_src_w STREQUAL "0" OR _hd_src_w STREQUAL "${_preview_w}")
    message(FATAL_ERROR "高清后源像素仍像预览：preview_w=${_preview_w}, line=${_line3}")
endif()

# #92 异步回投落地：上一轮探针入队的 L0(0,0) 已写进内存 LRU，这一次直接命中。
# 这一条同时证明「零同步读盘 + 后台回投 + tileReady 后重绘」整条链路在真机上成立。
pv_check_line("${_line4}"
    "pending=0;previewOnly=0;tile=1;guarded=0;l0tile=256x256"
    "async-filled")

# 复审 HOLD 的硬证据：tile-preview 到装源期间不得出现 ImageCache 整图补全。
if(NOT EXISTS "${_perf}")
    message(FATAL_ERROR "perf.csv 未生成，无法证明没有 req-full/decode-start")
endif()
file(STRINGS "${_perf}" _perf_lines)
foreach(_pl IN LISTS _perf_lines)
    if("${_pl}" MATCHES "req-full|decode-start")
        message(FATAL_ERROR "瓦片预览期间出现整图补全：${_pl}")
    endif()
endforeach()

message(STATUS "tiff-preview-state PASS\n  early: ${_line1}\n  actual-hold: ${_line2}\n  hd: ${_line3}\n  async-filled: ${_line4}")

# 全部断言 PASS 之后才清本用例自己的临时目录（夹具 TIFF / 瓦片 / perf 全在里面，
# 留着会把 build/ctest-tiff-preview 越攒越大）。FAIL 分支在上面直接
# message(FATAL_ERROR)，不会执行到这里，现场完整保留。只删自己的子目录，
# 不碰同工作根下的兄弟用例（tiff-preview-switch）。
file(REMOVE_RECURSE "${_case_dir}")
