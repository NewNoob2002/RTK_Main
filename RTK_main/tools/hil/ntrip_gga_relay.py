#!/usr/bin/env python3
"""NTRIP GGA 改写中继（G8 PointPerfect Flex，覆盖区外验证数据链路用）。

设备 → 本中继（明文 NTRIP）→ 上游 caster（可选 TLS）。上游下发的字节原样转发给设备；
设备上报的 GGA 把经纬度替换为覆盖区内的目标位置（保留时间、解状态、星数等），重算校验和。
认证头原样透传，中继不保存任何凭据。

只用于数据链路验证：参考站离设备真实位置很远，接收机拿不到有效 RTK 固定解。
"""

import argparse
import datetime as dt
import pathlib
import socket
import ssl
import sys
import threading
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from ntrip_probe import RtcmScanner, make_gga, nmea_checksum

DEFAULT_UPSTREAM = "ppntrip.services.u-blox.com"


def log(msg: str) -> None:
    print(f"{dt.datetime.now():%H:%M:%S} {msg}", flush=True)


def fmt_lat(v: float) -> tuple[str, str]:
    a = abs(v)
    d = int(a)
    return f"{d:02d}{(a - d) * 60:08.5f}", "N" if v >= 0 else "S"


def fmt_lon(v: float) -> tuple[str, str]:
    a = abs(v)
    d = int(a)
    return f"{d:03d}{(a - d) * 60:08.5f}", "E" if v >= 0 else "W"


def parse_dm(v: str, hemi: str, deg_width: int) -> float | None:
    try:
        d = int(v[:deg_width])
        m = float(v[deg_width:])
    except ValueError:
        return None
    x = d + m / 60.0
    return -x if hemi in ("S", "W") else x


def rewrite_gga(line: bytes, lat: float, lon: float) -> tuple[bytes, tuple[float, float] | None]:
    """把一行 xxGGA 的经纬度换成目标位置；非 GGA 或格式不对时原样返回。"""
    text = line.decode("ascii", errors="replace").strip()
    if not (text.startswith("$") and text[3:6] == "GGA"):
        return line, None
    body = text[1:].split("*", 1)[0]
    f = body.split(",")
    if len(f) < 10:
        return line, None
    orig = None
    if f[2] and f[4]:
        la = parse_dm(f[2], f[3], 2)
        lo = parse_dm(f[4], f[5], 3)
        if la is not None and lo is not None:
            orig = (la, lo)
    f[2], f[3] = fmt_lat(lat)
    f[4], f[5] = fmt_lon(lon)
    if f[6] in ("", "0"):
        # 无解 GGA 也改写位置并标为单点解，避免 caster 因无效位置不下发。
        f[6] = "1"
    body = ",".join(f)
    return f"${body}*{nmea_checksum(body)}\r\n".encode(), orig


class Session:
    def __init__(self, cli: socket.socket, addr: tuple, args: argparse.Namespace, sid: int) -> None:
        self.cli = cli
        self.addr = addr
        self.args = args
        self.sid = sid
        self.down = 0
        self.up_gga = 0
        self.last_orig: tuple[float, float] | None = None
        self.scan = RtcmScanner()
        self.t0 = time.monotonic()
        self.done = threading.Event()
        self.injected = 0
        self.last_inject = 0.0
        # 连接建立时视为刚收到过 GGA，给设备一个注入间隔的时间先自己上报。
        self.last_dev_gga = time.monotonic()

    def tag(self) -> str:
        return f"[s{self.sid} {self.addr[0]}:{self.addr[1]}]"

    def run(self) -> None:
        try:
            self._run()
        except (OSError, ssl.SSLError) as e:
            log(f"{self.tag()} error {type(e).__name__}: {e}")
        finally:
            self.done.set()
            for s in (self.cli,):
                try:
                    s.close()
                except OSError:
                    pass
            log(f"{self.tag()} closed after {time.monotonic() - self.t0:.1f}s down={self.down}B "
                f"frames={self.scan.frames} crc_err={self.scan.crc_errors} gga={self.up_gga} "
                f"types={sorted(self.scan.types)}")

    def _read_request(self) -> bytes:
        self.cli.settimeout(15)
        buf = b""
        while b"\r\n\r\n" not in buf:
            c = self.cli.recv(4096)
            if not c:
                raise OSError("client closed before request")
            buf += c
            if len(buf) > 8192:
                raise OSError("request header too large")
        return buf

    def _run(self) -> None:
        req = self._read_request()
        head, _, rest = req.partition(b"\r\n\r\n")
        lines = head.split(b"\r\n")
        log(f"{self.tag()} {lines[0].decode(errors='replace')}")
        # 改写 Host 头指向上游；其余头（含 Authorization、Ntrip-Version）原样透传。
        out = [lines[0]]
        for ln in lines[1:]:
            if ln.lower().startswith(b"host:"):
                continue
            out.append(ln)
        out.insert(1, f"Host: {self.args.upstream}:{self.args.upstream_port}".encode())
        up = socket.create_connection((self.args.upstream, self.args.upstream_port), timeout=15)
        if self.args.upstream_tls:
            up = ssl.create_default_context().wrap_socket(up, server_hostname=self.args.upstream)
        up.sendall(b"\r\n".join(out) + b"\r\n\r\n")
        t = threading.Thread(target=self._uplink, args=(up, rest), daemon=True)
        t.start()
        self._downlink(up)
        try:
            up.close()
        except OSError:
            pass

    def _downlink(self, up: socket.socket) -> None:
        up.settimeout(1.0)
        hdr_done = False
        hbuf = b""
        last_stat = time.monotonic()
        while not self.done.is_set():
            try:
                data = up.recv(8192)
            except (TimeoutError, ssl.SSLWantReadError):
                data = None
            if data == b"":
                log(f"{self.tag()} upstream closed")
                return
            if data:
                self.cli.sendall(data)
                self.down += len(data)
                if not hdr_done:
                    hbuf += data
                    if hbuf.startswith(b"ICY 200 OK\r\n") or b"\r\n\r\n" in hbuf:
                        status = hbuf.split(b"\r\n", 1)[0].decode(errors="replace")
                        log(f"{self.tag()} upstream: {status}")
                        hdr_done = True
                        body = hbuf.split(b"\r\n\r\n", 1)[1] if b"\r\n\r\n" in hbuf else hbuf[12:]
                        # chunked 时统计会有少量误判，只影响日志，不影响转发。
                        self.scan.feed(body, time.monotonic() - self.t0)
                else:
                    self.scan.feed(data, time.monotonic() - self.t0)
            self._maybe_inject(up)
            if time.monotonic() - last_stat >= self.args.stat_interval:
                last_stat = time.monotonic()
                o = self.last_orig
                pos = f"{o[0]:.5f},{o[1]:.5f}" if o else "none"
                log(f"{self.tag()} down={self.down}B frames={self.scan.frames} "
                    f"crc_err={self.scan.crc_errors} gga={self.up_gga} inj={self.injected} dev_pos={pos}")

    def _maybe_inject(self, up: socket.socket) -> None:
        """设备长时间不报 GGA（室内无定位时固件不上报）时代发目标位置，只用于室内链路验证。"""
        iv = self.args.inject_gga
        if not iv:
            return
        now = time.monotonic()
        if now - self.last_dev_gga < iv or now - self.last_inject < iv:
            return
        self.last_inject = now
        up.sendall(make_gga(self.args.lat, self.args.lon, 50.0, dt.datetime.now(dt.UTC)))
        self.injected += 1
        if self.injected == 1:
            log(f"{self.tag()} device silent, injecting GGA every {iv}s")

    def _uplink(self, up: socket.socket, initial: bytes) -> None:
        buf = bytearray(initial)
        self.cli.settimeout(1.0)
        try:
            while not self.done.is_set():
                while True:
                    i = buf.find(b"\n")
                    if i < 0:
                        break
                    line = bytes(buf[:i + 1])
                    del buf[:i + 1]
                    new, orig = rewrite_gga(line, self.args.lat, self.args.lon)
                    if new is not line:
                        self.up_gga += 1
                        self.last_dev_gga = time.monotonic()
                        if orig:
                            self.last_orig = orig
                        if self.up_gga == 1:
                            log(f"{self.tag()} first GGA in : {line.strip().decode(errors='replace')}")
                            log(f"{self.tag()} first GGA out: {new.strip().decode()}")
                    up.sendall(new)
                if len(buf) > 512:
                    # 不是行协议的上行数据直接透传。
                    up.sendall(bytes(buf))
                    buf.clear()
                try:
                    c = self.cli.recv(4096)
                except TimeoutError:
                    continue
                if not c:
                    log(f"{self.tag()} client closed")
                    self.done.set()
                    return
                buf += c
        except OSError as e:
            if not self.done.is_set():
                log(f"{self.tag()} uplink {type(e).__name__}: {e}")
            self.done.set()


def selftest() -> int:
    line = b"$GNGGA,081233.20,3113.82496,N,12128.42206,E,4,30,0.6,12.3,M,9.8,M,1.0,0000*00\r\n"
    new, orig = rewrite_gga(line, 25.03, 121.56)
    assert orig and abs(orig[0] - 31.230416) < 1e-5 and abs(orig[1] - 121.473701) < 1e-5, orig
    s = new.decode().strip()
    assert s.startswith("$GNGGA,081233.20,2501.80000,N,12133.60000,E,4,30,0.6,12.3,M"), s
    body = s[1:s.index("*")]
    assert s[-2:] == nmea_checksum(body)
    nofix = b"$GPGGA,000001.00,,,,,0,00,99.9,,M,,M,,*66\r\n"
    new2, orig2 = rewrite_gga(nofix, 25.03, 121.56)
    assert orig2 is None and b",1,00," in new2, new2
    other = b"$GPRMC,1,2,3*00\r\n"
    assert rewrite_gga(other, 0, 0)[0] is other
    print("selftest PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--listen", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=2101)
    ap.add_argument("--upstream", default=DEFAULT_UPSTREAM)
    ap.add_argument("--upstream-port", type=int, default=2102)
    ap.add_argument("--no-upstream-tls", dest="upstream_tls", action="store_false")
    ap.add_argument("--lat", type=float, help="改写后的纬度（覆盖区内）")
    ap.add_argument("--lon", type=float, help="改写后的经度（覆盖区内）")
    ap.add_argument("--stat-interval", type=float, default=10.0)
    ap.add_argument("--inject-gga", type=float, default=0.0,
                    help="设备超过该秒数未报 GGA 时由中继代发目标位置 GGA（0 关闭，室内链路验证用）")
    ap.add_argument("--max-sessions", type=int, default=2, help="并发上限，防止异常重连耗尽额度")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if args.lat is None or args.lon is None:
        ap.error("需要 --lat/--lon")
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.listen, args.port))
    srv.listen(4)
    log(f"relay {args.listen}:{args.port} -> {args.upstream}:{args.upstream_port} "
        f"tls={args.upstream_tls} gga->({args.lat},{args.lon})")
    sessions: list[Session] = []
    sid = 0
    while True:
        cli, addr = srv.accept()
        sessions = [s for s in sessions if not s.done.is_set()]
        if len(sessions) >= args.max_sessions:
            log(f"reject {addr[0]}:{addr[1]}: {len(sessions)} sessions active")
            cli.close()
            continue
        sid += 1
        s = Session(cli, addr, args, sid)
        sessions.append(s)
        threading.Thread(target=s.run, daemon=True).start()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
