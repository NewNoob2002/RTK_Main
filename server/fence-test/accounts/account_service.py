#!/usr/bin/env python3
"""设备 MQTT 账户服务：fence-svc 经内网调用，增删 mosquitto 密码文件中的设备账户。

仅用于测试 broker（docs/handoff/mqtt-self-hosting/examples）。fence-svc 对公网开放，因此不给它
Docker 或密码文件权限，只开放这里的几个操作。密码只在创建/重置的应答里出现一次，不落日志。

环境变量：
  ACCOUNTS_TOKEN    必填，Bearer 令牌（至少 16 字符）
  ACCOUNTS_PASSWD   必填，mosquitto password_file
  ACCOUNTS_ACL      必填，mosquitto acl_file；其中 `user X` 的账户视为保留名，不可经本服务操作
  ACCOUNTS_CA       必填，供设备导入的 broker CA（PEM）
  ACCOUNTS_RELOAD   必填，让 broker 重读密码文件的命令
  ACCOUNTS_HOST / ACCOUNTS_PORT   监听地址，默认 127.0.0.1:28091
"""

import base64
import hashlib
import hmac
import json
import os
import re
import secrets
import shlex
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

SN_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]{0,62}")
MAX_BATCH = 200
MAX_BODY = 64 * 1024
# 去掉 0/1/l/o 等易混字符；首位固定为字母，避免电子表格把密码当数字改写。
LETTERS = "abcdefghjkmnpqrstuvwxyz"
ALPHABET = LETTERS + "23456789"
PASSWORD_LEN = 15  # 手机 App 可输入的上限
ITERATIONS = 20000


class ApiError(Exception):
    def __init__(self, status, code, message, **extra):
        super().__init__(message)
        self.status = status
        self.body = {"error": code, "message": message, **extra}


def new_password():
    return secrets.choice(LETTERS) + "".join(secrets.choice(ALPHABET) for _ in range(PASSWORD_LEN - 1))


def hash_password(password):
    """mosquitto `$7$`：PBKDF2-HMAC-SHA512。"""
    salt = secrets.token_bytes(12)
    digest = hashlib.pbkdf2_hmac("sha512", password.encode(), salt, ITERATIONS)
    return "$7${}${}${}".format(ITERATIONS, base64.b64encode(salt).decode(), base64.b64encode(digest).decode())


class Accounts:
    def __init__(self, passwd, acl, reload_command):
        self.passwd = Path(passwd)
        self.acl = Path(acl)
        self.reload_command = shlex.split(reload_command)
        self.lock = threading.Lock()

    def reserved(self):
        names = {"me"}
        for line in self.acl.read_text(encoding="utf-8").splitlines():
            if line.startswith("user "):
                names.add(line[5:].strip())
        return names

    def _read(self):
        entries = {}
        for line in self.passwd.read_text(encoding="utf-8").splitlines():
            if line:
                name, _, digest = line.partition(":")
                entries[name] = digest
        return entries

    def _replace(self, data):
        # 同目录临时文件加 rename：broker 不会读到写了一半的内容。mkstemp 权限为 0600。
        fd, tmp = tempfile.mkstemp(dir=self.passwd.parent, prefix=".passwd-")
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(data)
                f.flush()
                os.fsync(f.fileno())
            os.replace(tmp, self.passwd)
        except BaseException:
            Path(tmp).unlink(missing_ok=True)
            raise

    def _commit(self, entries):
        before = self.passwd.read_bytes()
        self._replace("".join(f"{n}:{d}\n" for n, d in entries.items()).encode())
        try:
            subprocess.run(self.reload_command, check=True, timeout=20, stdin=subprocess.DEVNULL,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError) as e:
            self._replace(before)
            raise ApiError(502, "broker-reload-failed", "broker 未能重新加载账户，已还原") from e

    def _check(self, sn):
        if not isinstance(sn, str) or not SN_RE.fullmatch(sn):
            raise ApiError(400, "invalid-sn", f"SN 只能含字母、数字、- 和 _，以字母或数字开头，最长 63 位：{str(sn)[:80]}")
        if sn in self.reserved():
            raise ApiError(400, "reserved-sn", f"{sn} 是系统保留账户名")

    def list(self):
        with self.lock:
            return sorted(self._read().keys() - self.reserved())

    def create(self, sns):
        if not isinstance(sns, list) or not 1 <= len(sns) <= MAX_BATCH:
            raise ApiError(400, "invalid", f"一次创建 1～{MAX_BATCH} 个账户")
        for sn in sns:
            self._check(sn)
        if len(set(sns)) != len(sns):
            raise ApiError(400, "invalid", "SN 列表有重复")
        with self.lock:
            entries = self._read()
            existing = [sn for sn in sns if sn in entries]
            if existing:
                raise ApiError(409, "account-exists", "已有 MQTT 账户：" + "、".join(existing), existing=existing)
            return self._issue(entries, sns)

    def reset(self, sn):
        self._check(sn)
        with self.lock:
            entries = self._read()
            if sn not in entries:
                raise ApiError(404, "account-not-found", f"{sn} 没有 MQTT 账户")
            return self._issue(entries, [sn])

    def _issue(self, entries, sns):
        issued = [{"sn": sn, "password": new_password()} for sn in sns]
        entries.update((a["sn"], hash_password(a["password"])) for a in issued)
        self._commit(entries)
        return issued

    def delete(self, sn):
        self._check(sn)
        with self.lock:
            entries = self._read()
            if entries.pop(sn, None) is None:
                raise ApiError(404, "account-not-found", f"{sn} 没有 MQTT 账户")
            self._commit(entries)


def make_handler(accounts, token, ca_file):
    class Handler(BaseHTTPRequestHandler):
        server_version = "accounts"
        sys_version = ""
        timeout = 15

        def log_message(self, fmt, *args):
            # 仅记录方法、路径和状态码；应答体含密码，任何情况下都不输出。
            print(fmt % args, flush=True)

        def _send(self, status, body, content_type="application/json; charset=utf-8"):
            data = body if isinstance(body, bytes) else json.dumps(body, ensure_ascii=False).encode()
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def _body(self):
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                length = -1
            if not 0 <= length <= MAX_BODY:
                raise ApiError(413, "payload-too-large", "请求体过大")
            try:
                value = json.loads(self.rfile.read(length))
            except ValueError as e:
                raise ApiError(400, "invalid-json", "请求体不是合法 JSON") from e
            if not isinstance(value, dict):
                raise ApiError(400, "invalid", "请求体必须是 JSON 对象")
            return value

        def _route(self):
            given = self.headers.get("Authorization", "").encode("utf-8", "replace")
            if not hmac.compare_digest(given, f"Bearer {token}".encode()):
                raise ApiError(401, "unauthorized", "令牌无效")
            route = (self.command, self.path)
            if route == ("GET", "/accounts"):
                return 200, {"accounts": accounts.list()}
            if route == ("GET", "/ca"):
                return 200, Path(ca_file).read_bytes()
            if route == ("POST", "/accounts"):
                return 201, {"accounts": accounts.create(self._body().get("sns"))}
            if route == ("POST", "/reset"):
                return 200, {"accounts": accounts.reset(self._body().get("sn"))}
            if route == ("POST", "/delete"):
                accounts.delete(self._body().get("sn"))
                return 200, {"ok": True}
            raise ApiError(404, "not-found", "接口不存在")

        def _handle(self):
            try:
                status, body = self._route()
            except ApiError as e:
                status, body = e.status, e.body
            except Exception as e:  # 顶层边界：记录类型即可，细节可能含账户数据
                print(f"internal error: {type(e).__name__}", flush=True)
                status, body = 500, {"error": "internal", "message": "账户服务内部错误"}
            self._send(status, body, "application/x-pem-file" if isinstance(body, bytes) else "application/json; charset=utf-8")

        do_GET = do_POST = _handle

    return Handler


def main():
    env = os.environ
    token = env["ACCOUNTS_TOKEN"]
    if len(token) < 16:
        raise SystemExit("ACCOUNTS_TOKEN 至少 16 字符")
    accounts = Accounts(env["ACCOUNTS_PASSWD"], env["ACCOUNTS_ACL"], env["ACCOUNTS_RELOAD"])
    accounts.list()  # 配置有误时启动即失败
    Path(env["ACCOUNTS_CA"]).read_bytes()
    address = (env.get("ACCOUNTS_HOST", "127.0.0.1"), int(env.get("ACCOUNTS_PORT", "28091")))
    server = ThreadingHTTPServer(address, make_handler(accounts, token, env["ACCOUNTS_CA"]))
    print(f"listening {server.server_address[0]}:{server.server_address[1]}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
