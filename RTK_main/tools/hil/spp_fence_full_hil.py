"""PHONE RFCOMM 围栏满槽测试。默认仅允许空设备。"""

import argparse
import json
import math
import socket
import struct
import time
import zlib
from pathlib import Path

MAGIC = bytes.fromhex("aa441814")


def check(ok, message):
    if not ok:
        raise ValueError(message)


def frame(cmd, kind, data):
    raw = MAGIC + struct.pack("<H6xH3xB2x", cmd, len(data), kind) + data
    return raw + struct.pack("<I", zlib.crc32(raw))


def request(sock, cmd, data=b"", kind=0):
    sock.sendall(frame(cmd, kind, data))
    end = time.monotonic() + 10
    buf = bytearray()
    while True:
        sock.settimeout(max(0.001, end - time.monotonic()))
        chunk = sock.recv(4096)
        if not chunk:
            raise EOFError("SPP disconnected")
        buf.extend(chunk)
        while len(buf) >= 20:
            if not buf.startswith(MAGIC):
                del buf[0]
                continue
            size = 24 + struct.unpack_from("<H", buf, 12)[0]
            if len(buf) < size:
                break
            raw = bytes(buf[:size])
            del buf[:size]
            check(zlib.crc32(raw[:-4]) == int.from_bytes(raw[-4:], "little"), "CRC")
            if raw[4:6] == struct.pack("<H", cmd) and raw[17] == kind + 1:
                return raw[20:-4]


def name(i):
    return struct.pack("16s", f"F40_{i}".encode())


def points(i):
    for j in range(40):
        angle = math.tau * j / 40
        yield 31.2 + i * 0.01 + 0.001 * math.cos(angle), 121.3 + 0.001 * math.sin(angle)


def dm(x):
    return int(x) * 100 + (x - int(x)) * 60


def payload(i):
    pts = list(points(i))
    if i == 9:
        pts.append(pts[0])
    return (
        name(i)
        + bytes([1, 0, 0, 0, 1, len(pts), 0, 0])
        + b"".join(struct.pack("<dd", dm(x), dm(y)) for x, y in pts)
    )


def verify(i, raw):
    check(
        len(raw) == 680
        and raw[:16] == name(i)
        and raw[21] == 40
        and raw[-16:] == raw[24:40],
        f"detail {i}",
    )
    errors = [
        abs(a - b)
        for pair, ref in zip(struct.iter_unpack("<dd", raw[24:-16]), points(i))
        for a, b in zip(pair, ref)
    ]
    check(all(e <= 2e-7 for e in errors), f"coordinates {i}")
    return max(errors)


def selftest():
    for i in range(10):
        data = payload(i)
        check(len(data) == (680 if i == 9 else 664), "length")
        packet = frame(97, 2, data)
        check(
            packet[:4] == MAGIC
            and zlib.crc32(packet) == 0x2144DF1C
            and packet[20:-4] == data,
            "frame",
        )
        decoded = bytearray(data[:24])
        decoded[21] = 40
        for (v,) in struct.iter_unpack("<d", data[24:]):
            check(v > 180, "dm")
            d, m = divmod(v, 100)
            decoded.extend(struct.pack("<d", d + m / 60))
        if i != 9:
            decoded.extend(decoded[24:40])
        verify(i, decoded)
    print("PASS")


def run(s, args, result):
    def listing():
        raw = request(s, 96)
        check(raw and len(raw) == 1 + 16 * raw[0], "list")
        return [raw[j : j + 16] for j in range(1, len(raw), 16)]

    def write(cmd, data, expected=b"\x01\x01"):
        resp = request(s, cmd, data, 2)
        check(resp == expected, f"{cmd:x} {data[:16]!r} response {resp.hex()}")

    def delete(key):
        write(98, key + bytes([0, 5]) + bytes(30))

    before = listing()
    result["before"] = [n.hex() for n in before]
    old = None
    if before:
        check(
            args.restore_single and args.cleanup and len(before) == 1,
            "requires empty device or verified backup",
        )
        old = args.restore_single.read_bytes()
        check(
            old[:16] == before[0]
            and len(old) == 40 + 16 * old[21]
            and old[-16:] == old[24:40]
            and request(s, 97, before[0]) == old,
            "backup mismatch",
        )
    keys = [name(i) for i in range(10)]
    check(not set(before).intersection(keys + [name(10)]), "name collision")
    attempted = []
    try:
        if old:
            delete(before[0])
        for i, key in enumerate(keys):
            attempted.append(key)
            write(97, payload(i))
            result["accepted"] = i + 1
        attempted.append(name(10))
        write(97, payload(10), b"\x02\x02")
        result["overflow"] = "0202"
        check(sorted(listing()) == sorted(keys), "full list")
        result["errors_deg"] = [
            verify(i, request(s, 97, key)) for i, key in enumerate(keys)
        ]
        print("FULL", result, flush=True)
        end = time.monotonic() + args.hold
        while (remaining := end - time.monotonic()) > 0:
            time.sleep(min(1, remaining))
            check(sorted(listing()) == sorted(keys), "hold list")
    finally:
        if args.cleanup:
            for key in listing():
                if key in attempted:
                    delete(key)
            if old and before[0] not in listing():
                write(97, old[:-16])
            check(
                listing() == before and (not old or request(s, 97, before[0]) == old),
                "restore",
            )
            result["restored"] = True


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--addr")
    p.add_argument("--local")
    p.add_argument("--channel", type=int, default=1)
    p.add_argument("--cleanup", action="store_true")
    p.add_argument("--hold", type=float, default=0)
    p.add_argument(
        "--restore-single",
        type=Path,
        help="仅限已核实槽 0、类型 0 的单条 0x61 应答负载备份，需 --cleanup",
    )
    p.add_argument("--json-out", type=Path)
    args = p.parse_args()
    if args.selftest:
        return selftest()
    if not args.addr:
        p.error("--addr required")
    result = {}
    try:
        with socket.socket(
            socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM
        ) as s:
            s.settimeout(12)
            if args.local:
                s.bind((args.local, 0))
            s.connect((args.addr, args.channel))
            run(s, args, result)
            result["status"] = "PASS"
    except Exception as exc:
        result.update(status="FAIL", error=str(exc))
        raise
    finally:
        if args.json_out:
            args.json_out.write_text(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
