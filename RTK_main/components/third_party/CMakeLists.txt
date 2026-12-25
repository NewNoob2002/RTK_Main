# 第三方开源库汇总组件（ADR-0020 / ADR-0032）：
# - WouoUI-PageVersion（MPL-2.0）：仅编译 OLED 所需的图形与字体子集。
# - ttlappalainen/NMEA2000 4.25.1（MIT）：仅编译核心收发、地址声明、产品信息、心跳与组功能子集。
set(_nmea2000_srcs
    "nmea2000/NMEA2000.cpp"
    "nmea2000/N2kMsg.cpp"
    "nmea2000/N2kMessages.cpp"
    "nmea2000/N2kGroupFunction.cpp"
    "nmea2000/N2kGroupFunctionDefaultHandlers.cpp"
    "nmea2000/N2kStream.cpp"
    "nmea2000/N2kTimer.cpp"
)

if(ESP_PLATFORM)
    set(_tp_srcs "")
    set(_tp_incs "")
    if(NOT DEFINED CONFIG_RTK_OLED_ENABLE OR CONFIG_RTK_OLED_ENABLE)
        list(APPEND _tp_srcs "wououi/WouoUI_graph.c" "wououi/WouoUI_font.c")
        list(APPEND _tp_incs "wououi")
    endif()
    if(CONFIG_RTK_N2K_ENABLE)
        list(APPEND _tp_srcs ${_nmea2000_srcs})
        list(APPEND _tp_incs "nmea2000")
    endif()
    idf_component_register(
        SRCS ${_tp_srcs}
        INCLUDE_DIRS ${_tp_incs}
        REQUIRES esp_timer
    )
    # 第三方上游代码保留原样以遵守最小改动原则，仅抑制无关告警以维持 0-warning 构建。
    if(_tp_srcs)
        target_compile_options(${COMPONENT_LIB} PRIVATE
            -Wno-char-subscripts
            -Wno-implicit-fallthrough
            -Wno-unused-parameter
            -Wno-sign-compare
            -Wno-shadow
            -Wno-deprecated-declarations
            -Wno-missing-field-initializers
            -Wno-type-limits
            -Wno-stringop-truncation
        )
    endif()
else()
    if(NOT TARGET third_party_wououi)
        add_library(third_party_wououi STATIC
            "${CMAKE_CURRENT_LIST_DIR}/wououi/WouoUI_graph.c"
            "${CMAKE_CURRENT_LIST_DIR}/wououi/WouoUI_font.c"
        )
        target_include_directories(third_party_wououi PUBLIC "${CMAKE_CURRENT_LIST_DIR}/wououi")
        target_compile_options(third_party_wououi PRIVATE -Wno-char-subscripts -Wno-implicit-fallthrough)
    endif()
    if(NOT TARGET third_party_nmea2000)
        set(_host_nmea2000_srcs "")
        foreach(_f IN LISTS _nmea2000_srcs)
            list(APPEND _host_nmea2000_srcs "${CMAKE_CURRENT_LIST_DIR}/${_f}")
        endforeach()
        add_library(third_party_nmea2000 STATIC ${_host_nmea2000_srcs})
        target_include_directories(third_party_nmea2000 SYSTEM PUBLIC "${CMAKE_CURRENT_LIST_DIR}/nmea2000")
        target_compile_options(third_party_nmea2000 PRIVATE
            -fno-exceptions -fno-rtti
            -Wno-implicit-fallthrough
            -Wno-unused-parameter
            -Wno-sign-compare
            -Wno-shadow
            -Wno-deprecated-declarations
            -Wno-missing-field-initializers
            -Wno-type-limits
        )
    endif()
endif()
