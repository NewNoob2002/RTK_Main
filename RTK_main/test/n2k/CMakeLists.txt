# NMEA 2000 纯组件主机单元测试工程（ADR-0032）。
cmake_minimum_required(VERSION 3.22)
project(n2k_tests C CXX)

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

add_library(unity STATIC ${UNITY_DIR}/unity.c)
target_include_directories(unity SYSTEM PUBLIC ${UNITY_DIR})
target_compile_definitions(unity PUBLIC UNITY_INCLUDE_DOUBLE)

add_subdirectory(${PROJ_ROOT}/components/app_fw app_fw_build)
add_subdirectory(${PROJ_ROOT}/components/stream_demux stream_demux_build)
add_subdirectory(${PROJ_ROOT}/components/gnss gnss_build)
add_subdirectory(${PROJ_ROOT}/components/third_party third_party_build)
add_subdirectory(${PROJ_ROOT}/components/n2k n2k_build)

target_compile_options(n2k PRIVATE -fno-exceptions -fno-rtti)

enable_testing()
add_executable(test_n2k TestN2k.cpp)
target_link_libraries(test_n2k PRIVATE n2k third_party_nmea2000 unity)
target_include_directories(test_n2k PRIVATE ${PROJ_ROOT}/components/n2k/private_include)
target_compile_options(test_n2k PRIVATE
    -fno-exceptions -fno-rtti
    -Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
add_test(NAME test_n2k COMMAND test_n2k)
