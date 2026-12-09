cmake_minimum_required(VERSION 3.22)
project(external_speak_host C)
enable_testing()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
option(ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)

set(SPEAKER "${CMAKE_CURRENT_LIST_DIR}/../../main")
set(RTK "${CMAKE_CURRENT_LIST_DIR}/../../../RTK_main")
set(PROTO "${RTK}/components/device_proto")
add_executable(alarm_logic_test AlarmLogicTest.c "${SPEAKER}/AlarmLogic.c"
               "${PROTO}/DevProtoAlarm.c" "${PROTO}/DevProtoFrame.c")
target_include_directories(alarm_logic_test PRIVATE "${SPEAKER}" "${PROTO}/include")
target_compile_options(alarm_logic_test PRIVATE -Wall -Wextra -Wshadow -Wstrict-prototypes -UNDEBUG)
include("${RTK}/cmake/strict_warnings.cmake")
rtk_strict_warnings(alarm_logic_test)
if(ENABLE_SANITIZERS)
    target_compile_options(alarm_logic_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all
                           -fno-omit-frame-pointer)
    target_link_options(alarm_logic_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME alarm_logic COMMAND alarm_logic_test)
