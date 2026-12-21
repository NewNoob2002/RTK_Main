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
               "${PROTO}/DevProtoAlarm.c" "${PROTO}/DevProtoAlarmV2.c" "${PROTO}/DevProtoFrame.c")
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

add_executable(dbg1_proto_test Dbg1ProtoTest.c "${SPEAKER}/Dbg1Proto.c" "${SPEAKER}/Ident.c")
target_include_directories(dbg1_proto_test PRIVATE "${SPEAKER}")
target_compile_options(dbg1_proto_test PRIVATE -Wall -Wextra -Wshadow -Wstrict-prototypes -UNDEBUG)
rtk_strict_warnings(dbg1_proto_test)
if(ENABLE_SANITIZERS)
    target_compile_options(dbg1_proto_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all
                           -fno-omit-frame-pointer)
    target_link_options(dbg1_proto_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME dbg1_proto COMMAND dbg1_proto_test)

add_executable(prompt_test PromptTest.c "${SPEAKER}/Prompt.c")
target_include_directories(prompt_test PRIVATE "${SPEAKER}" "${PROTO}/include")
target_compile_options(prompt_test PRIVATE -Wall -Wextra -Wshadow -Wstrict-prototypes -UNDEBUG)
target_link_libraries(prompt_test PRIVATE m)
rtk_strict_warnings(prompt_test)
if(ENABLE_SANITIZERS)
    target_compile_options(prompt_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all
                           -fno-omit-frame-pointer)
    target_link_options(prompt_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME prompt COMMAND prompt_test)

add_executable(ident_test IdentTest.c "${SPEAKER}/Ident.c"
               "${PROTO}/DevProtoAlarm.c" "${PROTO}/DevProtoAlarmV2.c" "${PROTO}/DevProtoFrame.c")
target_include_directories(ident_test PRIVATE "${SPEAKER}" "${PROTO}/include")
target_compile_options(ident_test PRIVATE -Wall -Wextra -Wshadow -Wstrict-prototypes -UNDEBUG)
rtk_strict_warnings(ident_test)
if(ENABLE_SANITIZERS)
    target_compile_options(ident_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all
                           -fno-omit-frame-pointer)
    target_link_options(ident_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME ident COMMAND ident_test)
