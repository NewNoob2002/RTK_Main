# 组合根与组件注册（ADR-0002 §4）。C 驱动 + C++ 应用（ADR-0003）。
# esp_hw_support：esp_read_mac；esp_system：复位原因/堆/TWDT；console：UART0 REPL。
# esp_adc / esp_driver_gpio：板型识别与电源保持。esp_driver_uart：控制台与 GNSS。
# 模块源码按目录发现；IDF 的依赖扫描以脚本模式运行，不能使用 CONFIGURE_DEPENDS。
set(web_priv_requires esp_wifi esp_netif esp_event esp_http_server)
set(web_embed_files "")
set(web_ui_gz "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
set(web_login_gz "${CMAKE_CURRENT_BINARY_DIR}/login.html.gz")
set(web_config_enabled ON)
if(DEFINED CONFIG_RTK_WIFI_CONFIG_ENABLE AND NOT CONFIG_RTK_WIFI_CONFIG_ENABLE)
    set(web_config_enabled OFF)
    set(web_priv_requires "")
endif()
set(cellular_enabled ON)
if(DEFINED CONFIG_RTK_CELLULAR_ENABLE AND NOT CONFIG_RTK_CELLULAR_ENABLE)
    set(cellular_enabled OFF)
endif()
set(oled_enabled ON)
set(oled_priv_requires third_party)
set(oled_board_sources "board/Sh1106.cpp")
if(DEFINED CONFIG_RTK_OLED_ENABLE AND NOT CONFIG_RTK_OLED_ENABLE)
    set(oled_enabled OFF)
    set(oled_priv_requires "")
    set(oled_board_sources "")
endif()
set(fence_enabled ON)
if(DEFINED CONFIG_RTK_FENCE_ENABLE AND NOT CONFIG_RTK_FENCE_ENABLE)
    set(fence_enabled OFF)
endif()
set(n2k_enabled OFF)
set(n2k_priv_requires n2k esp_driver_twai)
set(n2k_board_sources "")
if(NOT CMAKE_SCRIPT_MODE_FILE)
    if(CONFIG_RTK_N2K_ENABLE)
        set(n2k_enabled ON)
        set(n2k_board_sources "board/TwaiBus.cpp")
    else()
        set(n2k_priv_requires "")
    endif()
endif()
set(tp_priv_requires third_party)
if(NOT CMAKE_SCRIPT_MODE_FILE AND NOT oled_enabled AND NOT n2k_enabled)
    set(tp_priv_requires "")
endif()

if(NOT CMAKE_SCRIPT_MODE_FILE)
    include(${CMAKE_CURRENT_LIST_DIR}/../cmake/product_family.cmake)
    rtk_verify_project_name()
    file(GLOB_RECURSE module_sources CONFIGURE_DEPENDS "modules/*.cpp")
    # 模板仅作新增模块参考并由主机测试持续编译，不编入固件。
    list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/_template/")
    if(NOT ((CONFIG_RTK_CONSOLE_PROFILE_DEV OR
             (CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION AND CONFIG_RTK_WS_CONSOLE)) AND
            CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH))
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/system/CoreDumpCmds\\.cpp$")
    endif()
    if(DEFINED CONFIG_RTK_MAINT_PUBKEY_HEX AND NOT "${CONFIG_RTK_MAINT_PUBKEY_HEX}" STREQUAL "")
        string(LENGTH "${CONFIG_RTK_MAINT_PUBKEY_HEX}" maint_pubkey_len)
        if(NOT maint_pubkey_len EQUAL 130)
            message(FATAL_ERROR "RTK_MAINT_PUBKEY_HEX must contain exactly 130 hex characters")
        endif()
        string(SUBSTRING "${CONFIG_RTK_MAINT_PUBKEY_HEX}" 0 2 maint_pubkey_prefix)
        if(NOT maint_pubkey_prefix STREQUAL "04")
            message(FATAL_ERROR "RTK_MAINT_PUBKEY_HEX must use the uncompressed 04 prefix")
        endif()
        string(REGEX MATCH "[^0-9A-Fa-f]" maint_pubkey_bad_char "${CONFIG_RTK_MAINT_PUBKEY_HEX}")
        if(NOT maint_pubkey_bad_char STREQUAL "")
            message(FATAL_ERROR "RTK_MAINT_PUBKEY_HEX must contain only hexadecimal characters")
        endif()
        set(maint_dev_pubkey
            "040328c9e54acb26b8358d05b809bd7798c63120e82a24cf3b57ccfbc739f51858d73a62dfd36424986c6c02858d5133efda133503441451803c77093e2ad91425")
        string(TOLOWER "${CONFIG_RTK_MAINT_PUBKEY_HEX}" maint_pubkey_lower)
        if(CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION AND
           "${maint_pubkey_lower}" STREQUAL "${maint_dev_pubkey}")
            message(FATAL_ERROR "PRODUCTION must not embed the repository development maintenance key")
        endif()
    endif()
    # ADR-0009 §2.6：追踪关闭时整个 debug 模块不编译（module_list.inc 与 app_main 同步按 FW_TRACE_ENABLED 排除）。
    if(DEFINED CONFIG_RTK_TRACE_ENABLE AND NOT CONFIG_RTK_TRACE_ENABLE)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/debug/")
    endif()
    # ADR-0010 §2.7：GNSS 关闭时整个 gnss 模块不编译。
    if(DEFINED CONFIG_RTK_GNSS_ENABLE AND NOT CONFIG_RTK_GNSS_ENABLE)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/gnss/")
    endif()
    # ADR-0032 §5：4G / OLED / 围栏编译开关，关闭后对应源码与胶水不参与编译链接。
    if(NOT cellular_enabled)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/net/")
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/ca/CaMqtt\\.cpp$")
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/storage/MqttSettings\\.cpp$")
    endif()
    if(NOT oled_enabled)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/oled/")
    endif()
    if(NOT fence_enabled)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/fence/")
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/web/WebFence\\.cpp$")
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/net/MqttFence\\.cpp$")
    endif()
    if(NOT n2k_enabled)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/n2k/")
    endif()
    # ADR-0017 §4：关闭 Wi-Fi 配置模式时不编译 web 模块、不嵌入页面、不链入 Wi-Fi（G3-idf-wifi-off）。
    if(NOT web_config_enabled)
        list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/web/")
    else()
        if(DEFINED CONFIG_RTK_OTA_ENABLE AND NOT CONFIG_RTK_OTA_ENABLE)
            list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/web/WebOta\\.cpp$")
        endif()
        if(NOT CONFIG_RTK_WS_CONSOLE)
            list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/web/WebConsole.*\\.cpp$")
        endif()
        # W7 F8：关闭强制门户时不编译 WebDns.cpp。
        if(DEFINED CONFIG_RTK_WIFI_CAPTIVE_PORTAL AND NOT CONFIG_RTK_WIFI_CAPTIVE_PORTAL)
            list(FILTER module_sources EXCLUDE REGEX "(^|/)modules/web/WebDns\\.cpp$")
        endif()
        if(NOT CMAKE_BUILD_EARLY_EXPANSION)
            set(web_ui_dir "${CMAKE_CURRENT_LIST_DIR}/web/ui")
            set(web_pack_script "${CMAKE_CURRENT_LIST_DIR}/../tools/web_mock/pack.py")
            add_custom_command(
                OUTPUT "${web_ui_gz}"
                COMMAND python3 "${web_pack_script}" --ui-dir "${web_ui_dir}" --out "${web_ui_gz}"
                DEPENDS "${web_pack_script}"
                        "${web_ui_dir}/index.html"
                        "${web_ui_dir}/app.css"
                        "${web_ui_dir}/app.js"
                        "${web_ui_dir}/index.html.gz"
                        "${web_ui_dir}/logo.png"
                COMMENT "Packing and gzipping web UI (<= 96 KiB)"
                VERBATIM)
            add_custom_command(
                OUTPUT "${web_login_gz}"
                COMMAND python3 "${web_pack_script}" --login --ui-dir "${web_ui_dir}" --out "${web_login_gz}"
                DEPENDS "${web_pack_script}" "${web_ui_dir}/login.html"
                COMMENT "Packing and gzipping Web login (<= 8 KiB)"
                VERBATIM)
            set(web_embed_files "${web_ui_gz}" "${web_login_gz}")
        endif()
    endif()
endif()
idf_component_register(
    SRCS "AppMain.cpp"
         "app/App.cpp"
         "app/BootBuffers.cpp"
         "app/BootConfig.cpp"
         "app/BootGuard.cpp"
         "app/BootFlow.cpp"
         "app/BootSteps.cpp"
         "app/ConsoleSetup.cpp"
         "app/ConsolePrivilege.cpp"
         "app/Executors.cpp"
         "app/SettingsBackend.cpp"
         "app/HardwareStatus.cpp"
         "app/RadioMode.cpp"
         "board/BoardCurrent.cpp"
         "board/BoardProfile.cpp"
         "board/PinOverride.cpp"
         "board/PinOverrideStore.cpp"
         "board/PartNumber.cpp"
         "board/HardwareReport.cpp"
         "board/BoardStartup.cpp"
         "board/I2cBus.cpp"
         "board/Charger.cpp"
         ${oled_board_sources}
         ${n2k_board_sources}
         "board/BatteryAdc.cpp"
         "board/PowerLogic.cpp"
         "data/AppData.cpp"
         "data/GnssOutput.cpp"
         "support/ConsoleSupport.cpp"
         "support/ResetReason.cpp"
         "support/UtcTime.cpp"
         ${module_sources}
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../components/link_core/private_include" "../components/gnss/private_include"
                      "../components/device_proto/private_include"
    PRIV_REQUIRES app_update esp_app_format bootloader_support espcoredump esp_timer esp_adc esp_driver_i2c esp_psram bt mbedtls ${tp_priv_requires} ${n2k_priv_requires} web_proto ${web_priv_requires}
    REQUIRES app_fw settings device_proto link_core rtos spp_server nvs_store cli stream_demux gnss cellular console esp_system esp_hw_support esp_driver_gpio esp_driver_uart freertos log
    EMBED_FILES ${web_embed_files})

set(rtk_cellular_def 0)
if(cellular_enabled)
    set(rtk_cellular_def 1)
endif()
set(rtk_oled_def 0)
if(oled_enabled)
    set(rtk_oled_def 1)
endif()
set(rtk_fence_def 0)
if(fence_enabled)
    set(rtk_fence_def 1)
endif()
set(rtk_n2k_def 0)
if(n2k_enabled)
    set(rtk_n2k_def 1)
endif()
# ADR-0032 §5：以编译定义提供组件开关宏，避免在 AppConfig.hpp 新增 #define 并触发 clang-tidy 宏白名单扩充。
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    RTK_CELLULAR_ENABLED=${rtk_cellular_def}
    RTK_OLED_ENABLED=${rtk_oled_def}
    RTK_FENCE_ENABLED=${rtk_fence_def}
    RTK_N2K_ENABLED=${rtk_n2k_def})

if(NOT CMAKE_SCRIPT_MODE_FILE AND NOT CMAKE_BUILD_EARLY_EXPANSION)
  if(cellular_enabled AND NOT "${CONFIG_RTK_MQTT_CA_PEM}" STREQUAL "")
    get_filename_component(mqtt_ca "${CONFIG_RTK_MQTT_CA_PEM}" REALPATH BASE_DIR "${PROJECT_DIR}")
    set(mqtt_test_ca "${CMAKE_CURRENT_LIST_DIR}/modules/net/certs/test-ca.pem")
    if(NOT EXISTS "${mqtt_ca}" OR IS_DIRECTORY "${mqtt_ca}")
        message(FATAL_ERROR "RTK_MQTT_CA_PEM must point to a readable PEM file")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mqtt_ca}" "${mqtt_test_ca}")
    file(SIZE "${mqtt_ca}" mqtt_ca_size)
    if(mqtt_ca_size LESS 1 OR mqtt_ca_size GREATER 4096)
        message(FATAL_ERROR "RTK_MQTT_CA_PEM must contain 1–4096 bytes")
    endif()
    file(SHA256 "${mqtt_ca}" mqtt_ca_hash)
    file(SHA256 "${mqtt_test_ca}" mqtt_test_hash)
    if(CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION AND mqtt_ca_hash STREQUAL mqtt_test_hash)
        message(WARNING "MQTT production build uses the development-only test CA")
    endif()
    string(SUBSTRING "${mqtt_ca_hash}" 0 16 mqtt_ca_id)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        RTK_MQTT_CA_EMBEDDED=1 RTK_MQTT_CA_ID="${mqtt_ca_id}" RTK_MQTT_CA_SIZE=${mqtt_ca_size})
    target_add_binary_data(${COMPONENT_LIB} "${mqtt_ca}" BINARY RENAME_TO rtk_mqtt_ca)
  else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RTK_MQTT_CA_EMBEDDED=0)
  endif()

  # ADR-0019 §2.6 构建标识：每次构建刷新 git 短哈希头文件，内容不变时不触发重编。
  # 不放进全局宏，避免每次提交都全量重编。
  set(rtk_git_rev_dir "${CMAKE_CURRENT_BINARY_DIR}/git_rev")
  set(rtk_git_rev_hdr "${rtk_git_rev_dir}/RtkGitRev.h")
  add_custom_target(rtk_git_rev
      COMMAND "${CMAKE_COMMAND}" "-DSRC_DIR=${PROJECT_DIR}" "-DOUT=${rtk_git_rev_hdr}"
              -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/git_rev.cmake"
      BYPRODUCTS "${rtk_git_rev_hdr}"
      COMMENT "Refreshing firmware git revision"
      VERBATIM)
  add_dependencies(${COMPONENT_LIB} rtk_git_rev)
  target_include_directories(${COMPONENT_LIB} PRIVATE "${rtk_git_rev_dir}")
endif()

# 分区读取和编码依赖已由 espcoredump 引入，仅 DEV 命令直接使用。
if(CONFIG_RTK_CONSOLE_PROFILE_DEV AND CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_partition idf::mbedtls)
endif()

# IDF 宏会触发 -Wold-style-cast/-Wconversion/-Wundef，本项目对其他依赖 IDF 的组件
# 同样不开启这三项；其余告警按 AGENTS.md 全开。
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough)

# 调试阶段告警即错误（cmake/strict_warnings.cmake，开关 CONFIG_RTK_STRICT_WARNINGS）
# 安全关断切入普通/OTA 重启及 ESP32 已恢复 cache 的 panic 路径。
target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=esp_restart,--wrap=esp_panic_handler")

# 全局 -Os（sdkconfig.defaults FLASH1）；实时数据路径恢复 -O2：GNSS 帧收发、RTCM 转发、
# 蓝牙 SPP 数据转发、Web 推送/发送；OLED 渲染链在 -Os 下内联减少、调用栈加深约 200 B
# （task.oled 3072 B 栈 HWM 480→272 B，2026-12-02 实测），一并保持 -O2。其余单元按体积优化。
set_source_files_properties(
    modules/gnss/GnssModule.cpp modules/gnss/GnssModuleFrames.cpp
    modules/rtcm/RtcmForwarder.cpp modules/rtcm/RtcmModule.cpp
    modules/bt_link/BtLinkGnss.cpp modules/bt_link/BtLinkSessions.cpp modules/bt_link/BtLinkModule.cpp
    modules/web/WebModule.cpp modules/web/WebServer.cpp
    PROPERTIES COMPILE_OPTIONS "-O2")
if(oled_enabled)
    set_source_files_properties(
        modules/oled/OledModule.cpp modules/oled/OledRenderCommon.cpp
        modules/oled/OledRenderDial.cpp
        modules/oled/OledRenderSub.cpp
        modules/oled/OledRenderPower.cpp
        modules/oled/OledRenderModal.cpp
        modules/oled/OledRenderNet.cpp
        modules/oled/OledRender.cpp
        PROPERTIES COMPILE_OPTIONS "-O2")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/strict_warnings.cmake)
rtk_strict_warnings(${COMPONENT_LIB})
