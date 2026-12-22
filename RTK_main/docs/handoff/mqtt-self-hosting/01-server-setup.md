# 1. Server Setup and Device Connection

## 1. Broker requirements

| Item | Requirement |
| --- | --- |
| Protocol | MQTT 3.1.1 |
| Transport | TLS on port 8883 (configurable). **TLS 1.2 must be enabled**; the device cannot use TLS 1.3 |
| Cipher suites | ECDHE with AES-GCM or ChaCha20-Poly1305, for example `ECDHE-ECDSA-AES256-GCM-SHA384` |
| Features | Retained messages, last will, QoS 0 and 1 |
| Accounts | Username and password, with permissions per topic |
| Session | The device uses Clean Session and a 60 s keep-alive |
| Payload size | At least 1,500 bytes |

The device verifies the broker's certificate. It does not present a client certificate, so do not require mutual TLS.

Plaintext MQTT on port 1883 is possible for isolated lab tests. Over plaintext the device refuses remote configuration and certificate changes.

### The broker must be reachable from the internet

The device connects over **4G only**. It cannot reach a private address such as `192.168.x.x` or `10.x.x.x`, even if it is in the same building: its Wi-Fi hotspot is for configuration only. The device always opens the connection, so only the broker needs a reachable address.

| Your situation | Solution |
| --- | --- |
| Production, no special reason to host locally | **Run everything on a small cloud server.** The simplest and most reliable choice |
| The data must stay on your own server, and you have no public IP | Relay port 8883 through a small cloud server, as shown below |
| Your router has a public IPv4 address | Forward TCP port 8883 to the server. If the address changes, use a dynamic DNS name |
| No connection to the internet is allowed | Ask your mobile operator for a private APN that is linked to your network |

To find out whether your router has a public IPv4 address, compare the WAN address shown in the router with the one reported by a "what is my IP" website. If they differ, your provider shares the address between customers and port forwarding will not work.

#### Relay through a cloud server

```text
 Device ── 4G ──► Cloud server :8883 ══ tunnel opened from your side ══► Local broker :8883
```

The relay only passes on encrypted bytes. TLS still ends at your local broker, so the certificates, passwords and data are not visible to the cloud server.

1. Choose the address of the **cloud server** as the broker address, and create the certificate for it: `./setup.sh relay.example.com`.
2. On the cloud server, open TCP port 8883 in the firewall. Add `GatewayPorts clientspecified` to `/etc/ssh/sshd_config` and reload the SSH service.
3. On the local server, open the tunnel:

   ```sh
   ssh -N -R 0.0.0.0:8883:localhost:8883 \
     -o ServerAliveInterval=30 -o ExitOnForwardFailure=yes tunnel@relay.example.com
   ```

4. In the device, enter `relay.example.com` and port 8883.

Run the tunnel as a system service that restarts automatically, with a dedicated SSH key and account. Dedicated tools such as frp or a WireGuard VPN with port forwarding work the same way. The relay must pass raw TCP: an HTTP proxy or web-only tunnel does not work. If the public port differs from 8883, enter that port in the device.

To check the path from outside your network, run the `openssl s_client` test in [Troubleshooting](#5-troubleshooting) from a phone hotspot.

## 2. Certificates

The device has no built-in CA. You import the CA that signed your broker certificate, as a PEM file of 1–4 certificates and at most 4,096 bytes. A private CA is fine.

The broker certificate must meet these rules:

| Connection address | Required SAN entries |
| --- | --- |
| DNS name | `DNS:mqtt.example.com` |
| IPv4 address | **Both** `DNS:203.0.113.10` and `IP:203.0.113.10` |

- `keyUsage` is `critical,digitalSignature`.
- If `extendedKeyUsage` is present, it includes `serverAuth`.
- The certificate is within its validity period and chains to the imported CA.

A certificate with only an `IP:` entry and no `keyUsage` was rejected in testing. `examples/setup.sh` creates a CA and a certificate that satisfy these rules, using ECDSA P-256.

To use your own certificate with the example, replace `secrets/ca.crt`, `secrets/broker/server.crt` and `secrets/broker/server.key`, and set `MQTT_HOST` in `.env` to a name or address listed in the certificate. The example's own services verify it too.

Prefer a DNS name: you can then move the server without reconfiguring devices. Use separate CAs for test and production, and keep the CA private key off the server.

## 3. Accounts and permissions

Give each device its own account. By default a device uses its SN as both MQTT Client ID and username. Give your backend a separate account.

| Account | May publish to | May subscribe to |
| --- | --- | --- |
| Device | its own `resp`, `evt`, `online`, `telemetry` | its own `req` |
| Backend | `p2/+/req` | `p2/+/resp`, `evt`, `online`, `telemetry` |

Mosquitto ACL, where `%u` is the username:

```text
pattern read p2/%u/req
pattern write p2/%u/resp
pattern write p2/%u/evt
pattern write p2/%u/online
pattern write p2/%u/telemetry

user backend
topic read p2/+/resp
topic read p2/+/evt
topic read p2/+/online
topic read p2/+/telemetry
topic write p2/+/req
```

These permissions are what proves which device sent a message: payloads carry no SN. Without them, one device account could impersonate another.

If you assign usernames that differ from the SN, `%u` no longer matches the topic. Write explicit rules per account instead, and remove the `pattern` lines, because they apply to every account:

```text
user customer-42
topic read p2/SN0001/req
topic write p2/SN0001/resp
topic write p2/SN0001/evt
topic write p2/SN0001/online
topic write p2/SN0001/telemetry
```

Rules for names:

- The SN in the topics is always the real device SN, whatever Client ID or username you choose.
- Client IDs must be unique on the broker. Two clients with the same ID keep disconnecting each other.
- Client ID and username may be up to 63 printable ASCII characters, without space, `"`, `\`, `;` or `,`.
- Never use a backend account name as a device SN.

**Never publish a retained message to `p2/<SN>/req`.** The broker would deliver that old command again at every reconnect. If one exists, clear it by publishing an empty retained message to the topic.

## 4. Configure the device

### Import the CA and enter the settings

1. Put the device in Wi-Fi configuration mode, from its screen menu or the mobile app.
2. Join the hotspot `P2-<SN>` and open `http://192.168.10.12`. Sign in with the web account supplied with the device.
3. Open **Certificates**. Under **MQTT broker CA**, upload your CA certificate (`secrets/ca.crt` in the example) and check that it is shown as valid.
4. Open the network page and fill in the MQTT settings below.
5. Enable MQTT and leave configuration mode. The device connects over 4G.

| Setting | Key | Default | Value |
| --- | --- | --- | --- |
| Enable MQTT | `mqtt.enable` | off | on |
| Broker host | `mqtt.host` | empty | DNS name or IPv4 address, up to 63 characters, without `mqtts://` |
| Port | `mqtt.port` | 8883 | 1–65535 |
| TLS | `mqtt.tls` | on | on |
| Client ID | `mqtt.client_id` | SN | blank uses the SN |
| Username | `mqtt.user` | SN | blank uses the SN |
| Password | `mqtt.pass` | empty | up to 63 characters; it cannot be read back |
| Interval (s) | `mqtt.interval` | 5 | telemetry interval, 1–3600 |

The mobile app can also set these, with shorter limits: 31 characters for the host, and 15 for the Client ID, username and password.

A 4G SIM with a working APN is required. Once connected, all of these settings except `mqtt.enable` can be changed remotely; see [cfg.set](03-command-api.md#cfgset).

### Check the connection

```sh
mosquitto_sub -h mqtt.example.com -p 8883 --cafile secrets/ca.crt \
  -u backend -P '<backend password>' -t 'p2/+/online' -t 'p2/+/telemetry' -v
```

Expect `p2/<SN>/online {"online":true}` first, then telemetry.

After a failed attempt, the device retries after 1 s, doubling up to 30 s.

## 5. Troubleshooting

Check the MQTT status on the device's network page together with the broker log.

| Symptom | Likely cause | Check |
| --- | --- | --- |
| Device never reaches the broker | No 4G data, wrong APN, closed port | 4G status on the device; firewall for port 8883 |
| "No CA installed" | TLS is on but no MQTT CA was imported | Import the CA on the Certificates page |
| "Network/TLS" error while opening | Wrong CA, missing SAN, expired certificate, TLS 1.2 disabled | The `openssl` test below |
| "Not authorized" on connect | Wrong username or password | Account on the broker; blank username means the SN |
| "Subscription rejected" | The account cannot read `p2/<SN>/req` | ACL and exact SN |
| Connects and drops repeatedly | Two clients share a Client ID | Client IDs in the broker log |
| Online but no telemetry | ACL blocks publishing, or a long `mqtt.interval` | Broker log for denied publishes |
| Telemetry without `lat` and `lon` | No valid position | Sky view; see [Position fields](02-telemetry-and-events.md#position-fields) |

Test the certificate from any computer:

```sh
openssl s_client -connect mqtt.example.com:8883 -tls1_2 -CAfile secrets/ca.crt </dev/null
```

The output must contain `Verify return code: 0 (ok)`. Then check the SAN list:

```sh
openssl x509 -in secrets/broker/server.crt -noout -ext subjectAltName,keyUsage,extendedKeyUsage
```

## 6. Renewing certificates

- **Broker certificate, same CA:** replace it on the broker. Devices need no change.
- **New CA:** rotate through a bundle that contains both CAs, so no device loses its connection:

1. Join the old and the new CA certificate into one PEM file (1–4 certificates, 4,096 bytes at most).
2. Send the bundle to every device with [`cfg.ca.set`](03-command-api.md#cfgcaset). The broker still uses its old certificate.
3. When all devices confirm the bundle, install the broker certificate issued by the new CA.
4. Send the new CA alone to every device.

Each device tests a new CA for up to 60 s and returns to the previous one if the connection fails. A device that stays offline throughout step 2 must be updated on site. Track expiry with [`cfg.ca.get`](03-command-api.md#cfgcaget) and start well before the old CA expires.
