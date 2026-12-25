"""连接会话跟踪与故障诊断：把 NTRIP / HTTP / MQTT 的连接归到具体设备，并给出断开原因与排查提示。

不记录任何密码；用户名、Client ID 等来自网络的文本一律视为不可信数据，只截断后原样输出，由前端用 textContent 渲染。
"""

import asyncio
import collections
import ipaddress
import re
import socket
import struct
import time

SN_RE = re.compile(r"[0-9]{4}[A-Z][0-9]{4}")
# MQTT 与 NTRIP 会话在这个时间窗内出现过同一公网 IP，才认为可能是同一台设备（蜂窝 IP 会变）
IP_MATCH_WINDOW_S = 600.0
# 设备超过该时间没有 TCP 应答，视为已经失联（断电、断网时 TCP 连接不会立即关闭）
PEER_SILENT_MS = 15000
RECENT_SESSIONS = 10
MAX_MQTT_SESSIONS = 1024

END_TEXT = {
    "device_closed": "设备主动断开",
    "device_lost": "设备连接中断",
    "upstream_closed": "上游差分服务断开",
    "upstream_silent": "上游 30 秒无数据",
    "upstream_error": "上游连接出错",
    "admin": "服务端切换配置",
    "table_done": "已返回挂载点列表",
    "http_done": "请求完成",
    "error": "异常结束",
}


def clean(text: object, limit: int = 64) -> str:
    return "".join(c if c.isprintable() else "?" for c in str(text)[:limit])


def tls_hint(err: str, service: str) -> tuple[str, str]:
    """返回 (错误码, 中文说明)。错误码以 noise_ 开头的基本只来自扫描器。"""
    low = err.lower().replace("_", " ")
    proto = service.split("_", 1)[0]
    ca = {
        "ntrip": "RTK NTRIP Test CA（本页可下载 ntrip-ca.pem）",
        "http": "RTK HTTP Test CA（本页可下载 http-ca.pem）",
    }.get(proto, "RTK MQTT Test CA")
    if "unknown ca" in low or "bad certificate" in low or "certificate unknown" in low:
        return (
            "ca_rejected",
            f"设备不信任服务端证书：CA 导入错了或没导入。请在设备 ca/{proto} 槽导入 {ca}",
        )
    if "certificate expired" in low:
        return "cert_time", "设备认为证书已过期：检查设备时间是否正确"
    if "http request" in low or "https proxy request" in low:
        return "noise_http", "对 TLS 端口发了明文 HTTP 请求"
    if "wrong version number" in low:
        return "plain_on_tls", "对 TLS 端口发了明文数据：设备可能没开 TLS，或端口填错"
    if "unsupported protocol" in low or "version too low" in low:
        return "noise_tls_ver", "客户端不支持 TLS 1.2"
    if "no shared cipher" in low or "key share" in low:
        return "noise_cipher", "没有共同支持的加密套件"
    if "reset" in low or "eof" in low or "broken pipe" in low:
        return "tls_reset", "握手中途断开：网络中断，或设备校验证书失败后直接断开"
    if "timeout" in low:
        return "tls_timeout", "握手超时：网络质量差，或对端没有发起 TLS"
    return "tls_other", "TLS 握手失败"


class Session:
    """一次连接。NTRIP/HTTP 由监听器填写，MQTT 由 broker 日志解析填写。"""

    _next = 0

    def __init__(self, service: str, ip: str, port: int, now: float | None = None):
        Session._next += 1
        self.id = Session._next
        self.service = service
        self.ip = ip
        self.port = port
        self.start = time.time() if now is None else now
        self.end: float | None = None
        self.phase = "connecting"
        self.valid = False  # 发来过符合协议的请求
        self.user = ""
        self.sn = ""
        self.agent = ""
        self.target = ""
        self.tls = ""
        self.bytes = 0
        self.last_data: float | None = None
        self.gga = 0
        self.last_gga: float | None = None
        self.gga_quality = ""
        self.end_code = ""
        self.err_code = ""
        self.err_text = ""
        self.err_detail = ""
        self.sock = None

    def fail(self, code: str, text: str, detail: str = ""):
        self.err_code, self.err_text, self.err_detail = code, text, clean(detail, 160)

    def note_gga(self, sentence: str, now: float | None = None):
        self.gga += 1
        self.last_gga = time.time() if now is None else now
        f = sentence.split(",")
        self.gga_quality = clean(f[6], 2) if len(f) > 6 else ""

    def close(self, now: float | None = None):
        if self.end is None:
            self.end = time.time() if now is None else now
        self.phase = "closed"
        self.sock = None

    def tcp(self) -> dict | None:
        """Linux TCP_INFO：对端最近一次应答距今多久、RTT。"""
        if self.sock is None:
            return None
        try:
            raw = self.sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_INFO, 104)
            vals = struct.unpack_from("16I", raw, 8)
        except (OSError, struct.error, ValueError):
            return None
        return {
            "ack_age_ms": vals[12],
            "rtt_ms": round(vals[15] / 1000),
            "unacked": vals[4],
        }

    def view(self) -> dict:
        return {
            "id": self.id,
            "service": self.service,
            "ip": self.ip,
            "port": self.port,
            "start": int(self.start * 1000),
            "end": int(self.end * 1000) if self.end else None,
            "target": self.target,
            "bytes": self.bytes,
            "gga": self.gga,
            "gga_quality": self.gga_quality,
            "last_gga": int(self.last_gga * 1000) if self.last_gga else None,
            "last_data": int(self.last_data * 1000) if self.last_data else None,
            "end_code": self.end_code,
            "end_text": END_TEXT.get(self.end_code, self.end_code),
            "err_code": self.err_code,
            "err_text": self.err_text,
            "err_detail": self.err_detail,
            "tls": self.tls,
        }


class MqttLog:
    """解析 mosquitto 日志行，得到每个 Client ID 的上线、断开与错误。"""

    _LINE = re.compile(r"^(?:(\d{9,11}): )?(.*)$")
    _CONN = re.compile(
        r"^New client connected from (\S+):([0-9]{1,5}) as (.+) \(p\d, c\d, k(\d+)(?:, u'(.*)')?\)\.$"
    )
    _DISC = re.compile(r"^Client (.+) \[(\S+):([0-9]{1,5})\] disconnected: (.+?)\.?$")
    _SSL = re.compile(r"^OpenSSL Error.*?error:[0-9A-Fa-f]+:(.+)$")

    REASONS = {
        "session taken over": (
            "taken_over",
            "同一 Client ID 又建立了新连接，旧连接被顶掉",
        ),
        "not authorised": (
            "auth",
            "认证失败：用户名、密码错误，或 broker 里没有这个账户",
        ),
        "exceeded timeout": (
            "timeout",
            "超过 1.5 倍心跳时间没收到数据：设备断电、断网或信号差",
        ),
        "connection closed by client": (
            "client_closed",
            "设备主动断开（切换模式、重启或改配置）",
        ),
    }

    def __init__(self, tracker: "Tracker"):
        self.tracker = tracker
        self.active: collections.OrderedDict[str, Session] = collections.OrderedDict()
        self.last_ssl = ("", 0.0)

    def feed(self, line: str, now: float | None = None):
        m = self._LINE.fullmatch(line.rstrip())
        if m is None:
            return
        ts = float(m.group(1)) if m.group(1) else (time.time() if now is None else now)
        text = m.group(2)
        if (e := self._SSL.match(text)) is not None:
            self.last_ssl = (clean(e.group(1), 160), ts)
            return
        ssl_err, ssl_ts = self.last_ssl
        self.last_ssl = ("", 0.0)
        if (c := self._CONN.match(text)) is not None:
            ip, port, cid, _keep, user = c.groups()
            ip = self._endpoint_ip(ip, int(port))
            if ip is None or len(cid) > 256:
                return
            old = self.active.pop(cid, None)
            if old is not None:
                old.end_code = old.end_code or "taken_over"
                self.tracker.finish(old, ts)
            s = Session("mqtt", ip, int(port), ts)
            s.valid, s.phase, s.target, s.user = (
                True,
                "online",
                clean(cid),
                clean(user or ""),
            )
            s.sn = (
                cid
                if SN_RE.fullmatch(cid)
                else (user if user and SN_RE.fullmatch(user) else "")
            )
            if len(self.active) >= MAX_MQTT_SESSIONS:
                _, oldest = self.active.popitem(last=False)
                # 容量淘汰时没有断开证据，不生成断开记录或继续用它推断身份。
                self.tracker.active.pop(oldest.id, None)
                oldest.close(ts)
            self.active[cid] = s
            self.tracker.add(s)
            return
        if (d := self._DISC.match(text)) is not None:
            self._disconnect(*d.groups(), ts, ssl_err if 0 <= ts - ssl_ts <= 1 else "")
            return
        if text.startswith("mosquitto version") and "starting" in text:
            for s in self.active.values():
                s.end_code = "broker_restart"
                self.tracker.finish(s, ts)
            self.active.clear()

    @staticmethod
    def _endpoint_ip(ip: str, port: int) -> str | None:
        if not 0 < port <= 65535:
            return None
        try:
            return str(ipaddress.ip_address(ip.removeprefix("[").removesuffix("]")))
        except ValueError:
            return None

    def _disconnect(
        self, cid: str, raw_ip: str, port: str, reason: str, ts: float, ssl_err: str
    ):
        ip = self._endpoint_ip(raw_ip, int(port))
        if ip is None or len(cid) > 256:
            return
        code, hint = self.REASONS.get(reason.lower(), ("protocol", "协议或 TLS 错误"))
        s = self.active.get(cid)
        if s is not None and s.ip == ip and s.port == int(port):
            del self.active[cid]
            s.end_code = code
            if code in ("timeout", "protocol"):
                s.fail(code, hint)
            self.tracker.finish(s, ts)
            return
        # 从未成功上线的连接：认证失败、TLS 失败或扫描器
        s = Session("mqtt", ip, int(port), ts)
        s.target = clean(cid) if cid != ip else ""
        s.sn = cid if SN_RE.fullmatch(cid) else ""
        s.valid = bool(s.sn)
        s.end_code = code
        if code == "protocol" and ssl_err:
            s.fail(*tls_hint(ssl_err, "mqtt"))
        else:
            s.fail(code, hint)
        self.tracker.add(s)
        self.tracker.finish(s, ts)


END_TEXT.update(
    {
        "taken_over": "被同一 Client ID 的新连接顶掉",
        "auth": "认证失败",
        "timeout": "心跳超时",
        "client_closed": "设备主动断开",
        "protocol": "协议或 TLS 错误",
        "broker_restart": "Broker 重启",
    }
)


def kind_of(service: str) -> str:
    return service.split("_", 1)[0]


class Tracker:
    def __init__(self):
        self.active: dict[int, Session] = {}
        self.history: collections.deque[Session] = collections.deque(maxlen=1500)
        self.noise: collections.deque[Session] = collections.deque(maxlen=300)
        self.noise_total: collections.Counter = collections.Counter()
        self.mqtt_ok = False
        self.mqtt_error = ""
        # 公网 IP → 该 IP 上近期的设备 MQTT 会话，避免每次汇总都扫描全部历史
        self.mqtt_by_ip: collections.OrderedDict[str, collections.deque[Session]] = (
            collections.OrderedDict()
        )

    def add(self, s: Session):
        self.active[s.id] = s
        if s.service == "mqtt" and s.sn and s.phase == "online":
            self.mqtt_by_ip.setdefault(s.ip, collections.deque(maxlen=50)).append(s)
            self.mqtt_by_ip.move_to_end(s.ip)
            if len(self.mqtt_by_ip) > 500:
                self.mqtt_by_ip.popitem(last=False)

    def finish(self, s: Session, now: float | None = None):
        if self.active.pop(s.id, None) is None:
            return
        s.close(now)
        if self.is_noise(s):
            self.noise.append(s)
            self.noise_total[kind_of(s.service)] += 1
        else:
            self.history.append(s)

    # ---- 身份 ----
    def _sn_by_ip(self, s: Session) -> list[str]:
        lo, hi = s.start - IP_MATCH_WINDOW_S, (s.end or time.time()) + IP_MATCH_WINDOW_S
        rows = self.mqtt_by_ip.get(s.ip, ())
        return sorted(
            {m.sn for m in rows if m.start <= hi and (m.end or time.time()) >= lo}
        )

    def identify(self, s: Session) -> tuple[str, str, str]:
        """返回 (分组键, 显示名, 依据)。依据：id=设备自报，ip=按 IP 推测，ip_multi=同 IP 有多台，none=未知。"""
        if s.sn:
            return s.sn, s.sn, "id"
        if s.service != "mqtt":
            sns = self._sn_by_ip(s)
            if len(sns) == 1:
                return sns[0], sns[0], "ip"
            if sns:
                return "ip:" + s.ip, " / ".join(sns), "ip_multi"
        if s.user:
            return f"user:{s.user}@{s.ip}", s.user, "none"
        return (
            "ip:" + s.ip,
            s.target if s.service == "mqtt" and s.target else s.ip,
            "none",
        )

    def has_mqtt_match(self, s: Session) -> bool:
        return bool(self._sn_by_ip(s))

    def is_noise(self, s: Session) -> bool:
        """公网扫描器：没发过合法请求、错误也不像真设备，而且 IP 对不上任何设备。"""
        if s.valid or s.err_code in ("ca_rejected", "cert_time"):
            return False
        return s.service == "mqtt" or not self.has_mqtt_match(s)

    # ---- 汇总 ----
    def clients(self, kind: str) -> list[dict]:
        groups: dict[str, dict] = {}
        rows = [
            s
            for s in (*self.history, *self.active.values())
            if kind_of(s.service) == kind
        ]
        for s in sorted(rows, key=lambda x: x.start):
            if s.end is None and self.is_noise(s):
                continue
            key, name, basis = self.identify(s)
            g = groups.setdefault(
                key, {"key": key, "name": name, "basis": basis, "sessions": []}
            )
            if basis == "ip":
                g["basis"] = "ip"  # 组内有推测归属的会话，整组保留推测提示。
            g["sessions"].append(s)
        out = [self._summary(kind, g) for g in groups.values()]
        out.sort(key=lambda c: (c["state"] == "offline", -c["last_seen"]))
        return out[:100]

    def _summary(self, kind: str, g: dict) -> dict:
        ss: list[Session] = g["sessions"]
        last = ss[-1]
        live = [s for s in ss if s.end is None]
        cur = live[-1] if live else None
        tcp = cur.tcp() if cur else None
        now = time.time()
        if cur is None:
            state = (
                "active"
                if kind == "http" and now - (last.end or 0) < 300
                else "offline"
            )
        elif tcp and tcp["unacked"] and tcp["ack_age_ms"] > PEER_SILENT_MS:
            state = "silent"
        else:
            state = "online"
        errs = [s for s in ss if s.err_code]
        err = errs[-1] if errs else None
        ok_after = bool(err) and any(
            s.valid and not s.err_code and s.start > err.start for s in ss
        )
        return {
            "key": g["key"],
            "name": g["name"],
            "basis": g["basis"],
            "state": state,
            "service": last.service,
            "ip": last.ip,
            "user": last.user,
            "agent": last.agent,
            "tls": last.tls,
            "current": cur.view() if cur else None,
            "live": len(live),
            "tcp": tcp,
            "first_seen": int(ss[0].start * 1000),
            "last_seen": int((now if cur else last.end) * 1000),
            "count": len(ss),
            "errors": len(errs),
            "bytes": sum(s.bytes for s in ss),
            "last_error": {**err.view(), "recovered": ok_after} if err else None,
            "hints": diagnose(kind, ss, now),
            "recent": [s.view() for s in reversed(ss[-RECENT_SESSIONS:])],
        }

    def noise_view(self, kind: str) -> dict:
        rows = [s for s in self.noise if kind_of(s.service) == kind]
        reasons = collections.Counter(
            s.err_text or END_TEXT.get(s.end_code, s.end_code) or "没有发送请求"
            for s in rows
        )
        return {
            "total": self.noise_total[kind],
            "ips": len({s.ip for s in rows}),
            "reasons": reasons.most_common(6),
        }

    def view(self) -> dict:
        return {
            "clients": {k: self.clients(k) for k in ("ntrip", "http", "mqtt")},
            "noise": {k: self.noise_view(k) for k in ("ntrip", "http", "mqtt")},
            "mqtt_log": {"ok": self.mqtt_ok, "error": self.mqtt_error},
        }


def diagnose(kind: str, ss: list[Session], now: float) -> list[dict]:
    """按会话历史给出当前仍有意义的提示。level: err / warn。"""
    hints: list[dict] = []
    last = ss[-1]
    if last.err_code:
        hints.append({"level": "err", "text": last.err_text})
    if kind == "ntrip":
        relay = [
            s
            for s in ss
            if s.end_code
            in ("upstream_closed", "upstream_silent", "device_closed", "device_lost")
            and s.bytes
        ]
        cut = [
            s
            for s in relay[-3:]
            if s.end_code == "upstream_closed"
            and s.gga == 0
            and 45 <= s.end - s.start <= 80
        ]
        if len(cut) >= 2:
            hints.append(
                {
                    "level": "warn",
                    "text": "上游每约 60 秒断开一次，且设备没有上传 GGA：通常是设备没有有效定位（室内），也可能是 GGA 上报间隔被设为 0",
                }
            )
        elif (
            last.end is None
            and last.phase == "streaming"
            and last.gga == 0
            and now - last.start > 30
        ):
            hints.append(
                {
                    "level": "warn",
                    "text": "已连接但还没收到 GGA：设备可能没有有效定位，上游约 60 秒后可能断开",
                }
            )
    if kind == "mqtt":
        recent = [
            s for s in ss if s.end_code == "taken_over" and s.end and now - s.end < 1800
        ]
        if len(recent) >= 4:
            ips = len({s.ip for s in recent})
            hints.append(
                {
                    "level": "warn",
                    "text": f"30 分钟内被顶掉 {len(recent)} 次（来自 {ips} 个 IP）：设备在反复重连，或有两台设备用了同一个 SN",
                }
            )
    return hints


_DOCKER_TS = re.compile(
    r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{9}Z"
)


async def _broker_lines(reader: asyncio.StreamReader):
    """跳过超限的整行，防止重连时卡在同一条日志。"""
    discard = False
    while True:
        try:
            line = await reader.readuntil(b"\n")
        except asyncio.LimitOverrunError as exc:
            await reader.readexactly(exc.consumed)
            discard = True
        except asyncio.IncompleteReadError:
            return
        else:
            if not discard:
                yield line.decode("utf-8", "replace").rstrip()
            discard = False


async def follow_broker(tracker: Tracker, container: str, retry_s: float = 5):
    """启动时回放 24 小时，重连时从最后消费的 Docker 时间戳继续。"""
    parser = MqttLog(tracker)
    initial_since = str(int(time.time()) - 86400)
    cursor = ""
    at_cursor = 0
    while True:
        spawn = asyncio.create_task(
            asyncio.create_subprocess_exec(
                "docker",
                "logs",
                "-f",
                "--timestamps",
                "--since",
                cursor or initial_since,
                container,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.STDOUT,
                limit=16384,
            )
        )
        proc = None
        try:
            proc = await asyncio.shield(spawn)
            tracker.mqtt_ok, tracker.mqtt_error = True, ""
            replay, skip = cursor, at_cursor
            async for line in _broker_lines(proc.stdout):
                stamp, _, entry = line.partition(" ")
                if not _DOCKER_TS.fullmatch(stamp) or stamp < replay:
                    continue
                # --since 可能包含边界。计数保留同一时间戳的多条真实记录。
                if stamp == replay and skip:
                    skip -= 1
                    continue
                if stamp > cursor:
                    cursor, at_cursor = stamp, 0
                if stamp == cursor:
                    at_cursor += 1
                parser.feed(entry)
            code = await proc.wait()
            tracker.mqtt_error = f"docker logs 退出（{code}），正在重连"
        except OSError as exc:
            tracker.mqtt_error = f"无法读取 broker 日志（{type(exc).__name__}）"
        finally:
            tracker.mqtt_ok = False
            if proc is None and not spawn.cancelled():
                try:
                    proc = await spawn
                except OSError:
                    pass
            if proc is not None:
                if proc.returncode is None:
                    try:
                        proc.kill()
                    except ProcessLookupError:
                        pass
                # 先排空 pipe，否则子进程退出后 wait() 仍可能等待读端。
                while await proc.stdout.read(65536):
                    pass
                await proc.wait()
        await asyncio.sleep(retry_s)
