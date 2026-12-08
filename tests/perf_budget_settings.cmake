# #96：设置页「性能预算」四档 + 缓存大小联动的自动化行为回归（离屏、不注入鼠标）。
#
# 覆盖三条验收条款：
#   1) 四档切换同步联动「缓存大小」默认值（低 192 / 中 512 / 高 1536 / 无限制 4096 MB）；
#   2) 用户手改「缓存大小」后，重启进程回读仍是手改值，不被档位建议值覆盖；
#   3) 配置持久化（ini / Config getter）与运行态（ImageCache 淘汰水位）、账本档位一致。
#
# 判定全部来自 --smoke perfbudget:<step>… 落盘的探针文件（SOLEVIEW_PROBE_OUT）；
# 样本图只用版本管理内的 docs/screenshots，不碰用户文件；配置走独立 ini。

cmake_minimum_required(VERSION 3.16)

foreach(_required SOLEVIEW_EXE SOLEVIEW_SOURCE_DIR SOLEVIEW_WORK_ROOT)
    if(NOT ${_required})
        message(FATAL_ERROR "缺少 -D${_required}=...")
    endif()
endforeach()

set(_case_dir "${SOLEVIEW_WORK_ROOT}/perfbudget-settings")
file(REMOVE_RECURSE "${_case_dir}")
file(MAKE_DIRECTORY "${_case_dir}/images" "${_case_dir}/Temp")

file(GLOB _fixture_images "${SOLEVIEW_SOURCE_DIR}/docs/screenshots/*.png")
list(LENGTH _fixture_images _fixture_count)
if(_fixture_count LESS 1)
    message(FATAL_ERROR "缺少样本图：${SOLEVIEW_SOURCE_DIR}/docs/screenshots/*.png")
endif()
list(GET _fixture_images 0 _first_image)
file(COPY "${_first_image}" DESTINATION "${_case_dir}/images")
get_filename_component(_image_name "${_first_image}" NAME)
set(_image "${_case_dir}/images/${_image_name}")
file(TO_NATIVE_PATH "${_image}" _image_native)
file(TO_NATIVE_PATH "${_case_dir}" _case_native)
file(TO_NATIVE_PATH "${_case_dir}/shot.png" _shot_native)

get_filename_component(_exe_dir "${SOLEVIEW_EXE}" DIRECTORY)
if(CMAKE_HOST_WIN32)
    set(_path_sep ";")
else()
    set(_path_sep ":")
endif()

set(_ini "${_case_dir}/soleview-test.ini")
file(TO_NATIVE_PATH "${_ini}" _ini_native)
set(_probe "${_case_dir}/probe.txt")
file(TO_NATIVE_PATH "${_probe}" _probe_native)

# 一次运行：spec 为 perfbudget 的 step 串；返回探针文件内容（每行一个 step）。
function(qv_run spec shot_delay)
    file(REMOVE "${_probe}")
    set(ENV{PATH} "${_exe_dir}${_path_sep}$ENV{PATH}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
                "QT_QPA_PLATFORM=offscreen"
                "SOLEVIEW_CONFIG_PATH=${_ini_native}"
                "SOLEVIEW_TILE_ROOT=${_case_native}/tiles"
                "SOLEVIEW_PROBE_OUT=${_probe_native}"
                "${SOLEVIEW_EXE}" "${_image_native}"
                --smoke "perfbudget:${spec}"
                --screenshot "${_shot_native}"
                --shot-delay ${shot_delay}
        WORKING_DIRECTORY "${_case_native}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
        TIMEOUT 90)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "程序退出码 ${_rc}\n${_out}\n${_err}")
    endif()
    if(NOT EXISTS "${_probe}")
        message(FATAL_ERROR "探针文件未生成：${_probe}\n${_out}\n${_err}")
    endif()
    file(READ "${_probe}" _content)
    set(QV_PROBE "${_content}" PARENT_SCOPE)
endfunction()

# 取某个 step 那一行里某字段的值；字段不存在直接判失败。
function(qv_field line field out_var)
    string(REGEX MATCH " ${field}=(\"[^\"]*\"|[^ \r\n]+)" _m "${line}")
    if(NOT _m)
        message(FATAL_ERROR "字段 ${field} 缺失：${line}")
    endif()
    string(REPLACE "\"" "" _v "${CMAKE_MATCH_1}")
    set(${out_var} "${_v}" PARENT_SCOPE)
endfunction()

# 按 step 名取整行。
function(qv_line content step out_var)
    string(REPLACE ";" "\\;" _c "${content}")
    string(FIND "${_c}" "step=${step} " _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "探针缺少 step=${step}：\n${_c}")
    endif()
    string(SUBSTRING "${_c}" ${_pos} -1 _rest)
    string(REGEX MATCH "^[^\r\n]*" _row "${_rest}")
    set(${out_var} "${_row}" PARENT_SCOPE)
endfunction()

# —— 第一轮：四档切换 + 手改 + 保存设置 ——
# 首条 smoke 命令在 1500ms 执行；探针内部再等 400+500ms 才落盘，留足余量。
# 必须以 save 收尾：进程退出时对话框走 reject，会按进入时的基线回滚（既有语义）。
qv_run("tier=0+tier=1+tier=2+tier=3+cache=777+save" 6000)
set(_p1 "${QV_PROBE}")

# 条款 1：四档联动的建议缓存上限。
qv_line("${_p1}" "tier=0" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "192")
    message(FATAL_ERROR "低档未联动 192 MB：${_row}")
endif()
qv_field("${_row}" "ini_cache" _v)
if(NOT _v STREQUAL "192")
    message(FATAL_ERROR "低档未写盘 192 MB：${_row}")
endif()

qv_line("${_p1}" "tier=1" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "512")
    message(FATAL_ERROR "中档未联动 512 MB：${_row}")
endif()

qv_line("${_p1}" "tier=2" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "1536")
    message(FATAL_ERROR "高档未联动 1536 MB：${_row}")
endif()

qv_line("${_p1}" "tier=3" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "4096")
    message(FATAL_ERROR "无限制档未联动 4096 MB：${_row}")
endif()
qv_field("${_row}" "ini_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "档位未持久化：${_row}")
endif()
qv_field("${_row}" "cfg_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "Config::perfBudgetTier 未读到 3：${_row}")
endif()

# 条款 3（第一轮）：运行态与配置同源。
qv_field("${_row}" "runtime_cache" _runtime)
qv_field("${_row}" "cfg_cache" _cfg)
if(NOT _runtime STREQUAL _cfg)
    message(FATAL_ERROR "运行态与 Config 不一致：${_row}")
endif()

# 条款 2（第一轮）：手改值写盘并生效。
qv_line("${_p1}" "cache=777" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "手改值未落到数值框：${_row}")
endif()
qv_field("${_row}" "ini_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "手改值未写盘：${_row}")
endif()
qv_field("${_row}" "runtime_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "手改值未下发运行态：${_row}")
endif()
qv_field("${_row}" "ini_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "手改缓存大小不应改动档位：${_row}")
endif()

# —— 第二轮：重启进程，只做 initial 取证 ——
# 手改值必须活过重启：回填期间切档信号被 m_loading 拦住，不得用建议值覆盖。
qv_run("dump" 5000)
set(_p2 "${QV_PROBE}")
qv_line("${_p2}" "initial" _row)
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "重启后手改值被覆盖：${_row}")
endif()
qv_field("${_row}" "ini_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "重启后 ini 手改值丢失：${_row}")
endif()
qv_field("${_row}" "cfg_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "重启后 Config 手改值丢失：${_row}")
endif()
qv_field("${_row}" "tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "重启后档位回填错误：${_row}")
endif()
qv_field("${_row}" "runtime_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "重启后运行态未按手改值生效：${_row}")
endif()

# 条款 3（账本档位）：本机自动选档必须落在三档之一，且与 PerfBudget 自动档同口径。
qv_field("${_row}" "ledger_main_mb" _main_mb)
if(NOT _main_mb STREQUAL "192" AND NOT _main_mb STREQUAL "512" AND NOT _main_mb STREQUAL "1536")
    message(FATAL_ERROR "账本主帧档位越界：${_row}")
endif()
qv_field("${_row}" "ledger_inflight_mb" _inflight_mb)
if(NOT _inflight_mb STREQUAL "192" AND NOT _inflight_mb STREQUAL "512" AND NOT _inflight_mb STREQUAL "1024")
    message(FATAL_ERROR "账本在飞档位越界：${_row}")
endif()

# —— 第三轮：切档后取消关闭，档位与缓存大小必须一起回滚 ——
# 基线是第二轮留下的 tier=3 / cache=777（每轮进程退出都按进入基线回滚，前面
# 只切不存的两轮等于没改）。这一轮先切到低档（联动 192）再手改 999，然后走
# 「取消」真实链路：两个值都必须回到 3 / 777，不能留「档位保留、缓存回滚」
# 或用建议值 192 覆盖手改基线的半状态。
qv_run("tier=0+cache=999+close" 6000)
set(_p3 "${QV_PROBE}")
qv_line("${_p3}" "after-close" _row)

qv_field("${_row}" "ini_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "取消后档位未回滚基线 3：${_row}")
endif()
qv_field("${_row}" "cfg_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "取消后 Config 档位未回滚基线 3：${_row}")
endif()
qv_field("${_row}" "tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "取消后档位下拉未回滚基线 3：${_row}")
endif()
qv_field("${_row}" "ini_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "取消后缓存大小未回滚基线 777：${_row}")
endif()
qv_field("${_row}" "cfg_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "取消后 Config 缓存大小未回滚基线 777：${_row}")
endif()
qv_field("${_row}" "cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "取消后缓存数值框被建议值覆盖：${_row}")
endif()
qv_field("${_row}" "runtime_cache" _v)
if(NOT _v STREQUAL "777")
    message(FATAL_ERROR "取消后运行态缓存未回滚 777：${_row}")
endif()
qv_field("${_row}" "runtime_tier" _v)
if(NOT _v STREQUAL "3")
    message(FATAL_ERROR "取消后运行态档位未回滚 3：${_row}")
endif()

message(STATUS "perf-budget-settings: PASS")
