#!/usr/bin/env python3
# 固件 Flash / IRAM / DRAM 体积红线门禁（G3d）：防止镜像或静态内存静默逼近上限。
# 由 run_gates.sh 或开发者本地在 ESP-IDF 环境下调用，只读检查构建产物，不修改文件。
"""校验固件 Flash / IRAM / DRAM 剩余空间是否满足红线预算（G3d）。

用法：
    python3 -I tools/ci/check_size_budget.py --build builds/ci-idf \
        [--partitions partitions.csv] [--min-flash-free 131072] \
        [--min-iram-free 8192] [--min-dram-free 12288]
退出码：0 PASS；1 超过红线；2 输入或工具错误。
"""

from __future__ import annotations

import argparse
import csv
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def parse_app_slot_bytes(partitions_path: Path) -> int:
    """解析 partitions.csv 中最小 app 分区槽位字节数（支持十六进制、十进制及 K/M 后缀）。"""
    slots: list[int] = []
    for raw in partitions_path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        cols = [c.strip() for c in next(csv.reader([line]))]
        if len(cols) < 5 or cols[1] != "app":
            continue
        size_tok = cols[4]
        if size_tok.lower().startswith("0x"):
            val = int(size_tok, 16)
        elif size_tok[-1:].upper() == "K":
            val = int(size_tok[:-1], 0) * 1024
        elif size_tok[-1:].upper() == "M":
            val = int(size_tok[:-1], 0) * 1024 * 1024
        else:
            val = int(size_tok, 0)
        slots.append(val)
    if not slots:
        raise RuntimeError(f"{partitions_path} 中未找到 app 分区定义")
    return min(slots)


def query_idf_size(map_path: Path) -> dict[str, dict[str, int]]:
    """调用当前 ESP-IDF Python 的 esp_idf_size 模块解析 .map，返回各内存域的 total/used/free。"""
    proc = subprocess.run(
        [sys.executable, "-m", "esp_idf_size", "--format", "json2", str(map_path)],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"esp_idf_size 失败（exit {proc.returncode}）：{proc.stderr.strip()}")
    data = json.loads(proc.stdout)
    regions: dict[str, dict[str, int]] = {}
    for entry in data.get("layout", []):
        name = entry.get("name")
        if isinstance(name, str):
            regions[name] = {
                "total": int(entry.get("total", 0)),
                "used": int(entry.get("used", 0)),
                "free": int(entry.get("free", 0)),
            }
    return regions


def check_budgets(
    bin_bytes: int,
    slot_bytes: int,
    regions: dict[str, dict[str, int]],
    min_flash_free: int,
    min_iram_free: int,
    min_dram_free: int,
) -> tuple[list[str], list[str]]:
    """校验 Flash/IRAM/DRAM 剩余量，返回 (摘要行列表, 违规列表)。"""
    flash_free = slot_bytes - bin_bytes
    flash_pct = 100.0 * bin_bytes / slot_bytes if slot_bytes > 0 else 100.0
    summary = [
        f"Flash: {bin_bytes:,} / {slot_bytes:,} B ({flash_pct:.1f}%), free {flash_free:,} B (min {min_flash_free:,} B)"
    ]
    failures: list[str] = []
    if flash_free < min_flash_free:
        failures.append(f"Flash 余量不足：free {flash_free} B < 红线 {min_flash_free} B")

    for region_name, min_free in (("IRAM", min_iram_free), ("DRAM", min_dram_free)):
        info = regions.get(region_name)
        if info is None:
            failures.append(f"esp_idf_size 输出缺少 {region_name} 内存域")
            continue
        used, total, free = info["used"], info["total"], info["free"]
        pct = 100.0 * used / total if total > 0 else 100.0
        summary.append(
            f"{region_name:5s}: {used:,} / {total:,} B ({pct:.1f}%), free {free:,} B (min {min_free:,} B)"
        )
        if free < min_free:
            failures.append(f"{region_name} 余量不足：free {free} B < 红线 {min_free} B")
    return summary, failures


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", required=True, help="idf.py 构建目录（含 rtk_main.bin 与 rtk_main.map）")
    ap.add_argument("--partitions", type=Path, default=ROOT / "partitions.csv", help="分区表路径")
    ap.add_argument("--min-flash-free", type=int, default=131072, help="Flash 最小剩余字节数（默认 128 KiB）")
    ap.add_argument("--min-iram-free", type=int, default=8192, help="IRAM 最小剩余字节数（默认 8 KiB，ADR-0017）")
    ap.add_argument("--min-dram-free", type=int, default=12288, help="静态 DRAM 最小剩余字节数（默认 12 KiB）")
    args = ap.parse_args(argv)

    build = Path(args.build)
    bin_path = build / "rtk_main.bin"
    map_path = build / "rtk_main.map"
    if not bin_path.is_file() or not map_path.is_file() or not args.partitions.is_file():
        print(f"ERROR: 缺少 {bin_path}、{map_path} 或 {args.partitions}", file=sys.stderr)
        return 2
    try:
        slot_bytes = parse_app_slot_bytes(args.partitions)
        regions = query_idf_size(map_path)
    except (RuntimeError, OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    summary, failures = check_budgets(
        bin_path.stat().st_size,
        slot_bytes,
        regions,
        args.min_flash_free,
        args.min_iram_free,
        args.min_dram_free,
    )
    for line in summary:
        print(line)
    if failures:
        for f in failures:
            print(f"FAIL: {f}")
        return 1
    print("G3d PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
