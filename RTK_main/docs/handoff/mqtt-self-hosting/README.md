# P2 RTK Receiver: MQTT Self-Hosting Guide

This guide explains how to run your own server for P2 RTK receivers: collect telemetry, receive alarms, and manage geofences and settings remotely.

It applies to **firmware V3.1.4** and MQTT protocol v1. A device reports what it supports in `dev.caps`; when this guide and a device's own `dev.caps` differ, follow `dev.caps`.

## Documents

| Document | Read it to |
| --- | --- |
| This page | Get the overview and receive a first message |
| [1. Server setup and device connection](01-server-setup.md) | Set up the broker, certificates, accounts and the device |
| [2. Telemetry and events](02-telemetry-and-events.md) | Store position, status and alarms |
| [3. Command API](03-command-api.md) | Look up any of the 20 operations and the result codes |
| [4. Backend implementation guide](04-implementation-guide.md) | Build reliable fence and configuration management |
| [5. Acceptance and appendix](05-acceptance-and-appendix.md) | Test your server; find limits, schemas and test vectors |
| `examples/` | Run a small working server |

**Only need telemetry?** Read this page and parts 1 and 2. Parts 3 and 4 matter once you send commands.

## How it fits together

```text
 P2 receiver ── 4G, MQTT over TLS 1.2 ──►  MQTT broker  ◄── MQTT over TLS ── Your backend
 (one account per device)                  (port 8883)                       (one account)
                                                                                  │
                                                                         database, map, alerts
```

You provide the broker and the backend. The device uses standard MQTT 3.1.1, so any broker with TLS 1.2, retained messages, last will and per-account topic permissions will do. The examples use Eclipse Mosquitto.

Every device has five topics. `<SN>` is its serial number.

| Topic | Direction | QoS | Retained | Content |
| --- | --- | ---: | --- | --- |
| `p2/<SN>/telemetry` | device → server | 0 | no | Position and status, every 5 s by default |
| `p2/<SN>/evt` | device → server | 1 | no | Fence alarms, change notices, restarts |
| `p2/<SN>/online` | device → server | 1 | **yes** | `{"online":true}` or `{"online":false}` |
| `p2/<SN>/req` | server → device | 1 | **never** | Commands |
| `p2/<SN>/resp` | device → server | 1 | no | Answers to commands |

All payloads are UTF-8 JSON.

## Quick start

You need a Linux host with Docker, Docker Compose v2 and OpenSSL, with port 8883 free. No device is needed for this test.

> **No public IP address?** The simulator works on a local network, but a real device connects over 4G and needs a broker that is reachable from the internet. See [the options](01-server-setup.md#the-broker-must-be-reachable-from-the-internet) before you run `setup.sh`, because the certificate must match the public address.

```sh
cd examples
./setup.sh mqtt.example.com        # the DNS name or IPv4 address devices will use
docker compose up -d --build
./add-device.sh SIM0001            # prints the username and password
```

Start a simulated device in a second terminal, using the password just printed:

```sh
read -rs DEVICE_PASSWORD && export DEVICE_PASSWORD
docker compose run --rm -e DEVICE_PASSWORD simulator SIM0001
```

Watch the server store its messages, then query and command the device:

```sh
docker compose logs -f ingest
docker compose run --rm ctl SIM0001 status
docker compose run --rm ctl SIM0001 fences
docker compose run --rm -T ctl SIM0001 fence-put 0 --if-ver 0 < fence.example.json
docker compose run --rm ctl SIM0001 alarm on
```

Telemetry, events and presence are in `data/app/p2.sqlite3`:

```sh
sqlite3 data/app/p2.sqlite3 "SELECT * FROM telemetry ORDER BY received_at DESC LIMIT 5"
```

To connect a real device, register its serial number with `./add-device.sh <SN>` and follow [Configure the device](01-server-setup.md#4-configure-the-device).

The example is a starting point, not a production system. [Part 4](04-implementation-guide.md#8-before-production) lists what to add.

## Know this before you design

- **Telemetry has no timestamp and no serial number.** Take the serial number from the topic and use your server's receive time.
- **Telemetry can be lost.** It is QoS 0 and is not stored while the device is offline, so expect gaps in a track.
- **Alarms are more reliable, within limits.** The device keeps the last 8 fence alarms in memory while disconnected and resends each one until the broker confirms it. They do not survive a restart.
- **A missing field means "unknown", not zero.** For example, there is no `lat` or `lon` without a valid position.
- **Fences can also be changed on site** through the device's web page or the mobile app. Your backend must detect this and never overwrite blindly.
- **Coordinates are WGS-84 decimal degrees.** Convert if your map uses GCJ-02 or BD-09.
- **ThingsBoard's device topics (`v1/devices/...`) are not supported.** Use a standard broker, with a bridge if you want the data in ThingsBoard.

## Terms

| Term | Meaning |
| --- | --- |
| SN | Device serial number, used in every topic |
| Broker | The MQTT server that relays messages |
| Slot | One numbered fence position in the device; P2 has 10, numbered from 0 |
| Alarm profile | Sound, light and vibration settings shared by all fences of one `type` |
| RTK fix | High-precision position: `fixed` is best, then `float` |
| NTRIP | Internet service that supplies RTK correction data |
| CA | Certificate authority; the device uses your CA certificate to verify your broker |
