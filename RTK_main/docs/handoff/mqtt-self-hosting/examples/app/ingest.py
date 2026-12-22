"""Store telemetry, events and presence from all devices in SQLite."""

import logging
import os
import re
import time

import p2mqtt

TOPIC_RE = re.compile(r"p2/([^/+#\0]{1,64})/(telemetry|evt|online)")
U32 = (0, 0xFFFFFFFF)
# Field: (minimum, maximum). Integers unless listed in DECIMAL.
REQUIRED = {"alarm": (0, 2), "set_ver": U32, "profile_rev": U32}
OPTIONAL = {"net_rtk": (0, 1), "lat": (-90, 90), "lon": (-180, 180), "alt_m": (-1e7, 1e7),
            "sats": (0, 255), "soc": (0, 100), "charging": (0, 1), "csq": (0, 31)}
DECIMAL = {"lat", "lon", "alt_m"}
FIXES = {"none", "single", "dgps", "float", "fixed"}
log = logging.getLogger("ingest")


def check_number(body, key, low, high):
    value = body[key]
    kinds = (int, float) if key in DECIMAL else int
    if isinstance(value, bool) or not isinstance(value, kinds) or not low <= value <= high:
        raise ValueError(f"bad field {key}")
    return value


def store_telemetry(db, sn, now, body):
    if body.get("fix") not in FIXES or not REQUIRED.keys() <= body.keys():
        raise ValueError("missing or bad required field")
    row = {"sn": sn, "received_at": now, "fix": body["fix"]}
    for key, limits in REQUIRED.items():
        row[key] = check_number(body, key, *limits)
    # An absent field means "unknown" and is stored as NULL, never as 0.
    for key, limits in OPTIONAL.items():
        row[key] = check_number(body, key, *limits) if key in body else None
    row["gga"] = body.get("gga")
    if not isinstance(row["gga"], (str, type(None))):
        raise ValueError("bad field gga")
    db.execute(f"INSERT INTO telemetry ({','.join(row)}) "
               f"VALUES ({','.join(':' + key for key in row)})", row)


def store_event(db, sn, now, body, payload):
    name, ts = body.get("evt"), body.get("ts")
    if not isinstance(name, str) or type(ts) not in (int, type(None)):
        raise ValueError("bad event")
    # Unknown event names are kept: newer firmware may add some.
    added = db.execute("INSERT OR IGNORE INTO events VALUES (?,?,?,?,?)",
                       (sn, now, name, ts, payload.decode("utf-8"))).rowcount
    if added:
        log.info("%s %s %s", sn, name, payload.decode("utf-8"))


def store(db, topic, payload, retained):
    match = TOPIC_RE.fullmatch(topic)
    if not match:
        raise ValueError("unexpected topic")
    sn, kind = match.groups()
    now = int(time.time() * 1000)
    body = p2mqtt.parse(payload)
    with db:  # One transaction per message; rolled back if anything is invalid.
        if kind == "online":
            if type(body.get("online")) is not bool:
                raise ValueError("bad presence")
            db.execute("INSERT INTO devices VALUES (?,?,?,NULL) ON CONFLICT (sn) DO UPDATE SET "
                       "online_changed_at = CASE WHEN online IS excluded.online "
                       "THEN online_changed_at ELSE excluded.online_changed_at END, "
                       "online = excluded.online", (sn, body["online"], now))
            log.info("%s online=%s", sn, body["online"])
        elif type(body.get("v")) is not int or body["v"] != 1:
            raise ValueError("unsupported protocol version")
        elif kind == "telemetry":
            store_telemetry(db, sn, now, body)
        else:
            store_event(db, sn, now, body, payload)
        if not retained and body.get("online") is not False:
            db.execute("INSERT INTO devices (sn, last_seen_at) VALUES (?,?) ON CONFLICT (sn) "
                       "DO UPDATE SET last_seen_at = excluded.last_seen_at", (sn, now))


def main():
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    db = p2mqtt.open_db(os.environ["DB_PATH"])

    def on_connect(client, _userdata, _flags, reason, _properties):
        if reason.is_failure:
            log.error("broker refused the connection: %s", reason)
            return
        client.subscribe([("p2/+/telemetry", 0), ("p2/+/evt", 1), ("p2/+/online", 1)])

    def on_subscribe(_client, _userdata, _mid, reasons, _properties):
        if any(reason.is_failure for reason in reasons):
            log.error("subscription denied, check the ACL")
        else:
            log.info("subscribed")

    def on_message(client, _userdata, message):
        try:
            store(db, message.topic, message.payload, message.retain)
        except ValueError as error:
            log.warning("dropped message on %s: %s", message.topic, error)
        # Acknowledge after the commit. A database error ends the process instead, and the
        # container restarts.
        client.ack(message.mid, message.qos)

    client = p2mqtt.make_client(f"p2-ingest-{os.urandom(6).hex()}", os.environ["MQTT_USERNAME"],
                                os.environ["MQTT_PASSWORD"], manual_ack=True)
    client.on_connect, client.on_subscribe = on_connect, on_subscribe
    client.on_message = on_message
    client.on_disconnect = lambda *args: log.warning("disconnected: %s", args[3])
    client.connect_async(os.environ["MQTT_HOST"], int(os.environ.get("MQTT_PORT", "8883")), 60)
    client.loop_forever(retry_first_connection=True)


if __name__ == "__main__":
    main()
