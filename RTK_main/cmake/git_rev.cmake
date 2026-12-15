# 构建标识（ADR-0019 §2.6）：每次构建以脚本模式运行，生成只含 git 短哈希的头文件。
# 输入：SRC_DIR 工程目录，OUT 输出头文件路径。
# 内容不变时不重写文件，避免每次构建都重编依赖它的源文件；只有 OtaRuntime.cpp 包含该头。
# 无 git 或不在仓库中时记为 unknown；工程目录内已跟踪文件有未提交改动时追加 -dirty。
if(NOT SRC_DIR OR NOT OUT)
    message(FATAL_ERROR "git_rev.cmake requires -DSRC_DIR=<dir> -DOUT=<header>")
endif()

set(rev "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=7 HEAD
        WORKING_DIRECTORY "${SRC_DIR}"
        OUTPUT_VARIABLE head
        RESULT_VARIABLE head_rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(head_rc EQUAL 0 AND NOT head STREQUAL "")
        set(rev "${head}")
        # 只看工程目录内已跟踪文件；构建目录等未跟踪文件不算改动。
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=no -- .
            WORKING_DIRECTORY "${SRC_DIR}"
            OUTPUT_VARIABLE dirty
            RESULT_VARIABLE dirty_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        if(NOT dirty_rc EQUAL 0)
            string(APPEND rev "-unknown")
        elseif(NOT dirty STREQUAL "")
            string(APPEND rev "-dirty")
        endif()
    endif()
endif()

set(content "// 由 cmake/git_rev.cmake 生成，勿手改。\n#pragma once\n#define RTK_FW_GIT_REV \"${rev}\"\n")
set(old "")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL content)
    file(WRITE "${OUT}" "${content}")
endif()
