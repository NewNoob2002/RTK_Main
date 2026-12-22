"""Minimal P2 device: presence, telemetry and the basic operations. For testing only.

It declares only the operations it implements, so a backend that respects dev.caps works
with it. Fences live in memory.
"""

import base64
import math
import os
import sys
import threading
import time
import zlib

import p2mqtt

SLOTS, MAX_POINTS, TYPES = 10, 40, 16
MAX_DOWN, MAX_UP = 1500, 1024
PAGE_BYTES = 3 * ((MAX_UP - 152) // 4)


class Refused(Exception):
    def __init__(self, code, msg, data=None):
        super().__init__(msg)
        self.code, self.msg, self.data = code, msg, data or {}


class Device:
    def __init__(self, sn, client):
        self.sn, self.client = sn, client
        self.slots = [{"ver": 0, "raw": None} for _ in range(SLOTS)]
        self.set_ver = 0
        self.remote_alarm = 0
        self.cache = {}  # The last eight answers, replayed when a request ID repeats.
        self.started = time.monotonic()
        self.ops = {"dev.caps": self.dev_caps, "dev.status": self.dev_status,
                    "fence.list": self.fence_list, "fence.get": self.fence_get,
                    "fence.put": self.fence_put, "fence.del": self.fence_del,
                    "alarm.remote": self.alarm_remote}

    def publish(self, kind, body, qos=1, retain=False):
        self.client.publish(f"p2/{self.sn}/{kind}", p2mqtt.dump(body), qos=qos, retain=retain)

    def handle(self, payload):
        try:
            request = p2mqtt.parse(payload)
            ident = request["id"]
            if type(ident) is not int or not 0 <= ident <= p2mqtt.U32_MAX:
                raise ValueError
        except (ValueError, KeyError):
            return  # Without a usable ID there is nothing to answer.
        if ident not in self.cache:
            self.cache[ident] = self.answer(ident, request, len(payload))
            if len(self.cache) > 8:
                del self.cache[next(iter(self.cache))]
        self.publish("resp", self.cache[ident])

    def answer(self, ident, request, size):
        code, msg, data = 0, "ok", {}
        try:
            if size > MAX_DOWN:
                raise Refused(10, "PAYLOAD_TOO_LARGE")
            if request.get("v") != 1 or request.get("op") not in self.ops:
                raise Refused(2, "UNSUPPORTED")
            if not isinstance(request.get("args"), dict):
                raise Refused(1, "BAD_REQUEST")
            data = self.ops[request["op"]](request["args"])
        except Refused as error:
            code, msg, data = error.code, error.msg, error.data
        except p2mqtt.RecordError as error:
            code, msg = error.code, str(error)
        return {"v": 1, "id": ident, "code": code, "msg": msg, "data": data}

    def dev_caps(self, _args):
        return {"fw": "simulator", "proto": [1], "ops": [{"op": op, "ver": 1} for op in self.ops],
                "limits": {"max_down_bytes": MAX_DOWN, "max_up_bytes": MAX_UP, "slots": SLOTS,
                           "max_points": MAX_POINTS, "types": TYPES, "max_inflight": 1}}

    def dev_status(self, _args):
        return {"net": "online", "fix": "fixed", "set_ver": self.set_ver, "alarm": 0,
                "profile_rev": 0, "soc": 87, "charging": 0, "csq": 24, "net_rtk": 1,
                "uptime_s": int(time.monotonic() - self.started),
                "remote_alarm": self.remote_alarm}

    def integer(self, args, key, high, required=True):
        value = args.get(key, None if required else 0)
        if type(value) is not int:
            raise Refused(1, "BAD_REQUEST")
        if not 0 <= value <= high:
            raise Refused(3, "OUT_OF_RANGE")
        return value

    def slot(self, args, write):
        index = self.integer(args, "slot", SLOTS - 1)
        slot = self.slots[index]
        if (write or "if_ver" in args) and self.integer(args, "if_ver",
                                                        p2mqtt.U32_MAX) != slot["ver"]:
            raise Refused(9, "VERSION_CONFLICT",
                          {"slot": index, "ver": slot["ver"], "set_ver": self.set_ver})
        return index, slot

    def fence_list(self, _args):
        return {"set_ver": self.set_ver, "items": [
            {"slot": i, "ver": s["ver"], **({"crc": zlib.crc32(s["raw"])} if s["raw"] else {})}
            for i, s in enumerate(self.slots)]}

    def fence_get(self, args):
        page = self.integer(args, "page", p2mqtt.U32_MAX, required=False)
        if page and "if_ver" not in args:
            raise Refused(1, "BAD_REQUEST")
        index, slot = self.slot(args, write=False)
        raw = slot["raw"]
        if not raw:
            raise Refused(32, "NOT_FOUND")
        pages = math.ceil(len(raw) / PAGE_BYTES)
        if page >= pages:
            raise Refused(3, "OUT_OF_RANGE")
        chunk = raw[page * PAGE_BYTES:(page + 1) * PAGE_BYTES]
        return {"slot": index, "ver": slot["ver"], "set_ver": self.set_ver,
                "crc": zlib.crc32(raw), "rec": base64.b64encode(chunk).decode("ascii"),
                "page": page, "pages": pages}

    def fence_put(self, args):
        if "txn" in args:
            raise Refused(2, "UNSUPPORTED")
        if not isinstance(args.get("rec"), str):
            raise Refused(1, "BAD_REQUEST")
        crc = self.integer(args, "crc", p2mqtt.U32_MAX)
        raw = p2mqtt.decode_base64(args["rec"])
        view = p2mqtt.decode_record(raw, crc)
        if len(view["points"]) > MAX_POINTS or view["type"] >= TYPES:
            raise Refused(3, "OUT_OF_RANGE")
        index, _ = self.slot(args, write=True)
        if any(s["raw"] and s["raw"][:16] == raw[:16] for i, s in enumerate(self.slots)
               if i != index):
            raise Refused(33, "DUPLICATE_NAME")
        return self.write(index, raw)

    def fence_del(self, args):
        index, slot = self.slot(args, write=True)
        if not slot["raw"]:
            raise Refused(32, "NOT_FOUND")
        return self.write(index, None)

    def write(self, index, raw):
        slot = self.slots[index]
        slot["ver"], slot["raw"] = slot["ver"] + 1, raw
        self.set_ver += 1
        versions = {"slot": index, "ver": slot["ver"], "set_ver": self.set_ver}
        self.publish("evt", {"v": 1, "evt": "fence.changed", "scope": "slot", **versions,
                             "src": "mqtt"})
        return versions

    def alarm_remote(self, args):
        self.remote_alarm = self.integer(args, "active", 1)
        return {"active": self.remote_alarm}

    def telemetry(self):
        angle = time.monotonic() / 20
        self.publish("telemetry", {
            "v": 1, "fix": "fixed", "alarm": 0, "set_ver": self.set_ver, "profile_rev": 0,
            "net_rtk": 1, "lat": round(31.23 + 0.0005 * math.sin(angle), 7),
            "lon": round(121.47 + 0.0005 * math.cos(angle), 7), "alt_m": 12.345, "sats": 24,
            "soc": 87, "charging": 0, "csq": 24}, qos=0)


def main():
    if len(sys.argv) != 2 or not p2mqtt.SN_RE.fullmatch(sys.argv[1]):
        raise SystemExit("usage: simulator.py <SN>   (password in DEVICE_PASSWORD)")
    sn = sys.argv[1]
    client = p2mqtt.make_client(sn, sn, os.environ["DEVICE_PASSWORD"])
    device = Device(sn, client)
    client.will_set(f"p2/{sn}/online", p2mqtt.dump({"online": False}), qos=1, retain=True)
    online, booted = threading.Event(), threading.Event()

    def on_connect(_client, _userdata, _flags, reason, _properties):
        if reason.is_failure:
            print(f"connection refused: {reason}")
        else:
            client.subscribe(f"p2/{sn}/req", qos=1)

    def on_subscribe(*_):
        device.publish("online", {"online": True}, retain=True)
        if not booted.is_set():
            device.publish("evt", {"v": 1, "evt": "dev.boot", "fw": "simulator",
                                   "set_ver": device.set_ver, "profile_rev": 0})
            booted.set()
        online.set()
        print(f"{sn} online")

    def on_message(_client, _userdata, message):
        print(f"<- {message.payload.decode('utf-8', 'replace')}")
        device.handle(message.payload)

    client.on_connect, client.on_subscribe = on_connect, on_subscribe
    client.on_message = on_message
    client.on_disconnect = lambda *_: online.clear()
    p2mqtt.connect(client)
    client.loop_start()
    try:
        while True:
            online.wait()
            device.telemetry()
            time.sleep(5)
    except KeyboardInterrupt:
        client.publish(f"p2/{sn}/online", p2mqtt.dump({"online": False}), qos=1,
                       retain=True).wait_for_publish(2)
        client.disconnect()
        client.loop_stop()


if __name__ == "__main__":
    main()
