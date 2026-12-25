"""cert-lab 回归测试：python3 -m unittest -v（只用标准库和 openssl 命令行）。"""

import asyncio
import base64
import os
import secrets
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

TMP = tempfile.TemporaryDirectory()
os.environ["CERT_LAB_DIR"] = TMP.name

import diag  # noqa: E402
import lab_server  # noqa: E402

SN = "1823P0021"
UA = "User-Agent: NTRIP RTKMain/1.0\r\n"
GGA = b"$GNGGA,070730.50,3111.9,N,12115.8,E,4,28,0.6,23.0,M,10.0,M,,*00\r\n"


def make_certs():
    d = Path(TMP.name) / "certs"
    d.mkdir()
    for name in ("ntrip-ca", "http-ca", "rogue-ca", "ntrip-valid", "http-valid"):
        subprocess.run(
            [
                "openssl",
                "req",
                "-x509",
                "-newkey",
                "ec",
                "-pkeyopt",
                "ec_paramgen_curve:prime256v1",
                "-nodes",
                "-days",
                "2",
                "-subj",
                f"/CN={name}",
                "-addext",
                "subjectAltName=IP:127.0.0.1",
                "-keyout",
                str(d / f"{name}.key"),
                "-out",
                str(d / f"{name}.pem"),
            ],
            check=True,
            capture_output=True,
        )


def setUpModule():
    make_certs()


def tearDownModule():
    TMP.cleanup()


class BrokerLogTest(unittest.TestCase):
    def setUp(self):
        self.t = diag.Tracker()
        self.log = diag.MqttLog(self.t)
        self.now = int(time.time())

    def feed(self, ago, text):
        self.log.feed(f"{self.now - ago}: {text}")

    def connect(self, ago, port, ip="39.0.0.1", sn=SN):
        self.feed(
            ago,
            f"New client connected from {ip}:{port} as {sn} (p4, c1, k60, u'{sn}').",
        )

    def test_online_and_takeover_loop(self):
        for i in range(6):
            if i:
                self.feed(
                    300 - i * 40,
                    f"Client {SN} [39.0.0.1:{100 + i - 1}] disconnected: session taken over.",
                )
            self.connect(300 - i * 40, 100 + i)
        [c] = self.t.clients("mqtt")
        self.assertEqual((c["name"], c["state"], c["count"]), (SN, "online", 6))
        self.assertIn("被顶掉 5 次", c["hints"][0]["text"])

    def test_auth_failure_names_device(self):
        self.feed(10, f"Client {SN} [39.0.0.1:5] disconnected: not authorised.")
        [c] = self.t.clients("mqtt")
        self.assertEqual((c["state"], c["last_error"]["err_code"]), ("offline", "auth"))

    def test_scanner_is_noise_but_ca_rejection_is_kept(self):
        self.feed(
            9,
            "OpenSSL Error while trying to get the error[0]: error:0A000102:SSL routines::unsupported protocol",
        )
        self.feed(9, "Client 66.0.0.1 [66.0.0.1:7] disconnected: Protocol error.")
        self.feed(
            8,
            "OpenSSL Error while trying to get the error[0]: error:0A000418:SSL routines::tlsv1 alert unknown ca",
        )
        self.feed(8, "Client 39.0.0.9 [39.0.0.9:7] disconnected: Protocol error.")
        [c] = self.t.clients("mqtt")
        self.assertEqual(
            (c["ip"], c["last_error"]["err_code"]), ("39.0.0.9", "ca_rejected")
        )
        self.assertEqual(self.t.noise_view("mqtt")["total"], 1)

    def test_ip_match_and_ambiguity(self):
        self.connect(100, 1)
        s = diag.Session("ntrip_tls", "39.0.0.1", 9)
        self.assertEqual(self.t.identify(s), (SN, SN, "ip"))
        self.connect(90, 2, sn="1823P0064")
        self.assertEqual(self.t.identify(s)[2], "ip_multi")
        old = diag.Session("ntrip_tls", "39.0.0.1", 9, self.now - 9000)
        old.end = self.now - 8000
        self.assertEqual(self.t.identify(old)[2], "none")

    def test_broker_restart_closes_sessions(self):
        self.connect(50, 1)
        self.feed(5, "mosquitto version 2.1.4 starting")
        self.assertEqual(self.t.clients("mqtt")[0]["state"], "offline")

    def test_malformed_ports_and_unrelated_tls_error(self):
        self.feed(
            10, "New client connected from 192.0.2.1:99999 as invalid (p4, c1, k60)."
        )
        self.feed(
            10,
            "OpenSSL Error while trying to get the error[0]: error:0A000418:SSL routines::tlsv1 alert unknown ca",
        )
        self.feed(9, "New connection from 192.0.2.1:321 on port 8883.")
        self.feed(9, "Client 192.0.2.1 [192.0.2.1:321] disconnected: Protocol error.")
        self.assertEqual(self.t.clients("mqtt"), [])
        self.assertEqual(self.t.noise_view("mqtt")["total"], 1)


class BrokerFollowerTest(unittest.IsolatedAsyncioTestCase):
    async def test_reconnect_replays_boundary_only_once_and_reaps_child(self):
        tracker = diag.Tracker()
        spawn = asyncio.create_subprocess_exec
        procs = []
        cursor = "2026-12-25T10:01:02.000000123Z"
        conn = (
            f"{cursor} New client connected from 192.0.2.1:1234 as {SN} (p4, c1, k60)."
        )
        gone = f"{cursor} Client {SN} [192.0.2.1:1234] disconnected: connection closed by client."

        async def fake_docker(*args, **kwargs):
            if procs:
                self.assertEqual(args[args.index("--since") + 1], cursor)
                lines = [conn, gone, conn]
            else:
                self.assertTrue(args[args.index("--since") + 1].isdigit())
                lines = [conn, gone]
            script = "import time; print(" + repr("\n".join(lines)) + ", flush=True)"
            if procs:
                script += "; time.sleep(30)"
            proc = await spawn(sys.executable, "-c", script, **kwargs)
            procs.append(proc)
            return proc

        with mock.patch.object(
            asyncio, "create_subprocess_exec", side_effect=fake_docker
        ):
            task = asyncio.create_task(diag.follow_broker(tracker, "unused", retry_s=0))
            try:
                async with asyncio.timeout(3):
                    while len(procs) < 2 or not tracker.active:
                        if task.done():
                            await task
                        await asyncio.sleep(0.01)
                [client] = tracker.clients("mqtt")
                self.assertEqual((client["count"], client["state"]), (2, "online"))
            finally:
                task.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await task
        self.assertEqual(len(procs), 2)
        self.assertTrue(all(p.returncode is not None for p in procs))
        self.assertFalse(tracker.mqtt_ok)


class RelayTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.lab = lab_server.CertLab()
        self.upstream_action = "stream"
        self.up_srv = await asyncio.start_server(self.fake_upstream, "127.0.0.1", 0)
        self.lab.upstream.update(
            host="127.0.0.1",
            port=self.up_srv.sockets[0].getsockname()[1],
            mountpoint="Office",
            enabled=True,
        )
        self.ports = {}
        for name in ("ntrip_plain", "ntrip_tls", "http_plain"):
            lst = self.lab.listeners[name]
            lst.spec = {**lst.spec, "port": 0}
            await lst.apply(lst.mode)
            self.ports[name] = lst.server.sockets[0].getsockname()[1]
        # broker 里同一 IP 有一台在线设备
        diag.MqttLog(self.lab.tracker).feed(
            f"New client connected from 127.0.0.1:1 as {SN} (p4, c1, k60, u'{SN}')."
        )

    async def asyncTearDown(self):
        for lst in self.lab.listeners.values():
            await lst.stop()
        self.up_srv.close()
        await self.up_srv.wait_closed()

    async def fake_upstream(self, reader, writer):
        await reader.readuntil(b"\r\n\r\n")
        if self.upstream_action == "reject":
            writer.write(b"HTTP/1.1 401 Unauthorized\r\n\r\n")
        else:
            writer.write(b"ICY 200 OK\r\n\r\n" + b"\xd3" * 100)
            await writer.drain()
            if self.upstream_action == "stream":
                await reader.read()
            else:
                await asyncio.sleep(0.5)
        writer.close()

    async def request(self, port, path="/Office", extra="", ctx=None):
        r, w = await asyncio.open_connection("127.0.0.1", port, ssl=ctx)
        w.write(f"GET {path} HTTP/1.1\r\n{UA}{extra}\r\n".encode())
        await w.drain()
        return r, w

    async def client(self, kind="ntrip"):
        await asyncio.sleep(0.3)
        [c] = self.lab.tracker.view()["clients"][kind]
        return c

    async def test_online_gga_then_device_close(self):
        _r, w = await self.request(self.ports["ntrip_plain"])
        w.write(GGA)
        await w.drain()
        await asyncio.sleep(0.4)
        c = await self.client()
        self.assertEqual((c["name"], c["basis"], c["state"]), (SN, "ip", "online"))
        self.assertEqual(
            (c["current"]["gga"], c["current"]["gga_quality"], c["current"]["bytes"]),
            (1, "4", 100),
        )
        self.assertIsNotNone(c["tcp"])
        w.close()
        c = await self.client()
        self.assertEqual(
            (c["state"], c["recent"][0]["end_code"]), ("offline", "device_closed")
        )

    async def test_upstream_close_is_attributed(self):
        self.upstream_action = "close"
        r, w = await self.request(self.ports["ntrip_plain"])
        await r.read()
        w.close()
        self.assertEqual(
            (await self.client())["recent"][0]["end_code"], "upstream_closed"
        )

    async def test_upstream_reject(self):
        self.upstream_action = "reject"
        r, w = await self.request(self.ports["ntrip_plain"])
        self.assertIn(b"502", await r.read())
        w.close()
        self.assertEqual((await self.client())["last_error"]["err_code"], "upstream")

    async def test_username_is_identity_and_password_never_exposed(self):
        password = secrets.token_hex(8)
        cred = base64.b64encode(f"1825L0001:{password}".encode()).decode()
        r, w = await self.request(
            self.ports["ntrip_plain"], "/Nope", f"Authorization: Basic {cred}\r\n"
        )
        self.assertIn(b"404", await r.read())
        w.close()
        c = await self.client()
        self.assertEqual(
            (c["name"], c["basis"], c["last_error"]["err_code"]),
            ("1825L0001", "id", "mount"),
        )
        dump = repr((self.lab.tracker.view(), self.lab.events_view()))
        self.assertNotIn(password, dump)
        self.assertNotIn(cred, dump)

    async def test_wrong_ca_and_tls_mixups(self):
        ctx = ssl.create_default_context(
            cafile=str(lab_server.CERTS_DIR / "rogue-ca.pem")
        )
        port = self.ports["ntrip_tls"]

        def reject_ca():
            # SSLSocket 会把 OpenSSL 生成的 alert 发出去。旧版 asyncio 客户端
            # 在本地校验失败后直接关闭 transport，服务端只能看到 EOF/reset。
            with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                with ctx.wrap_socket(sock, server_hostname="127.0.0.1"):
                    pass

        listener = self.lab.listeners["ntrip_tls"]
        for version in (ssl.TLSVersion.TLSv1_2, ssl.TLSVersion.TLSv1_3):
            with self.subTest(tls=version.name):
                listener.ssl_ctx.maximum_version = version
                listener.ssl_ctx.minimum_version = version
                ctx.minimum_version = version
                ctx.maximum_version = version
                with self.assertRaises(ssl.SSLCertVerificationError):
                    await asyncio.to_thread(reject_ca)
                self.assertEqual(
                    (await self.client())["last_error"]["err_code"], "ca_rejected"
                )
                self.assertEqual((listener.active_conns, len(listener.tasks)), (0, 0))

        # 直接关闭连接，没有证书错误 alert。
        _r, w = await asyncio.open_connection("127.0.0.1", port)
        w.transport.abort()
        self.assertEqual((await self.client())["last_error"]["err_code"], "tls_reset")
        with self.assertRaises((ssl.SSLError, OSError)):
            await self.request(self.ports["ntrip_plain"], ctx=ctx)
        self.assertEqual(
            (await self.client())["last_error"]["err_code"], "tls_on_plain"
        )
        r, w = await self.request(self.ports["ntrip_tls"])
        await r.read()
        w.close()
        self.assertEqual(
            (await self.client())["last_error"]["err_code"], "plain_on_tls"
        )

    async def test_switch_listener_reaps_relay_and_pumps(self):
        reader, writer = await self.request(self.ports["ntrip_plain"])
        await reader.readexactly(len(b"ICY 200 OK\r\n\r\n") + 100)
        listener = self.lab.listeners["ntrip_plain"]
        await asyncio.wait_for(listener.apply("off"), timeout=2)
        self.assertEqual(await reader.read(), b"")
        await lab_server.close_writer(writer)
        self.assertEqual((self.lab.relay_active, len(listener.tasks)), (0, 0))
        self.assertEqual((await self.client())["recent"][0]["end_code"], "admin")

    async def test_office_bypasses_auth_but_rtk_auth_requires_it(self):
        listener = self.lab.listeners["ntrip_plain"]
        listener.require_auth = True
        reader, writer = await self.request(self.ports["ntrip_plain"])
        self.assertEqual(await reader.readline(), b"ICY 200 OK\r\n")
        await lab_server.close_writer(writer)
        listener.require_auth = False
        reader, writer = await self.request(self.ports["ntrip_plain"], "/RTK_AUTH")
        self.assertIn(b"401", await reader.read())
        await lab_server.close_writer(writer)

    async def test_scanner_event_flood_and_query_redaction(self):
        reader, writer = await asyncio.open_connection(
            "127.0.0.1", self.ports["http_plain"]
        )
        value = "fixture-value"
        writer.write(f"GET /api/report?password={value} HTTP/1.1\r\n\r\n".encode())
        self.assertIn(b"200 OK", await reader.read())
        await lab_server.close_writer(writer)
        with mock.patch("builtins.print"):
            for _ in range(700):
                scanner = diag.Session("http_plain", "192.0.2.1", 1234)
                self.lab.record(
                    "http_plain", "192.0.2.1:1234", "plain", "SCAN", "", scanner
                )
        events = self.lab.events_view()
        self.assertTrue(any(e["event"] == "HTTP_200" for e in events))
        self.assertEqual(sum(e["noise"] for e in events), 50)
        self.assertNotIn(value, repr((events, self.lab.tracker.view())))

    async def test_http_json_sn(self):
        r, w = await asyncio.open_connection("127.0.0.1", self.ports["http_plain"])
        body = b'{"sn":"1826M0056"}'
        w.write(
            b"POST /api/v1/report HTTP/1.1\r\nContent-Length: %d\r\n\r\n%s"
            % (len(body), body)
        )
        self.assertIn(b"200 OK", await r.read())
        w.close()
        c = await self.client("http")
        self.assertEqual((c["name"], c["state"]), ("1826M0056", "active"))


class HintTest(unittest.TestCase):
    def test_sixty_second_cut_without_gga(self):
        now = time.time()
        ss = []
        for i in range(3):
            s = diag.Session("ntrip_tls", "39.0.0.1", i, now - 300 + i * 90)
            s.bytes, s.end_code, s.end = 58000, "upstream_closed", s.start + 60
            ss.append(s)
        self.assertIn("没有上传 GGA", diag.diagnose("ntrip", ss, now)[0]["text"])
        ss[-1].gga = ss[-2].gga = 5
        self.assertEqual(diag.diagnose("ntrip", ss, now), [])


if __name__ == "__main__":
    unittest.main()
