"""P2 MQTT protocol v1: envelope, request/response client and fence record codec."""

import base64
import binascii
import fcntl
import json
import math
import os
import re
import sqlite3
import struct
import threading
import time
import zlib

import paho.mqtt.client as mqtt

SN_RE = re.compile(r"[^/+#\0]{1,64}")
RESPONSE_TIMEOUT_S = 10
MAX_RESENDS = 3
U32_MAX = 0xFFFFFFFF


class DeviceError(Exception):
    """The device answered with a non-zero result code."""

    def __init__(self, code, msg, data):
        super().__init__(f"device returned code {code} ({msg}) {data}")
        self.code, self.data = code, data


class OutcomeUnknown(Exception):
    """No answer. A write may or may not have been applied: read the state back."""


def _unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate JSON key")
    return result


def _no_constant(token):
    raise ValueError(f"invalid JSON number {token}")


def parse(payload):
    """Parse one MQTT payload strictly and return the JSON object."""
    value = json.loads(payload.decode("utf-8"), object_pairs_hook=_unique,
                       parse_constant=_no_constant)
    if not isinstance(value, dict):
        raise ValueError("payload is not a JSON object")
    return value


def dump(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False,
                      allow_nan=False).encode("utf-8")


def make_client(client_id, username, password, **options):
    """MQTT 3.1.1 client, clean session, server certificate always verified."""
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id,
                         clean_session=True, protocol=mqtt.MQTTv311, **options)
    client.username_pw_set(username, password)
    client.tls_set(ca_certs=os.environ["MQTT_CA_FILE"])
    return client


def connect(client):
    client.connect(os.environ["MQTT_HOST"], int(os.environ.get("MQTT_PORT", "8883")), 60)


def open_db(path):
    """Open the database shared by ingest and the command client."""
    db = sqlite3.connect(path, timeout=30)
    db.execute("PRAGMA journal_mode=WAL")
    db.executescript("""
        CREATE TABLE IF NOT EXISTS request_ids (sn TEXT PRIMARY KEY, last INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS devices (
            sn TEXT PRIMARY KEY, online INTEGER, online_changed_at INTEGER, last_seen_at INTEGER);
        CREATE TABLE IF NOT EXISTS telemetry (
            sn TEXT NOT NULL, received_at INTEGER NOT NULL, fix TEXT NOT NULL,
            alarm INTEGER NOT NULL, set_ver INTEGER NOT NULL, profile_rev INTEGER NOT NULL,
            net_rtk INTEGER, lat REAL, lon REAL, alt_m REAL, sats INTEGER, soc INTEGER,
            charging INTEGER, csq INTEGER, gga TEXT);
        CREATE INDEX IF NOT EXISTS telemetry_sn_time ON telemetry (sn, received_at);
        CREATE TABLE IF NOT EXISTS events (
            sn TEXT NOT NULL, received_at INTEGER NOT NULL, evt TEXT NOT NULL,
            ts INTEGER, payload TEXT NOT NULL);
        CREATE INDEX IF NOT EXISTS events_sn_time ON events (sn, received_at);
        -- QoS 1 may deliver twice. An event with a device timestamp is stored once.
        CREATE UNIQUE INDEX IF NOT EXISTS events_once ON events (sn, payload)
            WHERE ts IS NOT NULL;
    """)
    return db


def next_id(db, sn):
    """Allocate a persistent request ID.

    The first ID comes from the clock, not from 1: after a lost database a low ID could
    match one of the eight answers cached in the device and replay an old result.
    """
    with db:
        row = db.execute(
            "INSERT INTO request_ids VALUES (?, ?) ON CONFLICT (sn) DO UPDATE "
            "SET last = (last + 1) & 4294967295 RETURNING last",
            (sn, int(time.time()) & U32_MAX)).fetchone()
    return row[0]


class DeviceLink:
    """Sends requests to one device, one at a time. Use as a context manager."""

    def __init__(self, sn, db_path):
        if not SN_RE.fullmatch(sn):
            raise ValueError("invalid SN")
        self.sn = sn
        self._db = open_db(db_path)
        # One writer per device on this host. A multi-host backend needs a shared lock.
        name = sn.encode("utf-8").hex()
        self._lock = open(f"{db_path}.{name}.lock", "w")
        fcntl.flock(self._lock, fcntl.LOCK_EX)
        self._max_down = 200  # Raised by caps(); until then send only small requests.
        self._changed = threading.Condition()
        self._ready = self._lost = False
        self._waiting, self._answer = None, None
        self._client = make_client(f"p2ctl-{os.urandom(6).hex()}", os.environ["MQTT_USERNAME"],
                                   os.environ["MQTT_PASSWORD"])
        self._client.on_connect = self._on_connect
        self._client.on_subscribe = self._on_subscribe
        self._client.on_disconnect = self._on_disconnect
        self._client.on_message = self._on_message

    def __enter__(self):
        try:
            connect(self._client)
            self._client.loop_start()
            with self._changed:
                self._changed.wait_for(lambda: self._ready or self._lost, 15)
            if not self._ready:
                raise ConnectionError("broker refused the connection or subscription")
        except BaseException:
            self.__exit__()
            raise
        return self

    def __exit__(self, *_):
        self._client.disconnect()
        self._client.loop_stop()
        self._db.close()
        self._lock.close()

    def _set(self, **state):
        with self._changed:
            for key, value in state.items():
                setattr(self, key, value)
            self._changed.notify_all()

    def _on_connect(self, client, _userdata, _flags, reason, _properties):
        if reason.is_failure:
            self._set(_lost=True)
        else:
            client.subscribe(f"p2/{self.sn}/resp", qos=1)

    def _on_subscribe(self, _client, _userdata, _mid, reasons, _properties):
        denied = any(reason.is_failure for reason in reasons)
        self._set(**{"_lost" if denied else "_ready": True})

    def _on_disconnect(self, *_):
        self._set(_lost=True)

    def _on_message(self, _client, _userdata, message):
        try:
            answer = parse(message.payload)
        except ValueError:
            return
        with self._changed:
            if answer.get("v") == 1 and answer.get("id") == self._waiting:
                self._answer = answer
                self._changed.notify_all()

    def request(self, op, args=None):
        """Send one operation and return the response data."""
        body = dump({"v": 1, "id": next_id(self._db, self.sn), "op": op, "args": args or {},
                     "ts": int(time.time() * 1000)})
        if len(body) > self._max_down:
            raise ValueError(f"request is {len(body)} bytes, device accepts {self._max_down}")
        with self._changed:
            self._waiting, self._answer = json.loads(body)["id"], None
        for _ in range(1 + MAX_RESENDS):  # Resend the identical bytes: same ID, same payload.
            if self._lost:
                break
            self._client.publish(f"p2/{self.sn}/req", body, qos=1, retain=False)
            with self._changed:
                self._changed.wait_for(lambda: self._answer or self._lost, RESPONSE_TIMEOUT_S)
                if self._answer:
                    break
        answer = self._answer
        if not answer:
            raise OutcomeUnknown(f"no answer to {op}; re-read the device state before retrying")
        if answer.get("code") != 0:
            raise DeviceError(answer.get("code"), answer.get("msg"), answer.get("data"))
        return answer["data"]

    def caps(self):
        """Negotiate capabilities. Call this first in every session."""
        caps = self.request("dev.caps")
        self._max_down = caps["limits"]["max_down_bytes"]
        return caps

    def fence_get(self, slot):
        """Read one slot, reassemble its pages and return (ver, view)."""
        first = page = self.request("fence.get", {"slot": slot})
        raw = b""
        for index in range(first["pages"]):
            if index:
                page = self.request("fence.get",
                                    {"slot": slot, "page": index, "if_ver": first["ver"]})
            for key in ("slot", "ver", "set_ver", "crc", "pages"):
                if page[key] != first[key]:
                    raise ValueError("record changed while reading; start again from page 0")
            if page["page"] != index:
                raise ValueError("unexpected page number")
            raw += base64.b64decode(page["rec"], validate=True)
        return first["ver"], decode_record(raw, first["crc"])

    def fence_put(self, slot, view, if_ver):
        """Create or replace one slot. if_ver is the version the change is based on."""
        raw = encode_record(view)
        return self.request("fence.put", {
            "slot": slot, "if_ver": if_ver, "crc": zlib.crc32(raw),
            "rec": base64.b64encode(raw).decode("ascii")})


FLAGS = ("enable", "led_warn", "beep_warn", "motor_warn")
POINT = struct.Struct("<dd")


class RecordError(ValueError):
    """Invalid fence record; code is the result code a device would return."""

    def __init__(self, code, reason):
        super().__init__(reason)
        self.code = code


def _check(ok, code, reason):
    if not ok:
        raise RecordError(code, reason)


def _quantize(degrees):
    return int(degrees * 1e7 + (0.5 if degrees >= 0 else -0.5))


def decode_record(raw, crc):
    """Decode a complete binary record (all pages joined) into its JSON view."""
    _check(len(raw) >= 24 and len(raw) == 24 + 16 * raw[21], 1, "length")
    _check(zlib.crc32(raw) == crc, 4, "CRC mismatch")
    _check(raw[21] >= 3, 3, "fewer than 3 points")
    name = raw[:16].rstrip(b"\0")
    _check(name and b"\0" not in name and raw[23] == 0, 1, "name or reserved byte")
    try:
        name = name.decode("utf-8")
    except UnicodeDecodeError as error:
        raise RecordError(1, "name is not UTF-8") from error
    _check(max(raw[16:20]) <= 1 and raw[20] in (1, 2), 3, "flags")
    points = [{"lat": lat, "lon": lon} for lat, lon in POINT.iter_unpack(raw[24:])]
    _check(all(abs(p["lat"]) <= 90 and abs(p["lon"]) <= 180 for p in points), 3, "coordinates")
    first, last = points[0], points[-1]
    _check(any(_quantize(first[k]) != _quantize(last[k]) for k in ("lat", "lon")), 3,
           "last point repeats the first")
    return {"name": name, **dict(zip(FLAGS, raw[16:20])), "warn_type": raw[20],
            "type": raw[22], "points": points}


def encode_record(view):
    """Encode a JSON view into the binary record. Coordinates are WGS-84 degrees."""
    name = view["name"].encode("utf-8")
    _check(1 <= len(name) <= 16 and b"\0" not in name, 1, "name must be 1-16 UTF-8 bytes")
    points = view["points"]
    _check(3 <= len(points) <= 255, 3, "point count")
    _check(all(math.isfinite(p[k]) for p in points for k in ("lat", "lon")), 3, "coordinates")
    try:
        header = bytes([*(view[k] for k in FLAGS), view["warn_type"], len(points),
                        view["type"], 0])
    except (TypeError, ValueError) as error:
        raise RecordError(3, "flags or type") from error
    raw = name.ljust(16, b"\0") + header + b"".join(
        POINT.pack(p["lat"], p["lon"]) for p in points)
    decode_record(raw, zlib.crc32(raw))
    return raw


def decode_base64(text):
    try:
        raw = base64.b64decode(text, validate=True)
    except (ValueError, binascii.Error) as error:
        raise RecordError(1, "base64") from error
    _check(base64.b64encode(raw).decode("ascii") == text, 1, "non-canonical base64")
    return raw
