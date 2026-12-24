# 4G 蜂窝链路纯逻辑 host 测试工程（ADR-0021，N1 交付）：AT 引擎分帧/超时 + 链路 FSM 全路径。
cmake_minimum_required(VERSION 3.22)
project(cellular_tests C CXX)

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

set(PROJ_CXX_STRICT
    -fno-exceptions -fno-rtti
    -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
    -Wnon-virtual-dtor -Woverloaded-virtual -Wcast-align -Wdouble-promotion -Wnull-dereference
    -Wimplicit-fallthrough -Wundef -Wswitch-default)

add_library(unity STATIC ${UNITY_DIR}/unity.c)
target_include_directories(unity SYSTEM PUBLIC ${UNITY_DIR})

add_subdirectory(${PROJ_ROOT}/components/cellular cellular_build)
target_compile_options(cellular PRIVATE -fno-exceptions -fno-rtti)

enable_testing()

include(${PROJ_ROOT}/cmake/pascal_case.cmake)
foreach(name test_at_engine test_link_fsm test_ntrip_client test_ntrip_types test_rtcm_arbiter test_ssl_context_config)
    rtk_pascal_case(_f "${name}")
    add_executable(${name} ${_f}.cpp)
    target_link_libraries(${name} cellular unity)
    target_compile_options(${name} PRIVATE ${PROJ_CXX_STRICT})
    add_test(NAME ${name} COMMAND ${name})
endforeach()

add_executable(test_cell_time TestCellTime.cpp
    ${PROJ_ROOT}/main/modules/net/CellTime.cpp
    ${PROJ_ROOT}/main/support/UtcTime.cpp)
target_include_directories(test_cell_time PRIVATE ${PROJ_ROOT}/main)
target_compile_options(test_cell_time PRIVATE ${PROJ_CXX_STRICT})
target_link_libraries(test_cell_time PRIVATE cellular unity)
add_test(NAME test_cell_time COMMAND test_cell_time)

add_subdirectory(${PROJ_ROOT}/components/app_fw app_fw_build)
add_subdirectory(${PROJ_ROOT}/components/web_proto web_proto_build)
add_subdirectory(${PROJ_ROOT}/components/settings settings_build)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(MQTT_VECTORS ${PROJ_ROOT}/docs/protocol/mqtt/vectors)
set(MQTT_FIXTURE ${CMAKE_CURRENT_BINARY_DIR}/MqttVectors.hpp)
add_custom_command(OUTPUT ${MQTT_FIXTURE}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/GenerateMqttVectors.py
            ${MQTT_VECTORS} ${MQTT_FIXTURE}
    DEPENDS GenerateMqttVectors.py ${MQTT_VECTORS}/operations.json
            ${MQTT_VECTORS}/messages.json ${MQTT_VECTORS}/records.json
    VERBATIM)
add_executable(test_mqtt TestMqtt.cpp ${MQTT_FIXTURE}
    ${PROJ_ROOT}/main/modules/net/MqttClient.cpp
    ${PROJ_ROOT}/main/modules/net/MqttProto.cpp
    ${PROJ_ROOT}/main/modules/net/StagedApply.cpp
    ${PROJ_ROOT}/main/modules/net/MqttFence.cpp
    ${PROJ_ROOT}/main/modules/ca/CaMetadata.cpp
    ${PROJ_ROOT}/main/modules/fence/FenceStore.cpp
    ${PROJ_ROOT}/main/modules/fence/FenceGeo.cpp
    ${PROJ_ROOT}/components/device_proto/Bytes.cpp
    ${PROJ_ROOT}/components/device_proto/Frame.cpp
    ${PROJ_ROOT}/components/device_proto/DevProtoFrame.c)
target_include_directories(test_mqtt PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/device_proto/include ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(test_mqtt PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:${PROJ_CXX_STRICT}>")
target_link_libraries(test_mqtt PRIVATE cellular unity web_proto settings)
add_test(NAME test_mqtt COMMAND test_mqtt)

add_executable(test_mqtt_fence_off TestMqttFenceOff.cpp
    ${PROJ_ROOT}/main/modules/net/MqttProto.cpp
    ${PROJ_ROOT}/main/modules/net/StagedApply.cpp
    ${PROJ_ROOT}/main/modules/ca/CaMetadata.cpp)
target_include_directories(test_mqtt_fence_off PRIVATE ${PROJ_ROOT}/main)
target_compile_definitions(test_mqtt_fence_off PRIVATE RTK_FENCE_ENABLED=0)
target_compile_options(test_mqtt_fence_off PRIVATE ${PROJ_CXX_STRICT})
target_link_libraries(test_mqtt_fence_off PRIVATE cellular unity web_proto settings)
add_test(NAME test_mqtt_fence_off COMMAND test_mqtt_fence_off)

add_executable(test_http_probe TestHttpProbe.cpp
    ${PROJ_ROOT}/main/modules/net/HttpProbe.cpp
    ${PROJ_ROOT}/main/modules/ca/CaMetadata.cpp)
target_include_directories(test_http_probe PRIVATE ${PROJ_ROOT}/main)
target_compile_options(test_http_probe PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:${PROJ_CXX_STRICT}>")
target_link_libraries(test_http_probe PRIVATE cellular unity)
add_test(NAME test_http_probe COMMAND test_http_probe)
