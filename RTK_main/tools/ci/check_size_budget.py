#!/usr/bin/env python3
# 固件 Flash / IRAM / DRAM 体积红线与 s_app 落段门禁（G3d）：防止镜像或静态内存静默逼近上限，以及 app::s_app 意外落入 .data。
# 由 run_gates.sh 或开发者本地在 ESP-IDF 环境下调用，只读检查构建产物，不修改文件。
"""校验固件 Flash / IRAM / DRAM 剩余空间与 app::s_app 落段是否满足红线预算（G3d）。

用法：
    python3 -I tools/ci/check_size_budget.py --build builds/ci-idf \
        [--partitions partitions.csv] [--min-flash-free 131072] \
        [--min-iram-free 8192] [--min-dram-free 12288]
退出码：0 PASS；1 超过红线或符号落段违规；2 输入或工具错误。
"""

from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP_CONTEXT_SYMBOL = "_ZN3app5s_appE"
APP_CONTEXT_SECTION = ".dram0.bss"
MAX_NONZERO_SAMPLES = 8


@dataclass(frozen=True)
class SymbolPlacement:
    """ELF 符号所在段与非零初值字节采样。"""

    name: str
    section: str | None
    size: int = 0
    nonzero_bytes: tuple[tuple[int, int], ...] = ()
    total_nonzero: int = 0


def sample_nonzero_bytes(
    data: bytes | bytearray | memoryview, limit: int = MAX_NONZERO_SAMPLES
) -> tuple[tuple[tuple[int, int], ...], int]:
    """扫描字节序列中的非零字节，返回 (前 limit 项 (偏移, 值), 非零总字节数)。"""
    samples: list[tuple[int, int]] = []
    total = 0
    for offset, value in enumerate(data):
        if value != 0:
            total += 1
            if len(samples) < limit:
                samples.append((offset, value))
    return tuple(samples), total


def inspect_elf_symbol(
    elf_path: Path,
    symbol_name: str = APP_CONTEXT_SYMBOL,
    max_nonzero: int = MAX_NONZERO_SAMPLES,
) -> SymbolPlacement:
    """从 ELF 符号表读取指定符号的所在段、大小与非零初值字节（延迟导入 pyelftools）。"""
    from elftools.elf.elffile import ELFFile
    from elftools.elf.sections import SymbolTableSection

    with elf_path.open("rb") as fp:
        elf = ELFFile(fp)
        for sec in elf.iter_sections():
            if not isinstance(sec, SymbolTableSection):
                continue
            syms = sec.get_symbol_by_name(symbol_name)
            if not syms:
                continue
            for sym in syms:
                shndx = sym["st_shndx"]
                if shndx == "SHN_UNDEF":
                    continue
                size = int(sym["st_size"])
                if not isinstance(shndx, int):
                    return SymbolPlacement(name=symbol_name, section=str(shndx), size=size)
                target_sec = elf.get_section(shndx)
                sec_name = target_sec.name
                nonzero_bytes: tuple[tuple[int, int], ...] = ()
                total_nonzero = 0
                if target_sec["sh_type"] != "SHT_NOBITS" and size > 0:
                    rel_off = int(sym["st_value"]) - int(target_sec["sh_addr"])
                    sec_data = target_sec.data()
                    if 0 <= rel_off and rel_off + size <= len(sec_data):
                        nonzero_bytes, total_nonzero = sample_nonzero_bytes(
                            memoryview(sec_data)[rel_off : rel_off + size],
                            limit=max_nonzero,
                        )
                return SymbolPlacement(
                    name=symbol_name,
                    section=sec_name,
                    size=size,
                    nonzero_bytes=nonzero_bytes,
                    total_nonzero=total_nonzero,
                )
    return SymbolPlacement(name=symbol_name, section=None)


def check_symbol_placement(
    placement: SymbolPlacement | None,
    symbol_name: str = APP_CONTEXT_SYMBOL,
    expected_section: str = APP_CONTEXT_SECTION,
) -> tuple[str, str | None]:
    """校验目标符号是否落入期望段，返回 (摘要行, 违规说明或 None)。"""
    name = placement.name if placement is not None else symbol_name
    if placement is None or placement.section is None:
        return (
            f"Symbol {name}: MISSING (expected {expected_section})",
            f"ELF 缺少符号 {name}（期望位于 {expected_section}）",
        )
    if placement.section == expected_section:
        return (f"Symbol {name}: {placement.section} ({placement.size:,} B)", None)
    summary = f"Symbol {name}: {placement.section} ({placement.size:,} B, expected {expected_section})"
    detail = f"符号 {name} 位于 {placement.section}（{placement.size:,} B），期望 {expected_section}"
    if placement.nonzero_bytes:
        samples = ", ".join(f"+{off}=0x{val:02X}" for off, val in placement.nonzero_bytes)
        total = max(placement.total_nonzero, len(placement.nonzero_bytes))
        if total > len(placement.nonzero_bytes):
            samples += f" ...（共 {total} 个非零字节）"
        detail += f"；非零字节: {samples}"
    return summary, detail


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
    ap.add_argument("--build", required=True, help="idf.py 构建目录（含 <project>.bin、<project>.map 与 <project>.elf）")
    ap.add_argument("--project-name", default="rtk_main", help="工程名（默认 rtk_main，如 rtk_main_4m / rtk_main_8m）")
    ap.add_argument("--partitions", type=Path, default=ROOT / "partitions.csv", help="分区表路径")
    ap.add_argument("--min-flash-free", type=int, default=131072, help="Flash 最小剩余字节数（默认 128 KiB）")
    ap.add_argument("--min-iram-free", type=int, default=8192, help="IRAM 最小剩余字节数（默认 8 KiB，ADR-0017）")
    ap.add_argument("--min-dram-free", type=int, default=12288, help="静态 DRAM 最小剩余字节数（默认 12 KiB）")
    args = ap.parse_args(argv)

    build = Path(args.build)
    bin_path = build / f"{args.project_name}.bin"
    map_path = build / f"{args.project_name}.map"
    elf_path = build / f"{args.project_name}.elf"
    if (
        not bin_path.is_file()
        or not map_path.is_file()
        or not elf_path.is_file()
        or not args.partitions.is_file()
    ):
        print(
            f"ERROR: 缺少 {bin_path}、{map_path}、{elf_path} 或 {args.partitions}",
            file=sys.stderr,
        )
        return 2
    try:
        slot_bytes = parse_app_slot_bytes(args.partitions)
        regions = query_idf_size(map_path)
        app_placement = inspect_elf_symbol(elf_path, APP_CONTEXT_SYMBOL)
    except (RuntimeError, OSError, ValueError, ImportError) as exc:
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
    sym_summary, sym_failure = check_symbol_placement(app_placement)
    summary.append(sym_summary)
    if sym_failure is not None:
        failures.append(sym_failure)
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
