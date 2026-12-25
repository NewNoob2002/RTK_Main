#!/usr/bin/env python3
"""RTK Cert Lab: NTRIP (mock + upstream Caster relay) & HTTP(S) CA validation servers + admin API."""

import asyncio
import base64
import collections
import datetime
import hashlib
import hmac
import json
import os
import re
import secrets
import signal
import ssl
import subprocess
import tempfile
import time
from pathlib import Path

import diag

BASE_DIR = Path(os.environ.get("CERT_LAB_DIR", "/home/gtc/rtk-cert-lab"))
BROKER_CONTAINER = os.environ.get("CERT_LAB_BROKER", "examples-broker-1")
CERTS_DIR = BASE_DIR / "certs"
STATE_FILE = BASE_DIR / "state.json"
ENV_FILE = BASE_DIR / "admin.env"

VALID_MODES = ("off", "plain", "tls_valid", "tls_wrong_ca", "tls_wrong_san")

SERVICE_SPECS = {
    "ntrip_plain": {
        "port": 2101,
        "kind": "ntrip",
        "ca": "ntrip",
        "label": "NTRIP 明文 (2101)",
        "default_mode": "plain",
    },
    "ntrip_tls": {
        "port": 2102,
        "kind": "ntrip",
        "ca": "ntrip",
        "label": "NTRIP TLS (2102)",
        "default_mode": "tls_valid",
    },
    "http_plain": {
        "port": 28080,
        "kind": "http",
        "ca": "http",
        "label": "HTTP JSON 明文 (28080)",
        "default_mode": "plain",
    },
    "http_tls": {
        "port": 28443,
        "kind": "http",
        "ca": "http",
        "label": "HTTPS JSON TLS (28443)",
        "default_mode": "tls_valid",
    },
}

DEFAULT_UPSTREAM = {
    "enabled": True,
    "host": "47.103.96.216",
    "port": 8080,
    "mountpoint": "Office",
    "random_auth": True,
    "user_prefix": "p2vps",
    "username": "",
    "password": "",
}


def load_env(path: Path) -> dict[str, str]:
    env: dict[str, str] = {}
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                env[k.strip()] = v.strip()
    return env


def crc24q(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc & 0xFFFFFF


def build_rtcm3(payload: bytes) -> bytes:
    hdr = bytes([0xD3, (len(payload) >> 8) & 0x03, len(payload) & 0xFF])
    body = hdr + payload
    c = crc24q(body)
    return body + bytes([(c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF])


MOCK_RTCM_1005 = build_rtcm3(bytes.fromhex("3ed000038a1234567890abcdef01234567890a"))


def cert_meta(pem_path: Path) -> dict:
    raw = pem_path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    subj = subprocess.check_output(
        ["openssl", "x509", "-in", str(pem_path), "-noout", "-subject", "-enddate"],
        text=True,
    )
    cn = ""
    not_after = ""
    for line in subj.splitlines():
        if line.startswith("subject="):
            cn = line.split("=", 1)[1].strip()
        elif line.startswith("notAfter="):
            not_after = line.split("=", 1)[1].strip()
    return {
        "file": pem_path.name,
        "size": len(raw),
        "sha256": sha,
        "subject": cn,
        "not_after": not_after,
    }


def make_ssl_context(kind: str, mode: str) -> ssl.SSLContext:
    if mode == "tls_valid":
        cert = CERTS_DIR / f"{kind}-valid.pem"
        key = CERTS_DIR / f"{kind}-valid.key"
    elif mode == "tls_wrong_san":
        cert = CERTS_DIR / f"{kind}-wrong-san.pem"
        key = CERTS_DIR / f"{kind}-wrong-san.key"
    elif mode == "tls_wrong_ca":
        cert = CERTS_DIR / "rogue-leaf.pem"
        key = CERTS_DIR / "rogue-leaf.key"
    else:
        raise ValueError(f"not a tls mode: {mode}")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.options |= ssl.OP_NO_TICKET
    ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
    return ctx


MAX_CLIENTS_PER_LISTENER = 128
MAX_BODY = 65536
_REQUEST_PATH = re.compile(r"/[A-Za-z0-9/_.%~-]*")
_HOST = re.compile(r"[A-Za-z0-9.:_-]{1,253}")
_MOUNT = re.compile(r"[A-Za-z0-9_.~-]{1,128}")
_UPSTREAM_STATUS = re.compile(rb"(?:ICY|HTTP/1\.[01]) ([1-5][0-9]{2})(?:[ \r\n]|$)")


def content_length(headers: dict[str, str]) -> int:
    value = headers.get("content-length", "0")
    if not re.fullmatch(r"[0-9]{1,5}", value) or int(value) > MAX_BODY:
        raise ValueError("invalid content-length")
    return int(value)


def basic_auth(headers: dict[str, str]) -> tuple[bytes, bytes]:
    scheme, _, token = headers.get("authorization", "").partition(" ")
    if scheme.lower() == "basic":
        try:
            user, sep, password = base64.b64decode(
                token.strip(), validate=True
            ).partition(b":")
            if sep:
                return user, password
        except ValueError:
            pass
    return b"", b""


async def close_writer(writer: asyncio.StreamWriter):
    writer.close()
    try:
        await asyncio.wait_for(writer.wait_closed(), timeout=2)
    except asyncio.CancelledError:
        writer.transport.abort()
        raise
    except OSError:
        writer.transport.abort()


async def stop_tasks(tasks):
    pending = tuple(tasks)
    for task in pending:
        task.cancel()
    await asyncio.gather(*pending, return_exceptions=True)


def track_connection(tasks, handler, reader, writer):
    task = asyncio.create_task(handler(reader, writer))
    tasks.add(task)

    def done(completed):
        tasks.discard(completed)
        if completed.cancelled():
            # 任务可能在第一次运行前被取消，此时其 finally 不会执行。
            writer.transport.abort()

    task.add_done_callback(done)


class ManagedListener:
    def __init__(self, name: str, spec: dict, lab: "CertLab"):
        self.name = name
        self.spec = spec
        self.lab = lab
        self.mode = spec["default_mode"]
        self.require_auth = False
        self.server: asyncio.base_events.Server | None = None
        self.ssl_ctx: ssl.SSLContext | None = None
        self.active_conns = 0
        self.total_conns = 0
        self.tls_ok = 0
        self.tls_fail = 0
        self.last_error = ""
        self.tasks: set[asyncio.Task] = set()
        self.apply_lock = asyncio.Lock()

    def accept(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        if len(self.tasks) >= MAX_CLIENTS_PER_LISTENER:
            writer.transport.abort()
            return
        track_connection(self.tasks, self._accept_cb, reader, writer)

    async def stop(self):
        if self.server is not None:
            server, self.server = self.server, None
            server.close()
            await stop_tasks(self.tasks)
            await server.wait_closed()

    async def apply(self, mode: str, require_auth: bool | None = None):
        if mode not in VALID_MODES:
            raise ValueError(f"invalid mode: {mode}")
        ssl_ctx = (
            make_ssl_context(self.spec["ca"], mode) if mode.startswith("tls_") else None
        )
        async with self.apply_lock:
            await self.stop()
            self.mode, self.ssl_ctx, self.last_error = mode, ssl_ctx, ""
            if require_auth is not None:
                self.require_auth = bool(require_auth)
            if mode == "off":
                self.lab.record(self.name, "-", mode, "STOPPED", "listener closed")
                return
            self.server = await asyncio.start_server(
                self.accept,
                host="0.0.0.0",
                port=self.spec["port"],
                reuse_address=True,
            )
            self.lab.record(
                self.name,
                "-",
                mode,
                "STARTED",
                f"listening on :{self.spec['port']} auth={self.require_auth}",
            )

    def _tls_failure(self, sess: diag.Session, peer: str, mode: str, exc: Exception):
        reason = getattr(exc, "reason", None) or type(exc).__name__
        if isinstance(exc, ConnectionAbortedError) and "handshake" in str(exc):
            reason = "TLS handshake timeout"
        code, hint = diag.tls_hint(reason, self.name)
        if code == "noise_http" and self.lab.tracker.has_mqtt_match(sess):
            code, hint = diag.tls_hint("wrong version number", self.name)
        self.tls_fail += 1
        self.last_error = reason
        sess.fail(code, hint, reason)
        self.lab.record(self.name, peer, mode, "TLS_FAIL", self.last_error, sess)

    async def _accept_cb(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ):
        peer_info = writer.get_extra_info("peername")
        peer = f"{peer_info[0]}:{peer_info[1]}" if peer_info else "unknown"
        sess = diag.Session(
            self.name,
            peer_info[0] if peer_info else "unknown",
            peer_info[1] if peer_info else 0,
        )
        sess.sock = writer.get_extra_info("socket")
        self.lab.tracker.add(sess)
        self.active_conns += 1
        self.total_conns += 1
        mode = self.mode
        tls_detail = "plain"
        try:
            if self.ssl_ctx is not None:
                try:
                    await writer.start_tls(
                        self.ssl_ctx, ssl_handshake_timeout=12, ssl_shutdown_timeout=2
                    )
                    ssl_obj = writer.get_extra_info("ssl_object")
                    ver = ssl_obj.version() if ssl_obj else "TLS"
                    cip = ssl_obj.cipher()[0] if ssl_obj and ssl_obj.cipher() else "?"
                    reused = bool(ssl_obj.session_reused) if ssl_obj else False
                    tls_detail = f"{ver}/{cip} reused={int(reused)}"
                    self.tls_ok += 1
                    sess.tls = tls_detail
                except OSError as exc:
                    self._tls_failure(sess, peer, mode, exc)
                    return

            if self.spec["kind"] == "ntrip":
                await self._handle_ntrip(reader, writer, peer, mode, tls_detail, sess)
            else:
                await self._handle_http(reader, writer, peer, mode, tls_detail, sess)
        except asyncio.CancelledError:
            sess.end_code = "admin"
            raise
        except ssl.SSLError as exc:
            # start_tls() 之后到达的 alert 经 StreamReader 抛给应用。
            if sess.tls and sess.phase == "connecting" and not sess.valid:
                self.tls_ok -= 1
                self._tls_failure(sess, peer, mode, exc)
            else:
                sess.end_code = "device_lost"
        except (ConnectionResetError, BrokenPipeError, asyncio.IncompleteReadError):
            sess.end_code = sess.end_code or "device_lost"
        except (ValueError, asyncio.LimitOverrunError):
            sess.end_code = "error"
            sess.fail("request", "请求格式错误或超出大小限制")
            self.lab.record(self.name, peer, mode, "ERROR", sess.err_text, sess)
        except Exception as exc:
            sess.end_code = sess.end_code or "error"
            sess.fail("error", "请求处理出错", type(exc).__name__)
            self.lab.record(self.name, peer, mode, "ERROR", sess.err_detail, sess)
        finally:
            self.lab.tracker.finish(sess)
            self.active_conns -= 1
            if not (mode.startswith("tls_") and not sess.tls):
                await close_writer(writer)
            else:
                # 3.12/3.14 的 start_tls 失败时旧 StreamWriter 可能收不到关闭通知。
                writer.transport.abort()

    @staticmethod
    def _note_identity(sess: diag.Session, headers: dict[str, str]):
        """记录设备自报的身份，只取用户名。"""
        sess.agent = diag.clean(headers.get("user-agent", ""))
        user, _ = basic_auth(headers)
        sess.user = diag.clean(user.decode("utf-8", "replace"))
        for cand in (headers.get("x-device-sn", ""), sess.user):
            if diag.SN_RE.fullmatch(cand):
                sess.sn = cand
                break

    def _check_basic_auth(self, headers: dict[str, str]) -> bool:
        user, pwd = basic_auth(headers)
        return (
            bool(self.lab.test_pass)
            and hmac.compare_digest(user, self.lab.test_user.encode())
            and hmac.compare_digest(pwd, self.lab.test_pass.encode())
        )

    async def _handle_ntrip(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        peer: str,
        mode: str,
        tls_detail: str,
        sess: diag.Session,
    ):
        try:
            first = await asyncio.wait_for(reader.read(1), timeout=10.0)
            if first == b"\x16":
                sess.fail(
                    "tls_on_plain",
                    "对明文端口发起了 TLS：设备开了 TLS，但端口填成了 2101，应改为 2102",
                )
                self.lab.record(
                    self.name,
                    peer,
                    mode,
                    "TLS_ON_PLAIN",
                    f"{tls_detail} TLS ClientHello on NTRIP request",
                    sess,
                )
                return
            if not first:
                raise asyncio.IncompleteReadError(b"", None)
            raw_hdr = first + await asyncio.wait_for(
                reader.readuntil(b"\r\n\r\n"), timeout=10.0
            )
        except asyncio.TimeoutError:
            sess.fail("no_request", "连上后 10 秒没有发出完整的 NTRIP 请求")
            self.lab.record(
                self.name, peer, mode, "TIMEOUT", f"{tls_detail} no NTRIP request", sess
            )
            return
        except asyncio.IncompleteReadError:
            sess.end_code = "device_closed"
            self.lab.record(
                self.name,
                peer,
                mode,
                "CLOSED_NO_DATA",
                f"{tls_detail} peer closed before request",
                sess,
            )
            return
        lines = raw_hdr.decode("utf-8", "replace").split("\r\n")
        req_line = lines[0] if lines else ""
        parts = req_line.split()
        if len(parts) < 2 or parts[0] != "GET":
            raise ValueError("invalid NTRIP request line")
        path = parts[1]
        if not _REQUEST_PATH.fullmatch(path):
            raise ValueError("invalid NTRIP path")
        headers: dict[str, str] = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                headers[k.strip().lower()] = v.strip()

        self._note_identity(sess, headers)
        sess.valid = "ntrip" in sess.agent.lower()
        sess.target = diag.clean(path)

        up = self.lab.upstream
        up_mp = str(up.get("mountpoint", "")).strip()

        if path in ("/", ""):
            rows = []
            if up.get("enabled") and up_mp:
                rows.append(
                    f"STR;{up_mp};{up_mp};RTCM 3.x;Relay({up['host']}:{up['port']});2;GNSS;RTK_RELAY;CN;0.00;0.00;1;1;CertLab;none;B;N;9600;"
                )
            rows.append(
                "STR;RTK_TEST;RTK_TEST;RTCM 3.2;1005(1);2;GPS+BDS;RTK_LAB;CN;31.23;121.47;0;0;CertLab;none;B;N;9600;"
            )
            rows.append(
                "STR;RTK_AUTH;RTK_AUTH;RTCM 3.2;1005(1);2;GPS+BDS;RTK_LAB;CN;31.23;121.47;0;0;CertLab;none;B;N;9600;"
            )
            rows.append("ENDSOURCETABLE")
            table = ("\r\n".join(rows) + "\r\n").encode("ascii", "replace")
            resp = (
                b"SOURCETABLE 200 OK\r\n"
                b"Server: RTK-Cert-Lab/1.1\r\n"
                b"Content-Type: text/plain\r\n"
                + f"Content-Length: {len(table)}\r\n\r\n".encode("ascii")
                + table
            )
            writer.write(resp)
            await writer.drain()
            self.lab.record(
                self.name,
                peer,
                mode,
                "SOURCETABLE",
                f"{tls_detail} GET / (relay={bool(up.get('enabled'))})",
                sess,
            )
            sess.end_code = "table_done"
            return

        mount = path.lstrip("/")
        is_relay = bool(up.get("enabled")) and up_mp != "" and mount == up_mp
        if not is_relay and mount not in ("RTK_TEST", "RTK_AUTH"):
            writer.write(b"HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n")
            await writer.drain()
            avail = "、".join(
                m
                for m in ((up_mp if up.get("enabled") else ""), "RTK_TEST", "RTK_AUTH")
                if m
            )
            sess.fail("mount", f"挂载点 {diag.clean(mount, 32)} 不存在，可用：{avail}")
            self.lab.record(
                self.name, peer, mode, "404", f"{tls_detail} mount={mount}", sess
            )
            return

        need_auth = mount == "RTK_AUTH" or (mount != "Office" and self.require_auth)
        if need_auth and not self._check_basic_auth(headers):
            writer.write(
                b'HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm="RTK-NTRIP"\r\nConnection: close\r\n\r\n'
            )
            await writer.drain()
            sess.fail(
                "auth",
                "NTRIP 用户名或密码错误"
                if "authorization" in headers
                else "这个挂载点需要用户名和密码，但设备没有发送",
            )
            self.lab.record(
                self.name,
                peer,
                mode,
                "401",
                f"{tls_detail} mount={mount} auth failed",
                sess,
            )
            return

        if is_relay:
            sess.valid = True
            await self._relay_upstream(
                reader, writer, peer, mode, tls_detail, mount, sess
            )
            return

        writer.write(b"ICY 200 OK\r\n\r\n")
        await writer.drain()
        self.lab.record(
            self.name,
            peer,
            mode,
            "NTRIP_OK",
            f"{tls_detail} mount={mount} mock RTCM3",
            sess,
        )
        sess.valid, sess.phase, sess.end_code = True, "mock_streaming", "admin"

        sent = 0
        gga_seen = 0
        while not writer.is_closing() and self.mode == mode:
            try:
                line = await asyncio.wait_for(reader.readline(), timeout=1.0)
                if line == b"":
                    sess.end_code = "device_closed"
                    break
                text = line.decode("ascii", "replace").strip()
                if text.startswith("$") and "GGA" in text:
                    gga_seen += 1
                    sess.note_gga(text)
                    if gga_seen <= 3 or gga_seen % 10 == 0:
                        self.lab.record(
                            self.name,
                            peer,
                            mode,
                            "NTRIP_GGA",
                            f"mount={mount} #{gga_seen}",
                            sess,
                        )
            except asyncio.TimeoutError:
                pass
            writer.write(MOCK_RTCM_1005)
            await asyncio.wait_for(writer.drain(), timeout=30)
            sent += 1
            sess.bytes += len(MOCK_RTCM_1005)
            sess.last_data = time.time()
        self.lab.record(
            self.name,
            peer,
            mode,
            "NTRIP_END",
            f"mount={mount} frames={sent} gga={gga_seen} end={sess.end_code}",
            sess,
        )

    async def _relay_upstream(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        peer: str,
        mode: str,
        tls_detail: str,
        mount: str,
        sess: diag.Session,
    ):
        up_host, up_port, up_user, up_pass = self.lab.acquire_upstream_creds()
        up_writer = None
        rx_bytes = 0
        gga_seen = 0
        pumps = []
        self.lab.relay_active += 1
        self.lab.relay_total += 1
        try:
            up_reader, up_writer = await asyncio.wait_for(
                asyncio.open_connection(up_host, up_port), timeout=8.0
            )
            b64 = base64.b64encode(f"{up_user}:{up_pass}".encode("utf-8")).decode(
                "ascii"
            )
            req = (
                f"GET /{mount} HTTP/1.0\r\n"
                f"Host: {up_host}:{up_port}\r\n"
                f"User-Agent: NTRIP RTK-Cert-Lab/1.1\r\n"
                f"Accept: */*\r\n"
                f"Authorization: Basic {b64}\r\n\r\n"
            ).encode("ascii")
            up_writer.write(req)
            await up_writer.drain()

            # Read status line + optional headers (ICY 200 OK often ends with single \r\n)
            status_line = await asyncio.wait_for(up_reader.readline(), timeout=8.0)
            status = _UPSTREAM_STATUS.match(status_line)
            status_text = (
                status[0].decode("ascii").strip() if status else "无有效状态行"
            )
            if not status or status[1] != b"200":
                writer.write(b"HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n")
                await writer.drain()
                self.lab.relay_last_error = (
                    f"upstream {up_host}:{up_port}/{mount} -> {status_text}"
                )
                self.lab.record(
                    self.name,
                    peer,
                    mode,
                    "RELAY_FAIL",
                    f"{tls_detail} user={up_user} {self.lab.relay_last_error}",
                    sess,
                )
                sess.end_code = "upstream_error"
                sess.fail(
                    "upstream", "上游差分服务拒绝了请求，不是设备问题", status_text
                )
                return

            # Drain remaining HTTP header lines if HTTP/1.x response; ICY 200 OK may immediately follow with binary RTCM
            initial_extra = b""
            if status_text.upper().startswith("HTTP/"):
                async with asyncio.timeout(5):
                    header_bytes = 0
                    while (hl := await up_reader.readline()) not in (
                        b"",
                        b"\r\n",
                        b"\n",
                    ):
                        header_bytes += len(hl)
                        if header_bytes > MAX_BODY:
                            raise ValueError("upstream headers too large")
            else:
                try:
                    peek = await asyncio.wait_for(up_reader.read(4096), timeout=0.25)
                    if peek.startswith(b"\r\n"):
                        peek = peek[2:]
                    initial_extra = peek
                except asyncio.TimeoutError:
                    pass

            writer.write(b"ICY 200 OK\r\n\r\n")
            if initial_extra:
                writer.write(initial_extra)
                rx_bytes += len(initial_extra)
                sess.bytes += len(initial_extra)
                sess.last_data = time.time()
                self.lab.relay_bytes += len(initial_extra)
            await writer.drain()
            self.lab.relay_last_error = ""
            self.lab.record(
                self.name,
                peer,
                mode,
                "RELAY_OK",
                f"{tls_detail} -> {up_host}:{up_port}/{mount} user={up_user}",
                sess,
            )
            sess.phase = "streaming"

            # 两个 pump 都返回结束原因，先结束的一方就是断开方
            async def down_pump() -> str:
                nonlocal rx_bytes
                while (
                    not writer.is_closing()
                    and self.mode == mode
                    and self.lab.upstream.get("enabled")
                ):
                    try:
                        chunk = await asyncio.wait_for(
                            up_reader.read(4096), timeout=30.0
                        )
                    except asyncio.TimeoutError:
                        return "upstream_silent"
                    except OSError:
                        return "upstream_closed"
                    if not chunk:
                        return "upstream_closed"
                    try:
                        writer.write(chunk)
                        await asyncio.wait_for(writer.drain(), timeout=30)
                    except OSError:
                        return "device_lost"
                    rx_bytes += len(chunk)
                    self.lab.relay_bytes += len(chunk)
                    sess.bytes += len(chunk)
                    sess.last_data = time.time()
                return "device_lost" if writer.is_closing() else "admin"

            async def up_pump() -> str:
                nonlocal gga_seen
                while (
                    not up_writer.is_closing()
                    and self.mode == mode
                    and self.lab.upstream.get("enabled")
                ):
                    try:
                        line = await reader.readline()
                    except (OSError, ValueError):
                        return "device_lost"
                    if not line:
                        return "device_closed"
                    try:
                        up_writer.write(line)
                        await asyncio.wait_for(up_writer.drain(), timeout=30)
                    except OSError:
                        return "upstream_closed"
                    txt = line.decode("ascii", "replace").strip()
                    if txt.startswith("$") and "GGA" in txt:
                        gga_seen += 1
                        sess.note_gga(txt)
                        # C5_GGA_LOG: record every uplink GGA with UTC ms timestamp for C5 HIL
                        try:
                            ts = (
                                datetime.datetime.now(datetime.timezone.utc).strftime(
                                    "%Y-%m-%dT%H:%M:%S.%f"
                                )[:-3]
                                + "Z"
                            )
                            with open("/tmp/c5-gga.log", "a", encoding="utf-8") as gf:
                                gf.write(
                                    f"{ts} peer={peer} mount={mount} #{gga_seen} {txt}\n"
                                )
                        except Exception:
                            pass
                        if gga_seen <= 2 or gga_seen % 15 == 0:
                            self.lab.record(
                                self.name,
                                peer,
                                mode,
                                "RELAY_GGA",
                                f"mount={mount} #{gga_seen}",
                                sess,
                            )
                return "upstream_closed" if up_writer.is_closing() else "admin"

            t_down = asyncio.create_task(down_pump())
            t_up = asyncio.create_task(up_pump())
            pumps = [t_down, t_up]
            done, _ = await asyncio.wait(pumps, return_when=asyncio.FIRST_COMPLETED)
            first_done = t_down if t_down in done else t_up
            exc = first_done.exception()
            sess.end_code = "error" if exc else first_done.result()
            if exc:
                sess.fail("error", "转发过程出错", type(exc).__name__)
            self.lab.record(
                self.name,
                peer,
                mode,
                "RELAY_END",
                f"mount={mount} user={up_user} rx={rx_bytes}B gga={gga_seen} end={sess.end_code}",
                sess,
            )
        except Exception as exc:
            self.lab.relay_last_error = type(exc).__name__
            self.lab.record(
                self.name,
                peer,
                mode,
                "RELAY_ERR",
                f"{tls_detail} user={up_user} {self.lab.relay_last_error}",
                sess,
            )
            sess.end_code = "upstream_error"
            sess.fail(
                "upstream",
                "连不上上游差分服务，不是设备问题",
                self.lab.relay_last_error,
            )
            try:
                writer.write(b"HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n")
                await writer.drain()
            except Exception:
                pass
        finally:
            await stop_tasks(pumps)
            self.lab.relay_active -= 1
            self.lab.release_upstream_user(up_user)
            if up_writer is not None:
                await close_writer(up_writer)

    @staticmethod
    def _note_json_sn(sess: diag.Session, raw: str | bytes):
        try:
            data = json.loads(raw)
        except (ValueError, RecursionError):
            return
        sn = data.get("sn") if isinstance(data, dict) else None
        if isinstance(sn, str) and diag.SN_RE.fullmatch(sn):
            sess.sn, sess.valid = sn, True

    async def _handle_http(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        peer: str,
        mode: str,
        tls_detail: str,
        sess: diag.Session,
    ):
        try:
            first = await asyncio.wait_for(reader.read(1), timeout=10.0)
        except asyncio.TimeoutError:
            sess.fail("no_request", "连上后 10 秒没有发送请求")
            self.lab.record(
                self.name, peer, mode, "TIMEOUT", f"{tls_detail} no data", sess
            )
            return
        if not first:
            sess.end_code = "device_closed"
            self.lab.record(
                self.name,
                peer,
                mode,
                "CLOSED_NO_DATA",
                f"{tls_detail} peer closed before request",
                sess,
            )
            return

        if first == b"\x16":
            sess.fail("tls_on_plain", "对明文端口发起了 TLS：HTTPS 应使用 28443 端口")
            self.lab.record(
                self.name,
                peer,
                mode,
                "TLS_ON_PLAIN",
                f"{tls_detail} TLS ClientHello on HTTP request",
                sess,
            )
            return

        if first == b"{":
            rest = await asyncio.wait_for(reader.read(4096), timeout=3.0)
            raw_json = (first + rest).decode("utf-8", "replace").strip()
            reply = (
                json.dumps(
                    {
                        "ok": True,
                        "protocol": "raw_json",
                        "port": self.spec["port"],
                        "mode": mode,
                        "tls": mode.startswith("tls_"),
                        "received_bytes": len(raw_json),
                        "ts": int(time.time()),
                    }
                ).encode("utf-8")
                + b"\n"
            )
            writer.write(reply)
            await writer.drain()
            self.lab.record(
                self.name,
                peer,
                mode,
                "RAW_JSON",
                f"{tls_detail} {len(raw_json)}B",
                sess,
            )
            sess.valid, sess.target, sess.bytes, sess.end_code = (
                True,
                "裸 JSON",
                len(raw_json),
                "http_done",
            )
            sess.last_data = time.time()
            self._note_json_sn(sess, raw_json)
            return

        try:
            rest_hdr = await asyncio.wait_for(
                reader.readuntil(b"\r\n\r\n"), timeout=10.0
            )
        except asyncio.TimeoutError:
            sess.fail("no_request", "HTTP 请求头不完整")
            self.lab.record(
                self.name,
                peer,
                mode,
                "TIMEOUT",
                f"{tls_detail} incomplete HTTP header",
                sess,
            )
            return
        raw_hdr = first + rest_hdr
        lines = raw_hdr.decode("utf-8", "replace").split("\r\n")
        req_line = lines[0] if lines else ""
        parts = req_line.split()
        method = parts[0] if len(parts) >= 1 else "GET"
        path = parts[1] if len(parts) >= 2 else "/"
        headers: dict[str, str] = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        self._note_identity(sess, headers)
        path_only = path.partition("?")[0]
        log_path = path_only if _REQUEST_PATH.fullmatch(path_only) else "/?"
        if method not in ("GET", "POST", "PUT", "PATCH", "HEAD", "DELETE", "OPTIONS"):
            raise ValueError("invalid HTTP method")
        sess.target = diag.clean(f"{method} {log_path}")
        sess.valid = log_path.startswith("/api/")
        content_len = content_length(headers)
        body = b""
        if 0 < content_len <= 65536:
            body = await asyncio.wait_for(reader.readexactly(content_len), timeout=10.0)
            self._note_json_sn(sess, body)
        sess.bytes = len(body)
        sess.last_data = time.time()

        if self.require_auth and not self._check_basic_auth(headers):
            resp_body = json.dumps({"ok": False, "error": "unauthorized"}).encode(
                "utf-8"
            )
            writer.write(
                b"HTTP/1.1 401 Unauthorized\r\n"
                b'WWW-Authenticate: Basic realm="RTK-HTTP-LAB"\r\n'
                b"Content-Type: application/json\r\n"
                + f"Content-Length: {len(resp_body)}\r\nConnection: close\r\n\r\n".encode(
                    "ascii"
                )
                + resp_body
            )
            await writer.drain()
            self.lab.record(
                self.name, peer, mode, "401", f"{tls_detail} {method} {log_path}", sess
            )
            sess.fail("auth", "HTTP 用户名或密码错误")
            return

        parsed = None
        if body:
            try:
                parsed = json.loads(body.decode("utf-8"))
            except Exception:
                parsed = body.decode("utf-8", "replace")[:200]

        payload = {
            "ok": True,
            "service": self.name,
            "port": self.spec["port"],
            "mode": mode,
            "tls": mode.startswith("tls_"),
            "tls_detail": tls_detail,
            "method": method,
            "path": path,
            "received_bytes": len(body),
            "echo": parsed,
            "ts": int(time.time()),
        }
        resp_body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        writer.write(
            b"HTTP/1.1 200 OK\r\n"
            b"Content-Type: application/json\r\n"
            + f"Content-Length: {len(resp_body)}\r\nConnection: close\r\n\r\n".encode(
                "ascii"
            )
            + resp_body
        )
        await writer.drain()
        self.lab.record(
            self.name,
            peer,
            mode,
            "HTTP_200",
            f"{tls_detail} {method} {log_path} {len(body)}B",
            sess,
        )
        sess.end_code = "http_done"


def listening_ports() -> set[int]:
    """读内核监听表，不实际建连，避免每次刷新页面都在 broker 日志里留下一条 TLS 错误。"""
    ports: set[int] = set()
    for name in ("/proc/net/tcp", "/proc/net/tcp6"):
        try:
            rows = Path(name).read_text(encoding="ascii").splitlines()[1:]
        except OSError:
            continue
        for row in rows:
            f = row.split()
            if len(f) > 3 and f[3] == "0A":
                ports.add(int(f[1].rsplit(":", 1)[1], 16))
    return ports


class CertLab:
    def __init__(self):
        env = load_env(ENV_FILE)
        self.admin_user = env.get("ADMIN_USER", "admin")
        self.admin_pass = env.get("ADMIN_PASS", "")
        self.test_user = env.get("TEST_USER", "rtktest")
        self.test_pass = env.get("TEST_PASS", "")
        self.events: collections.deque[dict] = collections.deque(maxlen=600)
        self.noise_events: collections.deque[dict] = collections.deque(maxlen=50)
        self.tracker = diag.Tracker()
        self.listeners = {
            name: ManagedListener(name, spec, self)
            for name, spec in SERVICE_SPECS.items()
        }
        self.upstream: dict = dict(DEFAULT_UPSTREAM)
        self.active_upstream_users: collections.Counter[str] = collections.Counter()
        self.relay_seq = 0
        self.relay_active = 0
        self.relay_total = 0
        self.relay_bytes = 0
        self.relay_last_error = ""
        self.cas = {
            "ntrip": cert_meta(CERTS_DIR / "ntrip-ca.pem"),
            "http": cert_meta(CERTS_DIR / "http-ca.pem"),
            "rogue": cert_meta(CERTS_DIR / "rogue-ca.pem"),
        }

    def acquire_upstream_creds(self) -> tuple[str, int, str, str]:
        up = self.upstream
        host = str(up.get("host", "47.103.96.216")).strip()
        port = int(up.get("port", 8080))
        if up.get("random_auth", True) or not str(up.get("username", "")).strip():
            prefix = (
                "".join(
                    c
                    for c in str(up.get("user_prefix", "p2vps"))
                    if c.isalnum() or c in "_-"
                )[:12]
                or "p2vps"
            )
            while True:
                self.relay_seq += 1
                user = f"{prefix}_{self.relay_seq:02x}{secrets.token_hex(3)}"
                if user not in self.active_upstream_users:
                    self.active_upstream_users[user] += 1
                    break
            pwd = secrets.token_hex(6)
            return host, port, user, pwd
        user = str(up["username"]).strip()
        pwd = str(up.get("password", ""))
        self.active_upstream_users[user] += 1
        return host, port, user, pwd

    def release_upstream_user(self, user: str):
        self.active_upstream_users[user] -= 1
        if self.active_upstream_users[user] == 0:
            del self.active_upstream_users[user]

    def record(
        self,
        service: str,
        peer: str,
        mode: str,
        event: str,
        detail: str,
        sess: diag.Session | None = None,
    ):
        now = datetime.datetime.now(datetime.timezone.utc)
        ts = now.strftime("%H:%M:%S")
        detail = diag.clean(detail, 240)
        events = (
            self.noise_events
            if sess is not None and self.tracker.is_noise(sess)
            else self.events
        )
        events.append(
            {
                "sess": sess,
                "t": int(now.timestamp() * 1000),
                "ts": ts,
                "service": service,
                "peer": peer,
                "mode": mode,
                "event": event,
                "detail": detail,
            }
        )
        print(f"[{ts}] {service} {peer} ({mode}) {event}: {detail}", flush=True)

    def events_view(self) -> list[dict]:
        """给日志补上设备身份；扫描器的记录单独限量，避免把真实设备的日志挤掉。"""
        kept, noise = [], 0
        rows = (*reversed(self.events), *reversed(self.noise_events))
        for e in sorted(rows, key=lambda e: e["t"], reverse=True):
            sess = e["sess"]
            is_noise = sess is not None and self.tracker.is_noise(sess)
            noise += is_noise
            if (is_noise and noise > 50) or len(kept) >= 250:
                continue
            _, who, basis = self.tracker.identify(sess) if sess is not None else ("", "", "")
            kept.append(
                {
                    **{k: v for k, v in e.items() if k != "sess"},
                    "device": who,
                    "device_basis": basis,
                    "noise": is_noise,
                }
            )
        return kept[::-1]

    def save_state(self):
        data = {
            "services": {
                n: {"mode": l.mode, "require_auth": l.require_auth}
                for n, l in self.listeners.items()
            },
            "ntrip_upstream": self.upstream,
        }
        with tempfile.NamedTemporaryFile(
            mode="w", encoding="utf-8", dir=STATE_FILE.parent, delete=False
        ) as f:
            tmp = Path(f.name)
            try:
                json.dump(data, f, indent=2)
                f.close()
                tmp.replace(STATE_FILE)
            finally:
                tmp.unlink(missing_ok=True)

    async def start_all(self):
        saved = {}
        if STATE_FILE.exists():
            try:
                saved = json.loads(STATE_FILE.read_text(encoding="utf-8"))
            except Exception:
                saved = {}
        if not isinstance(saved, dict):
            saved = {}
        svc_saved = saved.get("services", saved)
        if isinstance(cfg := saved.get("ntrip_upstream"), dict):
            for key, default in DEFAULT_UPSTREAM.items():
                value = cfg.get(key, default)
                if type(value) is type(default):
                    self.upstream[key] = value
            if not _HOST.fullmatch(self.upstream["host"]):
                self.upstream["host"] = DEFAULT_UPSTREAM["host"]
            if not 1 <= self.upstream["port"] <= 65535:
                self.upstream["port"] = DEFAULT_UPSTREAM["port"]
            if not _MOUNT.fullmatch(self.upstream["mountpoint"]):
                self.upstream["mountpoint"] = DEFAULT_UPSTREAM["mountpoint"]
        for name, listener in self.listeners.items():
            cfg = svc_saved.get(name, {}) if isinstance(svc_saved, dict) else {}
            mode = (
                cfg.get("mode", listener.spec["default_mode"])
                if isinstance(cfg, dict)
                else listener.spec["default_mode"]
            )
            req_auth = (
                bool(cfg.get("require_auth", False)) if isinstance(cfg, dict) else False
            )
            await listener.apply(
                mode if mode in VALID_MODES else listener.spec["default_mode"], req_auth
            )
        # 启动只读取配置，避免服务重启时重写已有 state.json。

    async def test_upstream(self) -> dict:
        up = self.upstream
        mp = str(up.get("mountpoint", "")).strip()
        if not mp:
            return {"ok": False, "error": "mountpoint 为空"}
        host, port, user, pwd = self.acquire_upstream_creds()
        t0 = time.monotonic()
        writer = None
        try:
            reader, writer = await asyncio.wait_for(
                asyncio.open_connection(host, port), timeout=6.0
            )
            b64 = base64.b64encode(f"{user}:{pwd}".encode("utf-8")).decode("ascii")
            req = (
                f"GET /{mp} HTTP/1.0\r\n"
                f"Host: {host}:{port}\r\n"
                f"User-Agent: NTRIP RTK-Cert-Lab-Probe/1.1\r\n"
                f"Accept: */*\r\n"
                f"Authorization: Basic {b64}\r\n\r\n"
            ).encode("ascii")
            writer.write(req)
            await writer.drain()
            status = _UPSTREAM_STATUS.match(
                await asyncio.wait_for(reader.readline(), timeout=6.0)
            )
            status_line = (
                status[0].decode("ascii").strip() if status else "无有效状态行"
            )
            if not status or status[1] != b"200":
                return {
                    "ok": False,
                    "host": host,
                    "port": port,
                    "mountpoint": mp,
                    "used_user": user,
                    "status_line": status_line,
                    "latency_ms": int((time.monotonic() - t0) * 1000),
                }
            buf = b""
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline and len(buf) < 4096:
                rem = max(0.05, deadline - time.monotonic())
                try:
                    chunk = await asyncio.wait_for(reader.read(1024), timeout=rem)
                    if not chunk:
                        break
                    buf += chunk
                    if len(buf) >= 128 and b"\xd3" in buf:
                        break
                except asyncio.TimeoutError:
                    break
            rtcm_found = b"\xd3" in buf
            ms = int((time.monotonic() - t0) * 1000)
            self.record(
                "ntrip_upstream",
                f"{host}:{port}",
                "probe",
                "UPSTREAM_OK",
                f"/{mp} user={user} {len(buf)}B rtcm={rtcm_found} {ms}ms",
            )
            return {
                "ok": True,
                "host": host,
                "port": port,
                "mountpoint": mp,
                "used_user": user,
                "status_line": status_line,
                "bytes_received": len(buf),
                "rtcm_detected": rtcm_found,
                "latency_ms": ms,
            }
        except Exception as exc:
            ms = int((time.monotonic() - t0) * 1000)
            self.record(
                "ntrip_upstream",
                f"{host}:{port}",
                "probe",
                "UPSTREAM_ERR",
                f"/{mp} {type(exc).__name__}",
            )
            return {
                "ok": False,
                "host": host,
                "port": port,
                "mountpoint": mp,
                "used_user": user,
                "error": type(exc).__name__,
                "latency_ms": ms,
            }
        finally:
            self.release_upstream_user(user)
            if writer is not None:
                await close_writer(writer)

    def _check_admin(self, headers: dict[str, str]) -> bool:
        user, pwd = basic_auth(headers)
        return (
            bool(self.admin_pass)
            and hmac.compare_digest(user, self.admin_user.encode())
            and hmac.compare_digest(pwd, self.admin_pass.encode())
        )

    async def handle_admin(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ):
        try:
            raw_hdr = await asyncio.wait_for(
                reader.readuntil(b"\r\n\r\n"), timeout=10.0
            )
            lines = raw_hdr.decode("utf-8", "replace").split("\r\n")
            parts = lines[0].split()
            method = parts[0] if len(parts) >= 1 else "GET"
            path = (parts[1] if len(parts) >= 2 else "/").split("?", 1)[0]
            headers: dict[str, str] = {}
            for ln in lines[1:]:
                if ":" in ln:
                    k, v = ln.split(":", 1)
                    headers[k.strip().lower()] = v.strip()
            if not self._check_admin(headers):
                await self._send(
                    writer,
                    401,
                    "text/plain",
                    b"Unauthorized\n",
                    extra='WWW-Authenticate: Basic realm="RTK-Cert-Lab"\r\n',
                )
                return

            clen = content_length(headers)
            body = (
                await asyncio.wait_for(reader.readexactly(clen), timeout=10.0)
                if clen
                else b""
            )
            if method == "GET" and path in ("/", ""):
                # Redirect human visitors to the unified RTK Web Console
                await self._send(
                    writer,
                    200,
                    "text/html; charset=utf-8",
                    b'<!doctype html><meta charset="utf-8"><meta http-equiv="refresh" content="0;url=/#/ntrip"><a href="/#/ntrip">Go to RTK Console</a>',
                )
            elif method == "GET" and path == "/api/status":
                safe_up = {
                    "enabled": bool(self.upstream.get("enabled")),
                    "host": self.upstream.get("host", ""),
                    "port": int(self.upstream.get("port", 8080)),
                    "mountpoint": self.upstream.get("mountpoint", ""),
                    "random_auth": bool(self.upstream.get("random_auth", True)),
                    "user_prefix": self.upstream.get("user_prefix", "p2vps"),
                    "username": self.upstream.get("username", ""),
                    "has_password": bool(self.upstream.get("password")),
                    "active_sessions": self.relay_active,
                    "active_users": sorted(self.active_upstream_users),
                    "total_sessions": self.relay_total,
                    "total_bytes": self.relay_bytes,
                    "last_error": self.relay_last_error,
                }
                ports = listening_ports()
                out = {
                    "diag": self.tracker.view(),
                    "services": {
                        n: {
                            "label": l.spec["label"],
                            "port": l.spec["port"],
                            "kind": l.spec["kind"],
                            "mode": l.mode,
                            "require_auth": l.require_auth,
                            "active_conns": l.active_conns,
                            "total_conns": l.total_conns,
                            "tls_ok": l.tls_ok,
                            "tls_fail": l.tls_fail,
                            "last_error": l.last_error,
                        }
                        for n, l in self.listeners.items()
                    },
                    "ntrip_upstream": safe_up,
                    "cas": self.cas,
                    "mqtt_ports": {str(p): p in ports for p in (1883, 8883, 28883)},
                    "events": self.events_view(),
                }
                await self._send(
                    writer,
                    200,
                    "application/json",
                    json.dumps(out, ensure_ascii=False).encode("utf-8"),
                )
            elif method == "POST" and path.startswith("/api/service/"):
                name = path.removeprefix("/api/service/")
                if name not in self.listeners:
                    await self._send(
                        writer,
                        404,
                        "application/json",
                        b'{"ok":false,"error":"unknown service"}',
                    )
                    return
                req = json.loads(body.decode("utf-8")) if body else {}
                if not isinstance(req, dict):
                    raise ValueError("expected JSON object")
                mode = req.get("mode", self.listeners[name].mode)
                req_auth = req.get("require_auth", None)
                await self.listeners[name].apply(mode, req_auth)
                self.save_state()
                await self._send(
                    writer,
                    200,
                    "application/json",
                    json.dumps(
                        {
                            "ok": True,
                            "name": name,
                            "mode": mode,
                            "require_auth": self.listeners[name].require_auth,
                        }
                    ).encode("utf-8"),
                )
            elif method == "POST" and path == "/api/ntrip/upstream":
                req = json.loads(body.decode("utf-8")) if body else {}
                if not isinstance(req, dict):
                    raise ValueError("expected JSON object")
                host = str(req.get("host", self.upstream["host"])).strip()
                port = int(req.get("port", self.upstream["port"]))
                mp = (
                    str(req.get("mountpoint", self.upstream["mountpoint"]))
                    .strip()
                    .lstrip("/")
                )
                if (
                    not _HOST.fullmatch(host)
                    or not 1 <= port <= 65535
                    or not _MOUNT.fullmatch(mp)
                ):
                    await self._send(
                        writer,
                        400,
                        "application/json",
                        b'{"ok":false,"error":"invalid host/port/mountpoint"}',
                    )
                    return
                self.upstream["enabled"] = bool(
                    req.get("enabled", self.upstream["enabled"])
                )
                self.upstream["host"] = host
                self.upstream["port"] = port
                self.upstream["mountpoint"] = mp
                self.upstream["random_auth"] = bool(
                    req.get("random_auth", self.upstream["random_auth"])
                )
                if "user_prefix" in req:
                    self.upstream["user_prefix"] = (
                        str(req["user_prefix"]).strip()[:12] or "p2vps"
                    )
                if "username" in req:
                    self.upstream["username"] = str(req["username"]).strip()
                if "password" in req and str(req["password"]) != "":
                    self.upstream["password"] = str(req["password"])
                self.save_state()
                self.record(
                    "ntrip_upstream",
                    f"{host}:{port}",
                    "config",
                    "SAVED",
                    f"enabled={self.upstream['enabled']} mp={mp} random_auth={self.upstream['random_auth']}",
                )
                await self._send(writer, 200, "application/json", b'{"ok":true}')
            elif method == "POST" and path == "/api/ntrip/test-upstream":
                res = await self.test_upstream()
                await self._send(
                    writer,
                    200,
                    "application/json",
                    json.dumps(res, ensure_ascii=False).encode("utf-8"),
                )
            elif method == "POST" and path == "/api/events/clear":
                self.events.clear()
                self.noise_events.clear()
                await self._send(writer, 200, "application/json", b'{"ok":true}')
            elif method == "GET" and path.startswith("/api/ca/"):
                which = path.removeprefix("/api/ca/")
                if which not in ("ntrip", "http", "rogue"):
                    await self._send(writer, 404, "text/plain", b"Not Found\n")
                    return
                pem = (CERTS_DIR / f"{which}-ca.pem").read_bytes()
                await self._send(
                    writer,
                    200,
                    "application/x-pem-file",
                    pem,
                    extra=f'Content-Disposition: attachment; filename="{which}-ca.pem"\r\n',
                )
            else:
                await self._send(writer, 404, "text/plain", b"Not Found\n")
        except (
            ValueError,
            TypeError,
            RecursionError,
            asyncio.IncompleteReadError,
            asyncio.LimitOverrunError,
        ):
            try:
                await self._send(
                    writer,
                    400,
                    "application/json",
                    b'{"ok":false,"error":"invalid request"}',
                )
            except OSError:
                pass
        except Exception:
            try:
                await self._send(
                    writer,
                    500,
                    "application/json",
                    b'{"ok":false,"error":"request failed"}',
                )
            except OSError:
                pass
        finally:
            await close_writer(writer)

    @staticmethod
    async def _send(
        writer: asyncio.StreamWriter,
        status: int,
        ctype: str,
        body: bytes,
        extra: str = "",
    ):
        reason = {
            200: "OK",
            400: "Bad Request",
            401: "Unauthorized",
            404: "Not Found",
            500: "Internal Server Error",
        }.get(status, "OK")
        hdr = (
            f"HTTP/1.1 {status} {reason}\r\n"
            f"Content-Type: {ctype}\r\n"
            f"Content-Length: {len(body)}\r\n"
            f"Cache-Control: no-store\r\n"
            f"{extra}"
            f"Connection: close\r\n\r\n"
        ).encode("ascii")
        writer.write(hdr + body)
        await writer.drain()


async def main():
    lab = CertLab()
    servers = []
    admin_tasks: set[asyncio.Task] = set()
    stopped = asyncio.Event()
    loop = asyncio.get_running_loop()
    loop.add_signal_handler(signal.SIGTERM, stopped.set)

    def accept_admin(reader, writer):
        if len(admin_tasks) >= 32:
            writer.transport.abort()
            return
        track_connection(admin_tasks, lab.handle_admin, reader, writer)

    follower = asyncio.create_task(diag.follow_broker(lab.tracker, BROKER_CONTAINER))
    try:
        await lab.start_all()
        for host in ("127.0.0.1", "172.18.0.1"):
            try:
                srv = await asyncio.start_server(
                    accept_admin, host=host, port=28090, reuse_address=True
                )
                servers.append(srv)
                print(f"Admin API listening on {host}:28090", flush=True)
            except OSError as exc:
                print(f"Skip bind {host}:28090 ({exc})", flush=True)
        await stopped.wait()
    finally:
        for srv in servers:
            srv.close()
        try:
            await stop_tasks((follower, *admin_tasks))
            await asyncio.gather(
                *(l.stop() for l in lab.listeners.values()),
                *(s.wait_closed() for s in servers),
            )
        finally:
            loop.remove_signal_handler(signal.SIGTERM)


if __name__ == "__main__":
    asyncio.run(main())
