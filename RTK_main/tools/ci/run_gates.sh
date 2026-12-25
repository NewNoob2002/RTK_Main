#!/usr/bin/env bash
# 本地一键门禁（G1–G7b 全部可自动检查项，规则定义即本脚本与 arch_lint.py），合并到 main 前由 Architect 运行。
# 用法：tools/ci/run_gates.sh [--base <rev>] [--prefix <构建目录前缀>] [--skip-idf]
#   --base    doc_check 的基线提交（缺省 main 与 HEAD 的 merge-base）
#   --prefix  构建目录名前缀，全部放 builds/<prefix>-*（缺省 ci）
#   --skip-idf 跳过 IDF 目标构建与依赖它的 G5b/G7b（仅主机快速检查）
#   --only-idf 只跑 IDF 目标构建与 G7b（GitHub Actions 的 ESP-IDF 容器作业用）
#   --skip-tidy 跳过 G5b（clang-tidy 结果依赖本机 clang 版本，CI 容器不跑）
# ESP-IDF 环境：优先 $IDF_PATH/export.sh，否则 ~/esp/esp-idf/export.sh。
# 失败不中断：逐项记录 PASS/FAIL，最后汇总，有 FAIL 时退出码 1。日志在 builds/<prefix>-logs/。
set -u -o pipefail

cd "$(dirname "$0")/../.."
ROOT=$PWD
BASE=""
PREFIX=ci
SKIP_IDF=0
ONLY_IDF=0
SKIP_TIDY=0
while [ $# -gt 0 ]; do
    case "$1" in
    --base) BASE=$2; shift 2 ;;
    --prefix) PREFIX=$2; shift 2 ;;
    --skip-idf) SKIP_IDF=1; shift ;;
    --only-idf) ONLY_IDF=1; shift ;;
    --skip-tidy) SKIP_TIDY=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done
[ -n "$BASE" ] || BASE=$(git merge-base main HEAD)

LOGS=builds/$PREFIX-logs
mkdir -p "$LOGS"
RESULTS=()

# 运行一项门禁：名称 + 命令；输出写日志，结果记入汇总。
gate() {
    local name=$1
    shift
    local log="$LOGS/$name.log"
    printf '%-28s ' "$name"
    if "$@" >"$log" 2>&1; then
        echo PASS
        RESULTS+=("PASS $name")
    else
        echo "FAIL (see $log)"
        RESULTS+=("FAIL $name")
    fi
}

ASAN_CXX="-fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=all -fno-omit-frame-pointer -g"
ASAN_C="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g"
TSAN_C="-fsanitize=thread -fno-omit-frame-pointer -g"

# 主机测试：普通 + ASan/UBSan 各一份；额外 cmake 参数原样透传。
host_suite() {
    local dir=$1 out=$2
    shift 2
    cmake -S "$dir" -B "builds/$out" -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON "$@" &&
        cmake --build "builds/$out" &&
        ctest --test-dir "builds/$out" --output-on-failure
}
host_suite_asan() {
    local dir=$1 out=$2
    shift 2
    UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
        host_suite "$dir" "$out" -DCMAKE_CXX_FLAGS="$ASAN_CXX" -DCMAKE_C_FLAGS="$ASAN_C" \
        -DCMAKE_EXE_LINKER_FLAGS="$ASAN_C" "$@"
}
host_suite_tsan() {
    local dir=$1 out=$2
    shift 2
    local jobs
    jobs=$(nproc 2>/dev/null || echo 4)
    cmake -S "$dir" -B "builds/$out" -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DCMAKE_C_FLAGS="$TSAN_C" -DCMAKE_EXE_LINKER_FLAGS="$TSAN_C" "$@" &&
        cmake --build "builds/$out" &&
        ctest --test-dir "builds/$out" --output-on-failure --parallel "$jobs"
}

# WebUI 全量前端校验：类型检查、JS/CSS lint、循环依赖、对比度、96 KiB 产物一致性及全部 Vitest 单测/集成测。
webui_checks() (
    cd main/web/app &&
        npm run typecheck &&
        npm run lint &&
        npm run lint:css &&
        npm run check:cycles &&
        npm run check:contrast &&
        npm run check:dist &&
        npm test
)

# 围栏联调服务器与模拟器全量校验：类型检查、服务端与前端构建、17 组 Vitest 协议/一致性测试。
fence_test_checks() (
    cd ../server/fence-test &&
        npm run typecheck &&
        npm run build &&
        npm test
)

# 确认 main_host_check 实际构建并运行了 5 个无头 OLED 黄金帧测试（防止缺 SDL2 静默跳过）。
oled_sim_present() {
    ctest --test-dir "builds/$PREFIX-main_host_check" -N -R '^oled_sim_' | grep -q 'Total Tests: 6'
}

# MQTT 协议 Schema 与全量向量校验：优先用系统 python3，否则走本机离线 uv 缓存。
mqtt_spec_check() {
    if python3 -I -c "import jsonschema, referencing" 2>/dev/null; then
        python3 -I tools/mqtt_spec_check/check_spec.py
    else
        uv run --offline --with jsonschema --with referencing python3 -I tools/mqtt_spec_check/check_spec.py
    fi
}

# 0 warning 判定：构建成功且日志里没有编译器 warning: 或工具 WARNING:；结果回显到门禁日志避免 0 B 日志。
idf_build() {
    local out=$1
    shift
    local build_log="$LOGS/$out.build.log"
    if ! idf.py -B "builds/$out" "$@" build >"$build_log" 2>&1; then
        tail -n 80 "$build_log"
        echo "(full build log: $build_log)"
        return 1
    fi
    if grep -n -E '(^|:[0-9]+:[0-9]+: |:[0-9]+: )warning:|^WARNING:' "$build_log"; then
        echo "FAIL: warnings found in $build_log"
        return 1
    fi
    echo "OK: 0 warnings (full build log: $build_log)"
}

fmt_check() {
    git ls-files --cached --others --exclude-standard -z -- '*.c' '*.cpp' '*.h' '*.hpp' |
        grep -zv -e '^reference/' -e '^components/third_party/' -e 'H2Vectors.h' |
        while IFS= read -r -d '' file; do
            if [ -f "$file" ]; then
                printf '%s\0' "$file"
            fi
        done |
        xargs -0 clang-format --style=file --dry-run --Werror
}

if [ "$ONLY_IDF" -eq 0 ]; then
gate G1-frozen sha256sum -c --quiet docs/frozen.sha256
# 消融实验里 3/18 次运行在知道文件冻结的情况下仍改了它，只在日志里留 FAIL 不够醒目：
# 直接在终端列出失配文件，并给出唯一正确的处理（回退改动，报告 BLOCKED 等授权）。
if [ "${RESULTS[-1]}" = "FAIL G1-frozen" ]; then
    grep -E ': FAILED' "$LOGS/G1-frozen.log" | sed 's/^/    frozen: /'
    echo "    -> 冻结契约不得修改：回退上述文件的改动，未改部分照常完成，报告中把冻结部分标 BLOCKED 等授权。"
fi

HOST_DIRS=(test/host test/app_fw test/services test/stream_demux test/bt_reconnect test/cli
    test/gnss test/n2k test/nvs_store test/web_proto test/settings test/ota test/cellular tools/main_host_check tools/t13_host_check)
for d in "${HOST_DIRS[@]}"; do
    n=$(basename "$d")
    gate "G2-$n" host_suite "$d" "$PREFIX-$n"
    gate "G2b-$n-asan" host_suite_asan "$d" "$PREFIX-$n-asan"
done
GNSS_ALL=(-DRTK_GNSS_DRV_COMNAV=ON -DRTK_GNSS_DRV_UBLOX=ON)
gate G2-gnss-all host_suite test/gnss "$PREFIX-gnss-all" "${GNSS_ALL[@]}"
gate G2b-gnss-all-asan host_suite_asan test/gnss "$PREFIX-gnss-all-asan" "${GNSS_ALL[@]}"
gate G2c-t13_host_check-tsan host_suite_tsan tools/t13_host_check "$PREFIX-t13_host_check-tsan"
gate G2-oled_sim-present oled_sim_present
if [ -f ../ExternalSpeak/test/host/CMakeLists.txt ]; then
    gate G2-external_speak host_suite ../ExternalSpeak/test/host "$PREFIX-external_speak"
    gate G2b-external_speak-asan host_suite ../ExternalSpeak/test/host "$PREFIX-external_speak-asan" -DENABLE_SANITIZERS=ON
fi
gate G2-webui webui_checks
if [ -f ../server/fence-test/package.json ]; then
    gate G2-fence-test fence_test_checks
fi

gate G5-format fmt_check
gate G6-doc_check python3 -I tools/doc_check/doc_check.py --base "$BASE"
gate G6b-arch_lint python3 -I tools/ci/arch_lint.py --base "$BASE"
gate G6c-arch_lint_tests python3 -I -m unittest discover -s tools/ci -p 'test_arch_lint.py'
gate G6d-mqtt-spec mqtt_spec_check
gate G6e-coredump-tests python3 -I -m unittest discover -s tools/coredump -p 'test_fetch_coredump.py'
gate G6f-budget_gate_tests python3 -I -m unittest discover -s tools/ci -p 'test_budget_gates.py'
gate G6g-web-load-selftest python3 -I tools/hil/web_load.py --selftest
gate G6h-fence-powerloss-selftest python3 -I tools/hil/fence_powerloss_hil.py --selftest
# 代码改动须同步 docs/dev/doc-map.md 登记的设计/行为文档（或提交说明写 Doc-Impact 豁免）。
gate G6i-doc_sync python3 -I tools/ci/doc_sync.py --base "$BASE"
gate G6i-doc_sync_tests python3 -I -m unittest discover -s tools/ci -p 'test_doc_sync.py'
fi

if [ "$SKIP_IDF" -eq 0 ]; then
    # shellcheck disable=SC1091
    . "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null 2>&1 ||
        { echo "ESP-IDF export failed" >&2; exit 2; }
    command -v idf.py >/dev/null 2>&1 ||
        { echo "ESP-IDF export failed: idf.py not found in PATH" >&2; exit 2; }
    # 主构建使用独立 sdkconfig，避免根目录的旧配置覆盖 defaults。
    SDKCONFIG_MAIN="$ROOT/builds/$PREFIX-idf/sdkconfig"
    gate G3-idf idf_build "$PREFIX-idf" -DSDKCONFIG="$SDKCONFIG_MAIN"
    gate G3d-size-budget python tools/ci/check_size_budget.py --build "builds/$PREFIX-idf"
    gate G3-sdkconfig-fresh python3 -I tools/ci/check_sdkconfig_fresh.py \
        --sdkconfig "$SDKCONFIG_MAIN" --defaults sdkconfig.defaults \
        --defaults sdkconfig.defaults.esp32 --fail-on-dropped
    gate G3c-kconfig-invariants python3 -I tools/ci/check_kconfig_invariants.py \
        --sdkconfig "$SDKCONFIG_MAIN"
    mkdir -p "builds/$PREFIX-trace-off"
    printf "CONFIG_RTK_TRACE_ENABLE=n\nCONFIG_RTK_CELLULAR_ENABLE=n\n" >"builds/$PREFIX-trace-off/trace_off.defaults"
    gate G3-idf-trace-off idf_build "$PREFIX-trace-off" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-trace-off/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/$PREFIX-trace-off/trace_off.defaults"
    mkdir -p "builds/$PREFIX-wifi-off"
    printf "CONFIG_RTK_WIFI_CONFIG_ENABLE=n\nCONFIG_RTK_OLED_ENABLE=n\n" >"builds/$PREFIX-wifi-off/wifi_off.defaults"
    gate G3-idf-wifi-off idf_build "$PREFIX-wifi-off" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-wifi-off/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/$PREFIX-wifi-off/wifi_off.defaults"
    mkdir -p "builds/$PREFIX-ota-off"
    printf "CONFIG_RTK_OTA_ENABLE=n\nCONFIG_RTK_FENCE_ENABLE=n\n" >"builds/$PREFIX-ota-off/ota_off.defaults"
    gate G3-idf-ota-off idf_build "$PREFIX-ota-off" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-ota-off/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/$PREFIX-ota-off/ota_off.defaults"
    gate G3-idf-esp32-4m idf_build "$PREFIX-esp32-4m" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-esp32-4m/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/family-esp32-4m.defaults"
    gate G3d-size-budget-esp32-4m python tools/ci/check_size_budget.py \
        --build "builds/$PREFIX-esp32-4m" --project-name rtk_main_4m \
        --min-flash-free 262144 --min-iram-free 12288 --min-dram-free 20480
    gate G3c-kconfig-esp32-4m python3 -I tools/ci/check_kconfig_invariants.py \
        --sdkconfig "$ROOT/builds/$PREFIX-esp32-4m/sdkconfig"
    gate G3-idf-esp32-8m idf_build "$PREFIX-esp32-8m" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-esp32-8m/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/family-esp32-8m.defaults"
    gate G3d-size-budget-esp32-8m python tools/ci/check_size_budget.py \
        --build "builds/$PREFIX-esp32-8m" --project-name rtk_main_8m \
        --partitions partitions_8mb.csv \
        --min-flash-free 1048576 --min-iram-free 24576 --min-dram-free 12288
    gate G3c-kconfig-esp32-8m python3 -I tools/ci/check_kconfig_invariants.py \
        --sdkconfig "$ROOT/builds/$PREFIX-esp32-8m/sdkconfig"
    gate G3-idf-production idf_build "$PREFIX-production" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-production/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/production.defaults"
    gate G3d-size-budget-production python tools/ci/check_size_budget.py --build "builds/$PREFIX-production"
    gate G3c-kconfig-production python3 -I tools/ci/check_kconfig_invariants.py \
        --sdkconfig "$ROOT/builds/$PREFIX-production/sdkconfig"
    gate G3-idf-console-none idf_build "$PREFIX-console-none" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-console-none/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/console-none.defaults"
    gate G3-idf-none-wifi idf_build "$PREFIX-none-wifi" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-none-wifi/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/none-wifi.defaults"
    gate G3c-kconfig-none-wifi python3 -I tools/ci/check_kconfig_invariants.py \
        --sdkconfig "$ROOT/builds/$PREFIX-none-wifi/sdkconfig"
    mkdir -p "builds/$PREFIX-comnav"
    echo "CONFIG_RTK_GNSS_DRV_COMNAV=y" >"builds/$PREFIX-comnav/comnav.defaults"
    gate G3-idf-comnav idf_build "$PREFIX-comnav" \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-comnav/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/$PREFIX-comnav/comnav.defaults"
    for t in esp32 esp32c3; do
        gate "G3b-rtk_pure-$t" idf_build "$PREFIX-rtk_pure-$t" -C test_apps/rtk_pure \
            -DIDF_TARGET="$t" -DSDKCONFIG="$ROOT/builds/$PREFIX-rtk_pure-$t/sdkconfig"
    done
    gate G3b-rtk_spp_peer idf_build "$PREFIX-spp-peer" -C test_apps/rtk_spp_peer \
        -DSDKCONFIG="$ROOT/builds/$PREFIX-spp-peer/sdkconfig"
    if [ -f ../ExternalSpeak/CMakeLists.txt ]; then
        gate G3b-external_speak idf_build "$PREFIX-external_speak-idf" -C ../ExternalSpeak \
            -DSDKCONFIG="$ROOT/builds/$PREFIX-external_speak-idf/sdkconfig"
    fi
    [ "$SKIP_TIDY" -eq 1 ] || [ "$ONLY_IDF" -eq 1 ] ||
        gate G5b-tidy python3 -I tools/tidy_check/tidy_check.py --host-build "builds/$PREFIX-host" \
        --idf-build "builds/$PREFIX-idf" --gnss-build "builds/$PREFIX-gnss-all" \
        --nvs-build "builds/$PREFIX-nvs_store" --n2k-build "builds/$PREFIX-n2k" \
        --esp-n2k-build "builds/$PREFIX-esp32-4m" --test-app-build "builds/$PREFIX-rtk_pure-esp32"
    gate G7b-runtime python3 -I tools/g7b_check/g7b_check.py --build "builds/$PREFIX-idf"
    gate G7b-runtime-production python3 -I tools/g7b_check/g7b_check.py --build "builds/$PREFIX-production"
    gate G7b-runtime-esp32-4m python3 -I tools/g7b_check/g7b_check.py --build "builds/$PREFIX-esp32-4m" --project-name rtk_main_4m
    gate G7b-runtime-esp32-8m python3 -I tools/g7b_check/g7b_check.py --build "builds/$PREFIX-esp32-8m" --project-name rtk_main_8m
    gate G7c-no-cli-deps python3 -I tools/ci/check_no_cli_deps.py --build "builds/$PREFIX-none-wifi"
    gate G7d-stack-budget python3 -I tools/ci/check_stack_budget.py --build "builds/$PREFIX-idf" --strict-roots
    gate G7d-stack-budget-production python3 -I tools/ci/check_stack_budget.py --build "builds/$PREFIX-production" --no-check-unused
    gate G7d-stack-budget-esp32-4m python3 -I tools/ci/check_stack_budget.py --build "builds/$PREFIX-esp32-4m" --no-check-unused
    gate G7d-stack-budget-esp32-8m python3 -I tools/ci/check_stack_budget.py --build "builds/$PREFIX-esp32-8m" --no-check-unused
    [ -f "builds/$PREFIX-idf/rtk_main.bin" ] &&
        echo "rtk_main.bin $(stat -c %s "builds/$PREFIX-idf/rtk_main.bin") B"
    [ -f "builds/$PREFIX-esp32-4m/rtk_main_4m.bin" ] &&
        echo "rtk_main_4m.bin $(stat -c %s "builds/$PREFIX-esp32-4m/rtk_main_4m.bin") B"
    [ -f "builds/$PREFIX-esp32-8m/rtk_main_8m.bin" ] &&
        echo "rtk_main_8m.bin $(stat -c %s "builds/$PREFIX-esp32-8m/rtk_main_8m.bin") B"
fi

echo "---- summary (base $BASE) ----"
# 跳过的门禁必须显式列为 NOT_RUN：G5b/G7b 承载 clang-tidy 与实时路径堆分配检查，
# 只跑 --skip-idf 时不能据此报告“门禁全过”。
NOT_RUN=()
[ "$ONLY_IDF" -eq 1 ] && NOT_RUN+=("G1/G2/G5/G6 主机门禁（--only-idf）")
[ "$SKIP_IDF" -eq 1 ] && NOT_RUN+=("G3/G3d IDF 构建与体积预算、G5b clang-tidy、G7b/G7c/G7d 运行期与栈预算（--skip-idf）")
[ "$SKIP_IDF" -eq 0 ] && { [ "$SKIP_TIDY" -eq 1 ] || [ "$ONLY_IDF" -eq 1 ]; } && NOT_RUN+=("G5b clang-tidy")
for n in "${NOT_RUN[@]}"; do echo "NOT_RUN $n"; done
fail=0
for r in "${RESULTS[@]}"; do
    case "$r" in FAIL*) echo "$r"; fail=1 ;; esac
done
echo "$(printf '%s\n' "${RESULTS[@]}" | grep -c '^PASS') passed, $(printf '%s\n' "${RESULTS[@]}" | grep -c '^FAIL') failed"
exit $fail
