# 4. Backend Implementation Guide

This part explains how to combine the commands into a reliable backend. The message formats are in [part 3](03-command-api.md). `examples/app/p2mqtt.py` implements sections 1 and 3 to 5 in part.

## 1. Sending requests

For each device, run one queue that sends one request at a time:

```text
send(op, args):
  id = next stored ID for this device
  payload = serialize {v:1, id, op, args, ts}
  if size(payload) > max_down_bytes: fail locally
  repeat up to 4 times:
    publish payload (the same bytes every time)
    wait 10 s for a response with this id
    if received: return it
    if disconnected: stop
  mark the result as unknown; read the state again
```

Requests are cheap to repeat within one connection because the device remembers its last 8 answers. That memory is lost when the device restarts. After a disconnection, use a fresh read instead.

`fence.get`, `cfg.keys` and `cfg.get` keep only the most recent answers. With one request at a time this makes no difference.

## 2. When a device comes online

```text
online = true
  1. dev.caps       → which operations and limits apply
  2. dev.status     → current state, set_ver, profile_rev
  3. fence.list     → compare ver and crc of every slot with your copy
  4. fence.get      → only for new or changed slots
  5. fence.list     → again, if step 4 needed several requests;
                      if set_ver changed meanwhile, compare again
  6. alarm.profile.list → if profile_rev changed
  7. Save the new copy in one database transaction
  8. Send waiting changes (section 4)
```

Repeat steps 2–7 when you receive `fence.changed` or `dev.boot`, when `set_ver` or `profile_rev` in telemetry changes, and at regular intervals, for example every 5 minutes. Events can be lost; this comparison is what keeps your copy correct.

The retained `online` message is only a hint. The device is usable when `dev.caps` is answered. If it does not answer after all retries, treat the device as offline even if the retained message says otherwise.

If a serial number is reused for a replaced or reset unit, delete your stored copy and waiting changes first.

## 3. Changing data without conflicts

Fences can also be changed on site. The version numbers tell you when that happened:

1. The user edits a fence based on version 4.
2. Your backend sends the change with `if_ver: 4`.
3. If the slot is still at version 4, the device applies the change and returns version 5.
4. If someone changed it on site, the device returns code 9 and **changes nothing**.

On code 9, read the current fence, show both versions and let the user choose: keep the device's version, or submit again with a new `id` and the new version. **Never replace the version automatically and send again.** That would silently discard the change made on site.

After a timeout or code 6, the write may or may not have happened. Read the slot and compare it with what you sent.

## 4. Changes for offline devices

MQTT does not store requests for offline devices. Keep them in your own database:

- Store the change, the version it is based on, and an expiry time. We recommend 5 minutes.
- When the device returns, first complete section 2.
- Then send the changes one after another. Before each one, check that it has not expired and that its version still matches.
- If not, do not send it. Tell the user that it expired or conflicts.
- Two waiting changes for the same slot conflict with each other, because the first one increases the version.

The short expiry is intentional: a fence change that appears hours later can surprise the person using the device.

## 5. Encoding fences

```text
encode(fence):
  name = UTF-8 bytes, 1..16, no zero byte
  remove the last point if it repeats the first
  check 3 <= points <= max_points, -90 <= lat <= 90, -180 <= lon <= 180
  record = name padded to 16 bytes
         + enable, led_warn, beep_warn, motor_warn, warn_type, N, type, 0
         + for each point: lat, lon as little-endian float64
  return base64(record), crc32(record)

decode(rec, crc):
  record = base64 decode (join all pages first)
  check length == 24 + 16 * record[21], then crc32(record) == crc
  read the fields at their offsets
```

- Use 64-bit floats throughout. Rounding changes the CRC, and the fence then looks modified.
- In languages with signed 32-bit integers, convert the CRC to unsigned. In JavaScript: `crc >>> 0`.
- The device accepts polygons whose edges cross. Warn the user in your interface.

Test your code against `schemas/vectors/records.json` before you use a real device.

### Map coordinates

The device uses WGS-84. Many Chinese map services use GCJ-02 or BD-09, which are offset by up to several hundred metres. Convert at the edge of your system: map to WGS-84 before sending, and back for display. Then compare a known point on the map with the position read from the device.

## 6. Replacing all fences

Use `fence.sync` if several fences must change together, such as when a site plan changes.

1. Complete section 2, so that all versions are current.
2. Check that every record fits in `max_down_bytes`.
3. Send `begin`, then one `put` for each fence to keep, then `commit`.
4. Read `fence.list` and save the new versions.

| Problem | Reaction |
| --- | --- |
| Code 9 | Fences changed on site. Compare again and ask the user |
| Code 5 on `begin` | An old batch is open. Abort it if you know its `txn`, or wait 60 s |
| Code 8 | The batch expired. Start again with a new `txn` |
| Code 35 on `commit` | Add the missing fences and commit with a new `id` |
| No answer to `commit` | Read `fence.list` before anything else |

## 7. Suggested database

| Table | Key | Main columns |
| --- | --- | --- |
| `devices` | SN | online, last message, firmware, capabilities, last request ID |
| `fences` | SN + slot | `ver`, `crc`, record, name, time of last comparison |
| `fence_sets` | SN | `set_ver`, `profile_rev`, sync state |
| `profiles` | SN + type | mode, sound, blink, motor, your own name |
| `pending_changes` | ID | SN, change, base version, created, expires, result |
| `telemetry` | SN + time | see [part 2](02-telemetry-and-events.md#5-storing-the-data) |
| `events` | SN + time | event name, original JSON |
| `audit_log` | ID | user, SN, action, result, time |

Store `ver`, `set_ver`, `profile_rev`, `crc` and `id` in columns that hold unsigned 32-bit values.

## 8. Before production

The example shows the protocol. Add at least the following:

| Area | Needed |
| --- | --- |
| Users | Accounts, roles, login protection, and a check of which devices a user may control |
| Devices | A list of permitted serial numbers; create and revoke broker accounts automatically |
| Database | A production database, backups, retention rules. SQLite suits only small installations |
| Scaling | Exactly one sender per device across all servers |
| Conflicts | A screen for code 9 and for expired changes |
| Monitoring | Alerts for devices that go silent, repeated errors, and expiring certificates |
| Secrets | Passwords and private keys in a secret store, never in logs or exports |
| Audit | Who changed which device, when, and with what result |
| Network | Port 8883 open for devices only as needed; no public plaintext listener |
