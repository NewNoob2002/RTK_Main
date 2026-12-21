idf_component_register(
    SRCS "main.c" "AlarmLogic.c" "Audio.c" "Console.c" "Dbg1Proto.c" "Ident.c" "IdentStore.c"
         "Link.c" "Power.c" "PowerFilter.c" "Prompt.c" "Store.c" "ReconnectBridge.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES app_update bt bt_reconnect device_proto esp_adc esp_app_format esp_driver_gpio
                  esp_driver_i2c esp_driver_i2s esp_driver_uart esp_hw_support esp_timer nvs_flash)

set_target_properties(${COMPONENT_LIB} PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -Wshadow -Wimplicit-fallthrough -Wstrict-prototypes>
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough>)

include(${CMAKE_CURRENT_LIST_DIR}/../../RTK_main/cmake/strict_warnings.cmake)
rtk_strict_warnings(${COMPONENT_LIB})
