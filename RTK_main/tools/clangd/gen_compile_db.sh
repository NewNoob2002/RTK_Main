#!/usr/bin/env bash
# 为 clangd 生成编译数据库（只做 CMake 配置，不编译），位置与 .clangd 的规则一一对应：
#   builds/clangd/esp            ESP-IDF 固件（main、components、test_apps）
#   builds/clangd/<目录名>        每个主机测试工程（test/*、tools/*_host_check、tools/oled_sim）
# 主机工程各带一套 IDF/FreeRTOS shim，互相冲突，所以每个工程单独一个数据库。
# 用法：在 RTK_main 下运行 tools/clangd/gen_compile_db.sh [esp|host]（缺省两者都生成）。
# 新增组件、源文件或 include 路径后重新运行；clangd 会自动重新加载。
set -euo pipefail
cd "$(dirname "$0")/../.."
out=builds/clangd
what="${1:-all}"

gen_esp() {
    if [ -z "${IDF_PATH:-}" ]; then
        # shellcheck disable=SC1090
        . "${RTK_IDF_EXPORT:-$HOME/esp/esp-idf/export.sh}" >/dev/null
    fi
    mkdir -p "$out/esp"
    # 用默认 sdkconfig（sdkconfig.defaults，测试 CA），不影响任何正式构建目录。
    IDF_COMPONENT_MANAGER=0 idf.py -B "$out/esp" -DSDKCONFIG="$out/esp/sdkconfig" reconfigure >"$out/esp.log" 2>&1 \
        || { echo "esp: 配置失败，见 $out/esp.log" >&2; return 1; }
    echo "esp: $(grep -c '"file"' "$out/esp/compile_commands.json") 条"
}

gen_host() {
    local dir name
    for dir in test/*/ tools/main_host_check/ tools/t13_host_check/ tools/oled_sim/; do
        [ -f "$dir/CMakeLists.txt" ] || continue
        name=$(basename "$dir")
        cmake -S "$dir" -B "$out/$name" -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >"$out/$name.log" 2>&1 \
            || { echo "$name: 配置失败，见 $out/$name.log" >&2; continue; }
        echo "$name: $(grep -c '"file"' "$out/$name/compile_commands.json") 条"
    done
}

mkdir -p "$out"
case "$what" in
    esp) gen_esp ;;
    host) gen_host ;;
    all) gen_esp; gen_host ;;
    *) echo "用法：$0 [esp|host]" >&2; exit 2 ;;
esac
