#!/usr/bin/env python3
"""Offline mock HTTP + WebSocket server for RTK web UI (stdlib only)."""

import argparse
import base64
from contextlib import closing
from dataclasses import dataclass
import gzip
import hashlib
import hmac
import http.client
import http.server
import itertools
import json
import math
import pathlib
import re
import secrets
import socket
import socketserver
import struct
import sys
import threading
import time
import urllib.parse
import urllib.request
from datetime import datetime, timezone

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_FRAME_BYTES = 1024
OTA_HDR_BYTES = 288
OTA_IMG_MAGIC = 0xE9
OTA_CHIP_ID_ESP32 = 0x0000
OTA_DESC_MAGIC = 0xABCD5432
OTA_DEFAULT_MAX = 0x1E0000  # partitions.csv app0/app1 大小
OTA_RECV_TIMEOUT_S = 30.0
OTA_TOTAL_TIMEOUT_S = 150.0
OTA_DRAIN_TIMEOUT_S = 0.25
OTA_ERR_HTTP: dict[str, int] = {
    "busy": 409,
    "state": 409,
    "length": 411,
    "too_large": 413,
    "bad_image": 400,
    "validate": 400,
    "timeout": 408,
    "aborted": 503,
    "flash": 500,
}

CA_TARGETS = ("mqtt", "ntrip", "http")
CA_MAX_BYTES = 4096
CA_DISPLAY_MAX = datetime(2106, 2, 7, 6, 28, 15, tzinfo=timezone.utc)  # 0xFFFFFFFF
CA_MAX_CERTS = 4
CA_ERR_HTTP: dict[str, int] = {
    "busy": 409,
    "size": 413,
    "digest": 400,
    "not_pem": 400,
    "not_ca": 400,
    "expired": 400,
    "storage": 500,
    "target": 400,
    "not_found": 404,
}
CA_ERR_CODE = {
    "busy": 1, "size": 2, "digest": 4, "not_pem": 5, "not_ca": 6,
    "expired": 7, "storage": 8, "target": 9, "not_found": 10,
}


def _der_at(data: bytes, pos: int) -> tuple[int, bytes, int]:
    """读取一个 DER TLV，拒绝不定长与非法的越界长度。"""
    if pos + 2 > len(data):
        raise ValueError("short header")
    tag = data[pos]
    first = data[pos + 1]
    pos += 2
    if first < 0x80:
        length = first
    elif first == 0x80:
        raise ValueError("indefinite length")
    else:
        count = first & 0x7F
        if count > 4 or pos + count > len(data):
            raise ValueError("bad length")
        length = int.from_bytes(data[pos:pos + count], "big")
        pos += count
    if pos + length > len(data):
        raise ValueError("truncated value")
    return tag, data[pos:pos + length], pos + length


def _der_items(value: bytes) -> list[tuple[int, bytes]]:
    """按顺序拆出一个 DER 构造值的全部子项。"""
    items: list[tuple[int, bytes]] = []
    pos = 0
    while pos < len(value):
        tag, body, pos = _der_at(value, pos)
        items.append((tag, body))
    return items


def _der_oid(value: bytes) -> str:
    """把 OID 内容字节解码为点分数字，仅用于匹配标准扩展。"""
    if not value:
        return ""
    parts = [value[0] // 40, value[0] % 40]
    acc = 0
    for byte in value[1:]:
        acc = (acc << 7) | (byte & 0x7F)
        if not byte & 0x80:
            parts.append(acc)
            acc = 0
    return ".".join(str(part) for part in parts)


def _der_name_cn(name: bytes) -> str:
    """取 subject 中最后一个 CN，兼容 UTF8/Printable/IA5 字符串。"""
    found = ""
    try:
        for tag, rdn in _der_items(name):
            if tag != 0x31:
                continue
            for _, attribute in _der_items(rdn):
                parts = _der_items(attribute)
                if len(parts) != 2 or parts[0][0] != 0x06:
                    continue
                if _der_oid(parts[0][1]) == "2.5.4.3" and parts[1][0] in (0x0C, 0x13, 0x16):
                    found = parts[1][1].decode("utf-8", "replace")
    except ValueError:
        return ""
    # 与固件一致：控制字符替换为空格，避免 JSON 转义撑大应答。
    return "".join(" " if ord(ch) < 0x20 or ord(ch) == 0x7F else ch for ch in found)


def _der_time(tag: int, value: bytes) -> datetime | None:
    """解析 UTCTime/GeneralizedTime 的 UTC 形式；其他形式视为不可判定。"""
    try:
        text = value.decode("ascii").strip()
        if tag == 0x17:
            for fmt in ("%y%m%d%H%M%SZ", "%y%m%d%H%MZ"):
                try:
                    parsed = datetime.strptime(text, fmt)
                except ValueError:
                    continue
                return parsed.replace(tzinfo=timezone.utc) if parsed.year >= 1970 else None
        if tag == 0x18:
            return datetime.strptime(text, "%Y%m%d%H%M%SZ").replace(tzinfo=timezone.utc)
    except (ValueError, UnicodeDecodeError):
        return None
    return None


def _der_is_ca(extensions: bytes) -> bool:
    """仅接受 basicConstraints 明确 cA=TRUE 的证书。"""
    try:
        outer = _der_items(extensions)
        if len(outer) != 1 or outer[0][0] != 0x30:
            return False
        for tag, extension in _der_items(outer[0][1]):
            if tag != 0x30:
                continue
            parts = _der_items(extension)
            if len(parts) < 2 or parts[0][0] != 0x06 or _der_oid(parts[0][1]) != "2.5.29.19":
                continue
            index = 1
            if parts[index][0] == 0x01:
                index += 1
            if index >= len(parts) or parts[index][0] != 0x04:
                return False
            inner_tag, inner, _ = _der_at(parts[index][1], 0)
            if inner_tag != 0x30:
                return False
            fields = _der_items(inner)
            return bool(fields and fields[0][0] == 0x01 and fields[0][1] != b"\x00")
    except (ValueError, IndexError):
        return False
    return False


def _parse_ca_cert(der: bytes) -> dict | None:
    """取出 CN、有效期与 CA 标志；结构异常时返回 None。"""
    try:
        tag, cert, _ = _der_at(der, 0)
        if tag != 0x30:
            return None
        parts = _der_items(cert)
        if not parts or parts[0][0] != 0x30:
            return None
        fields = _der_items(parts[0][1])
        index = 1 if fields and fields[0][0] == 0xA0 else 0
        if len(fields) < index + 5:
            return None
        validity = _der_items(fields[index + 3][1])
        if len(validity) != 2:
            return None
        not_before = _der_time(validity[0][0], validity[0][1])
        not_after = _der_time(validity[1][0], validity[1][1])
        extensions = b""
        for tag2, body in fields[index + 5:]:
            if tag2 == 0xA3:
                extensions = body
        return {
            "cn": _der_name_cn(fields[index + 4][1]),
            "not_before": not_before,
            "not_after": not_after,
            "ca": _der_is_ca(extensions) if extensions else False,
        }
    except (ValueError, IndexError):
        return None
WS_ERRORS = (
    "bad_json", "too_long", "unknown_key", "bad_value", "locked",
    "busy", "unsupported", "failed", "timeout",
)
GNSS_FIX = {
    "none": ("none", None),
    "nofix": ("none", None),
    "single": ("single", 2200),
    "float": ("float", 180),
    "fixed": ("fixed", 12),
}
TELEMETRY_SCENARIOS = {*GNSS_FIX, "reconnect"}
INVALID_GNSS_TEXT = {
    "model": "<script>document.body.hidden=true</script>",
    "fw": '<img src=x onerror="this.hidden=true">',
}
CELLULAR_CAPS = {
    "net.enable": [0, 1],
    "net.apn": {"maxLen": 31},
    "net.user": {"maxLen": 31},
    "net.pass": {"maxLen": 31},
    "net.auth": {"min": 0, "max": 3},
    "ntrip.enable": [0, 1],
    "ntrip.tls": [0, 1],
    "ntrip.host": {"maxLen": 63},
    "ntrip.port": {"min": 1, "max": 65535},
    "ntrip.mount": {"maxLen": 31},
    "ntrip.user": {"maxLen": 16},
    "ntrip.pass": {"maxLen": 16},
    "ntrip.gga_interval": {"min": 0, "max": 60},
    "rtcm.source": ["auto", "phone", "ntrip"],
    "mqtt.enable": [0, 1],
    "mqtt.host": {"maxLen": 63},
    "mqtt.client_id": {"maxLen": 15},
    "mqtt.user": {"maxLen": 15},
    "mqtt.port": {"min": 1, "max": 65535},
    "mqtt.tls": [0, 1],
    "mqtt.pass": {"maxLen": 63},
    "mqtt.interval": {"min": 1, "max": 3600},
}
NETLOST_CAPS = {
    "ind.netlost.enable": [0, 1],
    "ind.netlost.threshold_s": {"min": 10, "max": 3600},
    "ind.netlost.beep": [0, 1],
    "ind.netlost.mask": {"min": 1, "max": 7},
}
MQTT_SCENARIOS = {
    "mqtt-online": "蜂窝已就绪，MQTT 在线并周期发布遥测。",
    "mqtt-warn": "蜂窝已就绪，MQTT 在线且收到服务器报警（warn=1）。",
    "mqtt-backoff": "蜂窝已就绪，MQTT 退避重试且带错误码（err=-5）。",
}
TABLE_SCENARIOS = {
    "table-ok": "源表返回两条挂载点。",
    "table-empty": "源表返回空列表。",
    "table-timeout": "源表命令无应答。",
    "table-error": "源表失败，依次返回 failed、busy。",
}
FENCE_SCENARIOS = {
    "fence": "围栏：10 槽、40 点示例围栏、16 类报警档案与改动记录，支持 §10 全部命令。",
    "fence-ext": "同 fence；POST /mock/fence-ext 模拟 MQTT 外部修改槽 0（用于冲突提醒）。",
}
FENCE_CMDS = {"time.sync", "fence.list", "fence.get", "fence.put", "fence.patch", "fence.del", "fence.log",
              "alarm.profile.get", "alarm.profile.set"}
FENCE_CAPS = {"slots": 10, "max_points": 40, "types": 16, "sounds": 1}
FENCE_PAGE_POINTS = 16
FENCE_METADATA_LIMITS = {"en": (0, 1), "led": (0, 1), "beep": (0, 1), "motor": (0, 1),
                         "warn": (1, 2), "type": (0, FENCE_CAPS["types"] - 1)}
FENCE_EPOCH_MIN = 1704067200000
FENCE_EPOCH_MAX = 3471292800000
SCENARIOS = {
    "normal": "沿用默认模拟行为。",
    "none": "GNSS 无定位，遥测发送空卫星表与无定位解。",
    "nofix": "GNSS 无定位，省略 hacc_mm。",
    "single": "GNSS 单点定位。",
    "float": "GNSS RTK 浮点解。",
    "fixed": "GNSS RTK 固定解。",
    "limited": "省略星座、截止角和蜂窝能力，目录只含 GGA、RMC。",
    "caps-change": "连接 20 秒后更新普通速率能力，保留蜂窝能力。",
    "gnss-fail": "GNSS 状态组只包含 state=failed。",
    "cell-offline": "蜂窝尚未注册，CSQ 为 99。",
    "cell-pending": "蜂窝启用中，状态包含 enable_pending:true 且随 net.enable 切换。",
    "ntrip-fail": "蜂窝已就绪，NTRIP 连接出错。",
    **MQTT_SCENARIOS,
    "corr-phone": "手簿通过蓝牙持续转发 RTCM。",
    "corr-none": "有蜂窝和蓝牙能力，但没有差分数据。",
    "catalog-ignored": "输出目录包含 ignored>0、历史非法周期与禁 Off 行。",
    "diag-trunc": "cmd diag 返回 truncated:true，cmd diag.tasks 返回任务栈快照。",
    "ack-timeout": "指定键不回 ACK。",
    "ack-late": "指定键的 ACK 延迟 4 秒。",
    "ack-error": "指定键依协议顺序循环返回全部 WS 错误码。",
    "save-fail": "保存命令返回 failed。",
    "save-timeout": "保存命令无应答。",
    "disconnect": "连接 30 秒后断开 WS，持续离线。",
    "reconnect": "连接 30 秒后断开 WS，5 秒后可重连。",
    **TABLE_SCENARIOS,
    "ota-ok": "有效固件上传成功并模拟重启。",
    "ota-fail": "依序循环注入全部 OTA 上传错误，回滚返回 no_valid_other。",
    "ota-stall": "限制上传读取速度，触发停滞。",
    "ota-busy": "上传及回滚返回 409 busy。",
    "ota-info-fail": "固件信息端点返回 500 flash。",
    "factory-locked": "解锁一律返回 bad_value。",
    "pins-disabled": "首次配置（setup=pins_disabled），模拟引脚覆盖启动失败被停用。",
    "pins-invalid": "首次配置（setup=pins_invalid），模拟引脚覆盖记录损坏或校验失败。",
    "netlost-omit": "能力包含断网告警键，但 config 快照省略（模拟 1024 B 截断）。",
    "invalid": "混入畸形和未知设备帧及含 HTML 的设备文本。",
    **FENCE_SCENARIOS,
}
CELLULAR_SCENARIOS = {
    "caps-change", "cell-offline", "cell-pending", "ntrip-fail", "corr-none",
    *TABLE_SCENARIOS, *MQTT_SCENARIOS,
}
SCENARIO_DELAYS = {"caps-change": 20.0, "disconnect": 30.0, "reconnect": 30.0}
RECONNECT_DELAY_S = 5.0
ACK_LATE_S = 4.0
MAC_RE = re.compile(r"([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}")
SN_RE = re.compile(r"[0-9A-Za-z-]{1,16}")
PN_RE = re.compile(r"(?:[0-9]{13})?")

VALID_BOOL = {"0", "1"}
OUTPUT_WHOLE = (0, 1000, 2000, 3000, 5000, 10000)
OUTPUT_RTCM = (0, 1000, 2000, 5000, 10000)
OUTPUT_BASE = {
    1005: 1000, 1006: 0, 1033: 10000, 1074: 1000, 1084: 1000, 1094: 1000,
    1124: 1000, 1077: 0, 1087: 0, 1097: 0, 1127: 0,
}
CONST_KEYS = {
    "gnss.const.gps",
    "gnss.const.bds",
    "gnss.const.glo",
    "gnss.const.gal",
}
CAPTIVE_PROBE_PATHS = (
    "/generate_204",
    "/gen_204",
    "/hotspot-detect.html",
    "/library/test/success.html",
    "/connecttest.txt",
    "/ncsi.txt",
    "/redirect",
)


def parse_esp_app_header(data: bytes) -> tuple[str, bytes] | None:
    """解析 ESP-IDF 镜像头与 esp_app_desc_t，返回 (version, project_name_bytes) 或 None。"""
    if len(data) < OTA_HDR_BYTES or data[0] != OTA_IMG_MAGIC:
        return None
    (chip_id,) = struct.unpack_from("<H", data, 12)
    if chip_id != OTA_CHIP_ID_ESP32:
        return None
    (magic_word,) = struct.unpack_from("<I", data, 32)
    if magic_word != OTA_DESC_MAGIC:
        return None
    ver_bytes = data[48:80].split(b"\x00", 1)[0]
    proj_bytes = data[80:112].split(b"\x00", 1)[0]
    version = ver_bytes.decode("utf-8", errors="replace")
    return version, proj_bytes


def build_mock_firmware(
    version: str,
    project: str = "rtk_main",
    total_size: int = 4096,
    img_magic: int = OTA_IMG_MAGIC,
    desc_magic: int = OTA_DESC_MAGIC,
    chip_id: int = OTA_CHIP_ID_ESP32,
    raw_version: bytes | None = None,
    raw_project: bytes | None = None,
) -> bytes:
    """构造带合法或指定畸形 esp_app_desc_t 头的测试固件字节串。"""
    size = max(total_size, OTA_HDR_BYTES)
    buf = bytearray(size)
    buf[0] = img_magic & 0xFF
    struct.pack_into("<H", buf, 12, chip_id & 0xFFFF)
    struct.pack_into("<I", buf, 32, desc_magic & 0xFFFFFFFF)
    ver_b = (raw_version if raw_version is not None else version.encode("utf-8"))[:32]
    proj_b = (raw_project if raw_project is not None else project.encode("utf-8"))[:32]
    buf[48 : 48 + len(ver_b)] = ver_b
    buf[80 : 80 + len(proj_b)] = proj_b
    return bytes(buf[:total_size])


@dataclass
class FencePutDraft:
    """仅属于发起上传的 WebSocket，断开后随 handler 一并释放。"""

    slot: int
    pages: int
    next_page: int
    fence: dict


AUTH_IDLE_S = 900
AUTH_MAX_SESSIONS = 4
AUTH_MAX_FAILURES = 5
AUTH_LOCK_S = 30
AUTH_MAX_BODY = 288
AUTH_READ_S = 5.0
AUTH_ITERATIONS = 4096
AUTH_USER = "admin"
AUTH_DEFAULT_PASSWORD = "12345678"
AUTH_CLOSE_CODE = 4401
AUTH_COOKIE_FLAGS = "Path=/; HttpOnly; SameSite=Strict"


@dataclass(eq=False)
class AuthSession:
    """Stable WS binding through cookie rotation."""

    touched: float
    sockets: dict[socket.socket, threading.Lock]
    active: bool = True


class MockAuth:
    """Serializes authentication while HTTP and WS handlers run in different threads."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.sessions: dict[str, AuthSession] = {}
        self.salt = secrets.token_bytes(16)
        self.password_hash = self.derive(AUTH_DEFAULT_PASSWORD)
        self.default_password = True
        self.failures = 0
        self.deadline = 0.0

    def derive(self, password: str) -> bytes:
        return hashlib.pbkdf2_hmac("sha256", password.encode("ascii"), self.salt, AUTH_ITERATIONS)

    def replace_password(self, password: str) -> None:
        self.salt = secrets.token_bytes(16)
        self.password_hash = self.derive(password)
        self.default_password = False

    def verify(self, token: str | None) -> AuthSession | None:
        """Refresh a valid token. Caller holds the auth lock."""
        session = self.sessions.get(token) if token else None
        now = time.monotonic()
        if session is None or not session.active or now - session.touched >= AUTH_IDLE_S:
            return None
        session.touched = now
        return session

    def revoke(self, token: str) -> list[tuple[socket.socket, threading.Lock]]:
        """Invalidate a session and return its sockets for closing outside the auth lock."""
        session = self.sessions.pop(token)
        session.active = False
        return list(session.sockets.items())

    def status(self) -> dict:
        return {"ok": True, "user": AUTH_USER, "default_pw": self.default_password, "safe_defaults": False}

    def locked(self) -> int:
        """Return the rounded-up lock time. Caller holds the auth lock."""
        left = max(0, math.ceil(self.deadline - time.monotonic()))
        if self.deadline and not left:
            self.failures = 0
            self.deadline = 0.0
        return left


def close_auth_sockets(sockets: list[tuple[socket.socket, threading.Lock]]) -> None:
    for sock, send_lock in sockets:
        try:
            ws_send_close(sock, send_lock, AUTH_CLOSE_CODE)
        except OSError:
            pass
        try:
            sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


class MockState:
    """Shared mutable device state for the mock server."""

    def __init__(
        self,
        unlock_token: str = "123456",
        no_const: bool = False,
        caps_cm680: bool = False,
        ota_err: str | None = None,
        ota_slow_kbps: float = 0.0,
        ota_max: int = OTA_DEFAULT_MAX,
        no_ota: bool = False,
        ca_busy: bool = False,
        ca_storage: bool = False,
        ca_time_known: bool = True,
        scenario: str = "normal",
        scenario_key: str = "gnss.rate",
        scenario_delay_s: float | None = None,
    ) -> None:
        """初始化所选场景的设备状态和错误序列。"""
        self.lock = threading.Lock()
        self.unlock_token = unlock_token
        self.scenario = scenario
        self.scenario_key = scenario_key
        self.scenario_delay_s = scenario_delay_s
        self.scenario_deadline: float | None = None
        self.ws_offline_until: float | None = None
        self.changed_rates: list[int] | None = None
        self.cellular = scenario in CELLULAR_SCENARIOS
        self.enable_pending: bool = scenario == "cell-pending"
        self.config_version: int = 0
        self.ws_errors = itertools.cycle(WS_ERRORS)
        self.ota_errors = itertools.cycle(OTA_ERR_HTTP)
        self.table_errors = itertools.cycle(("failed", "busy"))
        self.no_const = no_const or caps_cm680 or scenario == "limited"
        self.caps_cm680 = caps_cm680
        self.force_err: str | None = None
        self.drop_ack_key: str | None = None
        self.gnss_none: bool = False
        self.wl_version: int = 0
        self.start_time = time.monotonic()
        self.rtcm_rx = {"ntrip": 0, "phone": 0}
        self.rtcm_last_s: dict[str, int] = {}
        # 精确到达时刻（秒，相对启动），用于计算 age_ms；rtcm_last_s 只做每秒限流。
        self.rtcm_last_at: dict[str, float] = {}
        self.ota_running: str = "0.1.0-mock"
        self.ota_project: str = "rtk_main"
        self.ota_part: str = "app0"
        self.ota_state: str = "valid"
        self.ota_other: str | None = "0.0.9-mock" if scenario in ("ota-fail", "ota-busy") else None
        self.ota_max: int = ota_max
        self.ota_busy: bool = False
        self.ota_rebooting: bool = False
        self.ota_pending_ver: str | None = None
        self.ota_pending_part: str | None = None
        self.ota_reboot_timer: threading.Timer | None = None
        self.ota_err: str | None = ota_err or ("busy" if scenario == "ota-busy" else None)
        self.ota_slow_kbps: float = ota_slow_kbps
        if scenario == "ota-stall" and ota_slow_kbps == 0:
            # 合法镜像的最短请求体也会超过设备上传总时限。
            self.ota_slow_kbps = 1.0 / 1024.0
        self.ota_reboot_ms: int = 1500
        self.ota_recv_timeout_s: float = OTA_RECV_TIMEOUT_S
        self.ota_total_timeout_s: float = OTA_TOTAL_TIMEOUT_S
        self.ota_drain_timeout_s: float = OTA_DRAIN_TIMEOUT_S
        self.no_ota: bool = no_ota
        self.ca_slots: dict[str, dict | None] = {target: None for target in CA_TARGETS}
        self.ca_busy: bool = ca_busy
        self.ca_storage: bool = ca_storage
        self.ca_time_known: bool = ca_time_known
        self.ws_clients: set[socket.socket] = set()
        self.whitelist = ["AA:BB:CC:DD:EE:01", "AA:BB:CC:DD:EE:02"]
        self.config: dict[str, object] = {
            "gnss.rate": 10,
            "gga_gate": {"enabled": False, "min_sats": 8},
            "bt.pair_next": 0,
            "factory.sn": "P2A0001",
            "factory.pn": "1221160311112",
            "ind.netlost.enable": True,
            "ind.netlost.threshold_s": 300,
            "ind.netlost.beep": False,
            "ind.netlost.mask": 7,
        }
        if scenario == "netlost-omit":
            for key in NETLOST_CAPS:
                self.config.pop(key, None)
        self.output_overrides: dict[str, int] = {"RMC": 300} if scenario == "catalog-ignored" else {}
        if not self.no_const:
            self.config.update(
                {
                    "gnss.const.gps": 1,
                    "gnss.const.bds": 1,
                    "gnss.const.glo": 1,
                    "gnss.const.gal": 1,
                    "gnss.cutoff": 15,
                }
            )
        if self.cellular:
            mqtt_on = scenario in MQTT_SCENARIOS
            self.config.update({
                "net.enable": True, "net.apn": "", "net.user": "", "net.auth": 0,
                "net.pass": {"value": "", "set": False},
                "ntrip.tls": False, "ntrip.enable": scenario == "ntrip-fail", "ntrip.host": "caster.example.test",
                "ntrip.port": 2101, "ntrip.mount": "", "ntrip.user": "",
                "ntrip.pass": {"value": "", "set": False},
                "ntrip.gga_interval": 5, "rtcm.source": "auto",
                "mqtt.enable": mqtt_on,
                "mqtt.host": "broker.example.test" if mqtt_on else "",
                "mqtt.client_id": "", "mqtt.user": "",
                "mqtt.port": 8883, "mqtt.tls": True,
                "mqtt.pass": {"value": "", "set": mqtt_on},
                "mqtt.interval": 5,
            })
        self.mqtt_pub_ok = 12 if scenario in ("mqtt-online", "mqtt-warn") else 0
        self.mqtt_pub_fail = 3 if scenario == "mqtt-backoff" else 0
        self.mqtt_rx = 2 if scenario == "mqtt-warn" else 1 if scenario == "mqtt-online" else 0
        self.mqtt_last_s: int | None = None
        self.fence_on = scenario in FENCE_SCENARIOS
        if self.fence_on:
            self.init_fence()
        # 工厂引脚覆盖（契约 §2、§5）：模拟常见默认引脚及受限校验。
        self.pin_defaults: dict[int, int] = {
            1: 16, 2: 17, 3: 4, 4: 26, 5: 25, 6: 27, 7: 21, 8: 22, 12: 2, 13: 13, 14: 14,
        }
        self.pin_input_funcs: set[int] = {1, 4, 11}
        self.pin_overrides: dict[int, int] = {1: 18} if scenario == "pins-disabled" else {}
        self.pin_state: str = (
            "disabled" if scenario == "pins-disabled"
            else "invalid" if scenario == "pins-invalid"
            else "none"
        )
        self.pin_applied: bool = False

    def ca_view(self, target: str) -> dict:
        """返回单个 CA 槽的公开摘要，绝不暴露 PEM。"""
        slot = self.ca_slots[target]
        if slot is None:
            return {"ok": True, "target": target, "state": "none"}
        state = "time_unknown"
        if self.ca_time_known:
            state = "expired" if time.time() > slot["not_after_ts"] else "valid"
        return {
            "ok": True, "target": target, "state": state, "size": slot["size"],
            "sha256": slot["sha256"], "not_after": slot["not_after"], "cn": slot["cn"],
        }

    # ---- 电子围栏（ws-protocol §10）：内存模型，调用方持锁 ----
    def init_fence(self) -> None:
        """建立 3 个已用槽（含 40 点围栏）、默认报警档案与启动期改动记录。"""
        # 近似椭圆并带 3 瓣起伏，便于肉眼核对缩放与顶点序号。
        ring = [(399000000 + round(8000 * (1 + 0.15 * math.cos(3 * math.tau * i / 40)) * math.sin(math.tau * i / 40)),
                 1164000000 + round(12000 * (1 + 0.15 * math.cos(3 * math.tau * i / 40)) * math.cos(math.tau * i / 40)))
                for i in range(40)]
        self.fence_slots: list[dict | None] = [None] * 10
        self.fence_vers = [0] * 10
        self.fence_slots[0] = {"name": "Field-A", "en": 1, "led": 1, "beep": 1, "motor": 0,
                               "warn": 2, "type": 0, "src": "mqtt", "pts": ring}
        self.fence_slots[3] = {"name": "Gate", "en": 1, "led": 1, "beep": 0, "motor": 1, "warn": 1,
                               "type": 3, "src": "web", "pts": [(399100000, 1164100000), (399100000, 1164110000),
                                                                  (399110000, 1164110000), (399110000, 1164100000)]}
        self.fence_slots[7] = {"name": "\u5de5\u5730\u0042", "en": 0, "led": 0, "beep": 1, "motor": 0,
                               "warn": 2, "type": 15, "src": "boot", "pts": [
                                   (399200000, 1164200000), (399200000, 1164230000), (399220000, 1164250000),
                                   (399240000, 1164230000), (399240000, 1164200000)]}
        self.fence_vers[0], self.fence_vers[3], self.fence_vers[7] = 3, 1, 2
        self.fence_set_ver = 6
        self.fence_rev = 3
        self.fence_profile = [[1, 0, -1, 0] for _ in range(16)]
        self.fence_time: int | None = None
        self.fence_log: list[list] = [
            [1200, "uptime", "boot", "put", 0, 1, 0], [1210, "uptime", "mqtt", "patch", 0, 3, 0],
            [1500, "uptime", "web", "put", 3, 1, 0],
        ]

    def fence_status(self) -> dict:
        """生成 status.fence；报警槽取首个启用槽，仅用于演示报警条。"""
        slot = next((i for i, f in enumerate(self.fence_slots) if f and f["en"]), -1)
        return {"set_ver": self.fence_set_ver, "profile_rev": self.fence_rev,
                "alarm": 1 if slot >= 0 else 0, "slot": slot}

    def fence_note(self, src: str, op: str, slot: int, ver: int, code: int) -> None:
        """追加一条改动记录；校时后用 unix 秒，否则用 uptime 毫秒。最多保留 16 条。"""
        if self.fence_time is None:
            stamp: list = [int((time.monotonic() - self.start_time) * 1000), "uptime"]
        else:
            stamp = [int(time.time()), "browser"]
        self.fence_log.append([*stamp, src, op, slot, ver, code])
        del self.fence_log[:-16]

    def fence_ext_change(self) -> None:
        """模拟 MQTT 修改槽 0：改名、版本与 set_ver 递增并写入记录。"""
        with self.lock:
            slot = self.fence_slots[0]
            if slot is None:
                return
            slot["name"], slot["src"] = "MQTT-Edit", "mqtt"
            self.fence_vers[0] += 1
            self.fence_set_ver += 1
            self.fence_note("mqtt", "patch", 0, self.fence_vers[0], 0)

    @staticmethod
    def fence_metadata(args: dict) -> dict:
        """校验已给出的元数据字段。put 另要求字段齐全。"""
        changes = {}
        for key, (lo, hi) in FENCE_METADATA_LIMITS.items():
            if key in args:
                val = args[key]
                if type(val) is not int or not lo <= val <= hi:
                    raise ValueError(key)
                changes[key] = val
        if "name" in args:
            name = args["name"]
            if not isinstance(name, str) or not name.strip() or "\0" in name or len(name.encode("utf-8")) > 16:
                raise ValueError("name")
            changes["name"] = name
        return changes

    def fence_commit(self, slot: int, fence: dict, op: str) -> dict:
        """在持锁期间写入完整记录并更新版本和改动日志。"""
        name = fence["name"]
        if any(f and i != slot and f["name"] == name for i, f in enumerate(self.fence_slots)):
            self.fence_note("web", "reject", slot, self.fence_vers[slot], 33)
            return {"ok": False, "err": "dup_name"}
        self.fence_slots[slot] = {**fence, "src": "web"}
        self.fence_vers[slot] += 1
        self.fence_set_ver += 1
        self.fence_note("web", op, slot, self.fence_vers[slot], 0)
        return {"ok": True, "ver": self.fence_vers[slot], "set_ver": self.fence_set_ver}

    def fence_put(self, args: object, draft: FencePutDraft | None) -> tuple[dict, FencePutDraft | None]:
        """累积单连接分页，末页校验通过后一次写入。调用方持锁。"""
        bad = {"ok": False, "err": "bad_value"}
        if not isinstance(args, dict):
            return bad, None
        slot, page, pages, encoded = (args.get(k) for k in ("slot", "page", "pages", "pts"))
        if (any(type(v) is not int for v in (slot, page, pages)) or
                not 0 <= slot < FENCE_CAPS["slots"] or not 0 <= page < pages <= 3 or
                not isinstance(encoded, str)):
            return bad, None
        points = []
        pairs = encoded.split(";")
        if not 1 <= len(pairs) <= FENCE_PAGE_POINTS:
            return bad, None
        for pair in pairs:
            if re.fullmatch(r"-?[0-9]+,-?[0-9]+", pair) is None:
                return bad, None
            lat, lon = map(int, pair.split(","))
            if abs(lat) > 900_000_000 or abs(lon) > 1_800_000_000:
                return bad, None
            points.append((lat, lon))
        if page == 0:
            try:
                metadata = self.fence_metadata(args)
            except ValueError:
                return bad, None
            if len(metadata) != len(FENCE_METADATA_LIMITS) + 1:
                return bad, None
            draft = FencePutDraft(slot, pages, 0, {**metadata, "pts": []})
        if draft is None or (draft.slot, draft.next_page, draft.pages) != (slot, page, pages):
            return bad, None
        pts = draft.fence["pts"]
        if len(pts) + len(points) > FENCE_CAPS["max_points"]:
            return bad, None
        pts.extend(points)
        if page < pages - 1:
            draft.next_page += 1
            return {"ok": True}, draft
        if len(pts) < 3 or pts[0] == pts[-1]:
            return bad, None
        return self.fence_commit(slot, draft.fence, "put"), None

    def fence_cmd(self, rid: int, name: str, args: object) -> dict:
        """处理 §10 的 8 条命令，返回应答帧。调用方持锁。"""
        a: dict = args if isinstance(args, dict) else {}
        err = lambda e: {"t": "ack", "id": rid, "ok": False, "err": e}  # noqa: E731
        ok = lambda **kw: {"t": "ack", "id": rid, "ok": True, **kw}  # noqa: E731
        def num(key: str, lo: int, hi: int) -> int | None:
            v = a.get(key)
            return v if isinstance(v, int) and lo <= v <= hi else None
        if name == "time.sync":
            v = num("epoch_ms", FENCE_EPOCH_MIN, FENCE_EPOCH_MAX - 1)
            if v is None:
                return err("bad_value")
            self.fence_time = v
            return ok(ts_src="browser")
        if name == "fence.log":
            return {"t": "fence.log", "id": rid, "items": self.fence_log[-16:]}
        if name == "alarm.profile.get":
            return {"t": "alarm.profile", "id": rid, "rev": self.fence_rev, "items": self.fence_profile}
        if name == "alarm.profile.set":
            vals = (num("type", 0, 15), num("mode", 0, 3), num("sound", 0, FENCE_CAPS["sounds"] - 1),
                    num("blink_ms", -1, 2000), num("motor", 0, 1))
            if any(v is None for v in vals) or 0 < vals[3] < 100:
                return err("bad_value")
            self.fence_profile[vals[0]] = list(vals[1:])
            self.fence_rev += 1
            self.fence_note("web", "profile", 255, self.fence_rev, 0)
            return ok(rev=self.fence_rev)
        if name == "fence.list":
            page = num("page", 0, 1)
            if page is None:
                return err("bad_value")
            items = []
            for i in range(page * 5, page * 5 + 5):
                f = self.fence_slots[i]
                if f is None:
                    items.append({"slot": i, "ver": self.fence_vers[i], "n": 0, "src": "boot"})
                else:
                    items.append({"slot": i, "ver": self.fence_vers[i], "name": f["name"], "en": f["en"],
                                  "led": f["led"], "beep": f["beep"], "motor": f["motor"], "warn": f["warn"],
                                  "type": f["type"], "n": len(f["pts"]), "src": f["src"]})
            return {"t": "fence.list", "id": rid, "set_ver": self.fence_set_ver, "page": page, "pages": 2,
                    "items": items}
        slot_no = num("slot", 0, 9)
        if slot_no is None:
            return err("bad_value")
        f = self.fence_slots[slot_no]
        if f is None:
            return err("not_found")
        if name == "fence.get":
            pages = (len(f["pts"]) + FENCE_PAGE_POINTS - 1) // FENCE_PAGE_POINTS
            page = num("page", 0, pages - 1)
            if page is None:
                return err("bad_value")
            offset = page * FENCE_PAGE_POINTS
            return {"t": "fence.get", "id": rid, "slot": slot_no, "ver": self.fence_vers[slot_no], "page": page,
                    "pages": pages, "pts": [list(p) for p in f["pts"][offset:offset + FENCE_PAGE_POINTS]]}
        if name == "fence.del":
            self.fence_slots[slot_no] = None
            self.fence_vers[slot_no] += 1
            self.fence_set_ver += 1
            self.fence_note("web", "del", slot_no, self.fence_vers[slot_no], 0)
            return ok(ver=self.fence_vers[slot_no], set_ver=self.fence_set_ver)
        if name == "fence.patch":
            try:
                changes = self.fence_metadata(a)
            except ValueError:
                return err("bad_value")
            if not changes:
                return err("bad_value")
            return {"t": "ack", "id": rid, **self.fence_commit(slot_no, {**f, **changes}, "patch")}
        return err("unsupported")

    def factory_pins_get(self, rid: int) -> dict:
        """返回当前模拟设备的引脚覆盖快照（ws-protocol §12.3）。"""
        items = []
        for fid in sorted(self.pin_defaults):
            entry: dict[str, int] = {"f": fid, "d": self.pin_defaults[fid]}
            if fid in self.pin_overrides:
                entry["v"] = self.pin_overrides[fid]
            items.append(entry)
        return {
            "t": "factory.pins",
            "id": rid,
            "state": self.pin_state,
            "applied": self.pin_applied,
            "items": items,
        }

    def factory_pins_set(self, rid: int, args: object) -> dict:
        """校验并更新模拟设备的引脚覆盖（ws-protocol §12.4）。"""
        if not isinstance(args, dict):
            return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
        pins_raw = args.get("pins")
        confirm = args.get("confirm", 0)
        if not isinstance(pins_raw, str) or isinstance(confirm, bool) or confirm not in (0, 1):
            return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
        if pins_raw == "":
            self.pin_overrides = {}
            self.pin_state = "none"
            return {"t": "ack", "id": rid, "ok": True}
        parsed: dict[int, int] = {}
        for part in pins_raw.split(","):
            if "=" not in part or " " in part:
                return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
            left, right = part.split("=", 1)
            if not left.isdigit() or not right.isdigit():
                return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
            if (len(left) > 1 and left[0] == "0") or (len(right) > 1 and right[0] == "0"):
                return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
            fid, gpio = int(left), int(right)
            if fid < 1 or fid in parsed or gpio > 39:
                return {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
            parsed[fid] = gpio
        # 逐项执行模拟硬件约束校验。
        merged = dict(self.pin_defaults)
        for fid, gpio in parsed.items():
            if fid not in self.pin_defaults:
                return {"t": "ack", "id": rid, "ok": False, "err": "pin_unsupported", "f": fid, "gpio": gpio}
            if 6 <= gpio <= 11:
                return {"t": "ack", "id": rid, "ok": False, "err": "pin_flash", "f": fid, "gpio": gpio}
            if gpio >= 34 and fid not in self.pin_input_funcs:
                return {"t": "ack", "id": rid, "ok": False, "err": "pin_input_only", "f": fid, "gpio": gpio}
            merged[fid] = gpio
        seen_gpio: dict[int, int] = {}
        for fid in sorted(merged):
            gpio = merged[fid]
            if gpio in (1, 3) or gpio in seen_gpio:
                return {"t": "ack", "id": rid, "ok": False, "err": "pin_conflict", "f": fid, "gpio": gpio}
            seen_gpio[gpio] = fid
        for fid, gpio in parsed.items():
            if gpio in (0, 2, 5, 12, 15) and gpio != self.pin_defaults[fid] and confirm != 1:
                return {"t": "ack", "id": rid, "ok": False, "err": "pin_strapping", "f": fid, "gpio": gpio}
        self.pin_overrides = {fid: gpio for fid, gpio in parsed.items() if gpio != self.pin_defaults[fid]}
        self.pin_state = "pending" if self.pin_overrides else "none"
        return {"t": "ack", "id": rid, "ok": True}

    def caps(self) -> dict[str, object]:
        result: dict[str, object] = {
            "bt.wl.add": {"min": 17, "max": 17},
            "bt.wl.del": {"min": 17, "max": 17},
            "bt.pair_next": [0, 1],
            "factory.sn": {"min": 1, "max": 16},
            "factory.pn": {"maxLen": 13},
            "factory.pins": {"max": 14},
            **NETLOST_CAPS,
            "corr.links": ["bt", "cell"] if self.cellular else ["bt"],
        }
        if self.scenario in TELEMETRY_SCENARIOS:
            result["tele"] = ["sats", "pos"]
        if self.fence_on:
            result["fence"] = dict(FENCE_CAPS)
        if self.gnss_none:
            return result
        result.update({
            "gnss.rate": self.changed_rates or ([1, 2, 5, 10] if self.caps_cm680 else [1, 2, 5, 10, 20]),
            "gnss.gga_gate.enabled": [0, 1],
            "gnss.gga_gate.min_sats": {"min": 0, "max": 40},
        })
        if not self.no_const:
            result.update({key: [0, 1] for key in CONST_KEYS})
            result["gnss.cutoff"] = {"min": 0, "max": 90}
        return result

    def correction(self, now: float, ntrip_streaming: bool) -> dict:
        """采样模拟设备差分流，调用方持锁，每秒最多计入一个块。"""
        elapsed = now - self.start_time
        second = int(elapsed)
        mode = self.config.get("rtcm.source", "auto")
        if self.cellular and not self.config["net.enable"]:
            mode = "phone"
        source = None
        if self.scenario == "corr-phone":
            source = "phone"
        elif ntrip_streaming and mode != "phone":
            source = "ntrip"
        if source is not None and self.rtcm_last_s.get(source) != second:
            self.rtcm_last_s[source] = second
            self.rtcm_last_at[source] = elapsed
            self.rtcm_rx[source] = (self.rtcm_rx[source] + 256) & 0xFFFFFFFF

        corr = {"mode": mode, "active": "none", "link": "none", "rx": dict(self.rtcm_rx), "drop": 0}
        latest = max(self.rtcm_last_at, key=self.rtcm_last_at.__getitem__, default=None)
        if latest is not None:
            age_ms = int((elapsed - self.rtcm_last_at[latest]) * 1000)
            if age_ms < 5000:
                corr.update(active=latest, link="cell" if latest == "ntrip" else "bt", age_ms=age_ms)
        return corr

    def mqtt_status(self, now: float, ready: bool) -> dict:
        """采样模拟设备 MQTT 状态组（调用方持锁）。"""
        enabled = bool(self.config.get("mqtt.enable"))
        host = bool(self.config.get("mqtt.host"))
        if not enabled:
            state, err = "off", 0
        elif not ready or not host:
            state, err = "idle", 0
        elif self.scenario == "mqtt-backoff":
            state, err = "backoff", -5
        else:
            state, err = "online", 0
            second = int(now - self.start_time)
            if self.mqtt_last_s is None:
                self.mqtt_last_s = second
            elif second != self.mqtt_last_s:
                self.mqtt_last_s = second
                self.mqtt_pub_ok = (self.mqtt_pub_ok + 1) & 0xFFFFFFFF
        warn = 1 if (state == "online" and self.scenario == "mqtt-warn") else 0
        return {
            "state": state, "err": err,
            "pub_ok": self.mqtt_pub_ok, "pub_fail": self.mqtt_pub_fail,
            "rx": self.mqtt_rx, "warn": warn,
        }

    def output_rows(self) -> dict[str, tuple[int, tuple[int, ...]]]:
        """当前模拟型号的报文默认周期及可设周期，单位毫秒。"""
        if self.gnss_none:
            return {}
        timed = (0, 100, 200, 500, 1000, 2000, 3000, 5000)
        if not self.caps_cm680:
            timed = (0, 50, *timed[1:], 10000)
        if self.scenario == "limited":
            return {name: (500, timed) for name in ("GGA", "RMC")}
        rows = {name: (500, timed) for name in ("GGA", "GST", "RMC", "GSA")}
        if self.caps_cm680:
            rows["GSA"] = (500, OUTPUT_WHOLE)
        rows["GSV"] = (1000, OUTPUT_WHOLE)
        rows.update({name: (0, OUTPUT_WHOLE) for name in ("GLL", "VTG", "ZDA")})
        rows["BESTPOSB"] = (500, (0, 500, 1000, 2000))
        if not self.caps_cm680:
            rows["SATSINFOA"] = (3000, OUTPUT_WHOLE)
            rows["BASEINFOA"] = (5000, OUTPUT_WHOLE)
        rows.update({f"RTCM{key}": (ms, OUTPUT_RTCM) for key, ms in OUTPUT_BASE.items()})
        return rows

    def output_catalog(self, rid: int) -> dict:
        """编码与固件一致的字典、当前值、默认值、应用值和选项位图。"""
        periods: list[int] = []
        rows: dict[str, list[int]] = {}
        for name, (default, choices) in self.output_rows().items():
            mask = 0
            for period in choices:
                if period not in periods:
                    periods.append(period)
                mask |= 1 << periods.index(period)
            if self.scenario == "catalog-ignored" and name == "GGA" and 0 in periods:
                mask &= ~(1 << periods.index(0))
            configured = self.output_overrides.get(name, -1)
            applied = default if configured == -1 else configured
            if self.caps_cm680 and name == "GSA" and applied == 500:
                applied = 1000
            if name.startswith("RTCM"):
                applied = 0
            rows[name] = [configured, default, applied, mask]
        model = "unknown" if self.gnss_none else "CM680" if self.caps_cm680 else "UM980"
        ignored = 2 if self.scenario == "catalog-ignored" else 0
        return dict(t="ack", id=rid, ok=True, model=model, ignored=ignored, rows=rows, periods=periods)

    def ota_info(self) -> dict[str, object]:
        """构造 GET /ota/info 应答对象（调用方须持锁）。"""
        return {
            "running": self.ota_running,
            "project": self.ota_project,
            "part": self.ota_part,
            "state": "pending_verify" if self.ota_err == "state" else self.ota_state,
            "other": self.ota_other,
            "max": self.ota_max,
            "busy": self.ota_busy,
            # 构建标识（ADR-0019 §2.6）：mock 用固定值，other_build 与 other 同时为空。
            "git": "0000000",
            "build": "a1b2c3d4",
            "other_build": None if self.ota_other is None else "0f1e2d3c",
        }

    def complete_ota_reboot(self) -> None:
        """在唯一一次重启回调中原子切换运行槽快照、释放 busy 并断开所有活跃 WS。"""
        with self.lock:
            if not self.ota_rebooting:
                return
            self.ota_other = self.ota_running
            self.ota_running = "" if self.ota_pending_ver is None else self.ota_pending_ver
            if self.ota_pending_part is not None:
                self.ota_part = self.ota_pending_part
            self.ota_state = "valid"
            self.ota_pending_ver = None
            self.ota_pending_part = None
            self.ota_rebooting = False
            self.ota_busy = False
            self.ota_reboot_timer = None
            clients = list(self.ws_clients)
            self.ws_clients.clear()
        for cli in clients:
            try:
                cli.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                cli.close()
            except OSError:
                pass


def _mock_satellites() -> tuple[str, int]:
    """构造 30 颗混合星座卫星，含未跟踪和位置未知的卫星。"""
    packed = bytearray()
    used_count = 0
    counts = (8, 5, 5, 8, 2, 1, 1)
    for system, count in enumerate(counts):
        for index in range(count):
            row = len(packed) // 6
            prn = (3, 5, 7, 12, 193, 1, 120)[system] + index * 2
            elev = 7 + row * 29 % 78
            az = (19 + row * 137) % 360
            cn0 = 0 if row in (7, 17, 26, 29) else 21 + row * 17 % 30
            used = cn0 > 0 and row not in (3, 8, 13, 18)
            if row in (11, 27):
                elev = az = 0
            used_count += used
            packed.extend((system | (0x80 if used else 0), prn, elev, az >> 8, az & 255, cn0))
    return packed.hex(), used_count


MOCK_SAT_DATA, MOCK_SATS_USED = _mock_satellites()


def telemetry_frames(scenario: str, tick: int, gnss_none: bool) -> tuple[dict, dict]:
    """按秒生成可复现的卫星快照与毫米级缓慢漂移的定位解。"""
    fix, hacc = GNSS_FIX.get(scenario, GNSS_FIX["fixed"])
    if gnss_none or fix == "none":
        return {"t": "sats", "n": 0, "d": ""}, {"t": "pos", "fix": "none"}
    sats = {"t": "sats", "age_ms": 90, "n": len(MOCK_SAT_DATA) // 12, "d": MOCK_SAT_DATA}
    drift = 60 - abs(tick % 120 - 60)
    lat = 234567891 + 13 * drift
    lon = 123456789 + 19 * drift
    seconds = (8 * 3600 + 12 * 60 + 32 + tick) % 86400
    utc = f"{seconds // 3600:02}:{seconds // 60 % 60:02}:{seconds % 60:02}.200"
    pos = {
        "t": "pos", "fix": fix, "age_ms": 180, "lat": f"31.{lat:09}", "lon": f"121.{lon:09}",
        "alt_mm": 12345 + drift, "geoid_mm": -9876, "sats": MOCK_SATS_USED,
        "hdop": 72 + tick % 5, "pdop": 130 + tick % 7, "vdop": 110 + tick % 4,
        "diff_age_ds": 12, "station": 1234, "hacc_mm": hacc + tick % 8,
        "speed_mmps": 5, "course_cdeg": 12345, "utc": utc,
    }
    return sats, pos


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("socket closed")
        buf.extend(chunk)
    return bytes(buf)


def ws_read_frame(sock: socket.socket, require_mask: bool = True) -> tuple[int, bytes]:
    """Read one RFC 6455 frame. Returns (opcode, payload)."""
    hdr = _recv_exact(sock, 2)
    b0, b1 = hdr[0], hdr[1]
    opcode = b0 & 0x0F
    masked = (b1 & 0x80) != 0
    length = b1 & 0x7F
    if length == 126:
        (length,) = struct.unpack("!H", _recv_exact(sock, 2))
    elif length == 127:
        (length,) = struct.unpack("!Q", _recv_exact(sock, 8))

    if require_mask and length > MAX_FRAME_BYTES:
        raise ValueError("too_long")

    mask_key = _recv_exact(sock, 4) if masked else b""
    payload = _recv_exact(sock, length) if length > 0 else b""
    if masked:
        payload = bytes(b ^ mask_key[i % 4] for i, b in enumerate(payload))
    return opcode, payload


def ws_write_frame(
    sock: socket.socket, opcode: int, payload: bytes, mask: bool = False
) -> None:
    """Write one RFC 6455 frame."""
    header = bytearray([0x80 | (opcode & 0x0F)])
    length = len(payload)
    mask_bit = 0x80 if mask else 0x00
    if length < 126:
        header.append(mask_bit | length)
    elif length < 65536:
        header.append(mask_bit | 126)
        header.extend(struct.pack("!H", length))
    else:
        header.append(mask_bit | 127)
        header.extend(struct.pack("!Q", length))

    if mask:
        key = b"\x12\x34\x56\x78"
        header.extend(key)
        masked_payload = bytes(b ^ key[i % 4] for i, b in enumerate(payload))
        sock.sendall(bytes(header) + masked_payload)
    else:
        sock.sendall(bytes(header) + payload)


def ws_json_payload(obj: dict) -> bytes:
    """编码一帧 JSON 文本并校验设备发送上限。"""
    data = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if len(data) > MAX_FRAME_BYTES:
        raise ValueError(f"Outbound frame exceeds {MAX_FRAME_BYTES} B: {len(data)}")
    return data


def ws_send_json(sock: socket.socket, lock: threading.Lock, obj: dict) -> None:
    data = ws_json_payload(obj)
    with lock:
        ws_write_frame(sock, 0x1, data, mask=False)


def _no_dup_pairs(pairs: list[tuple[str, object]]) -> dict:
    out: dict = {}
    for k, v in pairs:
        if k in out:
            raise ValueError("duplicate_key")
        out[k] = v
    return out


def _is_v1_req_value(v: object) -> bool:
    """判断未知字段是否为设备支持的标量类型。"""
    return isinstance(v, (str, bool)) or isinstance(v, int) and -(2**31) <= v < 2**31


def _is_arg_value(v: object) -> bool:
    """判断 cmd.args 内的标量；epoch_ms 超出 32 位，故放宽到 JSON 安全整数。"""
    return isinstance(v, str) or (isinstance(v, int) and not isinstance(v, bool) and abs(v) <= 2**53)


def _is_args(v: object) -> bool:
    """cmd.args 必须是标量字典，键名受同一字符集约束。"""
    return isinstance(v, dict) and all(re.fullmatch(r"[a-z0-9._]+", k) and _is_arg_value(x) for k, x in v.items())


def ws_send_close(sock: socket.socket, lock: threading.Lock, code: int) -> None:
    with lock:
        ws_write_frame(sock, 0x8, struct.pack("!H", code), mask=False)


class MockHandler(http.server.BaseHTTPRequestHandler):
    """HTTP + WebSocket handler for mock UI."""

    protocol_version = "HTTP/1.1"
    ui_dir: pathlib.Path
    index_gz: bytes | None = None
    state: MockState
    canonical_host: str = ""
    auth: MockAuth | None = None
    login_gz: bytes = b""
    last_corr: dict | None = None
    last_hw: dict | None = None
    last_mqtt: dict | None = None
    last_mqtt_at: float = 0.0
    fence_put_draft: FencePutDraft | None = None

    def log_message(self, fmt: str, *args) -> None:
        pass

    def _portal_location(self) -> str:
        if self.canonical_host:
            return f"http://{self.canonical_host}/login"
        host, port = self.server.server_address[:2]
        return f"http://{host}:{port}/login"

    def _send_redirect(self, location: str, close: bool = False) -> None:
        self.send_response(302, "Found")
        self.send_header("Location", location)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", "0")
        if close:
            self.close_connection = True
            self.send_header("Connection", "close")
        self.end_headers()

    def _send_captive_redirect(self) -> None:
        self._send_redirect(self._portal_location(), self.command == "POST")

    def _send_json(self, status: int, obj: dict, close: bool = False, cookie: str | None = None) -> None:
        body = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        if close:
            self.close_connection = True
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if cookie is not None:
            self.send_header("Set-Cookie", cookie)
        if close:
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def _canonical(self) -> bool:
        return not self.canonical_host or (self.headers.get("Host") or "").strip() == self.canonical_host

    def _auth_token(self) -> str | None:
        header = self.headers.get("Cookie") or ""
        if len(header) > 512:
            return None
        matches = []
        for field in header.split(";"):
            name, sep, value = field.partition("=")
            if name.strip(" \t") == "rtk_sid":
                value = value.strip(" \t")
                if not sep:
                    return None
                matches.append(value[1:-1] if value.startswith('"') and value.endswith('"') else value)
        return matches[0] if len(matches) == 1 and re.fullmatch(r"[0-9a-f]{32}", matches[0]) else None

    def _session(self) -> AuthSession | None:
        auth = self.auth
        if auth is None:
            return None
        with auth.lock:
            return auth.verify(self._auth_token())

    def _require_auth(self) -> bool:
        if self.auth is None or self._session() is not None:
            return True
        self._send_json(401, {"ok": False, "err": "unauthorized"}, close=self.command == "POST")
        return False

    def _serve_login(self) -> None:
        if self.auth is None or self._session() is not None:
            self._send_redirect("/")
            return
        data = self.login_gz or gzip.compress((self.ui_dir / "login.html").read_bytes(), mtime=0)
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _auth_body(self, change: bool) -> dict | None:
        first, second = ("old", "new") if change else ("user", "pass")
        try:
            length = int(self.headers.get("Content-Length") or "0")
        except ValueError:
            length = 0
        if length <= 0 or length > AUTH_MAX_BODY:
            status, error = (413, "too_large") if length > AUTH_MAX_BODY else (400, "bad_request")
            self._send_json(status, {"ok": False, "err": error}, close=True)
            return None
        try:
            deadline = time.monotonic() + AUTH_READ_S
            body = bytearray()
            while len(body) < length:
                chunk, timed_out = self._read_body_chunk(length - len(body), deadline - time.monotonic())
                if timed_out or not chunk:
                    self._send_json(400, {"ok": False, "err": "bad_request"}, close=True)
                    return None
                body.extend(chunk)
            data = json.loads(body, object_pairs_hook=_no_dup_pairs)
            if (type(data) is not dict or data.keys() != {first, second}
                    or not all(type(data[key]) is str and len(data[key]) <= cap
                               and all(" " <= c <= "~" for c in data[key])
                               for key, cap in ((first, 63 if change else 31), (second, 63)))):
                raise ValueError("invalid account fields")
        except (ValueError, OSError, RecursionError):
            self._send_json(400, {"ok": False, "err": "bad_request"}, close=True)
            return None
        return data

    def _handle_auth_post(self, path: str) -> None:
        auth = self.auth
        if auth is None:
            if path == "/auth/password":
                self._send_json(403, {"ok": False, "err": "safe_defaults"}, close=True)
            else:
                self._send_json(200, {"ok": True}, close=True)
            return
        token = self._auth_token()
        if path == "/auth/logout":
            with auth.lock:
                sockets = auth.revoke(token) if token and auth.verify(token) else []
            close_auth_sockets(sockets)
            self._send_json(200, {"ok": True}, close=bool(self.headers.get("Content-Length") not in (None, "0")),
                            cookie=f"rtk_sid=; Max-Age=0; {AUTH_COOKIE_FLAGS}")
            return
        change = path == "/auth/password"
        with auth.lock:
            session = auth.verify(token) if change else None
            retry = auth.locked()
        if change and session is None:
            self._send_json(401, {"ok": False, "err": "unauthorized"}, close=True)
            return
        if retry:
            self._send_json(429, {"ok": False, "err": "locked", "retry_after": retry}, close=True)
            return
        data = self._auth_body(change)
        if data is None:
            return
        if change and len(data["new"]) < 6:
            self._send_json(400, {"ok": False, "err": "invalid_password"})
            return
        with auth.lock:
            status, response, cookie, sockets = self._auth_mutation(auth, token, data, change)
        close_auth_sockets(sockets)
        self._send_json(status, response, cookie=cookie)

    @staticmethod
    def _auth_mutation(auth: MockAuth, token: str | None, data: dict, change: bool) -> tuple:
        session = auth.verify(token) if change else None
        retry = auth.locked()
        if change and session is None:
            return 401, {"ok": False, "err": "unauthorized"}, None, []
        if retry:
            return 429, {"ok": False, "err": "locked", "retry_after": retry}, None, []
        candidate = data["old"] if change else data["pass"]
        password_ok = hmac.compare_digest(auth.derive(candidate), auth.password_hash)
        user_ok = change or hmac.compare_digest(data["user"], AUTH_USER)
        if not (password_ok and user_ok):
            auth.failures += 1
            left = AUTH_MAX_FAILURES - auth.failures
            if not left:
                auth.deadline = time.monotonic() + AUTH_LOCK_S
                return 429, {"ok": False, "err": "locked", "retry_after": AUTH_LOCK_S}, None, []
            return (403 if change else 401), {"ok": False, "err": "invalid_credentials", "attempts_left": left}, None, []
        auth.failures = 0
        fresh = secrets.token_hex(16)
        sockets = []
        if session is not None:
            auth.replace_password(data["new"])
            del auth.sessions[token]
            for other in list(auth.sessions):
                sockets.extend(auth.revoke(other))
        else:
            now = time.monotonic()
            for expired in [key for key, value in auth.sessions.items() if now - value.touched >= AUTH_IDLE_S]:
                sockets.extend(auth.revoke(expired))
            if len(auth.sessions) >= AUTH_MAX_SESSIONS:
                oldest = min(auth.sessions, key=lambda key: auth.sessions[key].touched)
                sockets.extend(auth.revoke(oldest))
            session = AuthSession(now, {})
        auth.sessions[fresh] = session
        return 200, ({"ok": True} if change else auth.status()), f"rtk_sid={fresh}; {AUTH_COOKIE_FLAGS}", sockets

    def _send_ca_error(self, err: str, close: bool = False) -> None:
        self._send_json(CA_ERR_HTTP[err], {"ok": False, "err": err, "code": CA_ERR_CODE[err]},
                        close=close)

    def _ca_target(self) -> str | None:
        """校验 target 查询参数，非法时直接应答错误并返回 None。"""
        query = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        target = query.get("target", [""])[0]
        if target not in CA_TARGETS:
            self._send_ca_error("target")
            return None
        return target

    def _handle_ca_info(self) -> None:
        target = self._ca_target()
        if target is None:
            return
        with self.state.lock:
            self._send_json(200, self.state.ca_view(target))

    def _handle_ca_delete(self) -> None:
        target = self._ca_target()
        if target is None:
            return
        with self.state.lock:
            if self.state.ca_slots[target] is None:
                self._send_ca_error("not_found")
                return
            self.state.ca_slots[target] = None
        self._send_json(200, {"ok": True})

    def _handle_ca_post(self) -> None:
        target = self._ca_target()
        if target is None:
            return
        raw_length = self.headers.get("Content-Length")
        try:
            length = int((raw_length or "").strip())
        except ValueError:
            length = -1
        if length < 1 or length > CA_MAX_BYTES:
            drained = length == 0 or (0 < length <= 256 * 1024 and
                                      self._drain_small_body(length))
            self._send_ca_error("size", close=not drained)
            return
        body = self.rfile.read(length)
        if len(body) != length:
            self._send_ca_error("size", close=True)
            return
        # 与固件一致：头存在但为空或不是 64 位十六进制即判摘要错误，仅完全缺失才视为未提供。
        raw_digest = self.headers.get("X-Ca-Sha256")
        digest = (raw_digest or "").strip().lower()
        actual = hashlib.sha256(body).hexdigest()
        if raw_digest is not None and (not re.fullmatch(r"[0-9a-f]{64}", digest) or digest != actual):
            self._send_ca_error("digest")
            return
        with self.state.lock:
            busy = self.state.ca_busy
        if busy:
            self._send_ca_error("busy")
            return
        certificates = self._parse_ca_bundle(body)
        if certificates is None:
            self._send_ca_error("not_pem")
            return
        if any(not cert["ca"] for cert in certificates):
            self._send_ca_error("not_ca")
            return
        if any(cert["not_before"] is None or cert["not_after"] is None for cert in certificates):
            self._send_ca_error("not_pem")
            return
        now = datetime.now(timezone.utc)
        with self.state.lock:
            time_known = self.state.ca_time_known
        if time_known and any(now < cert["not_before"] or now > cert["not_after"]
                              for cert in certificates):
            self._send_ca_error("expired")
            return
        if self.state.ca_storage:
            self._send_ca_error("storage")
            return
        # 与固件一致：展示到期日取链内最早者，并饱和到 32 位 Unix 秒上限（2106-02-07）；
        # 有效期判断仍用真实时间戳。
        earliest = min(cert["not_after"] for cert in certificates)
        display = min(earliest, CA_DISPLAY_MAX)
        slot = {
            "pem": body,
            "sha256": actual,
            "size": len(body),
            "cn": certificates[0]["cn"],
            "not_after": display.strftime("%Y-%m-%d"),
            "not_after_ts": earliest.timestamp(),
            "state": "time_unknown",
        }
        with self.state.lock:
            self.state.ca_slots[target] = slot
            view = self.state.ca_view(target)
        self._send_json(200, view)

    @staticmethod
    def _parse_ca_bundle(body: bytes) -> list[dict] | None:
        """逐个解析 PEM 证书块；数量、Base64 或 DER 异常时返回 None。"""
        begin = b"-----BEGIN CERTIFICATE-----"
        end = b"-----END CERTIFICATE-----"
        blocks = re.findall(re.escape(begin) + rb"[\s\S]*?" + re.escape(end), body)
        if not blocks or len(blocks) > CA_MAX_CERTS:
            return None
        if body.count(begin) != len(blocks) or body.count(end) != len(blocks):
            return None
        certificates: list[dict] = []
        for block in blocks:
            payload = block[len(begin):-len(end)]
            try:
                der = base64.b64decode(re.sub(rb"\s+", b"", payload), validate=True)
            except ValueError:
                return None
            parsed = _parse_ca_cert(der)
            if parsed is None:
                return None
            certificates.append(parsed)
        return certificates

    def _read_body_chunk(self, want: int, idle_timeout_s: float) -> tuple[bytes, bool]:
        """在空闲时限内读取一段请求体，返回 (chunk, timed_out)。"""
        old_timeout = self.connection.gettimeout()
        deadline = time.monotonic() + idle_timeout_s
        try:
            rem = deadline - time.monotonic()
            if rem <= 0:
                return b"", True
            self.connection.settimeout(rem)
            try:
                return self.rfile.read1(want), False
            except TimeoutError:
                return b"", True
        finally:
            try:
                self.connection.settimeout(old_timeout)
            except OSError:
                pass

    def _drain_small_body(
        self, remaining: int, limit: int = 256 * 1024, timeout_s: float | None = None
    ) -> bool:
        """限时排空小体积拒绝请求体；超时或过大立即放弃，由调用方关闭连接。"""
        if remaining <= 0:
            return True
        if remaining > limit:
            return False
        if timeout_s is None:
            timeout_s = self.state.ota_drain_timeout_s
        old_timeout = self.connection.gettimeout()
        deadline = time.monotonic() + timeout_s
        left = remaining
        try:
            while left > 0:
                rem = deadline - time.monotonic()
                if rem <= 0:
                    return False
                self.connection.settimeout(rem)
                try:
                    chunk = self.rfile.read1(min(4096, left))
                except (TimeoutError, OSError):
                    return False
                if not chunk:
                    return False
                left -= len(chunk)
            return True
        finally:
            try:
                self.connection.settimeout(old_timeout)
            except OSError:
                pass

    def do_GET(self) -> None:
        path = self.path.split("?", 1)[0]
        if path == "/ws":
            self._handle_ws()
            return
        if path == "/favicon.ico":
            self.send_response(204, "No Content")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path in CAPTIVE_PROBE_PATHS or not self._canonical():
            self._send_captive_redirect()
            return
        if path == "/login":
            self._serve_login()
            return
        if path in ("/ca/info", "/ota/info", "/auth/me") and not self._require_auth():
            return
        if path == "/auth/me":
            if self.auth is None:
                self._send_json(200, {"ok": True, "user": AUTH_USER, "default_pw": False, "safe_defaults": True})
            else:
                with self.auth.lock:
                    status = self.auth.status()
                self._send_json(200, status)
            return
        if path == "/ca/info":
            self._handle_ca_info()
            return
        if path == "/ota/info":
            if self.state.scenario == "ota-info-fail" and not self.state.no_ota:
                self._send_json(500, {"ok": False, "err": "flash"})
                return
            with self.state.lock:
                if self.state.no_ota:
                    self.send_response(404, "Not Found")
                    self.send_header("Content-Length", "0")
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    return
                info = self.state.ota_info()
            self._send_json(200, info)
            return

        routes = {
            "/": ("index.html", "text/html; charset=utf-8"),
            "/app.css": ("app.css", "text/css; charset=utf-8"),
            "/app.js": ("app.js", "application/javascript; charset=utf-8"),
            "/logo.png": ("logo.png", "image/png"),
        }
        if path not in routes or (self.index_gz is not None and path != "/"):
            self._send_captive_redirect()
            return

        if self.auth is not None and self._session() is None:
            self._send_redirect("/login")
            return

        fname, ctype = routes[path]
        packed = self.index_gz is not None
        if packed:
            data = self.index_gz
        else:
            fpath = self.ui_dir / fname
            if not fpath.is_file():
                self.send_error(404, "Not Found")
                return
            data = fpath.read_bytes()

        self.send_response(200)
        self.send_header("Content-Type", ctype)
        if packed:
            self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self) -> None:
        path = self.path.split("?", 1)[0]
        if path in ("/auth/login", "/auth/logout", "/auth/password"):
            if self._canonical():
                self._handle_auth_post(path)
            else:
                self._send_captive_redirect()
            return
        if path in ("/ca", "/ca/delete", "/ota", "/ota/rollback"):
            if not self._canonical():
                self._send_captive_redirect()
                return
            if not self._require_auth():
                return
        if path == "/ca":
            self._handle_ca_post()
            return
        if path == "/ca/delete":
            self._handle_ca_delete()
            return
        if path == "/mock/fence-ext" and self.state.scenario == "fence-ext":
            self.state.fence_ext_change()
            self.send_response(204, "No Content")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if path not in ("/ota", "/ota/rollback") or self.state.no_ota:
            self.send_response(404, "Not Found")
            self.send_header("Content-Length", "0")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if path == "/ota/rollback":
            self._handle_ota_rollback()
        else:
            self._handle_ota_post()

    def _schedule_ota_reboot(self, version: str) -> threading.Timer:
        """取得忙状态后登记目标槽。调用方持锁并在 HTTP 应答后启动定时器。"""
        self.state.ota_pending_ver = version
        self.state.ota_pending_part = "app1" if self.state.ota_part == "app0" else "app0"
        self.state.ota_rebooting = True
        self.state.ota_busy = True
        timer = threading.Timer(self.state.ota_reboot_ms / 1000.0, self.state.complete_ota_reboot)
        timer.daemon = True
        self.state.ota_reboot_timer = timer
        return timer

    def _handle_ota_rollback(self) -> None:
        timer = None
        with self.state.lock:
            version = self.state.ota_other
            if (self.state.ota_busy or self.state.ota_rebooting or self.state.ota_err == "busy"
                    or self.state.scenario == "ota-busy"):
                error = "busy"
            elif version is None or self.state.scenario == "ota-fail":
                error = "no_valid_other"
            else:
                error = None
                timer = self._schedule_ota_reboot(version)
        if error is not None:
            self._send_json(409, {"ok": False, "err": error})
            return
        try:
            self._send_json(200, {"ok": True, "ver": version, "reboot_ms": self.state.ota_reboot_ms})
        finally:
            if timer is not None:
                timer.start()

    def _handle_ota_post(self) -> None:
        cl_hdr = self.headers.get("Content-Length")
        parsed_cl: int | None = None
        if cl_hdr is not None:
            try:
                parsed_cl = int(cl_hdr.strip())
            except ValueError:
                parsed_cl = -1

        already_busy = False
        with self.state.lock:
            if self.state.ota_busy or self.state.ota_rebooting:
                already_busy = True
            else:
                self.state.ota_busy = True
                forced_err = self.state.ota_err
                if forced_err is None and self.state.scenario == "ota-fail":
                    forced_err = next(self.state.ota_errors)
                cur_state = self.state.ota_state
                ota_max = self.state.ota_max
                ota_project_bytes = self.state.ota_project.encode("utf-8")
                slow_kbps = self.state.ota_slow_kbps
                reboot_ms = self.state.ota_reboot_ms
                recv_timeout_s = self.state.ota_recv_timeout_s
                total_timeout_s = self.state.ota_total_timeout_s
                total_deadline = time.monotonic() + total_timeout_s
        if already_busy:
            drained = self._drain_small_body(parsed_cl or 0)
            try:
                self._send_json(OTA_ERR_HTTP["busy"], {"ok": False, "err": "busy"}, close=not drained)
            except OSError:
                self.close_connection = True
            return

        remaining = parsed_cl if (parsed_cl is not None and parsed_cl > 0) else 0
        owns_busy = True

        def release_busy() -> None:
            nonlocal owns_busy
            if owns_busy:
                with self.state.lock:
                    self.state.ota_busy = False
                owns_busy = False

        try:
            def fail(code: str, rem: int, drain: bool = True) -> None:
                release_busy()
                drained = self._drain_small_body(rem) if drain else False
                try:
                    self._send_json(OTA_ERR_HTTP[code], {"ok": False, "err": code}, close=not drained)
                except OSError:
                    self.close_connection = True

            if forced_err in ("busy", "state", "length", "too_large"):
                fail(forced_err, remaining)
                return
            if cur_state == "pending_verify":
                fail("state", remaining)
                return
            if parsed_cl is None or parsed_cl <= 0:
                fail("length", 0, drain=False)
                return
            if parsed_cl > ota_max:
                fail("too_large", remaining)
                return
            if parsed_cl <= OTA_HDR_BYTES:
                fail("bad_image", remaining)
                return

            hdr = bytearray()
            received = 0
            new_ver = ""
            header_checked = False
            chunk_sz = 4096
            if slow_kbps > 0:
                chunk_sz = min(4096, max(512, int(slow_kbps * 1024.0 / 10.0)))
            t0 = time.monotonic()

            while received < parsed_cl:
                total_rem = total_deadline - time.monotonic()
                if total_rem <= 0:
                    fail("timeout", 0, drain=False)
                    return
                want = min(chunk_sz, parsed_cl - received)
                try:
                    chunk, timed_out = self._read_body_chunk(want, min(recv_timeout_s, total_rem))
                except OSError:
                    fail("aborted", 0, drain=False)
                    return
                if timed_out:
                    fail("timeout", 0, drain=False)
                    return
                if not chunk:
                    fail("aborted", 0, drain=False)
                    return
                received += len(chunk)
                if time.monotonic() >= total_deadline:
                    fail("timeout", 0, drain=False)
                    return
                if not header_checked:
                    need = OTA_HDR_BYTES - len(hdr)
                    hdr.extend(chunk[:need])
                    if len(hdr) >= OTA_HDR_BYTES:
                        header_checked = True
                        if forced_err == "bad_image":
                            fail("bad_image", parsed_cl - received)
                            return
                        parsed = parse_esp_app_header(bytes(hdr))
                        if parsed is None or parsed[1] != ota_project_bytes:
                            fail("bad_image", parsed_cl - received)
                            return
                        new_ver = parsed[0]
                        # 失败场景保留配置页可见的另一槽，供上传失败后继续验证回滚错误。
                        if self.state.scenario != "ota-fail":
                            with self.state.lock:
                                self.state.ota_other = None
                if slow_kbps > 0:
                    elapsed = time.monotonic() - t0
                    expected = received / (slow_kbps * 1024.0)
                    if expected > elapsed:
                        sleep_s = expected - elapsed
                        rem_after = total_deadline - time.monotonic()
                        if rem_after <= 0:
                            fail("timeout", 0, drain=False)
                            return
                        if sleep_s >= rem_after:
                            time.sleep(rem_after)
                            fail("timeout", 0, drain=False)
                            return
                        time.sleep(sleep_s)

            if forced_err in ("validate", "timeout", "flash", "aborted"):
                fail(forced_err, 0, drain=True)
                return

            with self.state.lock:
                # 重启窗口保持 ota_busy，所有权交给重启定时器。
                timer = self._schedule_ota_reboot(new_ver)
                owns_busy = False

            try:
                self._send_json(200, {"ok": True, "ver": new_ver, "reboot_ms": reboot_ms})
            except OSError:
                self.close_connection = True
            finally:
                timer.start()
        finally:
            release_busy()

    def _handle_ws(self) -> None:
        self.close_connection = True
        key = self.headers.get("Sec-WebSocket-Key")
        if not key:
            self.send_error(400, "Missing Sec-WebSocket-Key")
            return
        accept = base64.b64encode(
            hashlib.sha1((key.strip() + WS_GUID).encode("ascii")).digest()
        ).decode("ascii")

        sock: socket.socket = self.connection
        send_lock = threading.Lock()
        stop_ev = threading.Event()
        tele_on = threading.Event()
        unlocked = False
        t_thread: threading.Thread | None = None
        auth = self.auth
        session = self._session() if self._canonical() else None
        rejected = auth is not None and session is None

        with self.state.lock:
            scenario = self.state.scenario
            now = time.monotonic()
            offline_until = self.state.ws_offline_until
            offline = offline_until is not None and now < offline_until
            if not offline and not rejected:
                self.state.ws_clients.add(sock)
            if not rejected and scenario in SCENARIO_DELAYS and self.state.scenario_deadline is None:
                delay = self.state.scenario_delay_s
                self.state.scenario_deadline = now + (
                    SCENARIO_DELAYS[scenario] if delay is None else delay
                )
            event_deadline = self.state.scenario_deadline
            if offline_until is not None or self.state.changed_rates is not None:
                event_deadline = None
            hello = {
                "t": "hello",
                "caps": self.state.caps(),
                "proto": 1,
                "board": "P2",
                "fw": self.state.ota_running,
                "bt_name": "P2-A1B2",
                "console": "dev",
                "factory": unlocked,
            }
            if scenario == "pins-disabled":
                hello["setup"] = "pins_disabled"
            elif scenario == "pins-invalid":
                hello["setup"] = "pins_invalid"
            cfg = {"t": "config", **self.state.config}
            wl = list(self.state.whitelist)
            last_wl_ver = self.state.wl_version
            cfg_ver_box = [self.state.config_version]

        if offline and not rejected:
            self.send_error(503, "WebSocket offline")
            return

        try:
            try:
                self.send_response(101, "Switching Protocols")
                self.send_header("Upgrade", "websocket")
                self.send_header("Connection", "Upgrade")
                self.send_header("Sec-WebSocket-Accept", accept)
                self.end_headers()
                if auth is not None:
                    with auth.lock:
                        bound = session is not None and session.active
                        if bound:
                            session.sockets[sock] = send_lock
                    if not bound:
                        ws_send_close(sock, send_lock, AUTH_CLOSE_CODE)
                        return
                ws_send_json(sock, send_lock, hello)
                if self.state.cellular:
                    ws_send_json(sock, send_lock, {"t": "caps", "cellular": True, "caps": CELLULAR_CAPS})
                ws_send_json(sock, send_lock, cfg)
                self._send_status(sock, send_lock, 0, include_bt=wl)
                if scenario == "invalid":
                    self._send_invalid(sock, send_lock)
            except OSError:
                return

            def ticker() -> None:
                """在绝对截止时间送出场景事件，并维持每秒状态心跳。"""
                nonlocal event_deadline, last_wl_ver
                tick = 1
                next_tick = time.monotonic() + 1.0
                while True:
                    wake_at = next_tick if event_deadline is None else min(next_tick, event_deadline)
                    if stop_ev.wait(max(0.0, wake_at - time.monotonic())):
                        return
                    try:
                        now = time.monotonic()
                        if auth is not None and session is not None:
                            with auth.lock:
                                valid = session.active and now - session.touched < AUTH_IDLE_S
                            if not valid:
                                close_auth_sockets([(sock, send_lock)])
                                return
                        if event_deadline is not None and now >= event_deadline:
                            event_deadline = None
                            if scenario != "caps-change":
                                self._disconnect_scenario(now)
                                return
                            with self.state.lock:
                                caps = self.state.caps()
                                rates = caps.get("gnss.rate")
                                if self.state.changed_rates is None and isinstance(rates, list) and len(rates) > 1:
                                    rates = rates.copy()
                                    # 保留正在应用的定位速率。
                                    rates.pop(-2 if rates[-1] == self.state.config.get("gnss.rate") else -1)
                                    self.state.changed_rates = rates
                                    caps["gnss.rate"] = rates
                                push_caps = "gnss.rate" in caps and self.state.changed_rates is not None
                            if push_caps:
                                ws_send_json(sock, send_lock, {"t": "caps", "caps": caps})
                        if now < next_tick:
                            continue
                        bt_wl = None
                        push_cfg = None
                        with self.state.lock:
                            if self.state.wl_version != last_wl_ver:
                                last_wl_ver = self.state.wl_version
                                bt_wl = list(self.state.whitelist)
                            if self.state.config_version != cfg_ver_box[0]:
                                cfg_ver_box[0] = self.state.config_version
                                push_cfg = {"t": "config", **self.state.config}
                        if push_cfg is not None:
                            ws_send_json(sock, send_lock, push_cfg)
                        self._send_status(sock, send_lock, tick, include_bt=bt_wl)
                        with send_lock:
                            if tele_on.is_set():
                                for frame in telemetry_frames(scenario, tick, self.state.gnss_none):
                                    ws_write_frame(sock, 0x1, ws_json_payload(frame))
                        tick += 1
                        next_tick = now + 1.0
                    except OSError:
                        break

            th = threading.Thread(target=ticker, daemon=True)
            th.start()
            t_thread = th

            while not stop_ev.is_set():
                try:
                    opcode, payload = ws_read_frame(sock, require_mask=True)
                except ValueError:
                    try:
                        ws_send_close(sock, send_lock, 1009)
                    except OSError:
                        pass
                    break
                except (EOFError, OSError):
                    break

                if auth is not None and session is not None:
                    with auth.lock:
                        now = time.monotonic()
                        valid = session.active and now - session.touched < AUTH_IDLE_S
                        if valid:
                            session.touched = now
                    if not valid:
                        ws_send_close(sock, send_lock, AUTH_CLOSE_CODE)
                        break
                if opcode == 0x8:
                    break
                if opcode == 0x9:
                    try:
                        with send_lock:
                            ws_write_frame(sock, 0xA, payload, mask=False)
                    except OSError:
                        break
                    continue
                if opcode != 0x1:
                    continue

                try:
                    unlocked, should_close = self._on_text(
                        sock, send_lock, payload, unlocked, stop_ev, tele_on, cfg_ver_box
                    )
                except OSError:
                    break
                if should_close:
                    break
        finally:
            if auth is not None and session is not None:
                with auth.lock:
                    session.sockets.pop(sock, None)
            self.fence_put_draft = None
            with self.state.lock:
                self.state.ws_clients.discard(sock)
            stop_ev.set()
            if t_thread is not None:
                t_thread.join(timeout=0.5)

    def _disconnect_scenario(self, now: float) -> None:
        """一次性断开所有 WS，并设置新握手可恢复的时间。"""
        with self.state.lock:
            if self.state.ws_offline_until is not None:
                return
            delay = self.state.scenario_delay_s
            outage = RECONNECT_DELAY_S if delay is None else delay
            self.state.ws_offline_until = now + outage if self.state.scenario == "reconnect" else math.inf
            clients = list(self.state.ws_clients)
        for client in clients:
            try:
                client.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def _send_invalid(self, sock: socket.socket, send_lock: threading.Lock) -> None:
        """在合法首屏帧后发送确定的畸形、未知和注入测试数据。"""
        with send_lock:
            ws_write_frame(sock, 0x1, b"{bad json")
        ws_send_json(sock, send_lock, {"t": "future.frame"})
        ws_send_json(sock, send_lock, {
            "t": "status", "future": {"value": True},
            "dev": {"uptime_s": "invalid", "heap_free": False},
            "gnss": {"state": 0, "fix": True, "fw": "X" * 512},
        })
        ws_send_json(sock, send_lock, {
            "t": "status", "gnss": {"state": "running", **INVALID_GNSS_TEXT},
        })

    def _send_status(
        self,
        sock: socket.socket,
        send_lock: threading.Lock,
        tick: int,
        include_bt: list[str] | None,
    ) -> None:
        # 先持 send_lock 再采样，保证 corr 采样顺序与发送顺序一致，基线不会被旧样本回退。
        # 锁顺序固定为 send_lock → state.lock，全文件无反向路径。
        with send_lock:
            self._send_status_locked(sock, tick, include_bt)

    def _send_status_locked(
        self,
        sock: socket.socket,
        tick: int,
        include_bt: list[str] | None,
    ) -> None:
        """调用方须持有本连接 send_lock。"""
        with self.state.lock:
            now = time.monotonic()
            uptime_s = int(now - self.state.start_time)
            hz = int(self.state.config["gnss.rate"])
            gnss_none = self.state.gnss_none
            cell_enabled = self.state.config.get("net.enable")
            ntrip_enabled = self.state.config.get("ntrip.enable")
            ready = cell_enabled and self.state.scenario not in ("cell-offline", "cell-pending")
            ntrip_error = ready and ntrip_enabled and self.state.scenario == "ntrip-fail"
            streaming = bool(
                ready and ntrip_enabled and not ntrip_error
                and self.state.config.get("ntrip.host") and self.state.config.get("ntrip.mount")
            )
            corr = self.state.correction(now, streaming)
            mqtt = self.state.mqtt_status(now, bool(ready)) if self.state.cellular else None
        gnss_obj: dict = {
            "state": "probing" if gnss_none else "running",
            "model": "CM680" if self.state.caps_cm680 else "UM980",
            "fw": "1.2.3",
            "fix": "none" if gnss_none else "fixed",
        }
        if not gnss_none:
            gnss_obj["sats"] = 22 + (tick % 5)
            gnss_obj["hacc_mm"] = 12 + (tick % 4) * 2
            gnss_obj["hz"] = hz
            if self.state.scenario in GNSS_FIX:
                fix, hacc = GNSS_FIX[self.state.scenario]
                gnss_obj["fix"] = fix
                if self.state.scenario in ("fixed", "none"):
                    gnss_obj["sats"] = MOCK_SATS_USED if fix == "fixed" else 0
                if hacc is None:
                    del gnss_obj["hacc_mm"]
                else:
                    gnss_obj["hacc_mm"] = hacc
            elif self.state.scenario == "corr-none":
                # 无差分数据时不可能是 RTK 解。
                gnss_obj["fix"] = "single"
                gnss_obj["hacc_mm"] = 1500
        if self.state.scenario == "gnss-fail":
            gnss_obj = {"state": "failed"}
        elif self.state.scenario == "invalid":
            # 前端按组替换状态，心跳继续提供 HTML 测试文本。
            gnss_obj.update(INVALID_GNSS_TEXT)
        msg: dict = {
            "t": "status",
            "dev": {
                "uptime_s": uptime_s,
                "heap_free": 49152 + (tick % 7) * 256,
                "heap_min": 44032,
                "heap_largest": 32768,
                "heap_int_free": 49152 + (tick % 7) * 256,
                "heap_int_min": 44032,
                "reset": "poweron",
            },
            "gnss": gnss_obj,
        }
        if include_bt is not None:
            msg["bt"] = {"whitelist": include_bt}
        if self.state.cellular:
            msg["cellular"] = {
                "phase": ("ready" if ready else "register") if cell_enabled else "off",
                "sim": "ready" if cell_enabled else "unknown",
                "csq": 18 if ready else 99,
                "ip": "10.1.2.3" if ready else "--",
                "ntrip": "error" if ntrip_error else "streaming" if streaming else "idle",
                "enable_pending": self.state.enable_pending,
            }
        # 组差分状态随连接保存，发送成功后才推进基线。
        if corr != self.last_corr:
            msg["corr"] = corr
        hw = {
            "pn": "1221160311112",
            "flags": 128,
            "cellular": "running" if self.state.cellular else "not_installed",
            "oled": "running",
            "radio": "not_installed",
            "tilt": "not_installed",
        }
        if hw != self.last_hw:
            msg["hw"] = hw
        send_mqtt = False
        if mqtt is not None:
            if self.last_mqtt is None:
                send_mqtt = True
            elif mqtt != self.last_mqtt:
                critical = any(mqtt[k] != self.last_mqtt[k] for k in ("state", "err", "warn"))
                send_mqtt = critical or (now - self.last_mqtt_at >= 5.0)
            if send_mqtt:
                msg["mqtt"] = mqtt
        if self.state.fence_on:
            with self.state.lock:
                msg["fence"] = self.state.fence_status()
        ws_write_frame(sock, 0x1, ws_json_payload(msg))
        self.last_corr = corr
        self.last_hw = hw
        if send_mqtt:
            self.last_mqtt = mqtt
            self.last_mqtt_at = now

    def _on_text(
        self,
        sock: socket.socket,
        send_lock: threading.Lock,
        payload: bytes,
        unlocked: bool,
        stop_ev: threading.Event,
        tele_on: threading.Event,
        cfg_ver_box: list[int] | None = None,
    ) -> tuple[bool, bool]:
        try:
            req = json.loads(payload.decode("utf-8"), object_pairs_hook=_no_dup_pairs)
        except (UnicodeDecodeError, json.JSONDecodeError, ValueError):
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": 0, "ok": False, "err": "bad_json"}
            )
            return unlocked, False

        if not isinstance(req, dict) or not all(
            re.fullmatch(r"[a-z0-9._]+", k) and (k == "id" or _is_v1_req_value(v) or (k == "args" and _is_args(v)))
            for k, v in req.items()
        ):
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": 0, "ok": False, "err": "bad_json"}
            )
            return unlocked, False

        rid = req.get("id")
        if isinstance(rid, bool) or not isinstance(rid, int):
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": 0, "ok": False, "err": "bad_json"}
            )
            return unlocked, False
        if not 1 <= rid <= 65535:
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": 0, "ok": False, "err": "bad_value"}
            )
            return unlocked, False

        rtype = req.get("t")
        required = {"unlock": ("token",), "cmd": ("name",), "set": ("key", "value")}
        if rtype not in required or not set(required[rtype]).issubset(req) or not all(
            isinstance(req[field], str)
            for field in ("token", "name", "key", "value") if field in req
        ):
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": 0, "ok": False, "err": "bad_json"}
            )
            return unlocked, False

        if rtype == "unlock":
            if self.state.scenario != "factory-locked" and req["token"] == self.state.unlock_token:
                ws_send_json(sock, send_lock, {"t": "ack", "id": rid, "ok": True})
                return True, False
            ws_send_json(
                sock, send_lock, {"t": "ack", "id": rid, "ok": False, "err": "bad_value"}
            )
            return False, False

        if rtype == "cmd":
            name = req["name"]
            bye_msg: dict | None = None
            should_close = False
            with self.state.lock:
                if name == "fence.put" and (
                    self.state.ota_busy or self.state.ota_rebooting or self.state.force_err is not None
                ):
                    self.fence_put_draft = None
                if self.state.ota_busy or self.state.ota_rebooting:
                    ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "busy"}
                elif self.state.force_err is not None:
                    ack_msg = {"t": "ack", "id": rid, "ok": False, "err": self.state.force_err}
                elif self.state.fence_on and name == "fence.put":
                    result, self.fence_put_draft = self.state.fence_put(req.get("args"), self.fence_put_draft)
                    ack_msg = {"t": "ack", "id": rid, **result}
                elif self.state.fence_on and name in FENCE_CMDS:
                    ack_msg = self.state.fence_cmd(rid, name, req.get("args"))
                elif name in ("tele.on", "tele.off") and self.state.scenario in TELEMETRY_SCENARIOS:
                    ack_msg = {"t": "ack", "id": rid, "ok": True}
                elif name == "gnss.catalog":
                    ack_msg = self.state.output_catalog(rid)
                elif name == "diag":
                    ack_msg = {
                        "t": "diag", "id": rid,
                        "heap_8bit": {
                            "free": 49152, "allocated": 16384, "min": 44032, "largest": 32768,
                            "free_blocks": 12, "allocated_blocks": 40, "total_blocks": 52,
                        },
                        "heap_internal": {
                            "free": 45056, "allocated": 12288, "min": 38912, "largest": 32768,
                            "free_blocks": 10, "allocated_blocks": 35, "total_blocks": 45,
                        },
                        "arena": {
                            "req": 20480, "actual": 21504,
                            "web": {"req": 8192, "actual": 8192},
                            "gnss.app_ring": {"req": 3072, "actual": 3076},
                            "gnss.latest": {"req": 1792, "actual": 1796},
                        },
                    }
                    if self.state.scenario == "diag-trunc":
                        ack_msg["truncated"] = True
                elif name == "diag.tasks":
                    ack_msg = {
                        "t": "diag.tasks", "id": rid,
                        "task_count": 14,
                        "tasks": {
                            "web_srv": {"stack": 6144, "hwm": 1280},
                            "gnss_rx": {"stack": 4096, "hwm": 912},
                        },
                    }
                elif name == "save":
                    if self.state.scenario == "save-timeout":
                        return unlocked, False
                    ack_msg = {"t": "ack", "id": rid, "ok": True}
                    if self.state.scenario == "save-fail":
                        ack_msg.update(ok=False, err="failed")
                elif name == "ntrip.table" and self.state.cellular:
                    if (self.state.scenario == "cell-offline" or not self.state.config["net.enable"]
                            or not self.state.config["ntrip.host"]):
                        ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "failed"}
                    elif self.state.scenario == "table-timeout":
                        return unlocked, False
                    elif self.state.scenario == "table-error":
                        ack_msg = {"t": "ack", "id": rid, "ok": False, "err": next(self.state.table_errors)}
                    else:
                        mounts = [] if self.state.scenario == "table-empty" else ["Office", "Field"]
                        ack_msg = {"t": "ack", "id": rid, "ok": True, "mounts": mounts}
                elif name == "exit":
                    ack_msg = {"t": "ack", "id": rid, "ok": True}
                    bye_msg = {"t": "bye", "reason": "exit"}
                    should_close = True
                elif name == "freset":
                    if not unlocked:
                        ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "locked"}
                    else:
                        ack_msg = {"t": "ack", "id": rid, "ok": True}
                        bye_msg = {"t": "bye", "reason": "freset"}
                        should_close = True
                elif name == "factory.pins.get":
                    if not unlocked:
                        ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "locked"}
                    else:
                        ack_msg = self.state.factory_pins_get(rid)
                elif name == "factory.pins.set":
                    if not unlocked:
                        ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "locked"}
                    else:
                        ack_msg = self.state.factory_pins_set(rid, req.get("args"))
                else:
                    ack_msg = {"t": "ack", "id": rid, "ok": False, "err": "unsupported"}
            with send_lock:
                if ack_msg.get("ok"):
                    if name == "tele.on":
                        tele_on.set()
                    elif name == "tele.off":
                        tele_on.clear()
                ws_write_frame(sock, 0x1, ws_json_payload(ack_msg))
            if bye_msg is not None:
                ws_send_json(sock, send_lock, bye_msg)
            return unlocked, should_close

        self._handle_set(sock, send_lock, rid, req["key"], req["value"], unlocked, stop_ev, cfg_ver_box)
        return unlocked, False

    def _handle_set(
        self,
        sock: socket.socket,
        send_lock: threading.Lock,
        rid: int,
        key: str,
        val: str,
        unlocked: bool,
        stop_ev: threading.Event,
        cfg_ver_box: list[int] | None = None,
    ) -> None:
        out_msgs: list[dict] = []
        send_bt_wl: list[str] | None = None

        with self.state.lock:
            if self.state.ota_busy or self.state.ota_rebooting:
                out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "busy"})
            elif self.state.force_err is not None:
                out_msgs.append(
                    {"t": "ack", "id": rid, "ok": False, "err": self.state.force_err}
                )
            elif key == self.state.drop_ack_key or (
                key == self.state.scenario_key and self.state.scenario == "ack-timeout"
            ):
                return
            elif key == self.state.scenario_key and self.state.scenario == "ack-error":
                out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": next(self.state.ws_errors)})
            elif key == "gnss.rate":
                if val not in {str(v) for v in self.state.caps().get(key, [])}:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    self.state.config[key] = int(val)
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
                    out_msgs.append({"t": "caps", "caps": self.state.caps()})
            elif key.startswith("gnss.out."):
                name = key.removeprefix("gnss.out.").upper()
                desc = self.state.output_rows().get(name)
                if desc is None:
                    error = "unsupported" if self.state.gnss_none else "unknown_key"
                elif val == "default":
                    self.state.output_overrides.pop(name, None)
                    error = None
                elif re.fullmatch(r"[0-9]{1,3}(\.[0-9]{1,3})?", val):
                    whole, _, fraction = val.partition(".")
                    period = int(whole) * 1000 + int(fraction.ljust(3, "0"))
                    error = None if period in desc[1] else "bad_value"
                    if error is None:
                        self.state.output_overrides[name] = period
                else:
                    error = "bad_value"
                out_msgs.append({"t": "ack", "id": rid, "ok": error is None}
                                if error is None else
                                {"t": "ack", "id": rid, "ok": False, "err": error})
                if error is None:
                    out_msgs.append({"t": "config", **self.state.config})
            elif key == "gnss.gga_gate.enabled":
                if val not in VALID_BOOL:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    gate = dict(self.state.config["gga_gate"])
                    gate["enabled"] = val == "1"
                    self.state.config["gga_gate"] = gate
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            elif key == "gnss.gga_gate.min_sats":
                if not re.fullmatch(r"0|[1-9][0-9]*", val) or int(val) > 40:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    gate = dict(self.state.config["gga_gate"])
                    gate["min_sats"] = int(val)
                    self.state.config["gga_gate"] = gate
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            elif key in CONST_KEYS:
                if self.state.no_const:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "unsupported"})
                elif val not in VALID_BOOL:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    self.state.config[key] = int(val)
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            elif key == "gnss.cutoff":
                if self.state.no_const:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "unsupported"})
                elif not re.fullmatch(r"0|[1-9][0-9]*", val) or int(val) > 90:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    self.state.config[key] = int(val)
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            elif key == "bt.pair_next":
                if val not in VALID_BOOL:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    self.state.config[key] = int(val)
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            elif key in ("bt.wl.add", "bt.wl.del"):
                if not MAC_RE.fullmatch(val):
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    mac = val.upper()
                    if key == "bt.wl.add":
                        new_wl = (
                            self.state.whitelist + [mac]
                            if mac not in self.state.whitelist
                            else list(self.state.whitelist)
                        )
                        probe = json.dumps(
                            {"t": "status", "bt": {"whitelist": new_wl}},
                            separators=(",", ":"),
                        ).encode("utf-8")
                        if len(probe) > MAX_FRAME_BYTES:
                            out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "failed"})
                        else:
                            self.state.whitelist = new_wl
                            send_bt_wl = list(self.state.whitelist)
                            self.state.wl_version += 1
                            out_msgs.append({"t": "ack", "id": rid, "ok": True})
                            out_msgs.append({"t": "config", **self.state.config})
                    else:
                        self.state.whitelist = [m for m in self.state.whitelist if m != mac]
                        send_bt_wl = list(self.state.whitelist)
                        self.state.wl_version += 1
                        out_msgs.append({"t": "ack", "id": rid, "ok": True})
                        out_msgs.append({"t": "config", **self.state.config})
            elif key in NETLOST_CAPS:
                error = None if self._set_netlost(key, val) else "bad_value"
                out_msgs.append({"t": "ack", "id": rid, "ok": error is None, **({"err": error} if error else {})})
                if error is None:
                    out_msgs.append({"t": "config", **self.state.config})
            elif key in CELLULAR_CAPS:
                if not self.state.cellular:
                    error = "unsupported"
                elif self._set_cellular(key, val):
                    error = None
                else:
                    error = "bad_value"
                ack = {"t": "ack", "id": rid, "ok": error is None}
                if error is not None:
                    ack["err"] = error
                out_msgs.append(ack)
                if error is None:
                    out_msgs.append({"t": "config", **self.state.config})
            elif key in ("factory.sn", "factory.pn"):
                if not unlocked:
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "locked"})
                elif not (SN_RE if key == "factory.sn" else PN_RE).fullmatch(val):
                    out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "bad_value"})
                else:
                    self.state.config[key] = val
                    out_msgs.append({"t": "ack", "id": rid, "ok": True})
                    out_msgs.append({"t": "config", **self.state.config})
            else:
                out_msgs.append({"t": "ack", "id": rid, "ok": False, "err": "unknown_key"})
            if any(m.get("t") == "config" for m in out_msgs):
                self.state.config_version += 1
                if cfg_ver_box is not None:
                    cfg_ver_box[0] = self.state.config_version

        if self.state.scenario == "ack-late" and key == self.state.scenario_key:
            def send_late() -> None:
                """发送本次 ACK 及最新快照，避免迟到的旧数据覆盖新设置。"""
                if stop_ev.is_set():
                    return
                try:
                    for msg in out_msgs:
                        with self.state.lock:
                            if msg["t"] == "config":
                                msg = {"t": "config", **self.state.config}
                            elif msg["t"] == "caps":
                                msg = {"t": "caps", "caps": self.state.caps()}
                        ws_send_json(sock, send_lock, msg)
                    if send_bt_wl is not None:
                        with self.state.lock:
                            wl = list(self.state.whitelist)
                        self._send_status(sock, send_lock, 0, include_bt=wl)
                except OSError:
                    pass

            timer = threading.Timer(ACK_LATE_S, send_late)
            timer.daemon = True
            timer.start()
        else:
            for msg in out_msgs:
                ws_send_json(sock, send_lock, msg)
            if send_bt_wl is not None:
                self._send_status(sock, send_lock, 0, include_bt=send_bt_wl)

    def _set_netlost(self, key: str, val: str) -> bool:
        """校验并更新断网告警配置，调用方持状态锁。"""
        domain = NETLOST_CAPS[key]
        if domain == [0, 1]:
            if val not in VALID_BOOL:
                return False
            value: object = val == "1"
        else:
            if not re.fullmatch(r"0|[1-9][0-9]*", val) or not domain["min"] <= int(val) <= domain["max"]:
                return False
            value = int(val)
        self.state.config[key] = value
        return True

    def _set_cellular(self, key: str, val: str) -> bool:
        """校验并更新蜂窝场景配置，调用方持状态锁。"""
        domain = CELLULAR_CAPS[key]
        if domain == [0, 1]:
            if val not in VALID_BOOL:
                return False
            value = val == "1"
        elif isinstance(domain, list):
            if val not in domain:
                return False
            value = val
        elif "maxLen" in domain:
            if len(val) > domain["maxLen"] or not all("!" <= ch <= "~" for ch in val):
                return False
            if key in ("ntrip.host", "mqtt.host") and not re.fullmatch(r"[0-9A-Za-z.-]*", val):
                return False
            if key == "ntrip.user" and ":" in val:
                return False
            if key == "mqtt.pass" and any(ch in val for ch in ('"', "\\", ";")):
                return False
            if key in ("net.apn", "net.user", "net.pass") and ('"' in val or "\\" in val):
                return False
            value = {"value": "", "set": bool(val)} if key.endswith(".pass") else val
            if key in ("mqtt.client_id", "mqtt.user"):
                if any(ch in val for ch in ('"', "\\", ";", ",")):
                    return False
                if val == self.state.config["factory.sn"]:
                    value = ""
        else:
            if not re.fullmatch(r"0|[1-9][0-9]*", val) or not domain["min"] <= int(val) <= domain["max"]:
                return False
            value = int(val)
        self.state.config[key] = value
        if key == "net.enable" and self.state.scenario == "cell-pending":
            self.state.enable_pending = bool(value)
        return True


class ThreadingHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


class _WsClient:
    """Minimal stdlib WebSocket client for --selftest."""

    def __init__(self, host: str, port: int, cookie: str | None = None) -> None:
        self.sock = socket.create_connection((host, port), timeout=5.0)
        self._buf = bytearray()
        key = base64.b64encode(b"0123456789abcdef").decode("ascii")
        cookie_header = f"Cookie: {cookie}\r\n" if cookie else ""
        req = (
            f"GET /ws HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n{cookie_header}\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        raw = b""
        while b"\r\n\r\n" not in raw:
            chunk = self.sock.recv(1024)
            if not chunk:
                raise EOFError("Handshake closed")
            raw += chunk
        hdr, rest = raw.split(b"\r\n\r\n", 1)
        expected = base64.b64encode(
            hashlib.sha1((key + WS_GUID).encode("ascii")).digest()
        ).decode("ascii")
        assert b"HTTP/1.1 101 Switching Protocols" in hdr, f"Handshake failed: {hdr!r}"
        assert expected.encode("ascii") in hdr, f"Bad Sec-WebSocket-Accept: {hdr!r}"
        self._buf.extend(rest)

    def _read_exact(self, n: int, deadline: float | None = None) -> bytes:
        while len(self._buf) < n:
            if deadline is not None:
                rem = deadline - time.monotonic()
                if rem <= 0:
                    raise TimeoutError("WS read deadline exceeded")
                self.sock.settimeout(rem)
            chunk = self.sock.recv(n - len(self._buf))
            if not chunk:
                raise EOFError("socket closed")
            self._buf.extend(chunk)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def send_text(self, text: str) -> None:
        ws_write_frame(self.sock, 0x1, text.encode("utf-8"), mask=True)

    def send_json(self, obj: dict) -> None:
        self.send_text(json.dumps(obj, separators=(",", ":")))

    def recv_next(self, deadline: float | None = None) -> tuple[int, bytes]:
        hdr = self._read_exact(2, deadline=deadline)
        b0, b1 = hdr[0], hdr[1]
        opcode = b0 & 0x0F
        length = b1 & 0x7F
        if length == 126:
            (length,) = struct.unpack("!H", self._read_exact(2, deadline=deadline))
        elif length == 127:
            (length,) = struct.unpack("!Q", self._read_exact(8, deadline=deadline))
        payload = self._read_exact(length, deadline=deadline) if length > 0 else b""
        return opcode, payload

    def recv_until(self, t_name: str) -> dict:
        for _ in range(20):
            op, data = self.recv_next()
            assert op == 0x1, f"Unexpected opcode {op}"
            msg = json.loads(data.decode("utf-8"))
            if msg.get("t") == t_name:
                return msg
        raise AssertionError(f"Did not receive t={t_name}")

    def close(self) -> None:
        self.sock.close()


def _wait_ws_closed(client: _WsClient, timeout_s: float) -> bool:
    """在绝对截止时间内等待 WS 客户端收到关闭帧或 EOF；持续收到普通帧超时后返回 False。"""
    deadline = time.monotonic() + timeout_s
    try:
        while True:
            if time.monotonic() >= deadline:
                return False
            op, _pl = client.recv_next(deadline=deadline)
            if op == 0x8:
                return True
    except TimeoutError:
        return False
    except (EOFError, ConnectionError):
        return True


def resolve_canonical_host(bind_host: str, actual_port: int, canonical_host: str | None) -> str:
    """根据绑定地址、实际端口与显式参数确定强制门户规范 Host。"""
    if canonical_host:
        return canonical_host
    host = "127.0.0.1" if bind_host in ("", "0.0.0.0") else bind_host
    return f"{host}:{actual_port}"


def run_auth_selftest(ui_dir: pathlib.Path) -> None:
    """Exercise the auth defaults with real HTTP and WS connections."""
    class Handler(MockHandler):
        pass

    Handler.ui_dir = ui_dir
    Handler.state = MockState()
    Handler.auth = MockAuth()
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        port = server.server_address[1]
        Handler.canonical_host = f"127.0.0.1:{port}"
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True)
        thread.start()

        def request(method: str, path: str, body: dict | bytes | None = None,
                    cookie: str | None = None) -> tuple:
            headers = {"Cookie": cookie} if cookie else {}
            if isinstance(body, dict):
                body = json.dumps(body).encode("ascii")
                headers["Content-Type"] = "application/json"
            with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)) as conn:
                conn.request(method, path, body, headers=headers)
                response = conn.getresponse()
                assert response.getheader("Cache-Control") == "no-store"
                return response.status, dict(response.getheaders()), response.read()

        def login(password: str = AUTH_DEFAULT_PASSWORD) -> str:
            status, headers, body = request("POST", "/auth/login", {"user": AUTH_USER, "pass": password})
            assert status == 200 and json.loads(body)["user"] == AUTH_USER
            assert headers["Set-Cookie"].endswith(AUTH_COOKIE_FLAGS)
            return headers["Set-Cookie"].split(";", 1)[0]

        try:
            assert request("GET", "/")[1]["Location"] == "/login"
            status, headers, body = request("GET", "/login")
            assert status == 200 and headers["Content-Encoding"] == "gzip" and b'/auth/login' in gzip.decompress(body)
            assert request("GET", "/auth/me")[0] == 401
            assert request("POST", "/ca?target=mqtt", b"unauthorized PEM")[0] == 401
            assert request("POST", "/ota", b"unauthorized firmware")[0] == 401
            with closing(_WsClient("127.0.0.1", port)) as peer:
                assert peer.recv_next() == (0x8, struct.pack("!H", AUTH_CLOSE_CODE))
            for attempts_left in range(AUTH_MAX_FAILURES - 1, -1, -1):
                status, _, body = request("POST", "/auth/login", {"user": AUTH_USER, "pass": "bad"})
                assert status == (401 if attempts_left else 429)
                assert json.loads(body) == ({"ok": False, "err": "invalid_credentials", "attempts_left": attempts_left}
                                            if attempts_left else {"ok": False, "err": "locked", "retry_after": AUTH_LOCK_S})
            assert request("POST", "/auth/login", {"user": AUTH_USER, "pass": AUTH_DEFAULT_PASSWORD})[0] == 429
            with Handler.auth.lock:
                Handler.auth.deadline = time.monotonic()
            one, two = login(), login()
            assert request("GET", "/login", cookie=one)[1]["Location"] == "/"
            assert request("GET", "/", cookie=one)[0] == 200
            with closing(_WsClient("127.0.0.1", port, one)) as first, closing(_WsClient("127.0.0.1", port, two)) as second:
                first.recv_until("status")
                second.recv_until("status")
                status, headers, _ = request("POST", "/auth/password",
                                             {"old": AUTH_DEFAULT_PASSWORD, "new": "updated test pass"}, one)
                assert status == 200
                rotated = headers["Set-Cookie"].split(";", 1)[0]
                assert rotated not in (one, two)
                close = (0x8, struct.pack("!H", AUTH_CLOSE_CODE))
                assert second.recv_next() == close
                assert request("GET", "/auth/me", cookie=one)[0] == 401
                assert request("GET", "/auth/me", cookie=rotated)[0] == 200
                assert request("POST", "/auth/logout", cookie=rotated)[0] == 200
                assert first.recv_next() == close
                assert request("GET", "/auth/me", cookie=rotated)[0] == 401
            assert login("updated test pass")
        finally:
            server.shutdown()
            thread.join()
    print("SELFTEST PASS: Web auth login, limits, password rotation, cookies and WS 4401")


def run_scenario_selftest(ui_dir: pathlib.Path) -> None:
    """用真实 HTTP 和 WS 连接验证每个场景及 gzip 首页。"""
    packed_page = gzip.compress(b"<!doctype html><title>mock</title>", mtime=0)
    timed_delay = 0.35
    tested = set()
    cases = [(scenario, False) for scenario in SCENARIOS]
    cases.append(("caps-change", True))
    for scenario, gnss_none in cases:
        state = MockState(
            scenario=scenario, scenario_key="bt.pair_next", scenario_delay_s=timed_delay,
        )
        state.gnss_none = gnss_none
        if scenario == "ota-stall":
            state.ota_total_timeout_s = 0.2

        class Handler(MockHandler):
            """隔离各场景的状态和 HTTP 首页。"""

        Handler.ui_dir = ui_dir
        Handler.index_gz = packed_page
        Handler.state = state
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            port = server.server_address[1]
            thread = threading.Thread(
                target=server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True,
            )
            thread.start()
            try:
                check_scenario(scenario, port, packed_page, timed_delay, gnss_none=gnss_none)
                tested.add(scenario)
            finally:
                server.shutdown()
                thread.join()
                if state.ota_reboot_timer is not None:
                    state.ota_reboot_timer.cancel()
    print(f"SELFTEST PASS: {len(tested)} scenarios and gzip index")


def check_telemetry(client: _WsClient, port: int, scenario: str) -> None:
    """验证订阅隔离、幂等 ACK、退订和确定性负载。"""
    def next_frame(peer: _WsClient) -> dict:
        opcode, payload = peer.recv_next()
        assert opcode == 0x1
        return json.loads(payload)

    assert next_frame(client)["t"] == "status"  # 第 1 秒未订阅。
    assert next_frame(client)["t"] == "status"  # 第 2 秒仍无遥测。
    for rid in (1, 2):
        client.send_json({"t": "cmd", "id": rid, "name": "tele.on"})
        assert next_frame(client) == {"t": "ack", "id": rid, "ok": True}
    samples = []
    with closing(_WsClient("127.0.0.1", port)) as peer:
        assert peer.recv_until("hello")["caps"]["tele"] == ["sats", "pos"]
        assert next_frame(peer)["t"] == "config"
        assert next_frame(peer)["t"] == "status"
        for _ in range(2):
            assert next_frame(client)["t"] == "status"
            sats, pos = next_frame(client), next_frame(client)
            samples.append(pos)
            assert len(ws_json_payload(sats)) < 830 and len(ws_json_payload(pos)) < 1024
            if scenario == "none":
                assert sats == {"t": "sats", "n": 0, "d": ""}
                assert pos == {"t": "pos", "fix": "none"}
            else:
                assert sats["t"] == "sats" and sats["n"] == 30
                raw = bytes.fromhex(sats["d"])
                assert len(raw) == sats["n"] * 6
                assert len({flags & 15 for flags in raw[0::6]}) >= 4
                assert 0 < raw[5::6].count(0) < 30
                assert sum(raw[i+2:i+5] == bytes(3) for i in range(0, len(raw), 6)) == 2
                assert 0 < sum(bool(flags & 128) for flags in raw[0::6]) == pos["sats"] < 30
                assert pos["t"] == "pos" and pos["fix"] == "fixed"
        assert next_frame(peer)["t"] == "status"
        assert next_frame(peer)["t"] == "status"
    if scenario == "fixed":
        first, second = samples
        assert second["alt_mm"] - first["alt_mm"] == 1
        assert 0 < float(second["lat"]) - float(first["lat"]) < 0.00000002
    client.send_json({"t": "cmd", "id": 3, "name": "tele.off"})
    assert next_frame(client) == {"t": "ack", "id": 3, "ok": True}
    assert next_frame(client)["t"] == "status"
    assert next_frame(client)["t"] == "status"


def check_fence_put(client: _WsClient, port: int) -> None:
    """在线验证 put 的分片隔离、校验、写入和读回。"""
    ids = itertools.count(100)

    def cmd(name: str, args: dict, reply: str = "ack", peer: _WsClient = client) -> dict:
        rid = next(ids)
        peer.send_json({"t": "cmd", "id": rid, "name": name, "args": args})
        result = peer.recv_until(reply)
        assert result.pop("id") == rid, result
        return result

    ok = {"t": "ack", "ok": True}
    bad = {"t": "ack", "ok": False, "err": "bad_value"}
    points = [[-900_000_000 + i, -1_800_000_000 + 2 * i] for i in range(40)]
    encoded = [",".join(map(str, point)) for point in points]
    first = {"slot": 1, "page": 0, "pages": 3, "name": "New zone", "en": 1, "led": 1, "beep": 0,
             "motor": 1, "warn": 2, "type": 15, "pts": ";".join(encoded[:16])}
    second = {"slot": 1, "page": 1, "pages": 3, "pts": ";".join(encoded[16:32])}
    third = {"slot": 1, "page": 2, "pages": 3, "pts": ";".join(encoded[32:])}

    assert cmd("fence.put", first) == ok
    assert cmd("fence.get", {"slot": 1, "page": 0})["err"] == "not_found"
    with closing(_WsClient("127.0.0.1", port)) as peer:
        assert cmd("fence.put", second, peer=peer) == bad
    assert cmd("fence.put", third) == bad
    assert cmd("fence.put", second) == bad
    with closing(_WsClient("127.0.0.1", port)) as peer:
        assert cmd("fence.put", first, peer=peer) == ok
    with closing(_WsClient("127.0.0.1", port)) as peer:
        assert cmd("fence.put", second, peer=peer) == bad

    assert cmd("fence.put", first) == ok
    assert cmd("fence.put", {**first, "name": " "}) == bad
    assert cmd("fence.put", second) == bad
    assert cmd("fence.put", first) == ok
    assert cmd("fence.put", {**second, "pages": 2}) == bad
    assert cmd("fence.put", second) == bad
    assert cmd("fence.put", first) == ok
    assert cmd("fence.put", second) == ok
    assert cmd("fence.put", {**third, "pts": ";".join(encoded[:9])}) == bad

    assert cmd("fence.put", first) == ok
    assert cmd("fence.put", second) == ok
    assert cmd("fence.put", third) == {**ok, "ver": 1, "set_ver": 9}
    readback = []
    for page in range(3):
        frame = cmd("fence.get", {"slot": 1, "page": page}, "fence.get")
        assert (frame["ver"], frame["page"], frame["pages"]) == (1, page, 3)
        readback.extend(frame["pts"])
    assert readback == points
    item = cmd("fence.list", {"page": 0}, "fence.list")["items"][1]
    assert item == {"slot": 1, "ver": 1, "n": 40, "src": "web",
                    **{key: first[key] for key in ("name", *FENCE_METADATA_LIMITS)}}

    single = {**first, "pages": 1, "pts": "900000000,1800000000;1,1;2,2"}
    for pts in ("1,2;3,4", "1,2;3,4;1,2", "900000001,0;1,1;2,2", "1.2,0;1,1;2,2", ";".join(encoded[:17])):
        assert cmd("fence.put", {**single, "pts": pts}) == bad
    assert cmd("fence.put", {**single, "name": "Field-A"}) == {"t": "ack", "ok": False, "err": "dup_name"}
    assert cmd("fence.put", single) == {**ok, "ver": 2, "set_ver": 10}
    assert cmd("fence.log", {}, "fence.log")["items"][-1][2:] == ["web", "put", 1, 2, 0]


def check_scenario(
    scenario: str, port: int, packed_page: bytes, timed_delay: float, *, gnss_none: bool,
) -> None:
    """检查一个场景发出的协议帧或 HTTP 应答。"""
    def http_request(method: str, path: str, body: bytes | None = None, headers=None):
        """完成一个本地 HTTP 请求并读取完整应答。"""
        with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)) as conn:
            conn.request(method, path, body=body, headers=headers or {})
            resp = conn.getresponse()
            return resp.status, dict(resp.getheaders()), resp.read()

    if scenario.startswith("ota-"):
        if scenario == "ota-info-fail":
            status, _, data = http_request("GET", "/ota/info")
            assert (status, json.loads(data)) == (500, {"ok": False, "err": "flash"})
            return

        if scenario in ("ota-fail", "ota-busy"):
            status, _, data = http_request("GET", "/ota/info")
            assert status == 200 and json.loads(data)["other"] == "0.0.9-mock"

        firmware = build_mock_firmware("6.2.0-scenario")
        if scenario == "ota-fail":
            for error, http_code in (
                ("busy", 409), ("state", 409), ("length", 411), ("too_large", 413),
                ("bad_image", 400), ("validate", 400), ("timeout", 408), ("aborted", 503),
                ("flash", 500), ("busy", 409),
            ):
                status, _, data = http_request("POST", "/ota", firmware)
                assert (status, json.loads(data)) == (http_code, {"ok": False, "err": error})
            status, _, data = http_request("GET", "/ota/info")
            assert status == 200 and json.loads(data)["other"] == "0.0.9-mock"
            status, _, data = http_request("POST", "/ota/rollback")
            assert (status, json.loads(data)) == (409, {"ok": False, "err": "no_valid_other"})
        elif scenario == "ota-ok":
            status, _, data = http_request("POST", "/ota", firmware)
            assert (status, json.loads(data)) == (200, {
                "ok": True, "ver": "6.2.0-scenario", "reboot_ms": 1500,
            })
        elif scenario == "ota-stall":
            start = time.monotonic()
            status, _, data = http_request("POST", "/ota", firmware)
            assert (status, json.loads(data)) == (408, {"ok": False, "err": "timeout"})
            assert time.monotonic() - start >= 0.2
        elif scenario == "ota-busy":
            for path, body in (("/ota", firmware), ("/ota/rollback", None)):
                status, _, data = http_request("POST", path, body)
                assert (status, json.loads(data)) == (409, {"ok": False, "err": "busy"})
        else:
            raise AssertionError(f"Missing scenario test: {scenario}")
        return

    with closing(_WsClient("127.0.0.1", port)) as client:
        hello = client.recv_until("hello")
        cellular = scenario in CELLULAR_SCENARIOS
        assert hello["caps"]["corr.links"] == (["bt", "cell"] if cellular else ["bt"])
        if cellular:
            assert "net.enable" not in hello["caps"]
            cellular_frame = client.recv_until("caps")
            assert cellular_frame["cellular"] is True
            assert cellular_frame["caps"]["net.enable"] == [0, 1]
            assert cellular_frame["caps"]["net.pass"] == {"maxLen": 31}
        opcode, payload = client.recv_next()
        assert opcode == 0x1
        initial_config = json.loads(payload)
        assert initial_config["t"] == "config"
        status = client.recv_until("status")
        if scenario != "corr-phone":
            assert status["corr"] == {
                "mode": "auto", "active": "none", "link": "none", "rx": {"ntrip": 0, "phone": 0}, "drop": 0,
            }

        def command(rid: int, name: str) -> None:
            """发送指定 ID 的命令。"""
            client.send_json({"t": "cmd", "id": rid, "name": name})

        def set_key(rid: int, key: str, value: str) -> None:
            """发送指定 ID 的设置请求。"""
            client.send_json({"t": "set", "id": rid, "key": key, "value": value})

        def expect_ack(rid: int, error: str | None = None, **extra) -> None:
            """检查完整 ACK，包括请求 ID 与场景字段。"""
            expected = {"t": "ack", "id": rid, "ok": error is None, **extra}
            if error is not None:
                expected["err"] = error
            assert client.recv_until("ack") == expected, (scenario, expected)

        if scenario == "normal":
            assert "tele" not in hello["caps"]
            assert status["gnss"]["fix"] == "fixed" and "cellular" not in status and "mqtt" not in status
            code, headers, data = http_request("GET", "/")
            assert code == 200 and data == packed_page
            assert headers["Content-Type"] == "text/html; charset=utf-8"
            assert headers["Content-Encoding"] == "gzip" and headers["Cache-Control"] == "no-store"
            for path in ("/app.css", "/app.js", "/logo.png", "/generate_204"):
                code, headers, data = http_request("GET", path)
                assert code == 302 and data == b"", path
                assert headers["Location"] == f"http://127.0.0.1:{port}/login"
                assert headers["Cache-Control"] == "no-store"
            assert http_request("GET", "/favicon.ico")[0] == 204
            assert http_request("GET", "/ota/info")[0] == 200
            command(2, "diag")
            diag = client.recv_until("diag")
            assert diag["id"] == 2 and not diag.get("truncated") and diag["arena"]["web"]["req"] == 8192
            command(3, "diag.tasks")
            tasks = client.recv_until("diag.tasks")
            assert tasks["id"] == 3 and tasks["task_count"] == 14 and tasks["tasks"]["web_srv"]["stack"] == 6144
            set_key(4, "ind.netlost.threshold_s", "450")
            expect_ack(4)
            assert client.recv_until("config")["ind.netlost.threshold_s"] == 450
            set_key(5, "ind.netlost.mask", "0")
            expect_ack(5, "bad_value")
            set_key(6, "ind.netlost.mask", "5")
            expect_ack(6)
            assert client.recv_until("config")["ind.netlost.mask"] == 5
        elif scenario == "netlost-omit":
            assert hello["caps"]["ind.netlost.enable"] == [0, 1]
            assert all(key not in initial_config for key in NETLOST_CAPS)
        elif scenario == "diag-trunc":
            command(1, "diag")
            diag = client.recv_until("diag")
            assert diag["id"] == 1 and diag.get("truncated") is True and diag["heap_8bit"]["free"] == 49152
            command(2, "diag.tasks")
            tasks = client.recv_until("diag.tasks")
            assert tasks["id"] == 2 and tasks["task_count"] == 14
        elif scenario == "catalog-ignored":
            command(1, "gnss.catalog")
            cat = client.recv_until("ack")
            assert cat["ok"] is True and cat["ignored"] == 2
            assert cat["rows"]["RMC"][0] == 300
            assert (cat["rows"]["GGA"][3] & (1 << cat["periods"].index(0))) == 0
        elif scenario == "cell-pending":
            assert status["cellular"]["enable_pending"] is True and status["cellular"]["csq"] == 99
            set_key(1, "net.enable", "0")
            expect_ack(1)
            assert client.recv_until("config")["net.enable"] is False
            assert client.recv_until("status")["cellular"]["enable_pending"] is False
            set_key(2, "net.enable", "1")
            expect_ack(2)
            assert client.recv_until("config")["net.enable"] is True
            assert client.recv_until("status")["cellular"]["enable_pending"] is True
        elif scenario in GNSS_FIX:
            gnss = status["gnss"]
            assert gnss["fix"] == GNSS_FIX[scenario][0]
            if scenario in ("none", "nofix"):
                assert "hacc_mm" not in gnss
            else:
                assert isinstance(gnss["hacc_mm"], int) and gnss["hacc_mm"] > 0
            if scenario in ("none", "fixed"):
                assert hello["caps"]["tele"] == ["sats", "pos"]
                check_telemetry(client, port, scenario)
            elif scenario != "nofix":
                assert client.recv_until("status")["gnss"]["hacc_mm"] == gnss["hacc_mm"]
        elif scenario in FENCE_SCENARIOS:
            assert hello["caps"]["fence"] == FENCE_CAPS, hello["caps"]
            assert status["fence"] == {"set_ver": 6, "profile_rev": 3, "alarm": 1, "slot": 0}, status
            fcmd = {"t": "cmd", "id": 1, "name": "time.sync", "args": {"epoch_ms": 1_800_000_000_000}}
            client.send_json(fcmd)
            expect_ack(1, ts_src="browser")
            client.send_json({"t": "cmd", "id": 2, "name": "time.sync", "args": {"epoch_ms": 1}})
            expect_ack(2, "bad_value")
            client.send_json({"t": "cmd", "id": 3, "name": "fence.list", "args": {"page": 0}})
            page0 = client.recv_until("fence.list")
            assert page0["id"] == 3 and page0["pages"] == 2 and [i["slot"] for i in page0["items"]] == [0, 1, 2, 3, 4], page0
            client.send_json({"t": "cmd", "id": 4, "name": "fence.get", "args": {"slot": 3, "page": 0}})
            got = client.recv_until("fence.get")
            assert got["id"] == 4 and got["slot"] == 3 and len(got["pts"]) == 4, got
            client.send_json({"t": "cmd", "id": 5, "name": "fence.patch", "args": {"slot": 3, "name": "Field-A"}})
            expect_ack(5, "dup_name")
            client.send_json({"t": "cmd", "id": 6, "name": "fence.patch", "args": {"slot": 3, "name": "Gate-2", "type": 5}})
            expect_ack(6, ver=2, set_ver=7)
            client.send_json({"t": "cmd", "id": 7, "name": "fence.del", "args": {"slot": 3}})
            expect_ack(7, ver=3, set_ver=8)
            client.send_json({"t": "cmd", "id": 8, "name": "fence.del", "args": {"slot": 3}})
            expect_ack(8, "not_found")
            client.send_json({"t": "cmd", "id": 9, "name": "alarm.profile.set", "args": {"type": 2, "mode": 2, "sound": 0, "blink_ms": 300, "motor": 1}})
            expect_ack(9, rev=4)
            client.send_json({"t": "cmd", "id": 10, "name": "alarm.profile.get"})
            prof = client.recv_until("alarm.profile")
            assert prof["rev"] == 4 and prof["items"][2] == [2, 0, 300, 1] and len(prof["items"]) == 16, prof
            client.send_json({"t": "cmd", "id": 11, "name": "fence.log"})
            log = client.recv_until("fence.log")
            assert log["id"] == 11 and 1 <= len(log["items"]) <= 16, log
            if scenario == "fence":
                check_fence_put(client, port)
            code, _, _ = http_request("POST", "/mock/fence-ext", b"")
            assert code == (204 if scenario == "fence-ext" else 404), (scenario, code)
        elif scenario == "gnss-fail":
            assert status["gnss"] == {"state": "failed"}
        elif scenario == "limited":
            assert "cellular" not in status
            assert not (CONST_KEYS | {"gnss.cutoff"}) & hello["caps"].keys()
            command(1, "gnss.catalog")
            assert set(client.recv_until("ack")["rows"]) == {"GGA", "RMC"}
        elif scenario == "caps-change":
            if gnss_none:
                assert "gnss.rate" not in hello["caps"]
                opcode, payload = client.recv_next()
                assert opcode == 0x1
                heartbeat = json.loads(payload)
                assert heartbeat["t"] == "status" and heartbeat["gnss"]["state"] == "probing"
                assert heartbeat["dev"]["heap_free"] != status["dev"]["heap_free"]
                return
            assert client.recv_until("caps") == {
                "t": "caps", "caps": {**hello["caps"], "gnss.rate": [1, 2, 5, 10]},
            }
            with closing(_WsClient("127.0.0.1", port)) as other:
                assert other.recv_until("hello")["caps"]["gnss.rate"] == [1, 2, 5, 10]
                assert other.recv_until("caps") == cellular_frame
        elif scenario == "cell-offline":
            assert status["cellular"] == {
                "phase": "register", "sim": "ready", "csq": 99,
                "ip": "--", "ntrip": "idle", "enable_pending": False,
            }
            command(1, "ntrip.table")
            expect_ack(1, "failed")
        elif scenario == "ntrip-fail":
            assert status["cellular"]["phase"] == "ready" and status["cellular"]["ntrip"] == "error"
        elif scenario == "mqtt-online":
            assert status["mqtt"] == {
                "state": "online", "err": 0, "pub_ok": 12, "pub_fail": 0, "rx": 1, "warn": 0,
            }
            # 计数变化在 5 s 内应节流，不随下一拍 status 重发。
            assert "mqtt" not in client.recv_until("status")
            set_key(1, "mqtt.enable", "0")
            expect_ack(1)
            assert client.recv_until("config")["mqtt.enable"] is False
            assert client.recv_until("status")["mqtt"]["state"] == "off"
            for rid, key in enumerate(("mqtt.client_id", "mqtt.user"), start=2):
                assert cellular_frame["caps"][key] == {"maxLen": 15}
                set_key(rid, key, "metro-unit-0001")
                expect_ack(rid)
                cfg = client.recv_until("config")
                assert cfg[key] == "metro-unit-0001"
                set_key(rid + 2, key, "bad,name")
                expect_ack(rid + 2, "bad_value")
                set_key(rid + 4, key, cfg["factory.sn"])
                expect_ack(rid + 4)
                assert client.recv_until("config")[key] == ""
        elif scenario == "mqtt-warn":
            assert status["mqtt"]["state"] == "online" and status["mqtt"]["warn"] == 1
        elif scenario == "mqtt-backoff":
            assert status["mqtt"]["state"] == "backoff" and status["mqtt"]["err"] == -5
            assert status["mqtt"]["pub_fail"] == 3
        elif scenario == "corr-phone":
            corr = status["corr"]
            assert (corr["mode"], corr["active"], corr["link"]) == ("auto", "phone", "bt")
            assert 0 <= corr["age_ms"] < 5000 and corr["rx"]["ntrip"] == 0
            assert client.recv_until("status")["corr"]["rx"]["phone"] > corr["rx"]["phone"] > 0
        elif scenario == "corr-none":
            assert status["gnss"]["fix"] == "single"
            assert "corr" not in client.recv_until("status")
        elif scenario == "ack-error":
            for rid, error in enumerate((
                "bad_json", "too_long", "unknown_key", "bad_value", "locked",
                "busy", "unsupported", "failed", "timeout", "bad_json",
            ), 1):
                set_key(rid, "bt.pair_next", "1")
                expect_ack(rid, error)
            set_key(11, "gnss.rate", "5")
            expect_ack(11)
            assert client.recv_until("config")["bt.pair_next"] == 0
        elif scenario == "ack-timeout":
            set_key(1, "bt.pair_next", "1")
            set_key(2, "gnss.rate", "5")
            expect_ack(2)
            assert client.recv_until("config")["bt.pair_next"] == 0
        elif scenario == "ack-late":
            start = time.monotonic()
            set_key(1, "bt.pair_next", "1")
            set_key(2, "gnss.rate", "5")
            expect_ack(2)
            expect_ack(1)
            assert time.monotonic() - start >= 4
            config = client.recv_until("config")
            assert config["bt.pair_next"] == 1 and config["gnss.rate"] == 5
        elif scenario in ("save-fail", "save-timeout"):
            command(1, "save")
            if scenario == "save-fail":
                expect_ack(1, "failed")
            else:
                set_key(2, "gnss.rate", "5")
                expect_ack(2)
        elif scenario in ("disconnect", "reconnect"):
            assert _wait_ws_closed(client, timeout_s=timed_delay + 1.0)
            headers = {"Sec-WebSocket-Key": "MDEyMzQ1Njc4OWFiY2RlZg=="}
            assert http_request("GET", "/ws", headers=headers)[0] == 503
            time.sleep(timed_delay + 0.05)
            if scenario == "reconnect":
                with closing(_WsClient("127.0.0.1", port)) as other:
                    assert other.recv_until("hello")["factory"] is False
                    assert not _wait_ws_closed(other, timeout_s=timed_delay + 0.05)
            else:
                assert http_request("GET", "/ws", headers=headers)[0] == 503
        elif scenario in TABLE_SCENARIOS:
            command(1, "ntrip.table")
            if scenario == "table-timeout":
                set_key(2, "ntrip.pass", "test-password")
                expect_ack(2)
                assert client.recv_until("config")["ntrip.pass"] == {"value": "", "set": True}
            elif scenario == "table-error":
                expect_ack(1, "failed")
                command(2, "ntrip.table")
                expect_ack(2, "busy")
            else:
                mounts = [] if scenario == "table-empty" else ["Office", "Field"]
                expect_ack(1, mounts=mounts)
            if scenario == "table-ok":
                for rid, (key, good, bad_values) in enumerate((
                    ("ntrip.host", "Caster-1.example", ("https://caster.example", "bad_host")),
                    ("ntrip.user", "User-1", ("user:pass",)),
                    ("net.apn", "internet.example", ('a"b', r"a\b")),
                    ("net.user", "User-2", ('a"b', r"a\b")),
                    ("net.pass", "test-password", ('a"b', r"a\b")),
                ), start=2):
                    for bad in bad_values:
                        set_key(rid, key, bad)
                        expect_ack(rid, "bad_value")
                    set_key(rid, key, good)
                    expect_ack(rid)
                    expected = {"value": "", "set": True} if key == "net.pass" else good
                    assert client.recv_until("config")[key] == expected
                set_key(7, "ntrip.mount", "Office")
                expect_ack(7)
                client.recv_until("config")
                set_key(8, "ntrip.enable", "1")
                expect_ack(8)
                client.recv_until("config")
                live = client.recv_until("status")
                assert live["cellular"]["ntrip"] == "streaming"
                assert (live["corr"]["active"], live["corr"]["link"]) == ("ntrip", "cell")
                assert 0 <= live["corr"]["age_ms"] < 5000 and live["corr"]["rx"]["ntrip"] > 0
        elif scenario == "factory-locked":
            client.send_json({"t": "unlock", "id": 1, "token": "123456"})
            expect_ack(1, "bad_value")
            set_key(2, "factory.sn", "TEST")
            expect_ack(2, "locked")
        elif scenario == "invalid":
            assert client.recv_next() == (0x1, b"{bad json")
            opcode, data = client.recv_next()
            assert opcode == 0x1 and json.loads(data)["t"] == "future.frame"
            bad_status = client.recv_until("status")
            assert "future" in bad_status and isinstance(bad_status["dev"]["uptime_s"], str)
            assert len(bad_status["gnss"]["fw"]) == 512
            html_status = client.recv_until("status")["gnss"]
            assert "<script>" in html_status["model"] and "<img " in html_status["fw"]
            for _ in range(2):
                heartbeat = client.recv_until("status")
                assert isinstance(heartbeat["dev"]["uptime_s"], int)
                assert heartbeat["gnss"]["model"] == html_status["model"]
                assert heartbeat["gnss"]["fw"] == html_status["fw"]
        else:
            raise AssertionError(f"Missing scenario test: {scenario}")


def run_selftest(ui_dir: pathlib.Path, caps_cm680: bool = False) -> int:
    """Run automated protocol + HTTP self-tests."""
    # 验证 0.0.0.0 回退与显式 --canonical-host 逻辑（与 CLI 共用同一函数）。
    assert resolve_canonical_host("0.0.0.0", 8080, None) == "127.0.0.1:8080"
    assert resolve_canonical_host("0.0.0.0", 8080, "192.168.10.12") == "192.168.10.12"

    state = MockState(unlock_token="123456", caps_cm680=caps_cm680)

    class Handler(MockHandler):
        pass

    Handler.ui_dir = ui_dir
    Handler.state = state

    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = srv.server_address[1]
    Handler.canonical_host = resolve_canonical_host("127.0.0.1", port, None)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()

    try:
        # 1. HTTP 静态资源与强制门户 302 重定向校验
        for path, code in [("/", 200), ("/app.css", 200), ("/app.js", 200), ("/logo.png", 200)]:
            with urllib.request.urlopen(f"http://127.0.0.1:{port}{path}") as resp:
                assert resp.status == code
                assert len(resp.read()) > 0

        expected_loc = f"http://{Handler.canonical_host}/login"
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)
        try:
            conn.request("GET", "/favicon.ico", headers={"Host": Handler.canonical_host})
            resp = conn.getresponse()
            assert resp.status == 204 and resp.read() == b""

            for probe_path in (*CAPTIVE_PROBE_PATHS, "/nonexistent"):
                conn.request("GET", probe_path, headers={"Host": "connectivitycheck.gstatic.com"})
                resp = conn.getresponse()
                body = resp.read()
                assert resp.status == 302, f"{probe_path}: got {resp.status}"
                assert resp.getheader("Location") == expected_loc, f"{probe_path}: bad Location"
                assert resp.getheader("Cache-Control") == "no-store", f"{probe_path}: bad Cache-Control"
                assert body == b"", f"{probe_path}: non-empty body"

            # GET / 携带非规范 Host 时应 302 重定向到规范根页
            conn.request("GET", "/", headers={"Host": "captive.apple.com"})
            resp = conn.getresponse()
            assert resp.status == 302 and resp.getheader("Location") == expected_loc
            assert resp.getheader("Cache-Control") == "no-store" and resp.read() == b""
        finally:
            conn.close()

        # 2. Initial hello / config / status
        c = _WsClient("127.0.0.1", port)
        hello = c.recv_until("hello")
        assert hello["proto"] == 1 and hello["factory"] is False
        cfg = c.recv_until("config")
        assert "gnss.rate" in cfg
        st = c.recv_until("status")
        assert "dev" in st and "gnss" in st and "bt" in st
        assert "gnss.out.gsv" not in hello["caps"] and "gnss.out.gsv" not in cfg
        c.send_json({"t": "cmd", "id": 2, "name": "gnss.catalog"})
        catalog = c.recv_until("ack")
        assert catalog["ok"] and catalog["rows"]["GSV"][:3] == [-1, 1000, 1000]
        assert ("SATSINFOA" in catalog["rows"]) != caps_cm680
        assert ("BASEINFOA" in catalog["rows"]) != caps_cm680
        if not caps_cm680:
            assert catalog["rows"]["SATSINFOA"][:3] == [-1, 3000, 3000]
            assert catalog["rows"]["BASEINFOA"][:3] == [-1, 5000, 5000]
        if caps_cm680:
            assert catalog["rows"]["GSA"][:3] == [-1, 500, 1000]
            c.send_json({"t": "set", "id": 3, "key": "gnss.out.gsa", "value": "0.5"})
            assert c.recv_until("ack") == {"t": "ack", "id": 3, "ok": False, "err": "bad_value"}
        for i, value, expected in ((4, "5", 5000), (5, "default", -1)):
            c.send_json({"t": "set", "id": i, "key": "gnss.out.gsv", "value": value})
            assert c.recv_until("ack") == {"t": "ack", "id": i, "ok": True}
            c.recv_until("config")
            c.send_json({"t": "cmd", "id": i + 100, "name": "gnss.catalog"})
            assert c.recv_until("ack")["rows"]["GSV"][0] == expected

        # 3. ws-protocol.md §6 example 1: set gnss.rate=10
        c.send_json({"t": "set", "id": 7, "key": "gnss.rate", "value": "10"})
        ack = c.recv_until("ack")
        assert ack == {"t": "ack", "id": 7, "ok": True}
        cfg = c.recv_until("config")
        assert cfg["gnss.rate"] == 10

        # 4. ws-protocol.md §6 example 2: set factory.sn while locked -> locked
        c.send_json({"t": "set", "id": 8, "key": "factory.sn", "value": "P2A0001"})
        ack = c.recv_until("ack")
        assert ack == {"t": "ack", "id": 8, "ok": False, "err": "locked"}

        # 5. All §5 error codes:
        # 坏 JSON 和越界 ID 均拒绝且不修改配置，错误码与设备解析器一致。
        c.send_text("{bad json")
        ack = c.recv_until("ack")
        assert ack["ok"] is False and ack["err"] == "bad_json"

        for bad_req, error in (
            ('{"t":"set","id":true,"key":"gnss.rate","value":"5"}', "bad_json"),
            ('{"t":"set","id":0,"key":"gnss.rate","value":"5"}', "bad_value"),
            ('{"t":"set","id":65536,"key":"gnss.rate","value":"5"}', "bad_value"),
            ('{"t":"set","key":"gnss.rate","value":"5"}', "bad_json"),
            ('{"t":"set","id":7,"id":8,"key":"gnss.rate","value":"5"}', "bad_json"),
            ('{"t":"set","id":7,"key":"gnss.rate","value":"5","extra":1.5}', "bad_json"),
            ('{"t":"set","id":7,"key":"gnss.rate","value":"5","extra":null}', "bad_json"),
            ('{"t":"unlock","id":7,"token":false}', "bad_json"),
            ('{"t":"foo","id":7}', "bad_json"),
        ):
            c.send_text(bad_req)
            ack = c.recv_until("ack")
            assert ack == {"t": "ack", "id": 0, "ok": False, "err": error}, bad_req
        with state.lock:
            assert state.config["gnss.rate"] == 10, "Invalid req mutated config"

        # unknown_key
        c.send_json({"t": "set", "id": 9, "key": "no.such.key", "value": "1"})
        ack = c.recv_until("ack")
        assert ack == {"t": "ack", "id": 9, "ok": False, "err": "unknown_key"}

        # bad_value (including trailing LF on MAC/SN)
        c.send_json({"t": "set", "id": 10, "key": "gnss.rate", "value": "99"})
        ack = c.recv_until("ack")
        assert ack == {"t": "ack", "id": 10, "ok": False, "err": "bad_value"}
        c.send_json({"t": "set", "id": 17, "key": "bt.wl.add", "value": "11:22:33:44:55:66\n"})
        assert c.recv_until("ack") == {"t": "ack", "id": 17, "ok": False, "err": "bad_value"}

        # unsupported
        c.send_json({"t": "cmd", "id": 11, "name": "invalid_cmd"})
        ack = c.recv_until("ack")
        assert ack == {"t": "ack", "id": 11, "ok": False, "err": "unsupported"}

        # busy / failed / timeout via forced error injection
        for idx, err_code in enumerate(("busy", "failed", "timeout"), start=12):
            with state.lock:
                state.force_err = err_code
            c.send_json({"t": "cmd", "id": idx, "name": "save"})
            ack = c.recv_until("ack")
            assert ack == {"t": "ack", "id": idx, "ok": False, "err": err_code}
        with state.lock:
            state.force_err = None
            state.drop_ack_key = "gnss.rate"
        c.send_json({"t": "set", "id": 15, "key": "gnss.rate", "value": "5"})
        c.sock.settimeout(0.35)
        try:
            while True:
                op, data = c.recv_next()
                if op == 0x1:
                    msg = json.loads(data.decode("utf-8"))
                    assert msg.get("t") != "ack", f"Unexpected ack when drop_ack active: {msg}"
        except TimeoutError:
            pass
        finally:
            c.sock.settimeout(5.0)
        with state.lock:
            state.drop_ack_key = None
            assert state.config["gnss.rate"] == 10
        c.close()

        # Reconnect after drop-ack: verify config re-synced and next save works
        c = _WsClient("127.0.0.1", port)
        c.recv_until("hello")
        assert c.recv_until("config")["gnss.rate"] == 10
        c.send_json({"t": "cmd", "id": 18, "name": "save"})
        assert c.recv_until("ack") == {"t": "ack", "id": 18, "ok": True}

        # 6. Unlock + factory.sn + whitelist (with config) + gnss_none + exit -> bye
        c.send_json({"t": "unlock", "id": 20, "token": "123456"})
        assert c.recv_until("ack") == {"t": "ack", "id": 20, "ok": True}

        c.send_json({"t": "set", "id": 19, "key": "factory.sn", "value": "P2B0042\n"})
        assert c.recv_until("ack") == {"t": "ack", "id": 19, "ok": False, "err": "bad_value"}

        c.send_json({"t": "set", "id": 21, "key": "factory.sn", "value": "P2B0042"})
        assert c.recv_until("ack") == {"t": "ack", "id": 21, "ok": True}
        assert c.recv_until("config")["factory.sn"] == "P2B0042"

        c.send_json({"t": "unlock", "id": 32, "token": "wrong"})
        assert c.recv_until("ack") == {"t": "ack", "id": 32, "ok": False, "err": "bad_value"}
        c.send_json({"t": "set", "id": 33, "key": "factory.sn", "value": "P2B0043"})
        assert c.recv_until("ack") == {"t": "ack", "id": 33, "ok": False, "err": "locked"}

        c.send_json({"t": "set", "id": 22, "key": "bt.wl.add", "value": "11:22:33:44:55:66"})
        assert c.recv_until("ack") == {"t": "ack", "id": 22, "ok": True}
        assert c.recv_until("config")["gnss.rate"] == 10
        st_bt = c.recv_until("status")
        assert "11:22:33:44:55:66" in st_bt["bt"]["whitelist"]

        c.send_json({"t": "set", "id": 23, "key": "bt.wl.del", "value": "11:22:33:44:55:66"})
        assert c.recv_until("ack") == {"t": "ack", "id": 23, "ok": True}
        assert c.recv_until("config")["gnss.rate"] == 10
        st_bt = c.recv_until("status")
        assert "11:22:33:44:55:66" not in st_bt["bt"]["whitelist"]

        with state.lock:
            state.gnss_none = True
        st_none = c.recv_until("status")
        while st_none["gnss"]["fix"] != "none":
            st_none = c.recv_until("status")
        assert "hacc_mm" not in st_none["gnss"] and "sats" not in st_none["gnss"]
        with state.lock:
            state.gnss_none = False

        c.send_json({"t": "cmd", "id": 24, "name": "save"})
        assert c.recv_until("ack") == {"t": "ack", "id": 24, "ok": True}

        # Q1 GGA quality gate config & validation
        c.send_json({"t": "set", "id": 26, "key": "gnss.gga_gate.enabled", "value": "1"})
        assert c.recv_until("ack") == {"t": "ack", "id": 26, "ok": True}
        assert c.recv_until("config")["gga_gate"] == {"enabled": True, "min_sats": 8}

        c.send_json({"t": "set", "id": 27, "key": "gnss.gga_gate.min_sats", "value": "12"})
        assert c.recv_until("ack") == {"t": "ack", "id": 27, "ok": True}
        assert c.recv_until("config")["gga_gate"] == {"enabled": True, "min_sats": 12}

        for bad_idx, bad_val in enumerate(("-1", "41", "08", "abc"), start=28):
            c.send_json(
                {"t": "set", "id": bad_idx, "key": "gnss.gga_gate.min_sats", "value": bad_val}
            )
            assert c.recv_until("ack") == {
                "t": "ack",
                "id": bad_idx,
                "ok": False,
                "err": "bad_value",
            }

        c.send_json({"t": "cmd", "id": 25, "name": "exit"})
        assert c.recv_until("ack") == {"t": "ack", "id": 25, "ok": True}
        assert c.recv_until("bye") == {"t": "bye", "reason": "exit"}
        c.close()

        # 7. too_long (> 1024 B) -> close code 1009
        c2 = _WsClient("127.0.0.1", port)
        c2.recv_until("hello")
        c2.send_text("x" * 1025)
        for _ in range(10):
            op, payload = c2.recv_next()
            if op == 0x8:
                (code,) = struct.unpack("!H", payload[:2])
                assert code == 1009, f"Expected 1009, got {code}"
                break
        else:
            raise AssertionError("Expected close frame 1009 for too_long")
        c2.close()

        # 8. OTA endpoints (ADR-0019 §2.3)
        def http_req(
            method: str,
            path: str,
            body: bytes | None = None,
            headers: dict[str, str] | None = None,
        ) -> tuple[int, str, bytes]:
            hc = http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)
            try:
                hc.request(method, path, body=body, headers=headers or {})
                r = hc.getresponse()
                return r.status, r.getheader("Content-Type") or "", r.read()
            finally:
                hc.close()

        # 8a. GET /ota/info contract
        st_code, ctype, raw_body = http_req("GET", "/ota/info")
        assert st_code == 200 and "application/json" in ctype
        info = json.loads(raw_body.decode("utf-8"))
        assert info == {
            "running": "0.1.0-mock",
            "project": "rtk_main",
            "part": "app0",
            "state": "valid",
            "other": None,
            "max": OTA_DEFAULT_MAX,
            "busy": False,
        }, f"Unexpected /ota/info: {info}"

        sc_rollback, _, rb_rollback = http_req("POST", "/ota/rollback")
        assert sc_rollback == 409 and json.loads(rb_rollback) == {"ok": False, "err": "no_valid_other"}

        valid_bin = build_mock_firmware("6.2.0-test", "rtk_main", total_size=4096)

        # 8b. Missing Content-Length (raw HTTP) and Content-Length: 0 -> 411 length
        raw_sock = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        try:
            raw_sock.sendall(
                f"POST /ota HTTP/1.1\r\nHost: {Handler.canonical_host}\r\n".encode("ascii") +
                b"Content-Type: application/octet-stream\r\nConnection: close\r\n\r\n"
            )
            raw_resp = b""
            while True:
                chunk = raw_sock.recv(4096)
                if not chunk:
                    break
                raw_resp += chunk
        finally:
            raw_sock.close()
        assert b" 411 " in raw_resp.split(b"\r\n", 1)[0]
        assert json.loads(raw_resp.split(b"\r\n\r\n", 1)[1].decode("utf-8")) == {
            "ok": False,
            "err": "length",
        }

        st_code, ctype, raw_body = http_req(
            "POST", "/ota", body=b"", headers={"Content-Type": "application/octet-stream", "Content-Length": "0"}
        )
        assert st_code == 411 and "application/json" in ctype
        assert json.loads(raw_body.decode("utf-8")) == {"ok": False, "err": "length"}

        # 8c. too_large (> max) -> 413 too_large
        with state.lock:
            state.ota_max = 2048
        st_code, ctype, raw_body = http_req(
            "POST", "/ota", body=valid_bin, headers={"Content-Type": "application/octet-stream"}
        )
        assert st_code == 413 and "application/json" in ctype
        assert json.loads(raw_body.decode("utf-8")) == {"ok": False, "err": "too_large"}
        with state.lock:
            state.ota_max = OTA_DEFAULT_MAX

        # 8d. bad_image: wrong byte 0, wrong chip_id (ESP32-S3), wrong desc magic, wrong project_name, BOM+project, <= 288 B
        assert parse_esp_app_header(valid_bin[: OTA_HDR_BYTES - 1]) is None
        parsed_32 = parse_esp_app_header(
            build_mock_firmware("", total_size=1024, raw_version=b"V" * 32, raw_project=b"P" * 32)
        )
        assert parsed_32 == ("V" * 32, b"P" * 32), f"32 B no-NUL parse mismatch: {parsed_32!r}"
        parsed_inv = parse_esp_app_header(
            build_mock_firmware("", total_size=1024, raw_version=b"\xff1.2.3", raw_project=b"rtk_main")
        )
        assert parsed_inv == ("\ufffd1.2.3", b"rtk_main"), f"invalid UTF-8 mismatch: {parsed_inv!r}"
        for raw_ver, want_ver in (
            (b"v1\xe2\x82", "v1\ufffd"),
            (b"\xe2\x82A", "\ufffdA"),
            (b"\xf0\x9f\x98", "\ufffd"),
            (b"\xf0\x9f.1", "\ufffd.1"),
            (b"\xf0\x9f\xe2\x82\xac", "\ufffd\u20ac"),
        ):
            parsed_trunc = parse_esp_app_header(
                build_mock_firmware("", total_size=1024, raw_version=raw_ver, raw_project=b"rtk_main")
            )
            assert parsed_trunc == (want_ver, b"rtk_main"), (
                f"truncated UTF-8 mismatch for {raw_ver!r}: {parsed_trunc!r}"
            )

        for bad_blob in (
            build_mock_firmware("6.2.0", "rtk_main", total_size=1024, img_magic=0x00),
            build_mock_firmware("6.2.0", "rtk_main", total_size=1024, chip_id=0x0009),
            build_mock_firmware("6.2.0", "rtk_main", total_size=1024, desc_magic=0x12345678),
            build_mock_firmware("6.2.0", "other_proj", total_size=1024),
            build_mock_firmware("6.2.0", total_size=1024, raw_project=b"\xef\xbb\xbf" + b"rtk_main"),
            build_mock_firmware("6.2.0", "rtk_main", total_size=OTA_HDR_BYTES),
        ):
            st_code, ctype, raw_body = http_req(
                "POST", "/ota", body=bad_blob, headers={"Content-Type": "application/octet-stream"}
            )
            assert st_code == 400 and "application/json" in ctype
            assert json.loads(raw_body.decode("utf-8")) == {"ok": False, "err": "bad_image"}

        # 8d-2. Oversized incomplete body (only 1 B sent) -> prompt 413 + no busy blockage
        with state.lock:
            state.ota_max = 2048
        s_over = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        try:
            t_over0 = time.monotonic()
            s_over.sendall(
                f"POST /ota HTTP/1.1\r\nHost: {Handler.canonical_host}\r\n".encode("ascii") +
                b"Content-Type: application/octet-stream\r\n"
                b"Content-Length: 4096\r\n\r\n\xe9"
            )
            over_resp = b""
            while True:
                ch = s_over.recv(4096)
                if not ch:
                    break
                over_resp += ch
            t_over = time.monotonic() - t_over0
        finally:
            s_over.close()
        assert t_over < 1.5, f"Incomplete 413 took too long: {t_over:.2f}s"
        assert b" 413 " in over_resp.split(b"\r\n", 1)[0], f"Expected 413, got {over_resp!r}"
        assert json.loads(over_resp.split(b"\r\n\r\n", 1)[1].decode("utf-8")) == {
            "ok": False,
            "err": "too_large",
        }
        with state.lock:
            state.ota_max = OTA_DEFAULT_MAX
            assert not state.ota_busy

        # 8d-3. Real receive stall after valid 288 B -> 408 timeout + busy released
        with state.lock:
            state.ota_recv_timeout_s = 0.35
        s_stall = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        try:
            stall_hdr = (
                f"POST /ota HTTP/1.1\r\nHost: {Handler.canonical_host}\r\n".encode("ascii") +
                b"Content-Type: application/octet-stream\r\n"
                b"Content-Length: 4096\r\n\r\n"
            )
            s_stall.sendall(stall_hdr + valid_bin[:OTA_HDR_BYTES])
            # Confirm busy is True while stalled
            deadline_b = time.monotonic() + 1.0
            saw_busy = False
            while time.monotonic() < deadline_b:
                _, _, rb_chk = http_req("GET", "/ota/info")
                if json.loads(rb_chk.decode("utf-8"))["busy"]:
                    saw_busy = True
                    break
                time.sleep(0.01)
            assert saw_busy, "Expected busy=True while receive stalled"
            stall_resp = b""
            while True:
                ch = s_stall.recv(4096)
                if not ch:
                    break
                stall_resp += ch
        finally:
            s_stall.close()
            with state.lock:
                state.ota_recv_timeout_s = OTA_RECV_TIMEOUT_S
        assert b" 408 " in stall_resp.split(b"\r\n", 1)[0], f"Expected 408, got {stall_resp!r}"
        assert json.loads(stall_resp.split(b"\r\n\r\n", 1)[1].decode("utf-8")) == {
            "ok": False,
            "err": "timeout",
        }
        _, _, rb_post_to = http_req("GET", "/ota/info")
        assert json.loads(rb_post_to.decode("utf-8"))["busy"] is False

        # 8d-4. Steady trickle (< recv timeout per chunk) exceeding total deadline -> 408 timeout
        with state.lock:
            state.ota_recv_timeout_s = 2.0
            state.ota_total_timeout_s = 0.45
        s_trickle = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        try:
            trickle_hdr = (
                f"POST /ota HTTP/1.1\r\nHost: {Handler.canonical_host}\r\n".encode("ascii") +
                b"Content-Type: application/octet-stream\r\n"
                b"Content-Length: 4096\r\n\r\n"
            )
            s_trickle.sendall(trickle_hdr + valid_bin[:OTA_HDR_BYTES])
            sent_off = OTA_HDR_BYTES
            for _ in range(8):
                time.sleep(0.08)
                try:
                    s_trickle.sendall(valid_bin[sent_off : sent_off + 64])
                    sent_off += 64
                except OSError:
                    break
            trickle_resp = b""
            while True:
                ch = s_trickle.recv(4096)
                if not ch:
                    break
                trickle_resp += ch
        finally:
            s_trickle.close()
            with state.lock:
                state.ota_recv_timeout_s = OTA_RECV_TIMEOUT_S
                state.ota_total_timeout_s = OTA_TOTAL_TIMEOUT_S
        assert b" 408 " in trickle_resp.split(b"\r\n", 1)[0], f"Expected 408, got {trickle_resp!r}"
        assert json.loads(trickle_resp.split(b"\r\n\r\n", 1)[1].decode("utf-8")) == {
            "ok": False,
            "err": "timeout",
        }
        _, _, rb_post_trickle = http_req("GET", "/ota/info")
        assert json.loads(rb_post_trickle.decode("utf-8"))["busy"] is False

        # 8e. Every --ota-err code maps to exact HTTP status + JSON
        for err_code, http_status in OTA_ERR_HTTP.items():
            with state.lock:
                state.ota_err = err_code
            if err_code == "state":
                sc_i, _, rb_i = http_req("GET", "/ota/info")
                assert sc_i == 200 and json.loads(rb_i.decode("utf-8"))["state"] == "pending_verify"
            st_code, ctype, raw_body = http_req(
                "POST", "/ota", body=valid_bin, headers={"Content-Type": "application/octet-stream"}
            )
            assert st_code == http_status, f"{err_code}: expected {http_status}, got {st_code}"
            assert "application/json" in ctype
            assert json.loads(raw_body.decode("utf-8")) == {"ok": False, "err": err_code}
        with state.lock:
            state.ota_err = None

        # 8f. Slow upload throttle + concurrent busy (HTTP & WS set/cmd) + reboot window atomicity + WS EOF disconnect
        slow_bin = build_mock_firmware("6.2.0-test", "rtk_main", total_size=8192)
        with state.lock:
            state.ota_slow_kbps = 32.0
            state.ota_reboot_ms = 250
        c3 = _WsClient("127.0.0.1", port)
        c3.recv_until("hello")
        c3.recv_until("config")
        c3.recv_until("status")

        upload_res: dict[str, object] = {}

        def _do_upload() -> None:
            t_start = time.monotonic()
            upload_res["resp"] = http_req(
                "POST", "/ota", body=slow_bin, headers={"Content-Type": "application/octet-stream"}
            )
            upload_res["elapsed"] = time.monotonic() - t_start

        up_th = threading.Thread(target=_do_upload)
        up_th.start()
        # Wait until upload is active
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            with state.lock:
                if state.ota_busy:
                    break
            time.sleep(0.01)
        assert state.ota_busy, "Expected ota_busy during slow upload"
        # Concurrent WS set & cmd -> busy (and config untouched); concurrent POST /ota -> 409 busy
        c3.send_json({"t": "set", "id": 40, "key": "gnss.rate", "value": "5"})
        assert c3.recv_until("ack") == {"t": "ack", "id": 40, "ok": False, "err": "busy"}
        c3.send_json({"t": "cmd", "id": 41, "name": "exit"})
        assert c3.recv_until("ack") == {"t": "ack", "id": 41, "ok": False, "err": "busy"}
        with state.lock:
            assert state.config["gnss.rate"] == 10, "WS set mutated config while ota_busy"
        sc_busy, _, rb_busy = http_req(
            "POST", "/ota", body=valid_bin, headers={"Content-Type": "application/octet-stream"}
        )
        assert sc_busy == 409 and json.loads(rb_busy.decode("utf-8")) == {"ok": False, "err": "busy"}

        sc_rollback, _, rb_rollback = http_req("POST", "/ota/rollback")
        assert sc_rollback == 409 and json.loads(rb_rollback) == {"ok": False, "err": "busy"}

        up_th.join(timeout=5.0)
        assert not up_th.is_alive()
        st_code, ctype, raw_body = upload_res["resp"]  # type: ignore[misc]
        assert st_code == 200 and "application/json" in ctype
        assert json.loads(raw_body.decode("utf-8")) == {
            "ok": True,
            "ver": "6.2.0-test",
            "reboot_ms": 250,
        }
        assert float(upload_res["elapsed"]) >= 0.15, f"Slow throttle too fast: {upload_res['elapsed']}"

        # Immediately after 200 (before reboot completes): running/other/part must NOT switch yet, busy=True, 2nd POST -> 409 busy
        st_pre, _, rb_pre = http_req("GET", "/ota/info")
        assert st_pre == 200
        info_pre = json.loads(rb_pre.decode("utf-8"))
        assert info_pre["running"] == "0.1.0-mock", f"Switched before reboot: {info_pre}"
        assert info_pre["other"] is None, f"other switched before reboot: {info_pre}"
        assert info_pre["part"] == "app0", f"part switched before reboot: {info_pre}"
        assert info_pre["busy"] is True, f"Expected busy=True in reboot window: {info_pre}"
        sc_win, _, rb_win = http_req(
            "POST", "/ota", body=valid_bin, headers={"Content-Type": "application/octet-stream"}
        )
        assert sc_win == 409 and json.loads(rb_win.decode("utf-8")) == {"ok": False, "err": "busy"}

        # Verify simulated reboot disconnects active WS client via EOF or close frame within absolute deadline
        try:
            ws_closed = _wait_ws_closed(c3, timeout_s=2.0)
        finally:
            c3.close()
        assert ws_closed, "Expected mock reboot to close active WS connection (EOF/close within absolute deadline)"

        # Regression check: _wait_ws_closed must fail within absolute deadline even when status frames keep arriving
        class _SpamWsClient:
            def recv_next(self, deadline: float | None = None) -> tuple[int, bytes]:
                time.sleep(0.04)
                return 0x1, b'{"t":"status"}'

        t_spam0 = time.monotonic()
        assert not _wait_ws_closed(_SpamWsClient(), timeout_s=0.18), (  # type: ignore[arg-type]
            "Expected _wait_ws_closed to return False when status frames keep arriving past absolute deadline"
        )
        t_spam = time.monotonic() - t_spam0
        assert t_spam < 0.8, f"_wait_ws_closed exceeded absolute deadline bound: {t_spam:.2f}s"

        # Regression check: BrokenPipeError during initial WS snapshot send must clean up ws_clients without leaking fileno()==-1
        orig_send_status = Handler._send_status
        injected_fail = {"armed": True}

        def _fail_first_status(
            self_h: MockHandler,
            sock_h: socket.socket,
            send_lock_h: threading.Lock,
            tick_h: int,
            include_bt: list[str] | None,
        ) -> None:
            if tick_h == 0 and injected_fail["armed"]:
                injected_fail["armed"] = False
                raise BrokenPipeError("injected initial status failure")
            orig_send_status(self_h, sock_h, send_lock_h, tick_h, include_bt)

        Handler._send_status = _fail_first_status  # type: ignore[method-assign]
        try:
            c_fail = _WsClient("127.0.0.1", port)
            try:
                assert _wait_ws_closed(c_fail, timeout_s=1.5), (
                    "Expected WS connection to close after initial status send failure"
                )
            finally:
                c_fail.close()
        finally:
            Handler._send_status = orig_send_status  # type: ignore[method-assign]
        deadline_ws_clean = time.monotonic() + 1.0
        while time.monotonic() < deadline_ws_clean:
            with state.lock:
                if not state.ws_clients:
                    break
            time.sleep(0.01)
        with state.lock:
            assert not state.ws_clients, (
                f"Leaked ws_clients after initial send failure: {[s.fileno() for s in state.ws_clients]}"
            )

        # Verify /ota/info updated atomically after reboot
        st_code, _, raw_body = http_req("GET", "/ota/info")
        assert st_code == 200
        info_after = json.loads(raw_body.decode("utf-8"))
        assert info_after["running"] == "6.2.0-test"
        assert info_after["other"] == "0.1.0-mock"
        assert info_after["part"] == "app1"
        assert info_after["busy"] is False

        # 8f-2. Empty version consistency (POST ver="" == post-reboot GET running="") & response send failure still reboots
        with state.lock:
            state.ota_slow_kbps = 0.0
            state.ota_reboot_ms = 80
        empty_ver_bin = build_mock_firmware("", "rtk_main", total_size=1024)
        st_ev, _, rb_ev = http_req(
            "POST", "/ota", body=empty_ver_bin, headers={"Content-Type": "application/octet-stream"}
        )
        assert st_ev == 200 and json.loads(rb_ev.decode("utf-8")) == {
            "ok": True,
            "ver": "",
            "reboot_ms": 80,
        }
        deadline_r = time.monotonic() + 1.5
        while time.monotonic() < deadline_r:
            _, _, rb_r = http_req("GET", "/ota/info")
            info_ev = json.loads(rb_r.decode("utf-8"))
            if not info_ev["busy"]:
                break
            time.sleep(0.02)
        assert info_ev["busy"] is False
        assert info_ev["running"] == "", f"Empty version mismatch: {info_ev}"
        assert info_ev["other"] == "6.2.0-test"
        assert info_ev["part"] == "app0"

        # Client closes socket right after sending full valid body -> reboot still runs and releases busy
        s_drop = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        drop_bin = build_mock_firmware("6.3.0-drop", "rtk_main", total_size=1024)
        s_drop.sendall(
            (
                f"POST /ota HTTP/1.1\r\nHost: {Handler.canonical_host}\r\n"
                f"Content-Type: application/octet-stream\r\n"
                f"Content-Length: {len(drop_bin)}\r\n\r\n"
            ).encode("ascii")
            + drop_bin
        )
        s_drop.close()
        deadline_d = time.monotonic() + 1.5
        while time.monotonic() < deadline_d:
            _, _, rb_d = http_req("GET", "/ota/info")
            info_d = json.loads(rb_d.decode("utf-8"))
            if info_d["running"] == "6.3.0-drop" and not info_d["busy"]:
                break
            time.sleep(0.02)
        assert info_d["running"] == "6.3.0-drop" and info_d["busy"] is False and info_d["part"] == "app1"

        # 手动切槽允许回到带空版本字段的合法旧槽。
        sc_rollback, ctype, rb_rollback = http_req("POST", "/ota/rollback")
        assert sc_rollback == 200 and "application/json" in ctype
        assert json.loads(rb_rollback) == {"ok": True, "ver": "", "reboot_ms": 80}
        deadline_rollback = time.monotonic() + 1.5
        while time.monotonic() < deadline_rollback:
            _, _, rb_info = http_req("GET", "/ota/info")
            rollback_info = json.loads(rb_info)
            if not rollback_info["busy"]:
                break
            time.sleep(0.02)
        assert rollback_info["running"] == "" and rollback_info["part"] == "app0"
        assert rollback_info["other"] == "6.3.0-drop" and not rollback_info["busy"]

        # 8g. --no-ota returns 404 on /ota/info
        with state.lock:
            state.no_ota = True
        st_code, _, _ = http_req("GET", "/ota/info")
        assert st_code == 404
        st_code, _, _ = http_req("POST", "/ota/rollback")
        assert st_code == 404

    finally:
        with state.lock:
            t = state.ota_reboot_timer
            state.ota_reboot_timer = None
        if t is not None:
            t.cancel()
        srv.shutdown()
        srv.server_close()
    run_scenario_selftest(ui_dir)
    print("SELFTEST PASS: HTTP, WS handshake, §6 examples, all §5 error codes, bye, 1009, OTA §2.3")
    return 0


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="RTK Web UI mock server.")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--unlock-token", default="123456")
    parser.add_argument("--no-auth", action="store_true", help="Bypass Web login for existing UI scenarios")
    parser.add_argument("--index", type=pathlib.Path, help="用指定 .html.gz 文件提供 GET /")
    parser.add_argument("--list-scenarios", action="store_true", help="列出场景及其行为")
    parser.add_argument(
        "--scenario", choices=SCENARIOS, default="normal",
        help="选择确定性的设备场景（默认 normal）",
    )
    parser.add_argument("--scenario-key", default="gnss.rate", help="ACK 场景的目标设置键")
    parser.add_argument(
        "--scenario-delay-s", type=float,
        help="覆盖 caps-change、disconnect、reconnect 的等待时间（reconnect 的两个阶段均使用该值）",
    )
    parser.add_argument("--no-const", action="store_true", help="Omit gnss.const.* keys")
    parser.add_argument(
        "--force-err",
        default=None,
        choices=["busy", "timeout", "failed", "unsupported", "locked"],
        help="Force all set/cmd requests to fail with this error code",
    )
    parser.add_argument(
        "--drop-ack",
        default=None,
        help="Drop ack for set requests matching this key (e.g. gnss.rate)",
    )
    parser.add_argument(
        "--gnss-none",
        action="store_true",
        help="Report fix=none and omit sats/hacc_mm/hz in GNSS status",
    )
    parser.add_argument("--selftest", action="store_true", help="Run self-test and exit")
    parser.add_argument("--caps-cm680", action="store_true", help="Use verified CM680 capabilities")
    parser.add_argument(
        "--canonical-host",
        default=None,
        help="强制门户 302 目标规范 Host（默认使用绑定地址与实际端口，0.0.0.0 回退为 127.0.0.1）",
    )
    parser.add_argument(
        "--ota-err",
        default=None,
        choices=list(OTA_ERR_HTTP.keys()),
        help="Inject specified OTA error code on POST /ota",
    )
    parser.add_argument(
        "--ota-slow-kbps",
        type=float,
        default=0.0,
        help="Throttle POST /ota body read speed in KB/s (0 = unlimited)",
    )
    parser.add_argument(
        "--ota-max",
        type=int,
        default=OTA_DEFAULT_MAX,
        help="Target OTA partition max size in bytes (default 1966080)",
    )
    parser.add_argument(
        "--no-ota",
        action="store_true",
        help="Return 404 for /ota/info and /ota (simulate legacy firmware)",
    )
    parser.add_argument("--ca-busy", action="store_true", help="POST /ca returns 409 busy")
    parser.add_argument("--ca-storage", action="store_true",
                        help="POST /ca validates, then returns 500 storage")
    parser.add_argument("--ca-time-unknown", action="store_true",
                        help="Treat device time as unknown so expired CAs are accepted")
    args = parser.parse_args()
    if args.list_scenarios:
        for name, description in SCENARIOS.items():
            print(f"{name}\t{description}")
        return 0
    if args.scenario_delay_s is not None and (
        not math.isfinite(args.scenario_delay_s) or args.scenario_delay_s < 0
    ):
        parser.error("--scenario-delay-s must be finite and >= 0")
    if args.ota_slow_kbps < 0:
        parser.error("--ota-slow-kbps must be >= 0")
    if args.ota_max <= 0:
        parser.error("--ota-max must be > 0")

    ui_dir = repo_root / "main" / "web" / "ui"
    if args.selftest:
        run_auth_selftest(ui_dir)
        return run_selftest(ui_dir, args.caps_cm680)

    index_gz = None
    if args.index is not None:
        try:
            index_gz = args.index.read_bytes()
        except OSError as exc:
            parser.error(f"--index: {exc}")

    state = MockState(
        unlock_token=args.unlock_token,
        no_const=args.no_const,
        caps_cm680=args.caps_cm680,
        ota_err=args.ota_err,
        ota_slow_kbps=args.ota_slow_kbps,
        ota_max=args.ota_max,
        no_ota=args.no_ota,
        ca_busy=args.ca_busy,
        ca_storage=args.ca_storage,
        ca_time_known=not args.ca_time_unknown,
        scenario=args.scenario,
        scenario_key=args.scenario_key,
        scenario_delay_s=args.scenario_delay_s,
    )
    state.force_err = args.force_err
    state.drop_ack_key = args.drop_ack
    state.gnss_none = args.gnss_none

    class Handler(MockHandler):
        pass

    Handler.ui_dir = ui_dir
    Handler.state = state
    Handler.index_gz = index_gz
    if not args.no_auth:
        Handler.auth = MockAuth()
        Handler.login_gz = gzip.compress((ui_dir / "login.html").read_bytes(), mtime=0)

    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    actual_port = srv.server_address[1]
    Handler.canonical_host = resolve_canonical_host(args.host, actual_port, args.canonical_host)
    print(f"Serving {args.index or ui_dir} at http://{args.host}:{actual_port}/ (ws://.../ws)", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
