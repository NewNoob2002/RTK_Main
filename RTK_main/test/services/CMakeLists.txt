# CommandRouter 与 4 个服务的 host 测试（ADR-0007 §8）。
# 独立 CMake 工程；Unity 取自 ESP-IDF 自带副本（与 test/host 相同的做法与告警组）。
# 普通构建与 ASan/UBSan 构建都要通过：
#   cmake -S test/services -B builds/services && cmake --build builds/services
#   ctest --test-dir builds/services --output-on-failure
# 与目标一致的语言运行时约束：-fno-exceptions -fno-rtti（CPP-001/002）。
cmake_minimum_required(VERSION 3.22)
project(services_tests C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(DEFINED ENV{IDF_PATH})
    set(IDF_DIR $ENV{IDF_PATH})
else()
    set(IDF_DIR $ENV{HOME}/esp/esp-idf)
endif()
set(UNITY_DIR ${IDF_DIR}/components/unity/unity/src)
if(NOT EXISTS ${UNITY_DIR}/unity.c)
    message(FATAL_ERROR "Unity not found at ${UNITY_DIR}")
endif()

set(PROJ_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(LINK_CORE_DIR ${PROJ_ROOT}/components/link_core)
set(DEV_PROTO_DIR ${PROJ_ROOT}/components/device_proto)
# 旧 CommandDispatcher 已退役；只在构建目录适配其命名空间/include，reference 原件不改。
include(${PROJ_ROOT}/cmake/pascal_case.cmake)
set(REF_SOURCE ${PROJ_ROOT}/reference/cpp-v3-dispatcher)
set(REF_GOLDEN ${CMAKE_CURRENT_BINARY_DIR}/golden)
set(REF_LEGACY_PREFIX "rtk")
foreach(relative command_dispatcher.cpp ${REF_LEGACY_PREFIX}/core/command_dispatcher.hpp)
    set(source ${REF_SOURCE}/${relative})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
    file(READ ${source} content)
    string(REPLACE "${REF_LEGACY_PREFIX}::" "" content "${content}")
    string(REPLACE "${REF_LEGACY_PREFIX}/" "" content "${content}")
    string(REPLACE "namespace proto = proto;\n" "" content "${content}")
    # 仅适配基础错误码；alarm::Status 仍为协议状态结构，golden 逻辑不变。
    string(REPLACE "const Status " "const fw::Status " content "${content}")
    # 工程头文件已改为 PascalCase；退役 dispatcher 自身保留原名，其余工程头 include 同步转换。
    string(REGEX MATCHALL "#include \"[a-z]+/[a-z0-9_]+\\.hpp\"" _incs "${content}")
    foreach(_inc IN LISTS _incs)
        string(REGEX REPLACE "#include \"([a-z]+)/([a-z0-9_]+)\\.hpp\"" "\\1;\\2" _parts "${_inc}")
        list(GET _parts 0 _dir)
        list(GET _parts 1 _stem)
        if(NOT _stem STREQUAL "command_dispatcher")
            rtk_pascal_case(_pascal "${_stem}")
            string(REPLACE "${_inc}" "#include \"${_dir}/${_pascal}.hpp\"" content "${content}")
        endif()
    endforeach()
    # ADR-0013 §2.1：工程 C++ 符号已改 lowerCamelCase，而退役参考实现的原件不改，
    # 故生成期按本次改名表做子串替换（string(REPLACE) 不分词边界）。长名在前，避免 handle_work_mode 里的 work_mode 先被替换；
    # 替换只改标识符，逻辑、字符串与字节布局保持参考实现原样。
    foreach(_rename IN ITEMS
            "handle_test_override=handleTestOverride"
            "handle_status_query=handleStatusQuery"
            "whitelist_changed=whitelistChanged"
            "build_status_push=buildStatusPush"
            "handle_heartbeat=handleHeartbeat"
            "handle_sat_track=handleSatTrack"
            "handle_dev_state=handleDevState"
            "decode_heartbeat=decodeHeartbeat"
            "handle_work_mode=handleWorkMode"
            "whitelist_clear=whitelistClear"
            "handle_dev_info=handleDevInfo"
            "handle_battery=handleBattery"
            "battery_temp_c=batteryTempC"
            "clear_override=clearOverride"
            "encode_status=encodeStatus"
            "response_type=responseType"
            "handle_radio=handleRadio"
            "alarm_source=alarmSource"
            "set_override=setOverride"
            "handle_fence=handleFence"
            "reply_result=replyResult"
            "build_frame=buildFrame"
            "handle_pair=handlePair"
            "fix_quality=fixQuality"
            "make_status=makeStatus"
            "battery_pct=batteryPct"
            "reply_build=replyBuild"
            "is_override=isOverride"
            "radio_type=radioType"
            "reply_fail=replyFail"
            "on_battery=onBattery"
            "handle_log=handleLog"
            "handle_com=handleCom"
            "fixed_str=fixedStr"
            "uptime_ms=uptimeMs"
            "pair_open=pairOpen"
            "work_mode=workMode"
            "has_role=hasRole"
            "board_fw=boardFw"
            "reply_ok=replyOk"
            "radio_fw=radioFw"
            "com_baud=comBaud"
            "board_sn=boardSn"
            "req_type=reqType"
            "fw_ver=fwVer"
            "now_ms=nowMs"
            "hw_ver=hwVer"
            "msg_id=msgId"
            "is_ok=fw::isOk")
        string(REPLACE "=" ";" _pair "${_rename}")
        list(GET _pair 0 _old)
        list(GET _pair 1 _new)
        string(REPLACE "${_old}" "${_new}" content "${content}")
    endforeach()
    string(REPLACE "${REF_LEGACY_PREFIX}/" "" output "${relative}")
    get_filename_component(output_dir ${REF_GOLDEN}/${output} DIRECTORY)
    file(MAKE_DIRECTORY ${output_dir})
    file(WRITE ${REF_GOLDEN}/${output} "${content}")
endforeach()

# 纯 C++ 组件的严格告警组（与 test/host/CMakeLists.txt 一致）。
set(PROJ_CXX_STRICT
    -fno-exceptions -fno-rtti
    -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
    -Wnon-virtual-dtor -Woverloaded-virtual -Wcast-align -Wdouble-promotion -Wnull-dereference
    -Wimplicit-fallthrough -Wundef -Wswitch-default)

# C 源文件严格告警（IDF 风格 + BARR-C 安全核心中可由编译器检查的部分）。
set(PROJ_C_STRICT
    -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wcast-align
    -Wimplicit-fallthrough -Wundef -Wswitch-default -Wvla -Wstrict-prototypes -Wmissing-prototypes
    -Wfloat-equal -Werror=implicit-function-declaration)

add_library(unity STATIC ${UNITY_DIR}/unity.c)
target_include_directories(unity SYSTEM PUBLIC ${UNITY_DIR})

add_library(dev_proto_c STATIC
    ${DEV_PROTO_DIR}/DevProtoFrame.c
    ${DEV_PROTO_DIR}/DevProtoAlarmV2.c
    ${DEV_PROTO_DIR}/DevProtoAlarm.c)
target_include_directories(dev_proto_c PUBLIC ${DEV_PROTO_DIR}/include)
target_compile_options(dev_proto_c PRIVATE ${PROJ_C_STRICT})

# 被测代码：device_proto 的 C++ 外观 + link_core（旧 dispatcher 保留作为 golden 基准）。
add_library(link_svc STATIC
    ${PROJ_ROOT}/components/app_fw/src/Status.cpp
    # link_core 的事件点经 fw::trace 上报（ADR-0009），测试要链上实现。
    ${PROJ_ROOT}/components/app_fw/src/Trace.cpp
    ${DEV_PROTO_DIR}/Bytes.cpp
    ${DEV_PROTO_DIR}/Frame.cpp
    ${DEV_PROTO_DIR}/AlarmCodec.cpp
    ${LINK_CORE_DIR}/AlarmSource.cpp
    ${LINK_CORE_DIR}/LinkManager.cpp
    ${LINK_CORE_DIR}/LinkService.cpp
    ${REF_GOLDEN}/command_dispatcher.cpp
    ${LINK_CORE_DIR}/CommandRouter.cpp
    ${LINK_CORE_DIR}/services/DeviceService.cpp
    ${LINK_CORE_DIR}/services/ConfigService.cpp
    ${LINK_CORE_DIR}/services/AlarmService.cpp
    ${LINK_CORE_DIR}/services/PairService.cpp
    ${LINK_CORE_DIR}/services/GnssService.cpp
    ${LINK_CORE_DIR}/services/PhoneCompatService.cpp)
target_include_directories(link_svc PUBLIC
    ${PROJ_ROOT}/components/app_fw/include
    ${DEV_PROTO_DIR}/include
    ${LINK_CORE_DIR}/include)
target_include_directories(link_svc PRIVATE
    ${LINK_CORE_DIR}/private_include ${DEV_PROTO_DIR}/private_include
    # 仅使用构建目录中适配后的 golden 头。
    ${REF_GOLDEN})
target_link_libraries(link_svc PUBLIC dev_proto_c)
target_compile_options(link_svc PRIVATE ${PROJ_CXX_STRICT})

enable_testing()
foreach(name test_command_router test_services_golden test_gnss_service test_link_trace test_alarm_fix_quality
             test_link_credit test_phone_compat)
    rtk_pascal_case(_f "${name}")
    add_executable(${name} ${_f}.cpp)
    target_link_libraries(${name} link_svc unity)
    target_compile_options(${name} PRIVATE ${PROJ_CXX_STRICT})
    add_test(NAME ${name} COMMAND ${name})
endforeach()

# golden 测试包含构建目录中的退役 dispatcher 头。
target_include_directories(test_services_golden PRIVATE ${REF_GOLDEN})

target_include_directories(test_phone_compat PRIVATE ${LINK_CORE_DIR}/private_include)

add_executable(test_alarm_v2 TestAlarmV2.c)
target_link_libraries(test_alarm_v2 PRIVATE dev_proto_c)
target_compile_options(test_alarm_v2 PRIVATE ${PROJ_C_STRICT} -UNDEBUG)
add_test(NAME test_alarm_v2 COMMAND test_alarm_v2)
