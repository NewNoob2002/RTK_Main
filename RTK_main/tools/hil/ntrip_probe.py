#!/usr/bin/env python3
"""PC 端 NTRIP 实网探测（G8 PointPerfect Flex 上板前置检查，不接触硬件）。

用途：用真实账户在 PC 上先确认认证、所在地区是否有数据、下发哪些 RTCM 报文，
把“账户/覆盖/协议”问题与“设备固件”问题分开。只用 Python 标准库。

凭据只从环境变量读取（默认 PP_NTRIP_USER / PP_NTRIP_PASS），不接受命令行明文，
输出里也只打印长度，避免进入 shell 历史与日志。
"""

import argparse
import base64
import datetime as dt
import json
import math
import os
import select
import socket
import ssl
import sys
import time

DEFAULT_HOST = "ppntrip.services.u-blox.com"
DEFAULT_MOUNT = "NEAR-RTCM"
# 设备侧限制（components/cellular/include/cellular/NtripTypes.hpp）：
# 用户名/密码/主机 64 B 含结尾 0；手机 0x12 字段 16 B（满 16 字符无结尾 0）；源表缓存挂载点 16 B。
DEV_CRED_MAX = 63
DEV_HOST_MAX = 63
PHONE_FIELD_MAX = 16
DEV_MOUNT_TABLE_MAX = 16
# PointPerfect 65 s 内收不到 GGA 会断开；设备允许 1–60 s。
CASTER_GGA_TIMEOUT_S = 65


def crc24q(data: bytes) -> int:
    """RTCM3 CRC-24Q（多项式 0x1864CFB）。"""
    crc = 0
    for b in data:
        crc ^= b << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc & 0xFFFFFF


def nmea_checksum(body: str) -> str:
    c = 0
    for ch in body:
        c ^= ord(ch)
    return f"{c:02X}"


def make_gga(lat: float, lon: float, alt: float, now: dt.datetime) -> bytes:
    """生成 fix=1、12 星、HDOP 1.0 的 GPGGA；caster 只用它选最近的数据源。"""
    def dm(v: float, deg_width: int) -> tuple[str, float]:
        a = abs(v)
        d = int(a)
        m = (a - d) * 60.0
        return f"{d:0{deg_width}d}{m:08.5f}", a

    lat_s, _ = dm(lat, 2)
    lon_s, _ = dm(lon, 3)
    body = (f"GPGGA,{now:%H%M%S}.00,{lat_s},{'N' if lat >= 0 else 'S'},"
            f"{lon_s},{'E' if lon >= 0 else 'W'},1,12,1.0,{alt:.1f},M,0.0,M,,")
    return f"${body}*{nmea_checksum(body)}\r\n".encode()


def ecef_to_llh(x: float, y: float, z: float) -> tuple[float, float, float]:
    """WGS84 ECEF→经纬高（迭代法，精度远超本工具需要）。"""
    a = 6378137.0
    f = 1 / 298.257223563
    e2 = f * (2 - f)
    lon = math.atan2(y, x)
    p = math.hypot(x, y)
    lat = math.atan2(z, p * (1 - e2))
    h = 0.0
    for _ in range(8):
        n = a / math.sqrt(1 - e2 * math.sin(lat) ** 2)
        h = p / math.cos(lat) - n
        lat = math.atan2(z, p * (1 - e2 * n / (n + h)))
    return math.degrees(lat), math.degrees(lon), h


def haversine_km(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    r = 6371.0
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp, dl = p2 - p1, math.radians(lon2 - lon1)
    h = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * r * math.asin(math.sqrt(h))


def bits(buf: bytes, pos: int, n: int, signed: bool = False) -> int:
    v = 0
    for i in range(pos, pos + n):
        v = (v << 1) | ((buf[i >> 3] >> (7 - (i & 7))) & 1)
    if signed and v & (1 << (n - 1)):
        v -= 1 << n
    return v


class RtcmScanner:
    """从任意切分的字节流中提取 RTCM3 帧，统计类型、字节、CRC 错误与 1005/1006 位置。"""

    def __init__(self) -> None:
        self.buf = bytearray()
        self.types: dict[int, dict] = {}
        self.crc_errors = 0
        self.junk_bytes = 0
        self.frames = 0
        self.station: dict | None = None
        self.first_frame_t: float | None = None

    def feed(self, data: bytes, t: float) -> None:
        self.buf += data
        while True:
            i = self.buf.find(0xD3)
            if i < 0:
                self.junk_bytes += len(self.buf)
                self.buf.clear()
                return
            if i:
                self.junk_bytes += i
                del self.buf[:i]
            if len(self.buf) < 3:
                return
            length = ((self.buf[1] & 0x03) << 8) | self.buf[2]
            if self.buf[1] & 0xFC:
                # 保留位非 0，不是帧头，跳过这个 0xD3。
                self.junk_bytes += 1
                del self.buf[:1]
                continue
            total = 3 + length + 3
            if len(self.buf) < total:
                return
            frame = bytes(self.buf[:total])
            if crc24q(frame[:-3]) != int.from_bytes(frame[-3:], "big"):
                self.crc_errors += 1
                del self.buf[:1]
                continue
            del self.buf[:total]
            self._frame(frame[3:-3], t)

    def _frame(self, payload: bytes, t: float) -> None:
        if len(payload) < 2:
            return
        mtype = bits(payload, 0, 12)
        self.frames += 1
        if self.first_frame_t is None:
            self.first_frame_t = t
        st = self.types.setdefault(mtype, {"count": 0, "bytes": 0, "first": t, "last": t})
        st["count"] += 1
        st["bytes"] += len(payload) + 6
        st["last"] = t
        if mtype in (1005, 1006) and len(payload) >= 19:
            sid = bits(payload, 12, 12)
            x = bits(payload, 34, 38, True) * 1e-4
            y = bits(payload, 74, 38, True) * 1e-4
            z = bits(payload, 114, 38, True) * 1e-4
            lat, lon, h = ecef_to_llh(x, y, z)
            self.station = {"msg": mtype, "id": sid, "lat": lat, "lon": lon, "h": h}


def build_request(host: str, port: int, mount: str, user: str, pw: str, rev2: bool) -> bytes:
    auth = base64.b64encode(f"{user}:{pw}".encode()).decode()
    lines = [f"GET /{mount} HTTP/1.{1 if rev2 else 0}",
             f"Host: {host}:{port}" if port not in (80, 443) else f"Host: {host}",
             "User-Agent: NTRIP RTK_Main-ntrip_probe/1.0",
             f"Authorization: Basic {auth}"]
    if rev2:
        lines += ["Ntrip-Version: Ntrip/2.0", "Connection: close"]
    return ("\r\n".join(lines) + "\r\n\r\n").encode()


class Chunked:
    """HTTP chunked 解码（NTRIP Rev2 下发数据可能分块）。"""

    def __init__(self) -> None:
        self.buf = bytearray()
        self.left = 0
        self.state = "size"

    def feed(self, data: bytes) -> bytes:
        self.buf += data
        out = bytearray()
        while True:
            if self.state == "size":
                i = self.buf.find(b"\r\n")
                if i < 0:
                    return bytes(out)
                size_s = self.buf[:i].split(b";")[0].strip()
                del self.buf[:i + 2]
                self.left = int(size_s or b"0", 16)
                self.state = "data" if self.left else "end"
            elif self.state == "data":
                n = min(self.left, len(self.buf))
                out += self.buf[:n]
                del self.buf[:n]
                self.left -= n
                if self.left:
                    return bytes(out)
                self.state = "crlf"
            elif self.state == "crlf":
                if len(self.buf) < 2:
                    return bytes(out)
                del self.buf[:2]
                self.state = "size"
            else:
                return bytes(out)


def connect(host: str, port: int, use_tls: bool, insecure: bool, timeout: float) -> socket.socket:
    raw = socket.create_connection((host, port), timeout=timeout)
    if not use_tls:
        return raw
    ctx = ssl.create_default_context()
    if insecure:
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
    return ctx.wrap_socket(raw, server_hostname=host)


def read_header(sock: socket.socket, timeout: float) -> tuple[str, dict, bytes]:
    sock.settimeout(timeout)
    buf = b""
    while b"\r\n\r\n" not in buf and not buf.startswith(b"ICY 200 OK\r\n"):
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf += chunk
        if len(buf) > 16384:
            break
    if buf.startswith(b"ICY 200 OK\r\n") and b"\r\n\r\n" not in buf[:64]:
        return "ICY 200 OK", {}, buf[len(b"ICY 200 OK\r\n"):]
    head, _, rest = buf.partition(b"\r\n\r\n")
    lines = head.decode(errors="replace").split("\r\n")
    hdrs = {}
    for ln in lines[1:]:
        k, _, v = ln.partition(":")
        hdrs[k.strip().lower()] = v.strip()
    return lines[0] if lines else "", hdrs, rest


def probe(args: argparse.Namespace, user: str, pw: str) -> dict:
    res: dict = {"host": args.host, "port": args.port, "tls": args.tls, "mount": args.mount,
                 "rev2": args.rev2, "verdict": "FAIL", "notes": []}
    t0 = time.monotonic()
    sock = connect(args.host, args.port, args.tls, args.insecure, args.timeout)
    if isinstance(sock, ssl.SSLSocket):
        cipher = sock.cipher()
        res["tls_version"] = sock.version()
        res["tls_cipher"] = cipher[0] if cipher else None
    sock.sendall(build_request(args.host, args.port, args.mount, user, pw, args.rev2))
    status, hdrs, rest = read_header(sock, args.timeout)
    res["status_line"] = status
    res["connect_s"] = round(time.monotonic() - t0, 3)
    if "200" not in status:
        res["notes"].append("caster 未返回 200（401/403 为凭据问题，404 为挂载点不存在）")
        sock.close()
        return res
    chunked = hdrs.get("transfer-encoding", "").lower() == "chunked"
    res["chunked"] = chunked
    dec = Chunked() if chunked else None
    sc = RtcmScanner()
    # 应答后立即上报一次位置：NEAR-* 挂载点按 GGA 选最近数据源，收到前不下发。
    sock.sendall(make_gga(args.lat, args.lon, args.alt, dt.datetime.now(dt.UTC)))
    last_gga = time.monotonic()
    gga_sent = 1
    total = 0
    start = time.monotonic()
    if rest:
        data = dec.feed(rest) if dec else rest
        total += len(data)
        sc.feed(data, 0.0)
    closed_by_peer = False
    while time.monotonic() - start < args.duration:
        now = time.monotonic()
        if args.gga_interval and now - last_gga >= args.gga_interval:
            sock.sendall(make_gga(args.lat, args.lon, args.alt, dt.datetime.now(dt.UTC)))
            last_gga = now
            gga_sent += 1
        r, _, _ = select.select([sock], [], [], 0.5)
        if not r and not (isinstance(sock, ssl.SSLSocket) and sock.pending()):
            continue
        try:
            data = sock.recv(8192)
        except (TimeoutError, ssl.SSLWantReadError):
            continue
        if not data:
            closed_by_peer = True
            break
        if dec:
            data = dec.feed(data)
        total += len(data)
        sc.feed(data, time.monotonic() - start)
    elapsed = time.monotonic() - start
    sock.close()

    res.update({
        "duration_s": round(elapsed, 1),
        "closed_by_peer": closed_by_peer,
        "gga_sent": gga_sent,
        "bytes": total,
        "avg_Bps": round(total / elapsed, 1) if elapsed else 0,
        "frames": sc.frames,
        "crc_errors": sc.crc_errors,
        "junk_bytes": sc.junk_bytes,
        "first_frame_s": None if sc.first_frame_t is None else round(sc.first_frame_t, 2),
        "types": {
            str(k): {
                "count": v["count"],
                "bytes": v["bytes"],
                "period_s": round((v["last"] - v["first"]) / (v["count"] - 1), 2) if v["count"] > 1 else None,
            } for k, v in sorted(sc.types.items())
        },
        "station": sc.station,
    })
    if sc.station:
        res["station"]["dist_km"] = round(haversine_km(args.lat, args.lon, sc.station["lat"], sc.station["lon"]), 2)
    msm = [k for k in sc.types if 1071 <= k <= 1137]
    ok = sc.frames > 0 and sc.crc_errors == 0 and bool(msm) and sc.station is not None
    if closed_by_peer:
        res["notes"].append("caster 在时长内主动断开（GGA 缺失/超出覆盖范围/并发超限）")
    if sc.frames == 0:
        res["notes"].append("已认证但无数据：多为 GGA 位置不在服务覆盖内")
    if not msm:
        res["notes"].append("未见 MSM 观测报文（1071–1137），接收机无法做 RTK")
    if sc.station is None:
        res["notes"].append("未见 1005/1006 参考站坐标")
    res["verdict"] = "PASS" if ok and not closed_by_peer else "FAIL"
    return res


def cred_report(user: str, pw: str, host: str, mount: str) -> list[str]:
    """按设备各入口的字段宽度检查长度；只报告长度，不输出内容。"""
    out = [f"user_len={len(user)} pass_len={len(pw)} host_len={len(host)} mount_len={len(mount)}"]
    for name, v in (("user", user), ("pass", pw)):
        if len(v) > DEV_CRED_MAX:
            out.append(f"FAIL {name} 超过设备上限 {DEV_CRED_MAX} 字符")
        elif len(v) > PHONE_FIELD_MAX:
            out.append(f"WARN {name} 超过手机 0x12 字段 {PHONE_FIELD_MAX} 字符，只能经 Web/控制台/MQTT 设置")
    if len(host) > DEV_HOST_MAX:
        out.append(f"FAIL host 超过设备上限 {DEV_HOST_MAX} 字符")
    if len(mount) > PHONE_FIELD_MAX:
        out.append(f"WARN mount 超过手机 0x12 字段 {PHONE_FIELD_MAX} 字符")
    return out


def fetch_sourcetable(args: argparse.Namespace) -> list[str]:
    sock = connect(args.host, args.port, args.tls, args.insecure, args.timeout)
    req = (f"GET / HTTP/1.1\r\nHost: {args.host}\r\nNtrip-Version: Ntrip/2.0\r\n"
           "User-Agent: NTRIP RTK_Main-ntrip_probe/1.0\r\nConnection: close\r\n\r\n")
    sock.sendall(req.encode())
    sock.settimeout(args.timeout)
    buf = b""
    while True:
        try:
            c = sock.recv(4096)
        except TimeoutError:
            break
        if not c:
            break
        buf += c
    sock.close()
    rows = []
    for ln in buf.decode(errors="replace").splitlines():
        if ln.startswith("STR;"):
            name = ln[4:].split(";", 1)[0]
            fmt = ln.split(";")[3] if ln.count(";") > 3 else "?"
            flag = "" if len(name) <= DEV_MOUNT_TABLE_MAX else f"  (>{DEV_MOUNT_TABLE_MAX} 字符，设备源表缓存会跳过)"
            rows.append(f"{name:20s} {fmt}{flag}")
    return rows


def selftest() -> int:
    assert crc24q(b"123456789") == 0xCDE703
    g = make_gga(35.6812345, 139.7671234, 40.0, dt.datetime(2026, 1, 1, 1, 2, 3, tzinfo=dt.UTC))
    assert g.startswith(b"$GPGGA,010203.00,3540.87407,N,13946.02740,E,1,12,1.0,40.0,M"), g
    body = g[1:g.index(b"*")].decode()
    assert g[g.index(b"*") + 1:g.index(b"*") + 3].decode() == nmea_checksum(body)
    # 1005：站号 7，ECEF 取东京附近一点，编码后再解出。
    x, y, z = -3959786.0, 3352557.0, 3697085.0
    bitsbuf = [(1005, 12), (7, 12), (0, 6), (1, 1), (0, 1), (0, 1), (0, 1)]
    bitsbuf += [(round(x * 1e4) & ((1 << 38) - 1), 38), (0, 2)]
    bitsbuf += [(round(y * 1e4) & ((1 << 38) - 1), 38), (0, 2)]
    bitsbuf += [(round(z * 1e4) & ((1 << 38) - 1), 38)]
    v, n = 0, 0
    for val, w in bitsbuf:
        v, n = (v << w) | val, n + w
    pad = (-n) % 8
    payload = (v << pad).to_bytes((n + pad) // 8, "big")
    head = bytes([0xD3, (len(payload) >> 8) & 3, len(payload) & 0xFF]) + payload
    frame = head + crc24q(head).to_bytes(3, "big")
    sc = RtcmScanner()
    # 前置垃圾 + 逐字节喂入，覆盖任意切分。
    for b in b"\x00\xd3\x10" + frame + frame[:5]:
        sc.feed(bytes([b]), 1.0)
    assert sc.frames == 1 and sc.crc_errors == 0, (sc.frames, sc.crc_errors)
    assert sc.station and sc.station["id"] == 7
    lat, lon, _ = ecef_to_llh(x, y, z)
    assert abs(sc.station["lat"] - lat) < 1e-6 and abs(sc.station["lon"] - lon) < 1e-6
    ck = Chunked()
    assert ck.feed(b"3\r\nabc\r\n") + ck.feed(b"2\r\nde\r\n0\r\n\r\n") == b"abcde"
    print("selftest PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=DEFAULT_HOST)
    ap.add_argument("--port", type=int, help="默认明文 2101，--tls 时 2102")
    ap.add_argument("--tls", action="store_true", help="TLS 连接（系统根证书校验）")
    ap.add_argument("--insecure", action="store_true", help="TLS 不校验证书（仅排障）")
    ap.add_argument("--mount", default=DEFAULT_MOUNT)
    ap.add_argument("--rev2", action="store_true", help="NTRIP Rev2 请求头")
    ap.add_argument("--lat", type=float, help="GGA 纬度（度，北正）")
    ap.add_argument("--lon", type=float, help="GGA 经度（度，东正）")
    ap.add_argument("--alt", type=float, default=50.0)
    ap.add_argument("--gga-interval", type=int, default=10, help="秒；0 只发一次（验证 caster 超时断开）")
    ap.add_argument("--duration", type=float, default=90.0, help="秒；PointPerfect 按连接时长计费，默认 90 s")
    ap.add_argument("--timeout", type=float, default=15.0)
    ap.add_argument("--user-env", default="PP_NTRIP_USER")
    ap.add_argument("--pass-env", default="PP_NTRIP_PASS")
    ap.add_argument("--sourcetable", action="store_true", help="只拉源表（无需凭据、不计费）")
    ap.add_argument("--json-out")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if args.port is None:
        args.port = 2102 if args.tls else 2101
    if args.sourcetable:
        for row in fetch_sourcetable(args):
            print(row)
        return 0
    user, pw = os.environ.get(args.user_env, ""), os.environ.get(args.pass_env, "")
    if not user or not pw:
        print(f"缺少凭据：请设置环境变量 {args.user_env} / {args.pass_env}", file=sys.stderr)
        return 2
    if args.lat is None or args.lon is None:
        print("需要 --lat/--lon（测试地点的大致位置，用于 GGA 选站）", file=sys.stderr)
        return 2
    if args.gga_interval > 60:
        print("WARN --gga-interval 大于设备上限 60 s", file=sys.stderr)
    for ln in cred_report(user, pw, args.host, args.mount):
        print(ln)
    try:
        res = probe(args, user, pw)
    except (OSError, ssl.SSLError) as e:
        res = {"verdict": "FAIL", "error": f"{type(e).__name__}: {e}"}
    print(json.dumps(res, ensure_ascii=False, indent=2))
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(res, f, ensure_ascii=False, indent=2)
    return 0 if res.get("verdict") == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
