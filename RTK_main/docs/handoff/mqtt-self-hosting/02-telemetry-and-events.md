# 2. Telemetry and Events

Subscribe to these topics with your backend account:

| Topic | QoS |
| --- | ---: |
| `p2/+/telemetry` | 0 |
| `p2/+/evt` | 1 |
| `p2/+/online` | 1 |

The serial number is the second topic level. Payloads never exceed 1,024 bytes. Ignore fields and event names you do not know: newer firmware may add them.

## 1. Telemetry: `p2/<SN>/telemetry`

Sent every `mqtt.interval` seconds (1–3600, default 5) while the device is connected. Treat the interval as a target: commands take priority and can delay a message.

```json
{"v":1,"fix":"fixed","alarm":0,"set_ver":12,"profile_rev":2,"net_rtk":1,"lat":31.230416,"lon":121.473701,"alt_m":12.345,"sats":24,"soc":87,"charging":0,"csq":24,"gga":"$GNGGA,081233.20,3113.82496,N,12128.42206,E,4,24,0.6,12.345,M,8.1,M,1.2,0000*5A"}
```

The smallest valid message:

```json
{"v":1,"fix":"none","alarm":2,"set_ver":0,"profile_rev":0}
```

| Field | Type | Always sent | Meaning |
| --- | --- | :---: | --- |
| `v` | integer | yes | Protocol version, `1`. Reject other values |
| `fix` | string | yes | Position quality, see below |
| `alarm` | integer | yes | Fence alarm: `0` normal, `1` alarm, `2` no valid position |
| `set_ver` | integer | yes | Version of the whole fence set. A change means fences were modified |
| `profile_rev` | integer | yes | Version of the alarm profiles |
| `net_rtk` | integer | no | `1` if corrections come from NTRIP over 4G, otherwise `0` |
| `lat`, `lon` | number | no | WGS-84 decimal degrees, 7 decimal places at most |
| `alt_m` | number | no | Altitude above mean sea level, in metres |
| `sats` | integer | no | Satellites used, 0–255 |
| `soc` | integer | no | Battery level, 0–100 % |
| `charging` | integer | no | `1` charging, `0` not charging |
| `csq` | integer | no | 4G signal, 0–31; higher is better |
| `gga` | string | no | Original NMEA GGA sentence, without the line ending |

Integers in the version fields are unsigned 32-bit: use a 64-bit column.

`alarm` covers fences only. An alarm that you started with `alarm.remote` appears as `remote_alarm` in `dev.status`.

### Fix quality

| `fix` | Meaning | Typical accuracy |
| --- | --- | --- |
| `none` | No valid position | — |
| `single` | Satellites only | metres |
| `dgps` | Differential corrections | around a metre |
| `float` | RTK, not yet resolved | decimetres |
| `fixed` | RTK resolved | centimetres |

The accuracy column is general GNSS guidance, not a specification of this device.

### Position fields

`lat`, `lon`, `alt_m` and `sats` appear together or not at all. They are missing when there is no valid position. They can also be missing while `fix` is not `none`, because the device withholds positions that fail its quality check, such as too few satellites. Test for the presence of `lat`; do not derive it from `fix`.

Do not replace a missing position with `0,0` or with the previous one. Show the last known position with its age instead.

### What telemetry does not contain

| You may want | Use instead |
| --- | --- |
| Time | Server receive time. `gga` contains the UTC time of day, without the date |
| Serial number | The topic |
| Speed and heading | Not available. Derive them from consecutive positions if you need them |
| Data from offline periods | Not available. Telemetry is not buffered |

## 2. Presence: `p2/<SN>/online`

| Payload | Sent when |
| --- | --- |
| `{"online":true}` | The device has connected and is ready for commands |
| `{"online":false}` | It disconnected normally, or the broker published its last will |

The message is retained, so you receive the current state of every device as soon as you subscribe.

After a sudden loss of signal, the broker notices only when the keep-alive expires, usually about 90 s. Combine presence with the time of the last message, and show a device as "not responding" when it has been silent for several intervals.

## 3. Events: `p2/<SN>/evt`

Every event has `v` and `evt`. Events may include `ts`, in Unix milliseconds UTC, always together with its source `ts_src`: `gnss`, `server` or `browser`. If the device has no reliable time, both are missing: use the receive time.

| `evt` | Meaning | Your reaction |
| --- | --- | --- |
| [`fence.alarm`](#fencealarm) | The device entered or left a fence | Notify users, store the event |
| [`fence.changed`](#fencechanged) | A fence was modified | Read the fences again |
| [`dev.boot`](#devboot) | The device started | Check fences and settings |
| [`net`](#net) | Connection restored after 60 s or more | Store for diagnosis |
| [`dev.cfg`](#devcfg) | Settings changed, or a trial of new connection settings ended | Read the settings again |
| [`dev.ca`](#devca) | A trial of a new MQTT CA ended | Update the rotation status |

### fence.alarm

```json
{"v":1,"evt":"fence.alarm","slot":0,"ver":4,"type":0,"state":"enter","alarm":1,"position":{"lat":31.23,"lon":121.47},"ts":1796282435000,"ts_src":"gnss"}
```

| Field | Meaning |
| --- | --- |
| `slot`, `ver` | Fence slot and its version at that moment |
| `type` | Alarm profile of the fence |
| `state` | `enter` or `exit`: the direction of the crossing |
| `alarm` | Whether this fence is now in alarm: `1` yes, `0` no |
| `position` | Where the crossing was detected, WGS-84 |

**Use `alarm`, not `state`, to raise or clear an alarm.** A fence may warn inside or outside: leaving a "stay inside" fence gives `"state":"exit","alarm":1`.

No crossing is reported without a valid position.

### fence.changed

```json
{"v":1,"evt":"fence.changed","scope":"slot","slot":0,"ver":4,"set_ver":8,"src":"web"}
{"v":1,"evt":"fence.changed","scope":"set","set_ver":9,"src":"mqtt"}
```

`scope` is `slot` for one fence, or `set` after a batch replacement. `src` shows who made the change: `web` (device web page), `bt` (mobile app), `mqtt` (your server) or `console` (service console).

Several changes made while offline are reported as one event with the latest state. Treat the event as a signal to call `fence.list`, not as a change log.

### dev.boot

```json
{"v":1,"evt":"dev.boot","fw":"V3.1.4","set_ver":8,"profile_rev":2}
```

Sent once per start, after the first successful connection.

### net

```json
{"v":1,"evt":"net","since_ms":65000}
```

`since_ms` is how long the MQTT connection was down.

### dev.cfg

```json
{"v":1,"evt":"dev.cfg","cfg_rev":4,"group":"ntrip","src":"web"}
{"v":1,"evt":"dev.cfg","cfg_rev":4,"group":"bearer","src":"mqtt","applied":false,"reason":"tls"}
```

`group` is `ntrip`, `gnss`, `report`, `netlost`, `spk` or `bearer`. `src` is `mqtt`, `web`, `phone` or `console`. `applied` and `reason` appear only for a trial of connection settings; see [Changing connection settings](03-command-api.md#changing-connection-settings).

### dev.ca

```json
{"v":1,"evt":"dev.ca","target":"mqtt","sha256":"<64 lowercase hex characters>","applied":true}
```

If `applied` is `false`, `reason` is `tls`, `mqtt`, `timeout`, `storage` or `aborted`, and the previous CA is still in use.

## 4. Delivery guarantees

| Message | While the device is offline | Duplicates |
| --- | --- | --- |
| Telemetry | Lost | Not expected |
| `fence.alarm` | Last 8 kept in memory; the oldest is overwritten, a restart clears them | Possible |
| `fence.changed` | Latest one kept, a restart clears it | Possible |
| `dev.cfg` | A limited number kept, a restart clears them | Possible |

"Delivered" means the broker has the message, not your backend. If your backend is disconnected with a clean session, the broker discards events meanwhile. Run at least two subscribers if a missed alarm is unacceptable. After any interruption, read the current state with commands instead of relying on events.

To remove duplicates, combine `SN + evt + slot + ver + state + ts`. If `ts` is missing you cannot be certain, so keep both rows rather than drop a real alarm.

## 5. Storing the data

Validate each message before storing it, and drop invalid ones with a log entry rather than stopping. `examples/app/ingest.py` does this. A practical layout:

| Table | Key | Content |
| --- | --- | --- |
| `telemetry` | SN + receive time | One column per field; missing fields as `NULL` |
| `events` | SN + receive time | Event name, `ts`, and the original JSON |
| `devices` | SN | Online flag, last message time, latest state |

At the default interval, one device sends about 17,000 telemetry messages per day. Partition by time, set a retention period, and thin out old data. Keep the original event JSON, since new fields may appear.

Position data can identify where people are. Restrict access to it and delete it when it is no longer needed.
