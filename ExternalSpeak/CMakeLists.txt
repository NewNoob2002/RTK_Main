cmake_minimum_required(VERSION 3.22)
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../RTK_main/components/stream_demux"
    "${CMAKE_CURRENT_LIST_DIR}/../RTK_main/components/app_fw"
    "${CMAKE_CURRENT_LIST_DIR}/../RTK_main/components/device_proto"
    "${CMAKE_CURRENT_LIST_DIR}/../RTK_main/components/bt_reconnect")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(external_speak)
