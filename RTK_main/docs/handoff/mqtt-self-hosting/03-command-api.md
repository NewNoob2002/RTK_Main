# 3. Command API

Your backend publishes a request to `p2/<SN>/req`. The device answers on `p2/<SN>/resp`. Both use QoS 1 and are never retained.

## 1. Request and response

```json
{"v":1,"id":1001,"op":"dev.status","args":{},"ts":1796282400000}
{"v":1,"id":1001,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2}}
```

| Request field | Type | Required | Meaning |
| --- | --- | :---: | --- |
| `v` | integer | yes | Protocol version, `1` |
| `id` | integer | yes | Request number for this device, unsigned 32-bit |
| `op` | string | yes | Operation name |
| `args` | object | yes | Arguments; `{}` if none |
| `ts` | integer | no | Server time, Unix milliseconds UTC. Helps the device keep time without GNSS |

| Response field | Type | Meaning |
| --- | --- | --- |
| `v` | integer | `1` |
| `id` | integer | The `id` of the request |
| `code` | integer | `0` for success; see [Result codes](#2-result-codes) |
| `msg` | string | For people and logs only. Decide on `code` |
| `data` | object | The result, or details of the error |

### Rules

1. **One request at a time per device.** Wait for the answer before sending the next. The limit is `max_inflight` in `dev.caps`, which is 1 for P2.
2. **Only one sender per device.** If several server processes can send, coordinate them with a lock.
3. **Increase `id` by 1 for each new request** and store it, so it continues after a restart.
4. **No answer after 10 s:** resend exactly the same bytes, with the same `id`, up to 3 times. The device recognizes the `id` and does not execute the request twice.
5. **Still no answer, or the connection dropped:** the result is unknown. Read the current state; do not repeat the write blindly.
6. **Stay within the payload limits.** Count the UTF-8 bytes of the whole JSON: 1,500 to the device, 1,024 from it. Take the limits from `dev.caps`.

A PUBACK from the broker only confirms that the broker has the message. Success is `code: 0` in the response.

JSON must be UTF-8 without a byte order mark and without duplicate keys. Write integers as plain decimal numbers: no quotes, fractions or exponents.

> **Choosing the first `id`:** the device keeps its last 8 answers in memory. If you lose your counter and restart from 1, an old answer could be returned for a new request. Start from the current Unix time in seconds instead, as the example does.

## 2. Result codes

| Code | Name | Meaning | What to do |
| ---: | --- | --- | --- |
| 0 | OK | Success | — |
| 1 | BAD_REQUEST | Missing or malformed field, or a forbidden combination | Fix the request |
| 2 | UNSUPPORTED | Unknown protocol version, operation or setting | Check `dev.caps` |
| 3 | OUT_OF_RANGE | A value is outside the allowed range | Check the limits |
| 4 | CRC_MISMATCH | Fence CRC or certificate SHA-256 does not match | Check your encoder |
| 5 | BUSY | Another request, batch, upload or trial is in progress | Wait, then send with a new `id` |
| 6 | STORAGE_FAIL | The device could not save | Result unknown: read the state back |
| 7 | NOT_AUTHORIZED | The device does not allow this, for example a write without TLS | Do not retry |
| 8 | TXN_INVALID | Batch or upload is missing, expired or out of order | Start again |
| 9 | VERSION_CONFLICT | The data changed since you read it | Read the new state and let the user decide |
| 10 | PAYLOAD_TOO_LARGE | The request or answer is too large | Send less, or ask for fewer items |
| 32 | NOT_FOUND | The fence slot or CA slot is empty | — |
| 33 | DUPLICATE_NAME | Another fence has this name | Choose another name |
| 34 | REVISION_EXHAUSTED | A version counter reached its maximum | Contact support |
| 35 | TXN_COUNT_MISMATCH | Number of fences differs from `count` | Add the missing fences, or start again |
| 64 | CA_PARSE_FAIL | Not a valid PEM certificate | Check the file |
| 65 | CA_NOT_CA | The certificate is not a CA | Use the CA, not the server certificate |
| 66 | CA_EXPIRED | A certificate is expired or not yet valid | Use a valid CA |
| 67 | CFG_APPLY_FAIL | The setting was refused by the hardware; the old value is kept | Check the value, then retry |

Treat any other non-zero code as a failure and do not retry automatically. `data` is `{}` for errors unless stated otherwise.

## 3. Operations

Only send operations listed in the device's `dev.caps`.

| Operation | Purpose |
| --- | --- |
| [`dev.caps`](#devcaps) | Capabilities and limits |
| [`dev.status`](#devstatus) | Current state |
| [`alarm.remote`](#alarmremote) | Start or stop an alarm remotely |
| [`fence.list`](#fencelist) | Overview of all slots |
| [`fence.get`](#fenceget) | Read one fence |
| [`fence.put`](#fenceput) | Create or replace one fence |
| [`fence.patch`](#fencepatch) | Change fence settings, not its shape |
| [`fence.del`](#fencedel) | Delete one fence |
| [`fence.sync.begin`, `.commit`, `.abort`](#fencesync) | Replace all fences in one step |
| [`alarm.profile.get`, `.set`, `.list`](#alarmprofile) | Sound, light and vibration settings |
| [`cfg.keys`](#cfgkeys), [`cfg.get`](#cfgget), [`cfg.set`](#cfgset) | Device settings |
| [`cfg.ca.get`](#cfgcaget), [`cfg.ca.set`](#cfgcaset), [`cfg.ca.reset`](#cfgcareset) | CA certificates |

The examples below show the `args` of the request and the `data` of a successful response, without the surrounding fields.

## 4. Device

### dev.caps

Call this first after every connection of the device.

```json
{"op":"dev.caps","args":{}}
```
```json
{
  "fw": "V3.1.4",
  "proto": [1],
  "ops": [{"op":"dev.caps","ver":1}, {"op":"dev.status","ver":1}, {"op":"fence.list","ver":1}],
  "limits": {"max_down_bytes":1500,"max_up_bytes":1024,"slots":10,"max_points":40,"types":16,"sounds":4,"max_inflight":1}
}
```

(`ops` is shortened here. V3.1.4 lists 20 operations.)

| Limit | P2 | Meaning |
| --- | ---: | --- |
| `max_down_bytes` | 1500 | Largest request |
| `max_up_bytes` | 1024 | Largest response |
| `slots` | 10 | Number of fence slots, numbered from 0 |
| `max_points` | 40 | Points per fence |
| `types` | 16 | Number of alarm profiles, numbered from 0 |
| `sounds` | 4 | Number of sounds, numbered from 0 |
| `max_inflight` | 1 | Requests that may be open at once |

Read the limits at run time; do not hard-code them.

### dev.status

```json
{"op":"dev.status","args":{}}
```
```json
{"net":"online","fix":"fixed","set_ver":12,"alarm":0,"profile_rev":2,"soc":87,"charging":0,"csq":24,"uptime_s":3605,"net_rtk":1,"remote_alarm":0}
```

`fix`, `alarm`, `set_ver`, `profile_rev`, `soc`, `charging`, `csq` and `net_rtk` have the same meaning as in [telemetry](02-telemetry-and-events.md#1-telemetry-p2sntelemetry). In addition:

| Field | Meaning |
| --- | --- |
| `net` | Always `"online"` |
| `uptime_s` | Seconds since the device started |
| `remote_alarm` | `1` while an alarm started by `alarm.remote` is active |

`net`, `fix`, `set_ver`, `alarm` and `profile_rev` are always present. The others are missing when unknown.

### alarm.remote

```json
{"op":"alarm.remote","args":{"active":1}}
```
```json
{"active":1}
```

`active` must be the integer `1` (start) or `0` (stop). `true` and `"1"` are rejected with code 1.

The alarm stops by itself after **10 minutes**, in case the server connection is lost. Send a new request with a new `id` to extend it.

## 5. Fences

A fence is a polygon stored in a numbered slot. Three version numbers prevent accidental overwrites. The device alone increases them:

| Version | Increases when |
| --- | --- |
| `ver` | This slot is written or deleted. **It is not reset on deletion** |
| `set_ver` | Any slot changes |
| `profile_rev` | Any alarm profile changes |

Every write must state the version it is based on (`if_ver`, `if_set_ver` or `if_profile_rev`). If it is outdated, the device changes nothing and returns code 9 with the current versions.

### Fence record

A fence travels as a binary record in base64 (`rec`) with a checksum (`crc`).

| Offset | Size | Content |
| ---: | ---: | --- |
| 0 | 16 | Name: 1–16 bytes of UTF-8, padded with zero bytes. Must be unique in the device |
| 16 | 1 | `enable`: 1 on, 0 off |
| 17 | 1 | `led_warn`: light, 1 or 0 |
| 18 | 1 | `beep_warn`: sound, 1 or 0 |
| 19 | 1 | `motor_warn`: vibration, 1 or 0 |
| 20 | 1 | `warn_type`: **1** warn when inside, **2** warn when outside |
| 21 | 1 | Number of points `N`, from 3 to `max_points` |
| 22 | 1 | `type`: alarm profile number |
| 23 | 1 | Reserved, 0 |
| 24 + 16 × n | 16 | Point n: latitude, then longitude, each a little-endian 64-bit float |

- The total length is `24 + 16 × N` bytes.
- `crc` is the CRC-32 of the whole record (as in zlib), written as an unsigned decimal number.
- `rec` is standard base64 with `=` padding and no spaces.
- Coordinates are WGS-84 decimal degrees.
- The polygon closes itself. **Do not repeat the first point at the end**: points are compared at 0.0000001° resolution, and a repeated last point is rejected with code 3.
- Fences that cross the 180° meridian are not supported.
- One Chinese character takes 3 bytes, so a name holds 5 of them.

Test value: a fence named `A` with the points (0,0), (0,1), (1,0), light and sound on, vibration off, `warn_type` 1 and `type` 0 gives `crc` `1010635253` and this `rec`:

```text
QQAAAAAAAAAAAAAAAAAAAAEBAQABAwAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA8D8AAAAAAADwPwAAAAAAAAAA
```

`examples/app/p2mqtt.py` contains a complete encoder and decoder. More test values are in `schemas/vectors/records.json`.

### fence.list

```json
{"op":"fence.list","args":{}}
```
```json
{"set_ver":12,"items":[{"slot":0,"ver":4,"crc":1392259686},{"slot":1,"ver":2},{"slot":2,"ver":0}]}
```

All slots are listed in order (shortened here). **A slot is in use if `crc` is present**, even if its value is 0. A slot without `crc` is empty but keeps its `ver`.

### fence.get

```json
{"op":"fence.get","args":{"slot":0}}
{"op":"fence.get","args":{"slot":0,"page":1,"if_ver":4}}
```
```json
{"slot":0,"ver":4,"set_ver":12,"crc":1392259686,"rec":"<base64>","page":0,"pages":2}
```

Large fences arrive in pages. A 40-point fence takes 2.

1. Request page 0. `page` may be omitted.
2. Request pages 1 to `pages - 1` with `if_ver` set to the `ver` from page 0.
3. Check that `slot`, `ver`, `set_ver`, `crc` and `pages` are the same on every page. If not, or on code 9, start again.
4. Decode each `rec` from base64 separately, then join the bytes.
5. Check the total length and the CRC of the joined record. `crc` always covers the whole record.

An empty slot returns code 32.

### fence.put

Creates or replaces a fence. The whole record must fit in one request; 40 points do.

```json
{"op":"fence.put","args":{"slot":1,"if_ver":2,"crc":1010635253,"rec":"<base64>"}}
```
```json
{"slot":1,"ver":3,"set_ver":13}
```

`if_ver` is the current `ver` of the slot, **also when the slot is empty**. On code 9, `data` contains the current `slot`, `ver` and `set_ver`.

### fence.patch

Changes settings without sending the points.

```json
{"op":"fence.patch","args":{"slot":0,"if_ver":4,"enable":0}}
```
```json
{"slot":0,"ver":5,"set_ver":14}
```

Give at least one of `name`, `enable`, `led_warn`, `beep_warn`, `motor_warn`, `warn_type`, `type`.

### fence.del

```json
{"op":"fence.del","args":{"slot":0,"if_ver":5}}
```
```json
{"slot":0,"ver":6,"set_ver":15}
```

### fence.sync

Replaces **the complete set** of fences in one step: either all changes apply or none do.

```json
{"op":"fence.sync.begin","args":{"txn":100,"if_set_ver":15,"count":2}}
{"op":"fence.put","args":{"txn":100,"slot":0,"if_ver":6,"crc":1010635253,"rec":"<base64>"}}
{"op":"fence.put","args":{"txn":100,"slot":1,"if_ver":3,"crc":1392259686,"rec":"<base64>"}}
{"op":"fence.sync.commit","args":{"txn":100}}
```

Answers to `begin`, to each `put`, and to `commit`:

```json
{"txn":100}
{"txn":100,"slot":0}
{"set_ver":18,"items":[{"slot":0,"ver":7},{"slot":1,"ver":4},{"slot":2,"ver":1}]}
```

- `txn` is a non-zero number that you have not used in this session.
- `count` is the number of fences that remain at the end. `0` deletes all.
- Send **every fence you want to keep**, including unchanged ones. Used slots that you do not send are emptied. In the example, slot 2 was emptied.
- Nothing is visible on the device until `commit`.
- The batch is dropped after 60 s without progress, when the device disconnects, or on `{"op":"fence.sync.abort","args":{"txn":100}}`.
- After your own server reconnects, do not continue an old batch. Read the state and start a new one.

If the answer to `commit` is lost, read `fence.list` to find out whether it was applied.

### alarm.profile

A profile defines how the device signals an alarm. Each fence refers to one through its `type`.

```json
{"op":"alarm.profile.get","args":{"type":0}}
{"op":"alarm.profile.set","args":{"type":0,"if_profile_rev":2,"mode":1,"sound":0,"blink_ms":500,"motor":1}}
{"op":"alarm.profile.list","args":{}}
```

Answers to `get`, `set` and `list`:

```json
{"type":0,"profile_rev":2,"mode":1,"sound":0,"blink_ms":null,"motor":1}
{"type":0,"profile_rev":3}
{"profile_rev":3,"items":[{"type":0,"mode":1,"sound":0,"blink_ms":500,"motor":1}]}
```

(`items` is shortened; it contains all 16 profiles.)

| Field | Values |
| --- | --- |
| `mode` | `0` off, `1` sound and light, `2` sound only, `3` light only |
| `sound` | `0` to `sounds - 1`. The built-in buzzer has a single tone; the external speaker distinguishes all four |
| `blink_ms` | `null` default rhythm, `0` constant light, `100`–`2000` blink period in ms |
| `motor` | `1` allow vibration, `0` do not |

`set` replaces the whole profile, so send every field. The device uses an output only if **both** the profile and the fence allow it. On code 9, `data` contains the current `profile_rev`.

The device does not store names for profiles. Keep names such as "Restricted area" in your backend.

## 6. Device settings

Changes require a TLS connection. Reading also works without TLS.

`cfg_rev` counts setting changes, including those made on site. In rare cases a power failure can leave it one step behind, so compare the actual values with `cfg.get` when it matters.

### cfg.keys

Lists the settings, five per page.

```json
{"op":"cfg.keys","args":{"page":0}}
```
```json
{"keys":[{"k":"gnss.rate","type":"enum","mode":"rw","min":1,"max":20,"enum":[1,2,5,10,20]}],"page":0,"pages":11,"cfg_rev":3}
```

(`keys` is shortened here.) `mode` is `rw` (can be changed), `ro` (read only) or `staged` (tested before it is kept). Available values depend on the model, so take them from here.

### cfg.get

Reads 1–16 settings.

```json
{"op":"cfg.get","args":{"keys":["mqtt.interval","ntrip.host","ntrip.pass"]}}
```
```json
{"values":{"mqtt.interval":5,"ntrip.host":"caster.example.com","ntrip.pass":"***"},"cfg_rev":4}
```

Passwords are never returned: `"***"` means set, `""` means not set. If the answer would be too large (code 10), ask for fewer keys.

### cfg.set

Changes 1–16 settings **of the same group**. Either all are applied or none.

```json
{"op":"cfg.set","args":{"items":{"ntrip.host":"caster.example.com","ntrip.port":2101,"ntrip.tls":false},"if_rev":4}}
```
```json
{"applied":true,"cfg_rev":5}
```

`if_rev` is optional. If given and outdated, the device returns code 9 with `{"cfg_rev":<current>}`. Use the JSON type of the setting: `true`/`false` for booleans, not `0`/`1`.

| Group | Setting | Values | Meaning |
| --- | --- | --- | --- |
| `report` | `mqtt.interval` | 1–3600 | Telemetry interval in seconds |
| `gnss` | `gnss.rate` | see `cfg.keys` | Position rate in Hz |
| | `gnss.gga_gate.min_sats` | 0–40 | Minimum satellites for a position to be released |
| `ntrip` | `ntrip.enable` | boolean | Use NTRIP corrections |
| | `ntrip.host`, `ntrip.port` | up to 63 characters; 1–65535 | Caster address |
| | `ntrip.tls` | boolean | TLS to the caster. Needs a CA in the `ntrip` slot |
| | `ntrip.mount` | up to 31 characters | Mountpoint |
| | `ntrip.user`, `ntrip.pass` | up to 63 characters | Login |
| | `ntrip.rev2` | boolean | Use NTRIP version 2 |
| | `ntrip.gga_interval` | 0–60 | Seconds between positions sent to the caster |
| | `rtcm.source` | `"auto"`, `"phone"`, `"ntrip"` | Preferred correction source |
| `netlost` | `ind.netlost.enable` | boolean | Warn when the network is lost |
| | `ind.netlost.threshold_s` | 10–3600 | Seconds before the warning |
| | `ind.netlost.beep` | boolean | Also beep |
| | `ind.netlost.mask` | 1–7 | Sum of: 1 = 4G data, 2 = NTRIP, 4 = MQTT |
| `spk` | `spk.volume` | 0–100 | External speaker volume, % |
| | `spk.mute_s` | 0–65535 | Mute time after the mute button, s. 0 = this alarm only |
| | `spk.delay_s` | 0–60 | Delay before warning that the receiver link is lost, s |
| | `spk.lost_volume` | 0–100, or 255 | Volume of that warning; 255 = same as `spk.volume` |
| | `spk.lost_tone` | 0–255 | Tone of that warning; 255 = silent |
| | `spk.led`, `spk.vibrate` | boolean | Speaker light and vibration |
| `bearer` | `mqtt.host`, `mqtt.port`, `mqtt.tls` | as in [part 1](01-server-setup.md#4-configure-the-device) | Broker address |
| | `mqtt.client_id`, `mqtt.user`, `mqtt.pass` | up to 63 characters | Broker login |
| | `net.apn`, `net.user`, `net.pass` | up to 31 characters | 4G access point |
| | `net.auth` | 0–3 | 0 none, 1 PAP, 2 CHAP, 3 PAP or CHAP |

When you switch `ntrip.tls` or `mqtt.tls`, include the matching host and port in the same request; otherwise the device returns code 1.

Some settings can be read but not changed remotely, among them `mqtt.enable`, `net.enable` and `gnss.gga_gate.enabled`.

Errors 3, 7 and 67 name the setting in `data`, for example `{"key":"mqtt.interval"}`. Code 67 also contains `owner`.

#### Changing connection settings

A wrong `bearer` setting could cut the device off, so it is tested first:

1. The device answers `{"staged":true,"applied":false,"cfg_rev":4}` and keeps its old settings.
2. It disconnects and tries the new settings for up to 60 s.
3. If the connection works, it keeps them. Otherwise it returns to the old settings.
4. It reports the result as a [`dev.cfg`](02-telemetry-and-events.md#devcfg) event.

If the values are the same as before, the answer is `"applied":true` and nothing is tested.

| `reason` | The trial failed because of |
| --- | --- |
| `pdp` | 4G data connection |
| `tls` | Certificate or TLS |
| `mqtt` | Login or subscription |
| `timeout` | No result within 60 s |
| `storage` | Saving on the device |
| `aborted` | Interruption |

**When moving to another broker, a success event arrives on the new broker, and a failure event on the old one.** Watch both. If no event arrives, read the settings with `cfg.get` once the device is online.

During the trial, further `bearer` changes and changes to the MQTT CA return code 5. Returning works only if the old settings are still valid: keep the old broker running until all devices have moved.

## 7. CA certificates

The device has three separate CA slots, selected by `target`: `mqtt`, `ntrip` and `http`. Changes require a TLS connection.

### cfg.ca.get

```json
{"op":"cfg.ca.get","args":{"target":"mqtt"}}
```
```json
{"target":"mqtt","state":"valid","sha256":"<64 hex characters>","size":1284,"not_after":"2036-11-22","cn":"Example CA","pending_sha256":null}
```

| Field | Meaning |
| --- | --- |
| `state` | `none`, `valid`, `expired` (or not yet valid), or `time_unknown` if the device has no reliable time |
| `sha256`, `size` | Of the original PEM file |
| `not_after` | Earliest expiry date in the file |
| `cn` | Name of the first certificate |
| `pending_sha256` | Only for `mqtt`. Normally `null` |

With `state` `none`, the certificate fields are missing. The certificate itself is never returned.

### cfg.ca.set

Uploads a PEM file of 1–4,096 bytes in pages of 768 bytes. The last page holds the rest.

```json
{"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<sha256 of the whole file>","size":1284,"page":0,"pages":2,"pem_b64":"<bytes 0-767 in base64>"}}
{"op":"cfg.ca.set","args":{"target":"mqtt","sha256":"<same>","size":1284,"page":1,"pages":2,"pem_b64":"<bytes 768-1283 in base64>"}}
```

Answers to the first and the last page:

```json
{"target":"mqtt","sha256":"<same>","staged":false,"applied":false}
{"target":"mqtt","sha256":"<same>","staged":true,"applied":false}
```

- `sha256` is written in lowercase hexadecimal.
- Send pages in order and wait for each answer. After 60 s without progress, start again from page 0.
- **`ntrip` and `http`:** the last answer has `"applied":true`. The certificate is saved.
- **`mqtt`:** the last answer has `"staged":true`. The device reconnects with the new CA within 60 s and keeps it only if that works. The result is a [`dev.ca`](02-telemetry-and-events.md#devca) event. If it does not arrive, compare `sha256` using `cfg.ca.get`.

### cfg.ca.reset

```json
{"op":"cfg.ca.reset","args":{"target":"ntrip"}}
```
```json
{"target":"ntrip"}
```

> **Warning:** do not reset `mqtt` on a device that uses TLS. Without a CA it can no longer connect, and a new CA must be imported on site. To change the CA, use `cfg.ca.set`.
