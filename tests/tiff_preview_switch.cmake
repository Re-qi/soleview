# 瓦片早帧 100% / 切图 / 失败 状态回归（离屏、不注入鼠标、只写测试工作目录）
#
# 目标（复审 HOLD 补充）：
#  - 瓦片预览期间按 100%（actual）不触发 req-full/整图解码；
#  - 切到另一张图后，不保留上一张瓦片的 pending/100% 意图，也不被晚到装源覆盖；
#  - 失败图清掉预览/缩放待完成态。
#
# 注：真正的 setZoomMode(0) 无整图解码 + 装源后 100% + L0 瓦片断言在
# tests/tiff_preview_state.cmake；本用例专门覆盖切图/失败。

cmake_minimum_required(VERSION 3.16)

foreach(_required SOLEVIEW_EXE SOLEVIEW_SOURCE_DIR SOLEVIEW_WORK_ROOT SOLEVIEW_FIXTURE_TOOL)
    if(NOT ${_required})
        message(FATAL_ERROR "缺少 -D${_required}=...")
    endif()
endforeach()

set(_case_dir "${SOLEVIEW_WORK_ROOT}/tiff-preview-switch")
file(REMOVE_RECURSE "${_case_dir}")
file(MAKE_DIRECTORY "${_case_dir}/switch" "${_case_dir}/switch/Temp"
                    "${_case_dir}/fail" "${_case_dir}/fail/Temp")

set(_fixture "${_case_dir}/fixture.tif")
file(TO_NATIVE_PATH "${_fixture}" _fixture_native)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "QT_QPA_PLATFORM=offscreen"
            "${SOLEVIEW_FIXTURE_TOOL}" --make-preview-fixture "${_fixture_native}"
    RESULT_VARIABLE _fixture_result
    ERROR_VARIABLE _fixture_err
    TIMEOUT 120)
if(NOT _fixture_result EQUAL 0 OR NOT EXISTS "${_fixture}")
    message(FATAL_ERROR "夹具生成失败 rc=${_fixture_result}\n${_fixture_err}")
endif()

# 目录内排序：a-big.tif 在前，z-small.png 在后；next 必须切到小图。
file(COPY "${_fixture}" DESTINATION "${_case_dir}/switch")
file(RENAME "${_case_dir}/switch/fixture.tif" "${_case_dir}/switch/a-big.tif")
file(GLOB _small_candidates "${SOLEVIEW_SOURCE_DIR}/docs/screenshots/*.png")
list(LENGTH _small_candidates _small_count)
if(_small_count EQUAL 0)
    message(FATAL_ERROR "缺少 docs/screenshots/*.png，无法构造切图样本")
endif()
list(GET _small_candidates 0 _small_src)
file(COPY "${_small_src}" DESTINATION "${_case_dir}/switch")
get_filename_component(_small_name "${_small_src}" NAME)
file(RENAME "${_case_dir}/switch/${_small_name}" "${_case_dir}/switch/z-small.png")

# 失败样本：一个极小的坏 TIFF（不必复制/截断大文件，避免测试耗材）。
file(WRITE "${_case_dir}/fail/truncated.tif" "not-a-tiff")
file(TO_NATIVE_PATH "${_case_dir}" _case_native)

get_filename_component(_exe_dir "${SOLEVIEW_EXE}" DIRECTORY)
if(CMAKE_HOST_WIN32)
    set(_path_sep ";")
else()
    set(_path_sep ":")
endif()
set(ENV{PATH} "${_exe_dir}${_path_sep}$ENV{PATH}")

file(TO_NATIVE_PATH "${_case_dir}/switch" _switch_native)
file(TO_NATIVE_PATH "${_case_dir}/switch/a-big.tif" _big_native)
file(TO_NATIVE_PATH "${_case_dir}/switch/shot.png" _switch_shot)
file(TO_NATIVE_PATH "${_case_dir}/switch/perf.csv" _switch_perf)
file(TO_NATIVE_PATH "${_case_dir}/switch/Temp/preview-state.txt" _switch_state)
file(TO_NATIVE_PATH "${_case_dir}/fail/truncated.tif" _fail_native)
file(TO_NATIVE_PATH "${_case_dir}/fail/shot.png" _fail_shot)
file(TO_NATIVE_PATH "${_case_dir}/fail/Temp/preview-state.txt" _fail_state)

# 1.5 noop, 2.8 早帧, 4.1 actual=100%, 5.4 仍 hold, 6.7 next, 8.0 切图后，
# 9.3/10.6/11.9 noop（等旧建层 8s 结束），13.2 再核一次。
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=offscreen"
            "SOLEVIEW_CONFIG_PATH=${_switch_native}/soleview-test.ini"
            "SOLEVIEW_TILE_ROOT=${_switch_native}/tiles"
            "SOLEVIEW_TILE_TEST_HOLD_AFTER_PREVIEW_MS=8000"
            "SOLEVIEW_PERF_LOG=${_switch_perf}"
            "${SOLEVIEW_EXE}" "${_big_native}"
            --smoke "noop,previewstate,actual,previewstate,next,previewstate,noop,noop,noop,previewstate"
            --screenshot "${_switch_shot}" --shot-delay 17000
    WORKING_DIRECTORY "${_switch_native}"
    RESULT_VARIABLE _switch_result
    ERROR_VARIABLE _switch_err
    TIMEOUT 90)
if(NOT _switch_result EQUAL 0 OR NOT EXISTS "${_switch_state}")
    message(FATAL_ERROR "切图用例失败 rc=${_switch_result}\n${_switch_err}")
endif()

file(READ "${_switch_state}" _switch_text)
string(REPLACE "\r\n" "\n" _switch_text "${_switch_text}")
string(REPLACE "\n" ";" _switch_lines "${_switch_text}")
list(LENGTH _switch_lines _switch_count)
if(_switch_count LESS 4)
    message(FATAL_ERROR "切图状态行数不足（${_switch_count}）：\n${_switch_text}")
endif()
list(GET _switch_lines 2 _switch_after)
list(GET _switch_lines 3 _switch_late)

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

pv_check_line("${_switch_after}"
    "pending=0;previewOnly=0;tile=0;guarded=0;zoommode=0;zoom=1.000;file=z-small.png"
    "switch-after")
pv_check_line("${_switch_late}"
    "pending=0;previewOnly=0;tile=0;guarded=0;file=z-small.png"
    "switch-late")

# 旧大图序列（tile-preview 所在 seq）不得有 req-full/decode-start；小图的新 seq 允许
# 正常的整图解码。另断言旧序列的晚到结果没有把画面改回大图（上面的 file 已覆盖）。
file(STRINGS "${_switch_perf}" _switch_perf_lines)
set(_tile_seq "")
foreach(_pl IN LISTS _switch_perf_lines)
    if(_pl MATCHES "^([0-9]+),tile-preview,")
        set(_tile_seq "${CMAKE_MATCH_1}")
        break()
    endif()
endforeach()
if(_tile_seq STREQUAL "")
    message(FATAL_ERROR "没有找到 tile-preview 序列")
endif()
foreach(_pl IN LISTS _switch_perf_lines)
    if(_pl MATCHES "^${_tile_seq},(req-full|decode-start),")
        message(FATAL_ERROR "旧瓦片序列 ${_tile_seq} 出现整图补全：${_pl}")
    endif()
endforeach()

# 失败样本：打不开的 TIFF 不得留下 pending/guard。
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=offscreen"
            "SOLEVIEW_CONFIG_PATH=${_case_native}/fail/soleview-test.ini"
            "SOLEVIEW_TILE_ROOT=${_case_native}/fail/tiles"
            "${SOLEVIEW_EXE}" "${_fail_native}"
            --smoke "noop,previewstate"
            --screenshot "${_fail_shot}" --shot-delay 5000
    WORKING_DIRECTORY "${_case_native}/fail"
    RESULT_VARIABLE _fail_result
    ERROR_VARIABLE _fail_err
    TIMEOUT 60)
if(NOT _fail_result EQUAL 0 OR NOT EXISTS "${_fail_state}")
    message(FATAL_ERROR "失败用例未落状态 rc=${_fail_result}\n${_fail_err}")
endif()
file(READ "${_fail_state}" _fail_text)
string(REPLACE "\r\n" "\n" _fail_text "${_fail_text}")
string(REPLACE "\n" ";" _fail_lines "${_fail_text}")
list(GET _fail_lines 0 _fail_line)
pv_check_line("${_fail_line}"
    "pending=0;previewOnly=0;tile=0;guarded=0"
    "fail-state")

message(STATUS "tiff-preview-switch PASS\n  switch: ${_switch_after}\n  late: ${_switch_late}\n  fail: ${_fail_line}")

# 全部断言 PASS 之后清本用例自己的临时目录（夹具 / 切图样本 / 两个子工作区
# / perf 全在里面）。任何 FAIL 都在上面 FATAL_ERROR 提前退出，不会走到这里，
# 失败现场保留。只删本用例的 _case_dir，不删公共工作根与兄弟用例目录。
file(REMOVE_RECURSE "${_case_dir}")
