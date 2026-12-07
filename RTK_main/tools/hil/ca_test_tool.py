#!/usr/bin/env python3
"""CA 测试证书生成与本地 mock HTTP 契约校验（不接触真实硬件）。"""

import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import urllib.error
import urllib.request

TARGETS = ("mqtt", "ntrip", "http")
VALID = "ca-valid.pem"
EXPIRED = "ca-expired.pem"
# 设备时间未同步时有效 CA 的状态为 time_unknown，同样表示已导入。
LIVE_STATES = ("valid", "time_unknown")
LEAF = "leaf.pem"
BIG = "big.pem"
GARBAGE = "garbage.pem"


def run_openssl(args: list[str], cwd: pathlib.Path) -> None:
    """执行 OpenSSL 并把失败信息原样带回，便于定位版本差异。"""
    proc = subprocess.run(["openssl", *args], cwd=cwd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError("openssl " + " ".join(args) + " failed:\n" + proc.stderr)


def generate(out: pathlib.Path) -> dict[str, pathlib.Path]:
    """生成 §3.7 的五类证书；big.pem 由四份有效 PEM 拼接超过 4096 字节。"""
    out.mkdir(parents=True, exist_ok=True)
    common = ["req", "-x509", "-newkey", "rsa:2048", "-nodes"]
    run_openssl([*common, "-days", "3650", "-subj", "/CN=P2 Test CA",
                 "-addext", "basicConstraints=critical,CA:TRUE",
                 "-keyout", "ca.key", "-out", VALID], out)
    run_openssl([*common, "-subj", "/CN=P2 Expired CA",
                 "-addext", "basicConstraints=critical,CA:TRUE",
                 "-not_before", "20200101000000Z", "-not_after", "20210101000000Z",
                 "-keyout", "expired.key", "-out", EXPIRED], out)
    run_openssl(["req", "-x509", "-CA", VALID, "-CAkey", "ca.key",
                 "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", "/CN=broker",
                 "-addext", "basicConstraints=critical,CA:FALSE",
                 "-keyout", "leaf.key", "-out", LEAF], out)
    valid = (out / VALID).read_bytes()
    (out / BIG).write_bytes(valid * 4)
    (out / GARBAGE).write_bytes(b"this is not a certificate\n")
    return {name: out / name for name in (VALID, EXPIRED, LEAF, BIG, GARBAGE)}


def describe(paths: dict[str, pathlib.Path]) -> None:
    for name, path in paths.items():
        body = path.read_bytes()
        print(f"{name}\t{len(body)} B\tsha256={hashlib.sha256(body).hexdigest()}")


class Http:
    """极简 JSON 客户端；非 2xx 也返回解析后的错误体。"""

    def __init__(self, base: str) -> None:
        self.base = base.rstrip("/")

    def call(self, method: str, path: str, body: bytes | None = None,
             headers: dict[str, str] | None = None) -> tuple[int, dict]:
        request = urllib.request.Request(self.base + path, data=body, method=method)
        request.add_header("Connection", "close")
        for key, value in (headers or {}).items():
            request.add_header(key, value)
        try:
            with urllib.request.urlopen(request, timeout=15) as response:
                return response.status, json.loads(response.read().decode("utf-8"))
        except urllib.error.HTTPError as error:
            raw = error.read()
            try:
                return error.code, json.loads(raw.decode("utf-8"))
            except (ValueError, UnicodeDecodeError):
                return error.code, {"raw": raw.decode("utf-8", "replace")}
        except (urllib.error.URLError, OSError) as error:
            # 传输异常转为可判定结果，避免单条用例中断后续断言。
            return 0, {"transport_error": repr(error)}


def verify(base: str, directory: pathlib.Path) -> int:
    client = Http(base)
    passed = 0
    failed: list[str] = []

    def check(name: str, condition: bool, detail: object = None) -> None:
        nonlocal passed
        if condition:
            passed += 1
            print(f"PASS {name}")
        else:
            failed.append(name)
            print(f"FAIL {name}: {detail}")

    def upload(target: str, body: bytes, sha256: str | None = None) -> tuple[int, dict]:
        headers = {"Content-Type": "application/x-pem-file"}
        if sha256 is not None:
            headers["X-Ca-Sha256"] = sha256
        return client.call("POST", "/ca?target=" + target, body, headers)

    valid = (directory / VALID).read_bytes()
    expired = (directory / EXPIRED).read_bytes()
    leaf = (directory / LEAF).read_bytes()
    big = (directory / BIG).read_bytes()
    garbage = (directory / GARBAGE).read_bytes()
    digest = hashlib.sha256(valid).hexdigest()

    status, info = client.call("GET", "/ca/info?target=mqtt")
    check("fresh mqtt is none", status == 200 and info.get("state") == "none", (status, info))
    if info.get("state") != "none":
        client.call("POST", "/ca/delete?target=mqtt")

    status, reply = upload("mqtt", valid, digest)
    check("valid mqtt upload", status == 200 and reply.get("ok") is True, (status, reply))
    status, info = client.call("GET", "/ca/info?target=mqtt")
    check("valid mqtt info", status == 200 and info.get("state") in LIVE_STATES, (status, info))
    check("info size", info.get("size") == len(valid), info.get("size"))
    check("info sha256", info.get("sha256") == digest, info.get("sha256"))
    check("info cn", info.get("cn") == "P2 Test CA", info.get("cn"))
    check("info not_after", bool(re.fullmatch(r"\d{4}-\d{2}-\d{2}", str(info.get("not_after")))),
          info.get("not_after"))

    status, reply = upload("ntrip", valid)
    check("valid ntrip upload without digest", status == 200 and reply.get("ok") is True, (status, reply))
    status, info = client.call("GET", "/ca/info?target=ntrip")
    check("ntrip independent", status == 200 and info.get("state") in LIVE_STATES, (status, info))
    status, reply = client.call("POST", "/ca/delete?target=ntrip")
    check("ntrip delete", status == 200 and reply.get("ok") is True, (status, reply))
    status, info = client.call("GET", "/ca/info?target=ntrip")
    check("ntrip empty after delete", status == 200 and info.get("state") == "none", (status, info))

    status, reply = client.call("POST", "/ca/delete?target=mqtt")
    check("mqtt delete", status == 200 and reply.get("ok") is True, (status, reply))
    status, invalid = client.call("POST", "/ca/delete?target=mqtt")
    check("delete missing", status == 404 and invalid.get("err") == "not_found"
          and invalid.get("code") == 10, (status, invalid))

    status, reply = upload("http", expired)
    if status == 200 and reply.get("state") == "time_unknown":
        # 设备时间未同步时固件按设计接收过期 CA（状态 time_unknown），此时无法判定过期拒绝。
        print("SKIP expired rejected: device time unsynced (CA accepted as time_unknown); "
              "sync time (NTP/GNSS) and rerun this case")
        client.call("POST", "/ca/delete?target=http")
    else:
        check("expired rejected", status == 400 and reply.get("err") == "expired"
              and reply.get("code") == 7, (status, reply))
    status, reply = upload("http", leaf)
    check("leaf rejected", status == 400 and reply.get("err") == "not_ca"
          and reply.get("code") == 6, (status, reply))
    status, reply = upload("http", big)
    check("oversize rejected", status == 413 and reply.get("err") == "size"
          and reply.get("code") == 2, (status, reply))
    status, reply = upload("http", garbage)
    check("garbage rejected", status == 400 and reply.get("err") == "not_pem"
          and reply.get("code") == 5, (status, reply))
    status, reply = upload("http", valid, "0" * 64)
    check("digest mismatch", status == 400 and reply.get("err") == "digest"
          and reply.get("code") == 4, (status, reply))
    status, info = client.call("GET", "/ca/info?target=bogus")
    check("bad target", status == 400 and info.get("err") == "target"
          and info.get("code") == 9, (status, info))

    status, info = client.call("GET", "/ca/info?target=http")
    check("rejections leave http empty", status == 200 and info.get("state") == "none", (status, info))

    if failed:
        print(f"FAILED: {len(failed)} check(s): " + ", ".join(failed))
        return 1
    print(f"PASS: CA HTTP contract ({passed} checks) at {base}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="CA test certificate generator and mock verifier")
    sub = parser.add_subparsers(dest="command", required=True)
    gen_parser = sub.add_parser("gen", help="generate the five §3.7 certificates")
    gen_parser.add_argument("--out", type=pathlib.Path, required=True)
    verify_parser = sub.add_parser("verify-http", help="verify the local mock CA endpoints")
    verify_parser.add_argument("--base", default="http://127.0.0.1:8787")
    verify_parser.add_argument("--dir", type=pathlib.Path, required=True)
    args = parser.parse_args()

    if args.command == "gen":
        try:
            paths = generate(args.out)
        except (RuntimeError, OSError) as error:
            print(f"FAIL: {error}", file=sys.stderr)
            return 1
        describe(paths)
        return 0
    return verify(args.base, args.dir)


if __name__ == "__main__":
    sys.exit(main())
