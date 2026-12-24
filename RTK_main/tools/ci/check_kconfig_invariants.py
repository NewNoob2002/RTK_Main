#!/usr/bin/env python3
# Kconfig 安全与实时不变量门禁（G3c）：防止裁剪配置误删关键保护（如 LWIP_NETIF_LOOPBACK、UART_ISR_IN_IRAM）。
# 由 run_gates.sh 或开发者本地只读调用，不修改任何文件。
"""校验已生成 sdkconfig 是否满足固件硬性 Kconfig 不变量（G3c）。

用法：
    python3 -I tools/ci/check_kconfig_invariants.py --sdkconfig builds/ci-idf/sdkconfig
退出码：0 PASS；1 违反不变量；2 输入错误。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SET_RE = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
UNSET_RE = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")


def parse_sdkconfig(path: Path) -> dict[str, str]:
    """解析 sdkconfig，把 'is not set' 统一记为 'n'。"""
    values: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line:
            continue
        m = UNSET_RE.match(line)
        if m:
            values[m.group(1)] = "n"
            continue
        if line.startswith("#"):
            continue
        m = SET_RE.match(line)
        if m:
            values[m.group(1)] = m.group(2)
    return values


def check_invariants(cfg: dict[str, str]) -> list[str]:
    """校验全局及条件 Kconfig 不变量，返回违规描述列表。"""
    errors: list[str] = []

    def require_eq(key: str, want: str, reason: str) -> None:
        got = cfg.get(key, "<missing>")
        if got != want:
            errors.append(f"{key}: want={want} got={got} ({reason})")

    # 1. 全档位必守不变量
    require_eq("CONFIG_UART_ISR_IN_IRAM", "y", "防写 Flash 关 cache 时 GNSS UART FIFO 溢出")
    require_eq("CONFIG_FREERTOS_CHECK_STACKOVERFLOW_CANARY", "y", "任务栈溢出金丝雀检测")
    require_eq("CONFIG_COMPILER_CXX_EXCEPTIONS", "n", "固件禁用 C++ 异常")
    require_eq("CONFIG_COMPILER_CXX_RTTI", "n", "固件禁用 C++ RTTI")
    require_eq("CONFIG_MBEDTLS_TLS_ENABLED", "n", "TLS 由 EC600U 模组承担，禁止拉入 mbedTLS TLS 栈")

    # 2. 启用 Wi-Fi 配置服务时的不变量
    if cfg.get("CONFIG_RTK_WIFI_CONFIG_ENABLE") == "y":
        require_eq("CONFIG_LWIP_NETIF_LOOPBACK", "y", "esp_http_server 控制 socket 依赖 loopback")
        raw_socks = cfg.get("CONFIG_LWIP_MAX_SOCKETS", "")
        try:
            socks = int(raw_socks)
        except ValueError:
            socks = -1
        if socks < 8:
            errors.append(f"CONFIG_LWIP_MAX_SOCKETS: want>=8 got={raw_socks or '<missing>'} (Wi-Fi/HTTPD/DNS 套接字下限)")

    # 3. PRODUCTION 档位不变量
    if cfg.get("CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION") == "y":
        require_eq("CONFIG_RTK_TRACE_ENABLE", "n", "量产档必须关闭追踪")
        require_eq("CONFIG_RTK_CONSOLE_UART_REPL", "n", "量产档必须关闭 UART 交互 REPL")
        require_eq("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", "y", "量产档必须开启 OTA 回滚保护")
        require_eq("CONFIG_ESP_TASK_WDT_PANIC", "y", "量产档任务看门狗超时必须触发 panic 复位并写 coredump")

    # 4. NONE 档位不变量
    if cfg.get("CONFIG_RTK_CONSOLE_PROFILE_NONE") == "y":
        require_eq("CONFIG_RTK_TRACE_ENABLE", "n", "无控制台档必须关闭追踪")
        # depends on !RTK_CONSOLE_PROFILE_NONE 时 Kconfig 会省略该行，缺失与 n 均表示已关闭。
        if cfg.get("CONFIG_RTK_WS_CONSOLE", "n") != "n":
            errors.append(
                f"CONFIG_RTK_WS_CONSOLE: want=n got={cfg.get('CONFIG_RTK_WS_CONSOLE')} (无控制台档必须关闭维护 WebSocket)"
            )

    # 5. 产品族不变量（ADR-0032 §1、§7）
    if cfg.get("CONFIG_RTK_FAMILY_ESP32_4M") == "y":
        require_eq("CONFIG_ESPTOOLPY_FLASHSIZE_4MB", "y", "esp32-4m 族必须为 4 MB Flash")
        if cfg.get("CONFIG_SPIRAM", "n") != "n":
            errors.append(f"CONFIG_SPIRAM: want=n got={cfg.get('CONFIG_SPIRAM')} (esp32-4m 族禁止启用 PSRAM)")
        require_eq("CONFIG_RTK_CELLULAR_ENABLE", "n", "esp32-4m 族默认不编入 4G")
        require_eq("CONFIG_RTK_OLED_ENABLE", "n", "esp32-4m 族默认不编入 OLED")
    if cfg.get("CONFIG_RTK_FAMILY_ESP32_8M") == "y":
        require_eq("CONFIG_ESPTOOLPY_FLASHSIZE_8MB", "y", "esp32-8m 族必须为 8 MB Flash")
        require_eq(
            "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME",
            '"partitions_8mb.csv"',
            "esp32-8m 族必须使用 8 MB 分区表",
        )
        require_eq("CONFIG_ESP32_REV_MIN_3", "y", "esp32-8m 族须设为芯片 rev >= 3.0 以保留原生原子指令")
        require_eq("CONFIG_SPIRAM", "y", "esp32-8m 族必须启用 PSRAM 支持")
        require_eq("CONFIG_SPIRAM_IGNORE_NOTFOUND", "y", "esp32-8m 族未检测到 PSRAM 时须继续启动")
        require_eq("CONFIG_SPIRAM_USE_CAPS_ALLOC", "y", "esp32-8m 族仅允许显式按能力分配 PSRAM")

    return errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--sdkconfig", required=True, help="待检查的 sdkconfig 路径")
    args = ap.parse_args(argv)
    path = Path(args.sdkconfig)
    if not path.is_file():
        print(f"ERROR: sdkconfig 不存在: {path}", file=sys.stderr)
        return 2
    errors = check_invariants(parse_sdkconfig(path))
    if errors:
        print(f"FAIL: {path} 违反 {len(errors)} 项 Kconfig 不变量：")
        for err in errors:
            print(f"  - {err}")
        return 1
    print(f"OK: {path} 满足全部 Kconfig 不变量")
    return 0


if __name__ == "__main__":
    sys.exit(main())
