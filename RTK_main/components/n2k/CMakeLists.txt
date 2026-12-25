# NMEA 2000 纯逻辑组件（ADR-0032）：设备身份派生、8 类 GNSS PGN 编码与协议栈封装。
# C++20、无 IDF/FreeRTOS 头文件依赖，既作为 ESP-IDF 组件，也可在主机测试中 add_subdirectory()。
set(_n2k_srcs
    src/Identity.cpp
    src/Encode.cpp
    src/Stack.cpp
)

if(ESP_PLATFORM)
    set(_srcs "")
    if(CONFIG_RTK_N2K_ENABLE)
        set(_srcs ${_n2k_srcs})
    endif()
    idf_component_register(
        SRCS ${_srcs}
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "private_include"
        REQUIRES app_fw gnss
        PRIV_REQUIRES third_party
    )
    set(_n2k_target ${COMPONENT_LIB})
else()
    cmake_minimum_required(VERSION 3.16)
    add_library(n2k STATIC ${_n2k_srcs})
    target_include_directories(n2k PUBLIC include PRIVATE private_include)
    target_link_libraries(n2k PUBLIC app_fw gnss PRIVATE third_party_nmea2000)
    target_compile_features(n2k PUBLIC cxx_std_20)
    set(_n2k_target n2k)
endif()

if(NOT ESP_PLATFORM OR CONFIG_RTK_N2K_ENABLE)
    # 私有实现包含第三方 NMEA2000.h（内联函数含旧式强转与隐式转换，且基类 tNMEA2000 刻意采用公有非虚析构）。
    target_compile_options(${_n2k_target} PRIVATE
        -Wall -Wextra -Werror -Wshadow -Woverloaded-virtual -Wimplicit-fallthrough)
    include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/strict_warnings.cmake)
    rtk_strict_warnings(${_n2k_target})
endif()
