#!/usr/bin/env python3
"""检查 sdkconfig 是否吸收了 sdkconfig.defaults（及额外 defaults）的全部取值（M1b）。

背景：根目录 `sdkconfig` 被 .gitignore 忽略，ESP-IDF 只在它不存在时才套用 defaults；
`sdkconfig.defaults` 追加新项（如 M1 的 BTU/BTC/ESP_TIMER 栈下调）后，旧 `sdkconfig` 不会更新，
构建出的镜像悄悄丢失这些项的收益。本脚本逐项比较 defaults 与实际 sdkconfig，不一致即失败。

用法：
    python3 -I tools/ci/check_sdkconfig_fresh.py [--sdkconfig sdkconfig] \
        [--defaults sdkconfig.defaults [--defaults configs/production.defaults ...]]
退出码：0 一致；1 存在不一致（列出符号及两侧取值）；2 参数/文件错误。
sdkconfig 中不存在的符号（依赖未满足而被 Kconfig 丢弃）只提示，不判失败。
修复：删除过期 sdkconfig 后重建，或 `idf.py -B <dir> -DSDKCONFIG=<dir>/sdkconfig ... build` 使用独立文件。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SET_RE = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
UNSET_RE = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")


def parse(path: Path) -> dict[str, str]:
    """解析 sdkconfig 风格文件；"is not set" 与 `=n` 统一记为 "n"，后出现的取值覆盖先出现的。"""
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


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--sdkconfig", default="sdkconfig", help="待检查的 sdkconfig（默认根目录 sdkconfig）")
    ap.add_argument("--defaults", action="append", help="defaults 文件，可重复，后者覆盖前者")
    ap.add_argument("--fail-on-dropped", action="store_true",
                    help="defaults 中非 n 项在 sdkconfig 中缺失（被 Kconfig 丢弃或拼错）时也判 FAIL")
    args = ap.parse_args()
    if args.defaults:
        defaults = args.defaults
    else:
        defaults = ["sdkconfig.defaults"]
        if Path("sdkconfig.defaults.esp32").is_file():
            defaults.append("sdkconfig.defaults.esp32")

    cfg_path = Path(args.sdkconfig)
    if not cfg_path.is_file():
        print(f"ERROR: {cfg_path} 不存在（首次构建会按 defaults 生成，无需检查）", file=sys.stderr)
        return 2
    wanted: dict[str, str] = {}
    for d in defaults:
        p = Path(d)
        if not p.is_file():
            print(f"ERROR: defaults 文件不存在: {p}", file=sys.stderr)
            return 2
        wanted.update(parse(p))
    actual = parse(cfg_path)

    stale: list[str] = []
    dropped: list[str] = []
    for key, want in sorted(wanted.items()):
        if key not in actual:
            if want != "n":
                dropped.append(key)
            continue
        if actual[key] != want:
            stale.append(f"  {key}: defaults={want} sdkconfig={actual[key]}")
    for key in dropped:
        level = "FAIL" if args.fail_on_dropped else "NOTE"
        print(f"{level}: {key} 在 sdkconfig 中不存在（依赖未满足被丢弃或键名错误）")
    if stale or (args.fail_on_dropped and dropped):
        if stale:
            print(f"FAIL: {cfg_path} 与 defaults 有 {len(stale)} 项不一致（疑似过期 sdkconfig）：")
            print("\n".join(stale))
            print("修复：删除该 sdkconfig 后重新构建，或用 -DSDKCONFIG=<构建目录>/sdkconfig 独立生成。")
        return 1
    print(f"OK: {cfg_path} 已吸收 {len(wanted)} 项 defaults")
    return 0


if __name__ == "__main__":
    sys.exit(main())
