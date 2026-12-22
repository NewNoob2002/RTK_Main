# 5. Acceptance and Appendix

## 1. Acceptance checklist

Test with the simulator first, then with at least one real device. Record the firmware version from `dev.caps`.

### Connection and security

| # | Test | Expected result |
| ---: | --- | --- |
| 1 | `openssl s_client -tls1_2` against the broker | `Verify return code: 0 (ok)` |
| 2 | Connect without a password, then with a wrong one | Refused |
| 3 | With device A's account, publish to `p2/<B>/telemetry` | Your backend receives nothing |
| 4 | With device A's account, subscribe to `p2/+/telemetry` | No messages from other devices |
| 5 | Subscribe to `p2/+/req` with a broker administrator account | No retained message |

### Telemetry and events

| # | Test | Expected result |
| ---: | --- | --- |
| 6 | Run a device for 10 minutes | Messages at about the set interval, stored under the right SN |
| 7 | Take the device indoors | `lat` and `lon` disappear; stored as "no value", not 0 |
| 8 | Disconnect the device abruptly | Shown offline after about 90 s |
| 9 | Restart the backend and the broker | Both recover without manual action |
| 10 | Send an invalid payload | Logged and dropped; other messages are still processed |
| 11 | Walk across a fence boundary outdoors | `fence.alarm` with the correct `state`, `alarm` and position |

### Commands

| # | Test | Expected result |
| ---: | --- | --- |
| 12 | Write a fence, read it back | Identical data and CRC |
| 13 | Write and read a 40-point fence | Works, using 2 pages |
| 14 | Change a fence on the device's web page | Your copy follows |
| 15 | Then submit a change based on the old version | Code 9; the device is not overwritten |
| 16 | Suppress one response | Resent with the same `id`, executed once |
| 17 | Submit a change while the device is offline, reconnect after it expired | Not sent; the user is informed |
| 18 | Start the remote alarm, then stop it | The device signals, then stops |
| 19 | Set a wrong `mqtt.host` on a test device | `applied:false`; the device returns to the old broker |
| 20 | Compare a known point on your map with the device | Same position |

Run test 19 only where you can reach the device.

## 2. Limits

| Item | Limit |
| --- | --- |
| Fences | 10, each with 3–40 points |
| Fence name | 1–16 bytes of UTF-8, unique in the device |
| Alarm profiles | 16 |
| Request, response, telemetry and event size | 1,500 bytes to the device, 1,024 from it |
| Open requests | 1 per device |
| Answers kept for resending | 8, until restart |
| Fence alarms kept while offline | 8, until restart |
| Remote alarm | Stops after 10 minutes |
| Batch, certificate upload | Dropped after 60 s without progress |
| Trial of connection settings or MQTT CA | 60 s |
| Telemetry interval | 1–3600 s |
| CA file | 1–4 certificates, 4,096 bytes |
| TLS | Version 1.2 only |

Not supported: client certificates (mutual TLS), buffering of telemetry while offline, fences across the 180° meridian, firmware update over MQTT, and ThingsBoard device topics.

Two cases have no recorded test on real devices yet: receiving `fence.alarm` over MQTT after an outdoor boundary crossing (the crossing detection and the alarm on the device itself are tested), and power loss at the moment a fence batch is committed. Include test 11 in your own acceptance.

## 3. Schemas and test vectors

The `schemas/` directory contains JSON Schema (Draft-07) definitions. Load all files first; they refer to each other by `$id`. The `rtk.invalid` addresses are identifiers only, not downloads.

| File | Content |
| --- | --- |
| `common.json` | Shared types and the error response |
| `operations.json` | `dev.*`, `fence.*`, `alarm.profile.get` and `.set` |
| `v1_1.json` | Telemetry, `alarm.profile.list`, `alarm.remote`, full `dev.status` |
| `cfg.json` | `cfg.keys`, `cfg.get`, `cfg.set`, `dev.cfg` event |
| `ca3.json` | `cfg.ca.*`, `dev.ca` event |
| `messages.json` | Other events and `online` |
| `vectors/` | Valid and invalid examples for each file |

Use `#/definitions/telemetry` in `v1_1.json` for telemetry, and names such as `#/definitions/fence.list.request` for operations.

A schema cannot check everything. Your code must also check the payload size, duplicate keys, the CRC, the limits from `dev.caps`, and consistency between pages.

To test the example's fence code against the vectors, run this in `examples/app`:

```sh
pip install -r requirements.txt
python3 -m unittest
```

## 4. Example files

| File | Purpose |
| --- | --- |
| `setup.sh` | Creates the CA, broker certificate and backend account |
| `add-device.sh` | Creates a device account, or replaces its password |
| `docker-compose.yml`, `broker/` | Broker with TLS and permissions |
| `app/ingest.py` | Stores telemetry, events and presence |
| `app/p2ctl.py` | Command line: `caps`, `status`, `fences`, `fence-get`, `fence-put`, `fence-del`, `alarm`, `call` |
| `app/p2mqtt.py` | Request handling and fence encoding, for reuse in your code |
| `app/simulator.py` | Simulated device with 7 of the 20 operations |

`call` sends any operation: `docker compose run --rm ctl <SN> call cfg.get '{"keys":["mqtt.interval"]}'`

`p2ctl` returns one of three kinds of result: the data, `DeviceError` with a result code, or `OutcomeUnknown` if the device did not answer.

## 5. Document history

| Version | Date | Applies to |
| --- | --- | --- |
| 1.0 | 2026-12-22 | Firmware V3.1.4, protocol v1.0.1 with the v1.1, CA and configuration extensions |
