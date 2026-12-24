# 调试阶段“告警即错误”（arch_lint A8 强制）：本工程组件与 main 调用 rtk_strict_warnings(<target>)。
# 原因：IDF v6.1 tools/cmake/build.cmake:184-192 给所有组件加了
#   -Wno-error=unused-function/unused-variable/unused-but-set-variable/deprecated-declarations/extra
#   以及 -Wno-unused-parameter、-Wno-sign-compare；
# 组件自己的 -Werror 不会覆盖针对单项的 -Wno-error=<x>，因此必须逐项写 -Werror=<x> 并重新打开两项告警。
# 开关：Kconfig CONFIG_RTK_STRICT_WARNINGS（main/Kconfig.projbuild，默认 y）；未定义（host 构建、test_apps）时视为开启。
include_guard(GLOBAL)

function(rtk_strict_warnings target)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        return()
    endif()
    # ESP32 启用 SPIRAM 时，esp_libc 会全局注入 -mdisable-hardware-atomics（S32C1I 不支持外部 PSRAM）。
    # 仅在按能力显式分配 PSRAM 且禁止外部 BSS/NOINIT/栈时，本工程 std::atomic 均位于内部 RAM，
    # 对本工程目标恢复硬件原子指令以维持 fw::kAtomicUsable 约束；IDF 组件仍保留规避。
    if(ESP_PLATFORM AND CMAKE_C_COMPILER_ID STREQUAL "GNU"
       AND CONFIG_RTK_FAMILY_ESP32_8M AND CONFIG_ESP32_REV_MIN_3
       AND CONFIG_SPIRAM AND CONFIG_SPIRAM_USE_CAPS_ALLOC
       AND NOT CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
       AND NOT CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY
       AND NOT CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
       AND NOT CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP)
        target_compile_options(${target} PRIVATE -mno-disable-hardware-atomics)
    endif()
    if(DEFINED CONFIG_RTK_STRICT_WARNINGS AND NOT CONFIG_RTK_STRICT_WARNINGS)
        return()
    endif()
    # 告警列表放在函数内：include_guard 下文件只展开一次，文件级 set() 只在首个组件的目录作用域可见。
    set(RTK_STRICT_WARNING_FLAGS
        -Werror
        -Werror=unused-function
        -Werror=unused-variable
        -Werror=unused-but-set-variable
        -Werror=deprecated-declarations
        -Werror=extra
        -Wunused-parameter
        -Wsign-compare)
    target_compile_options(${target} PRIVATE ${RTK_STRICT_WARNING_FLAGS})
    # ESP-IDF 目标构建输出每函数静态栈帧（.su）与调用图（.ci），供 G7d-stack-budget 门禁校验。
    if(ESP_PLATFORM AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE -fstack-usage -fcallgraph-info=su)
    endif()
endfunction()
