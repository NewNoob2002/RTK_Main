#!/usr/bin/env python3
"""从 DEV 控制台导出 Flash coredump，并可用对应 ELF 解码。"""

import argparse
import base64
import binascii
from collections.abc import Iterable, Iterator
import hashlib
import math
from pathlib import Path
import re
import subprocess
import tempfile
import time

COMMAND = b"sys coredump dump\r"
BEGIN = re.compile(rb"===COREDUMP BEGIN size=([0-9]{1,5})===")
END = re.compile(rb"===COREDUMP END sha256=([0-9a-f]{64})===")
LOG = re.compile(
    rb"(?:\x1b\[[0-9;]*m)*(?:\[\s*\d+\.\d{3}\] |\[(?:trace|log|report)\] "
    rb"|[EWIDV] \(\d+\) |    (?:[0-9a-f]{4,}: |\(\+\d+ bytes not shown\)))"
)
MAX_DUMP_BYTES = 64 * 1024  # partitions.csv 的 coredump 分区大小。
CHUNK_BYTES = 192
MAX_LINE_BYTES = 4096  # 包括传输期间穿插的控制台日志。


def receive_dump(lines: Iterable[bytes]) -> bytes:
    """接收一个完整帧。每行独立解码，最终校验原始字节数和 SHA-256。"""
    expected = None
    data = bytearray()
    for line in lines:
        line = line.rstrip(b"\r\n")
        if line.startswith(b"ERR "):
            raise ValueError(line.decode("ascii", errors="replace"))
        if expected is None:
            begin = BEGIN.fullmatch(line)
            if begin is not None:
                expected = int(begin[1])
                if not 0 < expected <= MAX_DUMP_BYTES:
                    raise ValueError(f"invalid coredump size: {expected}")
            continue

        if not line or LOG.match(line):
            continue
        end = END.fullmatch(line)
        if end is not None:
            if len(data) != expected:
                raise ValueError(f"size mismatch: expected {expected}, got {len(data)}")
            if hashlib.sha256(data).hexdigest().encode("ascii") != end[1]:
                raise ValueError("SHA-256 mismatch")
            return bytes(data)
        if line.startswith(b"===COREDUMP"):
            raise ValueError("invalid coredump marker")

        length = min(CHUNK_BYTES, expected - len(data))
        if length == 0 or len(line) != 4 * ((length + 2) // 3):
            raise ValueError("unexpected base64 line length")
        try:
            chunk = base64.b64decode(line, validate=True)
        except binascii.Error as error:
            raise ValueError("invalid base64 line") from error
        if len(chunk) != length:
            raise ValueError("unexpected decoded chunk length")
        data.extend(chunk)

    raise TimeoutError("coredump start marker missing" if expected is None
                       else "coredump end marker missing")


def serial_lines(port, timeout: float) -> Iterator[bytes]:
    """保留单次串口读超时截断的行，整个传输共用一个截止时间。"""
    deadline = time.monotonic() + timeout
    pending = b""
    while time.monotonic() < deadline:
        chunks = port.read(min(port.in_waiting or 1, MAX_LINE_BYTES))
        *lines, pending = (pending + chunks).split(b"\n")
        for line in lines:
            if len(line) >= MAX_LINE_BYTES:
                raise ValueError("console line too long")
            yield line
        if len(pending) >= MAX_LINE_BYTES:
            raise ValueError("console line too long")


def write_dump(path: Path, data: bytes) -> None:
    """同目录原子替换，避免传输或写盘失败留下半个镜像。"""
    temp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as output:
            temp_path = Path(output.name)
            output.write(data)
        temp_path.replace(path)
    finally:
        if temp_path is not None:
            temp_path.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="串口设备路径")
    parser.add_argument("--baud", type=int, default=2_000_000, help="波特率，默认 2000000")
    parser.add_argument("--timeout", type=float, default=15.0, help="传输超时秒数，默认 15")
    parser.add_argument("--output", type=Path, default=Path("coredump.bin"), help="原始镜像文件")
    parser.add_argument("--elf", type=Path, help="与崩溃镜像匹配的 ELF，指定时调用 espcoredump.py")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0 or args.baud <= 0:
        parser.error("--timeout and --baud must be positive and finite")
    if args.elf is not None and args.elf.resolve() == args.output.resolve():
        parser.error("--elf and --output must be different files")

    try:
        import serial
    except ImportError:
        parser.exit(1, "pyserial is required. Activate ESP-IDF export.sh first.\n")

    try:
        with serial.Serial(baudrate=args.baud, timeout=min(args.timeout, 0.2),
                           write_timeout=args.timeout) as port:
            # 设置在 open 之前，避免主动触发带自动下载电路板子的复位。
            port.dtr = False
            port.rts = False
            port.port = args.port
            port.open()
            port.reset_input_buffer()
            if port.write(COMMAND) != len(COMMAND):
                raise OSError("incomplete console command write")
            data = receive_dump(serial_lines(port, args.timeout))
        write_dump(args.output, data)
        print(f"Saved {len(data)} bytes to {args.output}", flush=True)
        if args.elf is not None:
            subprocess.run(["espcoredump.py", "info_corefile", "--core", str(args.output),
                            "--core-format", "raw", str(args.elf)], check=True)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
