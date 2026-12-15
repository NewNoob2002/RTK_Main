#!/usr/bin/env python3
"""室外 HIL 蓝牙 SPP 记录脚本（方案 A：C5 / F1-F3 / B5）。

零外部依赖（Linux BlueZ RFCOMM），扮演 PHONE 角色连接 P2 经典蓝牙 SPP：
  1. 自动发送 0x04 (interval=1) 订阅 1 Hz 原始 GGA 语句；
  2. 流式分拣协议帧（AA 44 18 14 + CRC32）与 NMEA 语句，带宿主 UTC 毫秒 + 单调毫秒时间戳落盘；
  3. 实时解析 GGA 定位质量/卫星数/经纬度并输出到终端；断线自动重连并续订。

用法示例（Linux 笔记本，需先与设备完成蓝牙配对）：
  python3 RTK_main/tools/hil/bt_outdoor_hil.py 0C:DC:7E:1C:85:EE --out ./outdoor-hil-logs
"""
import argparse
import csv
import datetime
import os
import socket
import struct
import sys
import time
import zlib

HDR = b"\xAA\x44\x18\x14"
CMD_GGA = 0x04
T_SET = 0x02


def build_frame(cmd: int, typ: int, interval: int = 0, payload: bytes = b"") -> bytes:
    header = (
        HDR
        + struct.pack("<H", cmd)
        + b"\x00" * 6
        + struct.pack("<H", len(payload))
        + b"\x00\x00"
        + bytes([0x00, typ, 0x00, interval & 0xFF])
        + payload
    )
    crc = zlib.crc32(header) & 0xFFFFFFFF
    return header + struct.pack("<I", crc)


def utc_ms() -> str:
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def nmea_to_deg(val: str, hemi: str) -> str:
    if not val or "." not in val:
        return ""
    dot = val.index(".")
    deg_len = dot - 2
    if deg_len <= 0:
        return ""
    try:
        deg = int(val[:deg_len])
        minutes = float(val[deg_len:])
        res = deg + minutes / 60.0
        if hemi in ("S", "W"):
            res = -res
        return f"{res:.8f}"
    except ValueError:
        return ""


def parse_gga(line: str) -> dict:
    body = line.split("*", 1)[0]
    parts = body.split(",")
    if len(parts) < 10:
        return {"gga_utc": "", "quality": "", "sats": "", "lat": "", "lon": ""}
    return {
        "gga_utc": parts[1],
        "lat": nmea_to_deg(parts[2], parts[3]),
        "lon": nmea_to_deg(parts[4], parts[5]),
        "quality": parts[6],
        "sats": parts[7],
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="RTK_main outdoor HIL Bluetooth SPP logger")
    ap.add_argument("mac", help="P2 Bluetooth MAC, e.g. 0C:DC:7E:1C:85:EE")
    ap.add_argument("--channel", type=int, default=1, help="RFCOMM channel (default: 1)")
    ap.add_argument("--interval", type=int, default=1, help="0x04 GGA subscription interval (default: 1)")
    ap.add_argument("--out", default="outdoor-hil-logs", help="Output directory")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    gga_path = os.path.join(args.out, "gga.csv")
    frm_path = os.path.join(args.out, "frames.csv")

    gga_new = not os.path.exists(gga_path)
    frm_new = not os.path.exists(frm_path)
    gga_f = open(gga_path, "a", newline="", encoding="utf-8")
    frm_f = open(frm_path, "a", newline="", encoding="utf-8")
    gga_w = csv.writer(gga_f)
    frm_w = csv.writer(frm_f)
    if gga_new:
        gga_w.writerow(["host_utc_ms", "host_mono_ms", "gga_utc", "quality", "sats", "lat", "lon", "raw_nmea"])
    if frm_new:
        frm_w.writerow(["host_utc_ms", "host_mono_ms", "cmd_hex", "type", "payload_len", "payload_hex"])

    print(f"[INFO] Logging to {args.out}/ (mac={args.mac}, ch={args.channel}, interval={args.interval})")
    print("[INFO] Press Ctrl+C to stop.")

    try:
        while True:
            sock = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
            sock.settimeout(5.0)
            try:
                print(f"[{utc_ms()}] Connecting to {args.mac} ch={args.channel} ...")
                sock.connect((args.mac, args.channel))
                sock.settimeout(0.5)
                print(f"[{utc_ms()}] Connected. Subscribing GGA (0x04, interval={args.interval}) ...")
                sock.sendall(build_frame(CMD_GGA, T_SET, interval=args.interval))
                buf = bytearray()
                while True:
                    try:
                        chunk = sock.recv(4096)
                    except socket.timeout:
                        continue
                    if not chunk:
                        print(f"[{utc_ms()}] Peer closed connection.")
                        break
                    t_utc = utc_ms()
                    t_mono = f"{time.monotonic() * 1000.0:.1f}"
                    buf += chunk
                    while buf:
                        if buf[0] == 0xAA:
                            if len(buf) < 20:
                                if HDR.startswith(bytes(buf[:4])):
                                    break
                            elif bytes(buf[:4]) == HDR:
                                plen = struct.unpack_from("<H", buf, 12)[0]
                                if len(buf) < 24 + plen:
                                    break
                                crc = struct.unpack_from("<I", buf, 20 + plen)[0]
                                if (zlib.crc32(bytes(buf[: 20 + plen])) & 0xFFFFFFFF) == crc:
                                    cmd = struct.unpack_from("<H", buf, 4)[0]
                                    typ = buf[17]
                                    payload = bytes(buf[20 : 20 + plen])
                                    frm_w.writerow([t_utc, t_mono, f"0x{cmd:04X}", typ, plen, payload.hex()])
                                    frm_f.flush()
                                    print(f"[{t_utc}] FRAME cmd=0x{cmd:04X} type={typ} len={plen} hex={payload.hex()[:48]}")
                                    del buf[: 24 + plen]
                                    continue
                            del buf[:1]
                        elif buf[0] in (0x24, 0x23):
                            eol = buf.find(b"\r\n")
                            if eol < 0:
                                if len(buf) > 8192:
                                    del buf[:]
                                break
                            raw = bytes(buf[:eol]).decode("ascii", "replace")
                            del buf[: eol + 2]
                            if "GGA" in raw:
                                g = parse_gga(raw)
                                gga_w.writerow([t_utc, t_mono, g["gga_utc"], g["quality"], g["sats"], g["lat"], g["lon"], raw])
                                gga_f.flush()
                                print(f"[{t_utc}] GGA q={g['quality']} sats={g['sats']} lat={g['lat']} lon={g['lon']}")
                        else:
                            del buf[:1]
            except OSError as exc:
                print(f"[{utc_ms()}] BT error: {exc}; retrying in 3 s ...")
                time.sleep(3.0)
            finally:
                try:
                    sock.close()
                except OSError:
                    pass
    except KeyboardInterrupt:
        print("\n[INFO] Stopped by user.")
    finally:
        gga_f.close()
        frm_f.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
