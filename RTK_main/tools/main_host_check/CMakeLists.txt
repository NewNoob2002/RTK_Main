# main_host_check 主机回归工程：用替身编译真实 main 模块与 link_core/rtos，不参与固件构建。
cmake_minimum_required(VERSION 3.22)
project(main_host_check C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# 组件编译开关由构建系统提供（ADR-0032 §5），与 main/CMakeLists.txt 保持一致。
add_compile_definitions(RTK_CELLULAR_ENABLED=1 RTK_OLED_ENABLED=1 RTK_FENCE_ENABLED=1 RTK_N2K_ENABLED=0)
get_filename_component(PROJ_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include_directories("${PROJ_ROOT}/components/link_core/private_include"
                    "${PROJ_ROOT}/components/spp_server/boot_include"
                    "${PROJ_ROOT}/components/device_proto/private_include"
                    "${PROJ_ROOT}/components/gnss/private_include")
find_package(Threads REQUIRED)
add_library(main_rtos STATIC ../t13_host_check/shim/FakeRtos.c)
# 通用键读写与身份持久化的主机替身。
# 单独成库：它是 C 代码，不能继承 C++ 专用告警（-fno-rtti/-Wnon-virtual-dtor）。
add_library(main_nvs_shim STATIC shim/NvsShim.c)
target_include_directories(main_nvs_shim PUBLIC shim PRIVATE ${PROJ_ROOT}/components/nvs_store/include)
target_include_directories(main_rtos PUBLIC ../t13_host_check/shim/inc)
target_link_libraries(main_rtos PUBLIC Threads::Threads)
add_subdirectory(${PROJ_ROOT}/components/stream_demux stream_demux_build)
add_subdirectory(${PROJ_ROOT}/components/app_fw app_fw_build)
add_subdirectory(${PROJ_ROOT}/components/settings settings_build)
include_directories(${PROJ_ROOT}/components/settings/include)
add_subdirectory(${PROJ_ROOT}/components/cellular cellular_build)
include_directories(${PROJ_ROOT}/components/cellular/include)
add_subdirectory(${PROJ_ROOT}/components/gnss gnss_build)
add_subdirectory(${PROJ_ROOT}/components/web_proto web_proto_build)
add_subdirectory(${PROJ_ROOT}/components/third_party third_party_build)
add_library(main_pure STATIC
    ${PROJ_ROOT}/components/device_proto/DevProtoFrame.c
    ${PROJ_ROOT}/components/device_proto/DevProtoAlarm.c
    ${PROJ_ROOT}/components/device_proto/DevProtoAlarmV2.c
    ${PROJ_ROOT}/components/device_proto/Frame.cpp
    ${PROJ_ROOT}/components/device_proto/DemuxFrame.cpp
    ${PROJ_ROOT}/components/device_proto/AlarmCodec.cpp
    ${PROJ_ROOT}/components/device_proto/Bytes.cpp
    ${PROJ_ROOT}/components/app_fw/src/Status.cpp
    ${PROJ_ROOT}/components/app_fw/src/Result.cpp
    ${PROJ_ROOT}/components/app_fw/src/FanoutRing.cpp
    ${PROJ_ROOT}/components/app_fw/src/FanoutRingRead.cpp
    ${PROJ_ROOT}/components/app_fw/src/Trace.cpp
    ${PROJ_ROOT}/components/app_fw/src/Tlog.cpp
    ${PROJ_ROOT}/components/app_fw/src/Log.cpp
    ${PROJ_ROOT}/components/cli/src/Out.cpp
    ${PROJ_ROOT}/components/link_core/AlarmSource.cpp
    ${PROJ_ROOT}/components/link_core/LinkManager.cpp
    ${PROJ_ROOT}/components/link_core/CommandRouter.cpp
    ${PROJ_ROOT}/components/link_core/services/DeviceService.cpp
    ${PROJ_ROOT}/components/link_core/services/ConfigService.cpp
    ${PROJ_ROOT}/components/link_core/services/AlarmService.cpp
    ${PROJ_ROOT}/components/link_core/services/PairService.cpp
    ${PROJ_ROOT}/components/link_core/services/GnssService.cpp
    ${PROJ_ROOT}/components/link_core/services/PhoneCompatService.cpp
    ${PROJ_ROOT}/components/link_core/LinkService.cpp)
target_include_directories(main_pure PUBLIC
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/device_proto/include ${PROJ_ROOT}/components/link_core/include)
target_include_directories(main_pure PRIVATE ${PROJ_ROOT}/components/link_core/private_include
    ${PROJ_ROOT}/components/cli/include)
target_link_libraries(main_pure PUBLIC stream_demux cellular web_proto)
target_compile_options(main_pure PRIVATE -Wall -Wextra -Werror -Wshadow)

add_library(main_pin_store STATIC ${PROJ_ROOT}/main/board/PinOverride.cpp
    ${PROJ_ROOT}/main/board/PinOverrideStore.cpp)
target_include_directories(main_pin_store PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/nvs_store/include)
target_compile_options(main_pin_store PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow)
target_link_libraries(main_pin_store PUBLIC main_pure main_nvs_shim)

foreach(profile dev production)
    add_executable(pin_override_${profile} PinOverrideCheck.cpp
        ${PROJ_ROOT}/main/board/PinOverride.cpp ${PROJ_ROOT}/main/modules/web/WebPins.cpp)
    target_include_directories(pin_override_${profile} PRIVATE ${PROJ_ROOT}/main)
    target_compile_options(pin_override_${profile} PRIVATE -UNDEBUG -fno-exceptions -fno-rtti
        -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion)
    target_link_libraries(pin_override_${profile} PRIVATE main_pure)
    if(profile STREQUAL "production")
        target_compile_definitions(pin_override_${profile} PRIVATE CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION=1)
    endif()
    add_test(NAME pin_override_${profile} COMMAND pin_override_${profile})
endforeach()

find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(main_ca STATIC
    ${PROJ_ROOT}/main/modules/net/StagedApply.cpp
    ${PROJ_ROOT}/main/modules/ca/CaStore.cpp
    ${PROJ_ROOT}/main/modules/ca/CaMetadata.cpp
    ${PROJ_ROOT}/main/modules/ca/CaMqtt.cpp
    ${PROJ_ROOT}/main/modules/ca/CaVerify.cpp
    ${PROJ_ROOT}/main/modules/ca/CaTime.cpp
    ${PROJ_ROOT}/main/support/UtcTime.cpp
    ${PROJ_ROOT}/main/modules/ca/CaPhone.cpp
    ${PROJ_ROOT}/main/app/ConsolePrivilege.cpp)
target_include_directories(main_ca BEFORE PRIVATE shim)
target_include_directories(main_ca PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/nvs_store/include ${PROJ_ROOT}/components/rtos/include)
target_compile_options(main_ca PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow)
target_link_libraries(main_ca PUBLIC main_pure main_rtos OpenSSL::Crypto)
enable_testing()
add_executable(ca_check CaCheck.cpp ${PROJ_ROOT}/test/nvs_store/FakeNvs.c
    ${PROJ_ROOT}/components/nvs_store/NvsStore.c)
target_include_directories(ca_check PRIVATE ${PROJ_ROOT}/main ${PROJ_ROOT}/test/nvs_store
    ${PROJ_ROOT}/components/nvs_store/include ${PROJ_ROOT}/components/nvs_store/boot_include)
# FakeNvs 自带 C 日志统计。保留 main_pure 中的真实 C++ 日志实现。
target_compile_definitions(ca_check PRIVATE $<$<COMPILE_LANGUAGE:C>:fw_log_c=ca_check_log_c>)
target_compile_options(ca_check PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wshadow)
target_link_libraries(ca_check PRIVATE main_ca)
add_test(NAME ca_check COMMAND ca_check)

# 同一真实组合根分别编译两种 Kconfig 分支，产品不增加测试开关或可替换调度框架。
foreach(policy concurrent preempt)
    add_executable(main_${policy} MainHostCheck.cpp ${PROJ_ROOT}/main/modules/rtcm/RtcmForwarder.cpp
        ${PROJ_ROOT}/main/board/BoardProfile.cpp ${PROJ_ROOT}/main/board/BoardCurrent.cpp
        ${PROJ_ROOT}/main/board/PowerLogic.cpp ${PROJ_ROOT}/main/modules/power/PowerModule.cpp
        ${PROJ_ROOT}/main/data/AppData.cpp ${PROJ_ROOT}/main/app/BootConfig.cpp
        ${PROJ_ROOT}/main/app/BootGuard.cpp
        ${PROJ_ROOT}/main/app/SettingsBackend.cpp
        ${PROJ_ROOT}/main/modules/storage/StorageModule.cpp ${PROJ_ROOT}/main/modules/storage/MqttSettings.cpp ${PROJ_ROOT}/main/modules/net/NetStore.cpp ${PROJ_ROOT}/main/modules/storage/CfgRevision.cpp ${PROJ_ROOT}/main/modules/storage/StoreKeys.cpp ${PROJ_ROOT}/main/modules/storage/StoreCatalog.cpp
        ${PROJ_ROOT}/main/modules/indicator/IndicatorCmds.cpp ${PROJ_ROOT}/main/modules/indicator/IndicatorEngine.cpp
        ${PROJ_ROOT}/main/modules/storage/ConfigCmds.cpp ${PROJ_ROOT}/main/support/ConsoleSupport.cpp
        ${PROJ_ROOT}/main/modules/bt_link/BtPairing.cpp
        ${PROJ_ROOT}/main/modules/system/FactoryReset.cpp
        ${PROJ_ROOT}/main/app/HardwareStatus.cpp
        ${PROJ_ROOT}/main/board/HardwareReport.cpp ${PROJ_ROOT}/main/board/PartNumber.cpp
        ${PROJ_ROOT}/main/modules/system/SystemModule.cpp
        ${PROJ_ROOT}/components/cli/src/Reply.cpp
        ${PROJ_ROOT}/components/rtos/Executor.cpp
        ${PROJ_ROOT}/main/modules/rtcm/RtcmModule.cpp
        ${PROJ_ROOT}/main/modules/net/NetModule.cpp ${PROJ_ROOT}/main/modules/net/NetMailbox.cpp
        ${PROJ_ROOT}/main/modules/net/MqttClient.cpp ${PROJ_ROOT}/main/modules/net/MqttProto.cpp
        ${PROJ_ROOT}/main/modules/net/MqttCfgPort.cpp
        ${PROJ_ROOT}/main/modules/net/HttpProbe.cpp
        ${PROJ_ROOT}/main/modules/net/CellTime.cpp
        # storage 的通用键表引用 DebugModule 的绑定函数，因此链接真实的 debug 模块。
        ${PROJ_ROOT}/main/modules/debug/DebugModule.cpp ${PROJ_ROOT}/main/modules/debug/DebugModuleLog.cpp ${PROJ_ROOT}/main/modules/debug/TraceText.cpp ${PROJ_ROOT}/main/modules/debug/TraceTextValues.cpp
        ${PROJ_ROOT}/components/spp_server/SppTransport.cpp)
    target_include_directories(main_${policy} BEFORE PRIVATE shim)
    target_include_directories(main_${policy} PRIVATE
        ${PROJ_ROOT}/main ${PROJ_ROOT}/components/spp_server/include
        ${PROJ_ROOT}/components/cli/include
        ${PROJ_ROOT}/components/gnss/include
        ${PROJ_ROOT}/components/nvs_store/include ${PROJ_ROOT}/components/rtos/include
        ${PROJ_ROOT}/components/app_fw/include)
    target_compile_options(main_${policy} PRIVATE -fno-exceptions -fno-rtti
        -Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
    # host 检查不跑 Kconfig：给出与 main/Kconfig.projbuild 默认值一致的文本日志环容量（ADR-0009 §2.11）。
    target_compile_definitions(main_${policy} PRIVATE CONFIG_RTK_LOG_RING_BYTES=4096
        CONFIG_RTK_CONSOLE_UART_NUM=0 CONFIG_RTK_CONSOLE_UART_BAUD=2000000)
    target_link_libraries(main_${policy} PRIVATE main_ca main_pin_store settings)
    add_test(NAME main_${policy}_pin_provision COMMAND main_${policy} pin_provision)
    target_link_options(main_${policy} PRIVATE -Wl,--wrap=ulTaskNotifyTake
        -Wl,--wrap=pthread_cond_timedwait)
    if(policy STREQUAL "preempt")
        target_compile_definitions(main_${policy} PRIVATE CONFIG_RTK_LINK_POLICY_PHONE_PREEMPT=1)
    endif()
    foreach(scenario policy_failure debug_cat_names credit_window save_recovery storage_backoff power_save_backoff power_standby power_short_key_ui power_oled_usb_final_flush power_oled_usb_final_timeout power_oled_usb_absent_no_wait power_oled_usb_already_flushed power_oled_usb_log_rebusy power_oled_usb_wake_on_flush power_oled_usb_wake_on_deadline power_shutdown_degraded_masks power_no_reopen power_fence_timeout power_log_drain power_log_drain_after_long_net power_low_battery power_busy_at_cut power_phone_whitelist_closed power_phone_whitelist_admitted power_timeout_recovery power_bt_pause rx_fairness rx_fast_partial rx_tick_budget rx_wake_level_recheck rx_512_partial_and_pause_isolation rtcm_pipe_direct_and_io_stats lifecycle_application
        power_battery_read_failure power_battery_charger_polling power_battery_usb_adc_safety
        power_battery_stat_pin power_low_battery_unknown_usb power_low_battery_standby
        power_battery_median power_battery_freshness power_oled_usb_preempt_before_deadline
        power_oled_usb_preempt_across_deadline
        power_oled_battery_final_flush power_oled_battery_final_timeout power_long_key_no_oled
        power_force_off_fallback power_oled_offline_direct_shutdown power_usb_change_wakes_ui
        power_participant_blocks_and_timeout_names power_oled_battery_to_usb_final_frame
        power_sim_battery_low_shutdown power_oled_usb_final_frame_stale_clock
        power_oled_battery_final_frame_stale_clock power_participant_four_slot_names
        power_sim_battery_boundary power_low_battery_real_zero_mv power_sim_battery_reinject
        power_oled_usb_late_u3_final_frame_hold power_sim_battery_redundant_off
            rtcm_mix rtcm_roles rtcm_replay_budget rtcm_reset_lifecycle rtcm_byte_budget storage_startup phone_nvs_readback factory_pn_write phone_http_v0_readback net_settings_persistence wifi_net_enable wifi_mqtt_allowed phone_gsm_config nav_lte_prewarm phone_ntrip_query_writeback phone_ntrip_table ntrip_table_reopen net_log_words ntrip_record_persistence phone_pair_policy pair_policy_persistence speaker_session speaker_status_encode cfg_transactions bearer_staged_config nvs_power_loss_fuzzer net_lost_persistence mqtt_persistence rtcm_concurrent_sources
            net_wake early_config_0 early_config_2 early_config_3 early_config_nvs_failure
            phone_mqtt_config phone_http_server_v1 phone_ca mqtt_ca mqtt_ca_stream_tls mqtt_ca_stream_plain http_probe_net
            factory_reset pairing_window web_s2_storage_bt device_name device_name_bare
            device_name_unknown device_name_null_hw
            hardware_status_cellular phone_snpn_hw_flags system_hw_report_log)
        add_test(NAME main_${policy}_${scenario} COMMAND main_${policy} ${scenario})
    endforeach()
endforeach()

# Executor.cpp 通过 fw::trace 报告轮次超时/投递失败、经 FW_LOG* 报启动错误，因此要链 Trace.cpp、Tlog.cpp（文本环）与 Log.cpp。
add_executable(executor_check ExecutorCheck.cpp ${PROJ_ROOT}/components/rtos/Executor.cpp
    ${PROJ_ROOT}/components/app_fw/src/Trace.cpp ${PROJ_ROOT}/components/app_fw/src/Tlog.cpp
    ${PROJ_ROOT}/components/app_fw/src/Log.cpp)
target_include_directories(executor_check BEFORE PRIVATE shim)
target_include_directories(executor_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/components/rtos/include ${PROJ_ROOT}/components/device_proto/include
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(executor_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
foreach(scenario lifecycle calls async invalid)
    add_test(NAME executor_${scenario} COMMAND executor_check ${scenario})
endforeach()

add_executable(executor_async_check ExecutorAsyncCheck.cpp ${PROJ_ROOT}/components/rtos/Executor.cpp
    ${PROJ_ROOT}/components/app_fw/src/Trace.cpp ${PROJ_ROOT}/components/app_fw/src/Tlog.cpp
    ${PROJ_ROOT}/components/app_fw/src/Log.cpp)
target_include_directories(executor_async_check BEFORE PRIVATE shim)
target_include_directories(executor_async_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/components/rtos/include ${PROJ_ROOT}/components/device_proto/include
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(executor_async_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_link_libraries(executor_async_check PRIVATE main_rtos)
foreach(scenario multi_producer_post concurrent_call cancel_stress)
    add_test(NAME executor_async_${scenario} COMMAND executor_async_check ${scenario})
endforeach()

add_executable(template_check TemplateCheck.cpp
    ${PROJ_ROOT}/main/board/BoardCurrent.cpp ${PROJ_ROOT}/main/board/BoardProfile.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtPairing.cpp
    ${PROJ_ROOT}/main/modules/_template/TemplateModule.cpp
    ${PROJ_ROOT}/main/modules/_template/TemplateCmds.cpp
    ${PROJ_ROOT}/main/data/AppData.cpp
    ${PROJ_ROOT}/main/support/ConsoleSupport.cpp
    ${PROJ_ROOT}/components/cli/src/Parse.cpp
    # debug 命令组用 cli::fail/dispatch（ADR-0009 §2.5）。
    ${PROJ_ROOT}/components/cli/src/Reply.cpp
    ${PROJ_ROOT}/components/rtos/Executor.cpp
    ${PROJ_ROOT}/main/app/HardwareStatus.cpp
    ${PROJ_ROOT}/main/board/HardwareReport.cpp ${PROJ_ROOT}/main/board/PartNumber.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtLinkModule.cpp ${PROJ_ROOT}/main/modules/bt_link/BtLinkSessions.cpp ${PROJ_ROOT}/main/modules/bt_link/BtLinkGnss.cpp
    ${PROJ_ROOT}/main/modules/rtcm/RtcmModule.cpp
    ${PROJ_ROOT}/main/modules/rtcm/RtcmForwarder.cpp
    ${PROJ_ROOT}/main/modules/storage/StorageModule.cpp ${PROJ_ROOT}/main/modules/storage/MqttSettings.cpp ${PROJ_ROOT}/main/modules/net/NetStore.cpp ${PROJ_ROOT}/main/modules/storage/CfgRevision.cpp ${PROJ_ROOT}/main/modules/storage/StoreKeys.cpp ${PROJ_ROOT}/main/modules/storage/StoreCatalog.cpp
    ${PROJ_ROOT}/main/modules/debug/DebugModule.cpp ${PROJ_ROOT}/main/modules/debug/DebugModuleLog.cpp ${PROJ_ROOT}/main/modules/debug/TraceText.cpp ${PROJ_ROOT}/main/modules/debug/TraceTextValues.cpp
    ${PROJ_ROOT}/main/modules/debug/DebugCmds.cpp
    ${PROJ_ROOT}/components/spp_server/SppTransport.cpp)
target_include_directories(template_check BEFORE PRIVATE shim)
target_include_directories(template_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/cli/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/nvs_store/include ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(template_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_compile_definitions(template_check PRIVATE CONFIG_RTK_LOG_RING_BYTES=4096)
target_link_libraries(template_check PRIVATE main_ca main_pin_store settings)
add_test(NAME template_module COMMAND template_check template_module)

add_executable(gnss_output_check GnssOutputCheck.cpp
    GnssResetCheck.cpp
    ${PROJ_ROOT}/components/rtos/Executor.cpp
    ${PROJ_ROOT}/main/app/SettingsBackend.cpp
    ${PROJ_ROOT}/main/board/BoardCurrent.cpp
    ${PROJ_ROOT}/main/board/BoardProfile.cpp
    ${PROJ_ROOT}/main/data/AppData.cpp
    ${PROJ_ROOT}/main/data/GnssOutput.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssBaseConfig.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssWorkMode.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModule.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleCmds.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleFrames.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleMaintenance.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModulePpp.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleMode.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleProbe.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleStore.cpp
    ${PROJ_ROOT}/main/modules/net/StagedApply.cpp
    ${PROJ_ROOT}/main/modules/net/MqttProto.cpp
    ${PROJ_ROOT}/main/modules/storage/CfgRevision.cpp ${PROJ_ROOT}/main/modules/storage/StoreKeys.cpp)
target_include_directories(gnss_output_check BEFORE PRIVATE shim)
target_include_directories(gnss_output_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/cli/include
    ${PROJ_ROOT}/components/bt_reconnect/include
    ${PROJ_ROOT}/components/nvs_store/include
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/link_core/include)
target_compile_options(gnss_output_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_compile_definitions(gnss_output_check PRIVATE CONFIG_RTK_GNSS_ENABLE=1 CONFIG_RTK_LOG_RING_BYTES=4096
    CONFIG_RTK_GNSS_UART_NUM=2 CONFIG_RTK_GNSS_PORT=2 CONFIG_RTK_GNSS_DEFAULT_BAUD=115200
    CONFIG_RTK_GNSS_TARGET_BAUD=460800 CONFIG_RTK_GNSS_RATE_HZ=1)
target_link_libraries(gnss_output_check PRIVATE main_pure main_ca main_nvs_shim main_rtos gnss settings web_proto)
add_test(NAME gnss_output COMMAND gnss_output_check)

add_executable(gnss_stream_check GnssStreamCheck.cpp
    ${PROJ_ROOT}/main/board/BoardCurrent.cpp
    ${PROJ_ROOT}/main/board/BoardProfile.cpp
    ${PROJ_ROOT}/main/data/AppData.cpp
    ${PROJ_ROOT}/main/data/GnssOutput.cpp
    ${PROJ_ROOT}/main/app/HardwareStatus.cpp
    ${PROJ_ROOT}/main/board/HardwareReport.cpp ${PROJ_ROOT}/main/board/PartNumber.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtLinkModule.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtLinkSessions.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtLinkGnss.cpp
    ${PROJ_ROOT}/main/modules/bt_link/NavGsv.cpp
    ${PROJ_ROOT}/main/modules/bt_link/BtPairing.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssBaseConfig.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssModuleStore.cpp
    ${PROJ_ROOT}/main/modules/storage/StorageModule.cpp ${PROJ_ROOT}/main/modules/storage/MqttSettings.cpp ${PROJ_ROOT}/main/modules/net/NetStore.cpp
    ${PROJ_ROOT}/main/modules/storage/CfgRevision.cpp ${PROJ_ROOT}/main/modules/storage/StoreKeys.cpp
    ${PROJ_ROOT}/main/modules/storage/StoreCatalog.cpp
    ${PROJ_ROOT}/main/modules/storage/ConfigCmds.cpp
    ${PROJ_ROOT}/main/support/ConsoleSupport.cpp
    ${PROJ_ROOT}/components/cli/src/Reply.cpp
    ${PROJ_ROOT}/components/rtos/Executor.cpp
    ${PROJ_ROOT}/main/modules/debug/DebugModule.cpp
    ${PROJ_ROOT}/main/modules/debug/DebugModuleLog.cpp
    ${PROJ_ROOT}/main/modules/debug/TraceText.cpp
    ${PROJ_ROOT}/main/modules/debug/TraceTextValues.cpp
    ${PROJ_ROOT}/components/spp_server/SppTransport.cpp)
target_include_directories(gnss_stream_check BEFORE PRIVATE shim)
target_include_directories(gnss_stream_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/cli/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/bt_reconnect/include
    ${PROJ_ROOT}/components/nvs_store/include
    ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(gnss_stream_check PRIVATE -ffunction-sections -fdata-sections -fno-exceptions
    -fno-rtti -Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough)
target_link_options(gnss_stream_check PRIVATE -Wl,--gc-sections)
target_compile_definitions(gnss_stream_check PRIVATE CONFIG_RTK_GNSS_ENABLE=1
    CONFIG_RTK_LOG_RING_BYTES=4096 CONFIG_RTK_CONSOLE_UART_NUM=0 CONFIG_RTK_CONSOLE_UART_BAUD=2000000
    CONFIG_RTK_GNSS_UART_NUM=2 CONFIG_RTK_GNSS_PORT=2
    CONFIG_RTK_GNSS_DEFAULT_BAUD=115200 CONFIG_RTK_GNSS_TARGET_BAUD=460800 CONFIG_RTK_GNSS_RATE_HZ=1)
target_link_libraries(gnss_stream_check PRIVATE main_ca main_pin_store gnss settings)
add_test(NAME gnss_stream COMMAND gnss_stream_check)

add_executable(gnss_mode_check GnssModeCheck.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssBaseConfig.cpp
    ${PROJ_ROOT}/main/modules/gnss/GnssWorkMode.cpp)
target_include_directories(gnss_mode_check BEFORE PRIVATE shim)
target_include_directories(gnss_mode_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/cli/include
    ${PROJ_ROOT}/components/bt_reconnect/include
    ${PROJ_ROOT}/components/nvs_store/include
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/link_core/include)
target_compile_options(gnss_mode_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_compile_definitions(gnss_mode_check PRIVATE CONFIG_RTK_GNSS_ENABLE=1 CONFIG_RTK_LOG_RING_BYTES=4096)
target_link_libraries(gnss_mode_check PRIVATE main_pure main_rtos gnss)
add_test(NAME gnss_mode COMMAND gnss_mode_check)

# 编译真实组合根的内存计划；函数分节仅裁去 host 无法运行的硬件入口，不替换待测绑定/回滚逻辑。
foreach(features on gnss_off trace_off all_off)
    set(boot_target boot_alloc_check_${features})
    add_executable(${boot_target} BootAllocCheck.cpp
        ${PROJ_ROOT}/main/app/App.cpp
        ${PROJ_ROOT}/main/app/BootBuffers.cpp
        ${PROJ_ROOT}/main/app/BootSteps.cpp
        ${PROJ_ROOT}/main/app/ConsoleSetup.cpp
        ${PROJ_ROOT}/main/modules/ca/CaCmds.cpp
        ${PROJ_ROOT}/main/board/BoardCurrent.cpp
        ${PROJ_ROOT}/main/board/BoardProfile.cpp
        ${PROJ_ROOT}/components/rtos/BootAlloc.cpp
        ${PROJ_ROOT}/main/data/AppData.cpp
        ${PROJ_ROOT}/main/data/GnssOutput.cpp
        ${PROJ_ROOT}/main/modules/debug/DebugModule.cpp ${PROJ_ROOT}/main/modules/debug/DebugModuleLog.cpp
        ${PROJ_ROOT}/main/modules/debug/TraceText.cpp ${PROJ_ROOT}/main/modules/debug/TraceTextValues.cpp
        ${PROJ_ROOT}/components/spp_server/SppServerInit.c
        ${PROJ_ROOT}/components/spp_server/SppServerSession.c
        ${PROJ_ROOT}/components/cli/src/Reply.cpp)
    target_include_directories(${boot_target} BEFORE PRIVATE shim)
    target_include_directories(${boot_target} PRIVATE ../t13_host_check/shim/inc
        ${PROJ_ROOT}/main ${PROJ_ROOT}/components/spp_server/include
        ${PROJ_ROOT}/components/spp_server/boot_include ${PROJ_ROOT}/components/spp_server/private_include
        ${PROJ_ROOT}/components/cli/include
        ${PROJ_ROOT}/components/nvs_store/include ${PROJ_ROOT}/components/rtos/include
        ${PROJ_ROOT}/components/app_fw/include ${PROJ_ROOT}/components/gnss/include
        ${PROJ_ROOT}/components/bt_reconnect/include)
    target_compile_options(${boot_target} PRIVATE -ffunction-sections -fdata-sections
        -Wall -Wextra -Werror -Wshadow -Wimplicit-fallthrough
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti;-Wnon-virtual-dtor;-Woverloaded-virtual>)
    target_link_options(${boot_target} PRIVATE -Wl,--gc-sections -Wl,--wrap=xTaskCreateStaticPinnedToCore)
    # 与产品 Kconfig 默认值一致；公共 C 头在未跑 Kconfig 时的兼容回退为 2 KiB，不能冒充产品的 4 KiB RX。
    target_compile_definitions(${boot_target} PRIVATE CONFIG_RTK_LOG_RING_BYTES=4096)
    if(features STREQUAL "on" OR features STREQUAL "trace_off")
        target_compile_definitions(${boot_target} PRIVATE CONFIG_RTK_GNSS_ENABLE=1 CONFIG_RTK_GNSS_PORT=2)
    endif()
    if(features STREQUAL "on")
        target_sources(${boot_target} PRIVATE
            ${PROJ_ROOT}/main/modules/web/WebServer.cpp
            ${PROJ_ROOT}/main/modules/web/WebOta.cpp
            ${PROJ_ROOT}/main/modules/web/WebCa.cpp)
        target_include_directories(${boot_target} BEFORE PRIVATE web_shim)
        target_include_directories(${boot_target} PRIVATE ${PROJ_ROOT}/components/web_proto/include)
        target_compile_definitions(${boot_target} PRIVATE CONFIG_RTK_WIFI_CONFIG_ENABLE=1
            CONFIG_RTK_WIFI_CAPTIVE_PORTAL=0 CONFIG_RTK_OTA_ENABLE=1
            CONFIG_SOC_BT_CLASSIC_SUPPORTED=1)
    else()
        target_compile_definitions(${boot_target} PRIVATE CONFIG_RTK_OTA_ENABLE=0)
    endif()
    if(features STREQUAL "trace_off" OR features STREQUAL "all_off")
        target_compile_definitions(${boot_target} PRIVATE FW_TRACE_ENABLED=0)
    endif()
    target_link_libraries(${boot_target} PRIVATE main_ca main_nvs_shim)
    add_test(NAME boot_alloc_${features} COMMAND ${boot_target})
endforeach()

# 启动步骤执行器（R8a）：纯 C++ 表驱动逻辑，用注入的计时/堆/降级钩子验证四种结果分类。
add_executable(boot_steps_check BootStepsCheck.cpp ${PROJ_ROOT}/main/app/BootSteps.cpp)
target_include_directories(boot_steps_check PRIVATE ${PROJ_ROOT}/main)
target_compile_options(boot_steps_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow
    -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
add_test(NAME boot_steps COMMAND boot_steps_check)

add_executable(radio_mode_check RadioModeCheck.cpp ${PROJ_ROOT}/main/app/RadioMode.cpp)
target_include_directories(radio_mode_check PRIVATE ${PROJ_ROOT}/main ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(radio_mode_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME radio_mode_check COMMAND radio_mode_check)

add_executable(boot_guard_check BootGuardCheck.cpp ${PROJ_ROOT}/main/app/BootGuard.cpp)
target_include_directories(boot_guard_check PRIVATE ${PROJ_ROOT}/main)
target_compile_options(boot_guard_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME boot_guard_check COMMAND boot_guard_check)

add_executable(boot_mode_matrix_check BootModeMatrixCheck.cpp
    ${PROJ_ROOT}/main/app/BootGuard.cpp
    ${PROJ_ROOT}/main/app/BootSteps.cpp
    ${PROJ_ROOT}/main/app/RadioMode.cpp)
target_include_directories(boot_mode_matrix_check PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(boot_mode_matrix_check PRIVATE -UNDEBUG -fno-exceptions -fno-rtti
    -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor
    -Woverloaded-virtual -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME boot_mode_matrix_check COMMAND boot_mode_matrix_check)

# 主机分别验证无 Kconfig 选择时的 DEV 回退，以及显式 PRODUCTION/NONE 映射。
foreach(profile Dev Production None)
    string(TOUPPER "${profile}" profile_config)
    string(TOLOWER "${profile}" profile_name)
    set(profile_target console_profile_check)
    if(NOT profile STREQUAL "Dev")
        string(APPEND profile_target "_${profile_name}")
    endif()
    add_executable(${profile_target} ConsoleProfileCheck.cpp)
    target_include_directories(${profile_target} PRIVATE ${PROJ_ROOT}/main)
    target_compile_definitions(${profile_target} PRIVATE
        EXPECTED_CONSOLE_PROFILE=k${profile} EXPECTED_CONSOLE_PROFILE_NAME="${profile_name}")
    if(NOT profile STREQUAL "Dev")
        target_compile_definitions(${profile_target} PRIVATE CONFIG_RTK_CONSOLE_PROFILE_${profile_config}=1)
    endif()
    target_compile_options(${profile_target} PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
        -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
        -Wimplicit-fallthrough -Wswitch-default -Wundef)
    add_test(NAME ${profile_target} COMMAND ${profile_target})
endforeach()

add_executable(board_profile_check BoardProfileCheck.cpp ${PROJ_ROOT}/main/board/BoardProfile.cpp)
target_include_directories(board_profile_check PRIVATE ${PROJ_ROOT}/main ${PROJ_ROOT}/components/app_fw/include)
target_compile_definitions(board_profile_check PRIVATE CONFIG_RTK_GNSS_UART_NUM=2)
target_compile_options(board_profile_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME board_profile_check COMMAND board_profile_check)

add_executable(board_resource_check BoardResourceCheck.cpp ${PROJ_ROOT}/main/board/BoardProfile.cpp)
target_include_directories(board_resource_check PRIVATE ${PROJ_ROOT}/main ${PROJ_ROOT}/components/app_fw/include)
target_compile_definitions(board_resource_check PRIVATE CONFIG_RTK_GNSS_UART_NUM=2)
target_compile_options(board_resource_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME board_resource_check COMMAND board_resource_check)

add_test(NAME board_resource_compile_fail
    COMMAND sh -c "out=$(\"$1\" -std=c++20 -fsyntax-only -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough -Wswitch-default -Wundef -I\"$2\" \"$3\" 2>&1); rc=$?; printf '%s\n' \"$out\"; test $rc -ne 0 && printf '%s\n' \"$out\" | grep -Eq '(kPinDuplicate|\\(Issue\\)5)[^0-9]*16([^0-9]|$)'"
    _ ${CMAKE_CXX_COMPILER} ${PROJ_ROOT}/main ${CMAKE_CURRENT_SOURCE_DIR}/BoardResourceFail.cpp)

add_executable(board_part_number_check PartNumberCheck.cpp
    ${PROJ_ROOT}/main/board/BoardProfile.cpp
    ${PROJ_ROOT}/main/board/PartNumber.cpp
    ${PROJ_ROOT}/main/board/HardwareReport.cpp)
target_include_directories(board_part_number_check PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include ${PROJ_ROOT}/components/gnss/include)
target_compile_definitions(board_part_number_check PRIVATE CONFIG_RTK_GNSS_UART_NUM=2)
target_compile_options(board_part_number_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME board_part_number_check COMMAND board_part_number_check)

foreach(variant p2_4m esp32_4m esp32_8m_dev esp32_8m_prod)
    set(family_target product_family_${variant}_check)
    add_executable(${family_target} ProductFamilyCheck.cpp
        ${PROJ_ROOT}/main/board/BoardProfile.cpp
        ${PROJ_ROOT}/main/board/PartNumber.cpp)
    target_include_directories(${family_target} PRIVATE ${PROJ_ROOT}/main
        ${PROJ_ROOT}/components/app_fw/include)
    target_compile_definitions(${family_target} PRIVATE CONFIG_RTK_GNSS_UART_NUM=2)
    if(variant STREQUAL "esp32_4m")
        target_compile_definitions(${family_target} PRIVATE CONFIG_RTK_FAMILY_ESP32_4M=1)
    elseif(variant STREQUAL "esp32_8m_dev")
        target_compile_definitions(${family_target} PRIVATE CONFIG_RTK_FAMILY_ESP32_8M=1)
    elseif(variant STREQUAL "esp32_8m_prod")
        target_compile_definitions(${family_target} PRIVATE CONFIG_RTK_FAMILY_ESP32_8M=1
            CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION=1)
    endif()
    target_compile_options(${family_target} PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
        -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
        -Wimplicit-fallthrough -Wswitch-default -Wundef)
    add_test(NAME ${family_target} COMMAND ${family_target})
endforeach()

add_executable(power_logic_check PowerLogicCheck.cpp ${PROJ_ROOT}/main/board/PowerLogic.cpp)
target_include_directories(power_logic_check PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(power_logic_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
add_test(NAME power_logic_check COMMAND power_logic_check)

add_executable(charger_check ChargerCheck.cpp
    ${PROJ_ROOT}/main/board/I2cBus.cpp
    ${PROJ_ROOT}/main/board/Charger.cpp ${PROJ_ROOT}/main/board/PowerLogic.cpp)
target_include_directories(charger_check PRIVATE shim ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/rtos/include)
target_compile_options(charger_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_link_libraries(charger_check PRIVATE main_pure)
foreach(scenario absent online mismatch02 mismatch03 readback02_high_bits init_timeout scan_errors recovery_retry)
    add_test(NAME charger_${scenario} COMMAND charger_check ${scenario})
endforeach()

add_executable(oled_ui_check OledUiCheck.cpp
    ${PROJ_ROOT}/main/modules/oled/OledAnim.cpp
    ${PROJ_ROOT}/main/modules/oled/OledUi.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderCommon.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderDial.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderSub.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderPower.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderModal.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderNet.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRender.cpp
    ${PROJ_ROOT}/main/board/PowerLogic.cpp)
target_include_directories(oled_ui_check PRIVATE
    ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/link_core/include)
target_compile_options(oled_ui_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
target_link_libraries(oled_ui_check PRIVATE main_pure third_party_wououi gnss)
add_test(NAME oled_ui_check COMMAND oled_ui_check)

add_executable(oled_driver_check OledDriverCheck.cpp
    ${PROJ_ROOT}/main/board/I2cBus.cpp
    ${PROJ_ROOT}/main/board/Charger.cpp
    ${PROJ_ROOT}/main/board/Sh1106.cpp
    ${PROJ_ROOT}/main/board/PowerLogic.cpp
    ${PROJ_ROOT}/main/modules/oled/OledAnim.cpp
    ${PROJ_ROOT}/main/modules/oled/OledUi.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderCommon.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderDial.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderSub.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderPower.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderModal.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderNet.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRender.cpp)
target_include_directories(oled_driver_check BEFORE PRIVATE shim web_shim)
target_include_directories(oled_driver_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/link_core/include)
target_compile_options(oled_driver_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_link_libraries(oled_driver_check PRIVATE main_pure third_party_wououi gnss)
foreach(scenario shared_both_online oled_absent_charger_ok charger_absent_oled_ok page_error_retry
    timeout_abort_reset_backoff page_lock_budget wake_fail_recovers init_cfg_fail_cleanup
    internal_timeout_recovery partial_page_revert sda_recovery_and_probe_retry)
    add_test(NAME oled_driver_${scenario} COMMAND oled_driver_check ${scenario})
endforeach()

add_executable(oled_module_check OledModuleCheck.cpp
    ${PROJ_ROOT}/main/board/BoardProfile.cpp
    ${PROJ_ROOT}/main/board/BoardCurrent.cpp
    ${PROJ_ROOT}/main/board/I2cBus.cpp
    ${PROJ_ROOT}/main/board/Sh1106.cpp
    ${PROJ_ROOT}/main/board/PowerLogic.cpp
    ${PROJ_ROOT}/main/data/AppData.cpp
    ${PROJ_ROOT}/main/modules/oled/OledAnim.cpp
    ${PROJ_ROOT}/main/modules/oled/OledUi.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderCommon.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderDial.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderSub.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderPower.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderModal.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRenderNet.cpp
    ${PROJ_ROOT}/main/modules/oled/OledRender.cpp
    ${PROJ_ROOT}/main/modules/oled/OledModule.cpp
    ${PROJ_ROOT}/main/modules/oled/OledActions.cpp)
target_include_directories(oled_module_check BEFORE PRIVATE shim web_shim)
target_include_directories(oled_module_check PRIVATE ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/rtos/include
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/nvs_store/include
    ${PROJ_ROOT}/components/cli/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/link_core/include
    ${PROJ_ROOT}/components/web_proto/include)
target_compile_definitions(oled_module_check PRIVATE CONFIG_RTK_LOG_RING_BYTES=4096)
target_compile_options(oled_module_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
target_link_libraries(oled_module_check PRIVATE main_pure third_party_wououi gnss)
foreach(scenario final_frame_orchestration busy_click_299_300_and_deadline_sleep
    click_page_deadline_299 click_page_deadline_300 battery_final_frame comm_actions
    offline_clears_oled_active background_init_retry reboot_banner_quiesce bench_and_event_wait wifi_view_model net_view_model wifi_logo bt_logo)
    add_test(NAME oled_module_${scenario} COMMAND oled_module_check ${scenario})
endforeach()

add_executable(web_server_check WebServerCheck.cpp
    ${PROJ_ROOT}/main/board/HardwareReport.cpp
    ${PROJ_ROOT}/main/board/PartNumber.cpp
    ${PROJ_ROOT}/main/modules/web/WebDns.cpp
    ${PROJ_ROOT}/main/modules/web/WebIdleTimer.cpp
    ${PROJ_ROOT}/main/modules/web/WebLogic.cpp
    ${PROJ_ROOT}/main/data/GnssOutput.cpp)
target_include_directories(web_server_check BEFORE PRIVATE shim)
target_include_directories(web_server_check PRIVATE
    ../t13_host_check/shim/inc
    ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include
    ${PROJ_ROOT}/components/device_proto/include
    ${PROJ_ROOT}/components/link_core/include
    ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/stream_demux/include
    ${PROJ_ROOT}/components/web_proto/include
    ${PROJ_ROOT}/components/rtos/include)
target_compile_options(web_server_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
target_link_libraries(web_server_check PRIVATE main_pure settings web_proto gnss Threads::Threads)
add_test(NAME web_server_check COMMAND web_server_check)

add_executable(web_auth_check WebAuthCheck.cpp ../../main/modules/web/WebAuthLogic.cpp)
target_include_directories(web_auth_check PRIVATE ../../main)
target_compile_features(web_auth_check PRIVATE cxx_std_23)
target_compile_options(web_auth_check PRIVATE -UNDEBUG -fno-exceptions -fno-rtti
    -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion)
add_test(NAME web_auth_check COMMAND web_auth_check)

add_executable(web_console_check WebConsoleCheck.cpp
    ${PROJ_ROOT}/main/modules/web/WebConsoleProto.cpp
    ${PROJ_ROOT}/main/modules/web/WebConsoleAuth.cpp)
target_include_directories(web_console_check PRIVATE ${PROJ_ROOT}/main)
target_compile_options(web_console_check PRIVATE -UNDEBUG -fno-exceptions -fno-rtti
    -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion)
target_link_libraries(web_console_check PRIVATE main_ca OpenSSL::Crypto)
add_test(NAME web_console_check COMMAND web_console_check)

set(fence_host_sources
    ${PROJ_ROOT}/main/modules/fence/FenceModule.cpp
    ${PROJ_ROOT}/main/modules/net/MqttFence.cpp
    ${PROJ_ROOT}/main/modules/indicator/IndicatorEngine.cpp
    ${PROJ_ROOT}/main/modules/fence/FenceStore.cpp
    ${PROJ_ROOT}/main/modules/fence/FenceGeo.cpp
    ${PROJ_ROOT}/main/modules/fence/FenceWire.cpp
    ${PROJ_ROOT}/main/modules/fence/TimeBase.cpp)

foreach(portal_mode on off)
    set(web_target web_module_check)
    set(portal_def 1)
    set(ota_def 1)
    set(web_ota_src ${PROJ_ROOT}/main/modules/web/WebOta.cpp
        ${PROJ_ROOT}/main/modules/ota/OtaRuntime.cpp)
    set(web_dns_src ${PROJ_ROOT}/main/modules/web/WebDns.cpp)
    if(portal_mode STREQUAL "off")
        set(web_target web_module_portal_off_check)
        set(portal_def 0)
        set(ota_def 0)
        set(web_ota_src "")
        set(web_dns_src "")
    endif()
    add_executable(${web_target} WebModuleCheck.cpp
        ${fence_host_sources}
        ${PROJ_ROOT}/main/app/SettingsBackend.cpp
        ${PROJ_ROOT}/main/board/PowerLogic.cpp
        ${PROJ_ROOT}/main/modules/power/PowerModule.cpp
        ${web_dns_src}
        ${web_ota_src}
        ${PROJ_ROOT}/main/modules/web/WebServer.cpp
        ${PROJ_ROOT}/main/modules/web/WebCa.cpp
        ${PROJ_ROOT}/main/modules/web/WebAuth.cpp
        ${PROJ_ROOT}/main/modules/web/WebAuthLogic.cpp
        ${PROJ_ROOT}/main/app/HardwareStatus.cpp
        ${PROJ_ROOT}/main/board/HardwareReport.cpp ${PROJ_ROOT}/main/board/PartNumber.cpp
        ${PROJ_ROOT}/main/modules/web/WebModule.cpp
        ${PROJ_ROOT}/main/modules/web/WebDiagnostics.cpp
        ${PROJ_ROOT}/main/modules/web/WebFence.cpp
        ${PROJ_ROOT}/main/modules/web/WebPins.cpp
        ${PROJ_ROOT}/main/modules/web/WebLogic.cpp
        ${PROJ_ROOT}/main/modules/web/WebIdleTimer.cpp
        ${PROJ_ROOT}/main/data/AppData.cpp
        ${PROJ_ROOT}/main/data/GnssOutput.cpp
        ${PROJ_ROOT}/main/board/BoardCurrent.cpp
        ${PROJ_ROOT}/main/board/BoardProfile.cpp
        ${PROJ_ROOT}/main/support/ResetReason.cpp
        ${PROJ_ROOT}/components/rtos/Executor.cpp)
    target_include_directories(${web_target} BEFORE PRIVATE web_shim shim)
    target_include_directories(${web_target} PRIVATE
        ../t13_host_check/shim/inc
        ${PROJ_ROOT}/main
        ${PROJ_ROOT}/components/app_fw/include
        ${PROJ_ROOT}/components/bt_reconnect/include
        ${PROJ_ROOT}/components/cli/include
        ${PROJ_ROOT}/components/device_proto/include
        ${PROJ_ROOT}/components/gnss/include
        ${PROJ_ROOT}/components/link_core/include
        ${PROJ_ROOT}/components/nvs_store/include
        ${PROJ_ROOT}/components/rtos/include
        ${PROJ_ROOT}/components/spp_server/include
        ${PROJ_ROOT}/components/stream_demux/include
        ${PROJ_ROOT}/components/web_proto/include)
    target_compile_definitions(${web_target} PRIVATE
        CONFIG_RTK_WIFI_CONFIG_ENABLE=1
        CONFIG_RTK_WIFI_CAPTIVE_PORTAL=${portal_def}
        CONFIG_RTK_OTA_ENABLE=${ota_def}
        CONFIG_RTK_OTA_VALID_DELAY_S=30
        CONFIG_RTK_WIFI_AP_PASSWORD="12345678"
        CONFIG_RTK_WIFI_AP_CHANNEL=0
        CONFIG_RTK_WIFI_IDLE_EXIT_S=300
        CONFIG_RTK_WEB_AUTH_DEFAULT_USER="admin"
        CONFIG_RTK_WEB_AUTH_DEFAULT_PASS="12345678"
        CONFIG_RTK_WEB_AUTH_SESSION_IDLE_S=900
        CONFIG_RTK_FACTORY_KEY="123456"
        CONFIG_HTTPD_WS_SUPPORT=1
        CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=1
        CONFIG_RTK_GNSS_ENABLE=1
        CONFIG_RTK_GNSS_PORT=2
        CONFIG_RTK_GNSS_RATE_HZ=1
        CONFIG_RTK_LOG_RING_BYTES=4096)
    target_compile_options(${web_target} PRIVATE -ffunction-sections -fdata-sections -fno-exceptions
        -fno-rtti -Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual
        -Wimplicit-fallthrough)
    target_link_options(${web_target} PRIVATE -Wl,--gc-sections)
    target_link_libraries(${web_target} PRIVATE main_ca settings gnss main_pin_store)
    add_test(NAME ${web_target} COMMAND ${web_target})
endforeach()

# SDL2 是外供主机依赖。具备 SDL2 的主机门禁同时运行无窗口 UI 验收。
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(OLED_SIM_SDL2 QUIET sdl2)
    if(OLED_SIM_SDL2_FOUND)
        add_subdirectory(../oled_sim oled_sim_build)
    endif()
endif()

# 4G 纯逻辑（控制台 AT 邮箱 / 低电量门控，N1 复审 #7/#8/#9/#13）。
add_executable(net_logic_check NetLogicCheck.cpp ${PROJ_ROOT}/main/modules/net/NetMailbox.cpp)
target_include_directories(net_logic_check PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/app_fw/include ${PROJ_ROOT}/components/cellular/include
    ${PROJ_ROOT}/components/web_proto/include)
target_compile_options(net_logic_check PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -Werror
    -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Woverloaded-virtual
    -Wimplicit-fallthrough -Wswitch-default -Wundef)
target_link_libraries(net_logic_check PRIVATE Threads::Threads)
add_test(NAME net_logic_check COMMAND net_logic_check)

add_executable(nav_gsv_check NavGsvCheck.cpp ${PROJ_ROOT}/main/modules/bt_link/NavGsv.cpp)
target_include_directories(nav_gsv_check PRIVATE ${PROJ_ROOT}/main ${PROJ_ROOT}/components/gnss/include)
target_compile_options(nav_gsv_check PRIVATE -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion)
add_test(NAME nav_gsv COMMAND nav_gsv_check)

add_executable(best_pos_check BestPosCheck.cpp)
target_compile_options(best_pos_check PRIVATE -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion)
target_link_libraries(best_pos_check PRIVATE gnss)
add_test(NAME best_pos COMMAND best_pos_check)

add_executable(buffer_peaks_check BufferPeaksCheck.cpp
)
target_include_directories(buffer_peaks_check PRIVATE
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/spp_server/include ../t13_host_check/shim/inc)
target_compile_options(buffer_peaks_check PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wshadow)
target_link_libraries(buffer_peaks_check PRIVATE app_fw stream_demux gnss)
add_test(NAME buffer_peaks_check COMMAND buffer_peaks_check)

add_executable(indicator_engine_check IndicatorEngineCheck.cpp
    ${PROJ_ROOT}/main/modules/indicator/IndicatorEngine.cpp)
target_include_directories(indicator_engine_check PRIVATE
    ${PROJ_ROOT}/main ${PROJ_ROOT}/components/app_fw/include)
target_compile_options(indicator_engine_check PRIVATE -fno-exceptions -fno-rtti
    -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast)
add_test(NAME indicator_engine_check COMMAND indicator_engine_check)

add_executable(fence_check FenceCheck.cpp
    ${PROJ_ROOT}/main/data/AppData.cpp
    ${PROJ_ROOT}/main/data/GnssOutput.cpp
    ${fence_host_sources})
target_include_directories(fence_check BEFORE PRIVATE shim web_shim)
target_include_directories(fence_check PRIVATE ${PROJ_ROOT}/main
    ${PROJ_ROOT}/components/link_core/private_include
    ${PROJ_ROOT}/components/cli/include ${PROJ_ROOT}/components/gnss/include
    ${PROJ_ROOT}/components/rtos/include ${PROJ_ROOT}/components/spp_server/include
    ${PROJ_ROOT}/components/nvs_store/include)
target_compile_definitions(fence_check PRIVATE CONFIG_RTK_GNSS_ENABLE=1)
target_compile_options(fence_check PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wshadow)
target_link_libraries(fence_check PRIVATE main_ca main_nvs_shim gnss)
add_test(NAME fence_check COMMAND fence_check)
