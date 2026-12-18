#!/usr/bin/env python3
"""REQ-004 围栏写入掉电恢复 HIL：在指定 NVS 写入阶段让 kLink 停住，人工物理断电后核对恢复结果。

依赖 DEV 档位固件的 `fence fault <before|after> <pending|slot|meta>`（见 main/modules/fence/FenceFault.hpp）。
单槽写入顺序为 pending → 槽 → meta；开机恢复按 pending 意图前滚，所以期望：

| 注入点                         | 恢复后目标槽 | set_ver |
| before:pending / after:pending / before:slot | 旧值 | 不变 |
| after:slot / before:meta / after:meta        | 新值 | +1   |

断电须同时拔电池与 USB；不得用软复位、长按关机替代（会绕开断电窗口）。
批量写（MQTT fence.sync）用 --external 模式：脚本只设注入点并等停住标记，写入由外部触发，结果人工比对。

用法：
  python3 tools/hil/fence_powerloss_hil.py --selftest
  python3 tools/hil/fence_powerloss_hil.py --serial /dev/ttyACM0 --slot 7 --rounds 3
  python3 tools/hil/fence_powerloss_hil.py --serial /dev/ttyACM0 --external before:meta
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from typing import Any

PROMPT = "console> "
HALT = "FENCE_FAULT_HALT"
# 新值落盘之前的注入点恢复为旧值，其余前滚为新值（FenceStore::loadSlots）。
OLD_POINTS = {"before:pending", "after:pending", "before:slot"}
ALL_POINTS = [
    "before:pending",
    "after:pending",
    "before:slot",
    "after:slot",
    "before:meta",
    "after:meta",
]
# 两组可区分的测试多边形（上海附近，度），仅用于存储比对，不要求在定位附近。
SHAPE_A = ["31.2000000,121.4000000", "31.2010000,121.4000000", "31.2010000,121.4010000", "31.2000000,121.4010000"]
SHAPE_B = ["31.3000000,121.5000000", "31.3020000,121.5000000", "31.3010000,121.5020000"]


@dataclass
class Snapshot:
    set_ver: int
    slots: dict[int, str] = field(default_factory=dict)  # 槽号 -> `fence get` 全文（去掉 ver 行差异前的原文）
    vers: dict[int, int] = field(default_factory=dict)


def parse_list(text: str) -> tuple[int, dict[int, int]]:
    """解析 `fence list`：返回 set_ver 与 {槽: ver}。"""
    m = re.search(r"(?m)^set_ver=(\d+)", text)
    if not m:
        raise ValueError(f"no set_ver in: {text!r}")
    vers = {int(s): int(v) for s, v in re.findall(r"(?m)^slot=(\d+) name=.* ver=(\d+)\r?$", text)}
    return int(m.group(1)), vers


def body_of(text: str, command: str) -> str:
    """去掉回显、提示符与 OK 行，只留命令输出正文。"""
    lines = []
    for line in text.replace("\r", "").split("\n"):
        if not line or line == command or line.startswith(PROMPT.strip()) or line == "OK":
            continue
        if re.match(r"^\x1b\[|^[IWED] \(\d+\)|^\[\s*\d+\.\d+\]", line):  # 夹杂的日志
            continue
        lines.append(line)
    return "\n".join(lines)


def points_of(get_body: str) -> list[str]:
    return re.findall(r"(?m)^(-?\d+\.\d+,-?\d+\.\d+)$", get_body)


def verdict(point: str, op: str, old: Snapshot, new: Snapshot, slot: int, new_points: list[str]) -> list[str]:
    """按注入点判定恢复结果，返回失败原因列表（空表示通过）。"""
    errors = []
    expect_old = point in OLD_POINTS
    if expect_old:
        if new.set_ver != old.set_ver:
            errors.append(f"set_ver {old.set_ver}->{new.set_ver}, expected unchanged")
        if new.slots.get(slot) != old.slots.get(slot):
            errors.append("target slot not equal to old record")
    else:
        if new.set_ver != old.set_ver + 1:
            errors.append(f"set_ver {old.set_ver}->{new.set_ver}, expected +1")
        if op == "del":
            if slot in new.vers:
                errors.append("deleted slot still listed")
        elif points_of(new.slots.get(slot, "")) != new_points:
            errors.append("target slot vertices differ from new record")
    for other, text in old.slots.items():
        if other != slot and new.slots.get(other) != text:
            errors.append(f"untouched slot {other} changed")
    return errors


class Console:
    def __init__(self, port: str, baud: int) -> None:
        import serial  # type: ignore[import-untyped]

        self.port, self.baud, self.serial_mod = port, baud, serial
        self.ser: Any = None

    def open(self, wait_s: float = 60.0) -> None:
        deadline = time.monotonic() + wait_s
        while True:
            try:
                self.ser = self.serial_mod.Serial(self.port, baudrate=self.baud, timeout=0.1, write_timeout=1.0)
                return
            except self.serial_mod.SerialException:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.5)

    def close(self) -> None:
        if self.ser is not None:
            try:
                self.ser.close()
            finally:
                self.ser = None

    def read_until(self, pred, timeout: float) -> str:
        buf = ""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf += chunk.decode("utf-8", "replace")
                if pred(buf):
                    return buf
        return buf

    def run(self, command: str, timeout: float = 5.0) -> str:
        self.ser.reset_input_buffer()
        self.ser.write(command.encode() + b"\r")
        out = self.read_until(lambda t: PROMPT in t.split(command, 1)[-1], timeout)
        if re.search(r"(?m)^ERR\b", out):
            raise RuntimeError(f"{command}: {out.strip()}")
        return body_of(out, command)

    def wait_ready(self, timeout: float = 60.0) -> None:
        """等启动完成：反复回车直到 `fence list` 有 set_ver。"""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                parse_list(self.run("fence list", 3.0))
                return
            except (RuntimeError, ValueError):
                time.sleep(1.0)
        raise TimeoutError("console/fence not ready after reboot")

    def snapshot(self) -> Snapshot:
        set_ver, vers = parse_list(self.run("fence list"))
        snap = Snapshot(set_ver, vers=vers)
        for slot in vers:
            snap.slots[slot] = self.run(f"fence get {slot}", 8.0)
        return snap


# 自动模式：以串口设备节点消失再出现判定已断电复电（USB 一并拔掉时节点必然消失），免人工回车。
AUTO_DETECT = False
BOOT_LOGS: list[str] = []


def alert(reason: str) -> None:
    """台架桌面提醒操作员断电（尽力而为，无桌面环境时静默跳过）。"""
    if shutil.which("notify-send"):
        subprocess.run(["notify-send", "-u", "critical", "围栏掉电测试：现在断电", reason], check=False)
    sound = "/usr/share/sounds/freedesktop/stereo/alarm-clock-elapsed.oga"
    if shutil.which("paplay") and os.path.exists(sound):
        subprocess.Popen(["paplay", sound], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def wait_reboot(con: Console) -> str:
    """等设备真正重启：串口节点消失后重现，或 USB 桥仍供电时在持续读到的串流中看到 `boot done`。

    USB 桥可能由主机 VBUS 供电，只拔电池时节点不消失；因此保持串口打开持续读取，同时容忍节点消失。
    """
    buf = ""
    while "boot done" not in buf:
        try:
            if con.ser is None:
                if not os.path.exists(con.port):
                    time.sleep(0.2)
                    continue
                con.open(5.0)
            chunk = con.ser.read(4096)
            if chunk:
                buf += chunk.decode("utf-8", "replace")
        except (OSError, con.serial_mod.SerialException):
            con.close()
            print(">>> 串口断开，等待复电 ...", flush=True)
            time.sleep(0.2)
    # 读到 boot done 后再收 2 s 尾部日志。
    end = time.monotonic() + 2.0
    while time.monotonic() < end:
        buf += con.ser.read(4096).decode("utf-8", "replace")
    return buf


def power_cycle(con: Console, reason: str) -> None:
    con.close()
    if AUTO_DETECT:
        print(f"\n>>> {reason}\n>>> PULL_POWER_NOW 拔掉电池和 USB，等 5 s 再接回并开机", flush=True)
        alert(reason)
        BOOT_LOGS.append(wait_reboot(con))
        for line in BOOT_LOGS[-1].splitlines():
            if re.search(r"(?i)fence|reset reason|power_on|E:|abort|panic", line):
                print(f"    boot| {line.strip()}", flush=True)
        con.close()
        if "Previous boot did not complete" in BOOT_LOGS[-1]:
            # 守卫已计数：继续断电可能进入 safeDefaults 或切换 OTA 槽，立即停止由人工处理。
            raise SystemExit("ABORT: boot guard counted a failed boot; let device run 30 s then reboot")
    else:
        input(f"\n>>> {reason}\n>>> 现在拔掉电池和 USB，等 5 s 再接回并开机，然后按回车 ... ")
    con.open()
    con.wait_ready()


# BootConfig 启动守卫：上电后运行未满 CONFIG_RTK_BOOT_STABLE_S（30 s）即断电会累计启动失败，
# 满 3 次进入 safeDefaults（StorageModule 不初始化围栏，list 为空），满 5 次切换 OTA 槽。
# 因此每次断电前须等设备运行满稳定时长，留 5 s 余量。
STABLE_UPTIME_MS = 35_000


def settle(con: Console) -> None:
    """等设备 uptime 超过启动守卫稳定时长，避免断电被计为启动失败。"""
    while True:
        m = re.search(r"uptime\s+(\d+) ms", con.run("sys info"))
        if not m:
            raise ValueError("sys info: no uptime")
        left = STABLE_UPTIME_MS - int(m.group(1))
        if left <= 0:
            return
        print(f"    等待启动守卫稳定 {left / 1000:.0f} s ...", flush=True)
        time.sleep(left / 1000 + 0.5)


def one_round(con: Console, point: str, op: str, slot: int) -> dict:
    # 基线：目标槽为旧值 A（不注入）。
    con.run("fence fault off")
    con.run(f"fence add {slot} pl_old 0 {' '.join(SHAPE_A)}", 8.0)
    old = con.snapshot()
    when, key = point.split(":")
    settle(con)
    con.run(f"fence fault {when} {key}")
    command = f"fence del {slot}" if op == "del" else f"fence add {slot} pl_new 0 {' '.join(SHAPE_B)}"
    con.ser.reset_input_buffer()
    con.ser.write(command.encode() + b"\r")
    out = con.read_until(lambda t: HALT in t, 10.0)
    if HALT not in out:
        return {"point": point, "op": op, "result": "FAIL", "errors": ["no FENCE_FAULT_HALT within 10 s"]}
    power_cycle(con, f"[{point} {op}] 已停在注入点")
    new = con.snapshot()
    errors = []
    if new.set_ver == 0 and old.set_ver != 0:
        # 存储未就绪（load 失败）时 list 为空；记录现场后等一会儿再看是否自行恢复。
        errors.append("store not ready after power-on: " + con.run("fence status").replace("\n", " | ")[:200])
        time.sleep(10.0)
        new = con.snapshot()
    errors += verdict(point, op, old, new, slot, SHAPE_B)
    # 恢复后可再写，且修复过的 meta 经第二次断电不变。
    try:
        con.run(f"fence add {slot} pl_post 0 {' '.join(SHAPE_A)}", 8.0)
        after_write = con.snapshot()
        settle(con)
        power_cycle(con, f"[{point} {op}] 二次断电核对持久化")
        again = con.snapshot()
        if again.set_ver != after_write.set_ver or again.slots != after_write.slots:
            errors.append("state changed across second power cycle")
    except (RuntimeError, ValueError, TimeoutError) as exc:
        errors.append(f"post-recovery write failed: {exc}")
    return {"point": point, "op": op, "result": "FAIL" if errors else "PASS", "errors": errors,
            "set_ver": [old.set_ver, new.set_ver]}


def selftest() -> int:
    listing = "set_ver=12\nslot=3 name=pl_old enabled=1 points=4 ver=5\nslot=7 name=x enabled=1 points=3 ver=2\n"
    assert parse_list(listing) == (12, {3: 5, 7: 2})
    raw = "fence get 3\r\nI (12) fence: x\r\n[  72.420] [SYS] W: net: x\r\nslot=3 name=a\r\n31.2000000,121.4000000\r\nOK\r\nconsole> "
    assert body_of(raw, "fence get 3") == "slot=3 name=a\n31.2000000,121.4000000"
    get_b = "slot=3 name=pl_new\n" + "\n".join(SHAPE_B)
    old = Snapshot(10, {3: "A", 5: "C"}, {3: 1, 5: 1})
    assert verdict("before:slot", "put", old, Snapshot(10, {3: "A", 5: "C"}, {3: 1, 5: 1}), 3, SHAPE_B) == []
    assert verdict("before:meta", "put", old, Snapshot(11, {3: get_b, 5: "C"}, {3: 2, 5: 1}), 3, SHAPE_B) == []
    assert verdict("before:meta", "del", old, Snapshot(11, {5: "C"}, {5: 1}), 3, SHAPE_B) == []
    assert verdict("before:meta", "put", old, Snapshot(10, {3: "A", 5: "C"}, {3: 1, 5: 1}), 3, SHAPE_B)
    assert verdict("after:pending", "put", old, Snapshot(10, {3: "A", 5: "X"}, {3: 1, 5: 1}), 3, SHAPE_B)
    print("selftest OK")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--selftest", action="store_true", help="无板自检解析与判定逻辑")
    ap.add_argument("--serial", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=2000000)
    ap.add_argument("--slot", type=int, default=9, help="被测槽，其他已有槽须保持不变")
    ap.add_argument("--points", default=",".join(ALL_POINTS), help="逗号分隔的注入点")
    ap.add_argument("--ops", default="put,del")
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--external", metavar="WHEN:KEY", help="只设注入点并等停住（批量写由外部 MQTT 触发）")
    ap.add_argument("--json-out")
    ap.add_argument("--auto", action="store_true", help="以串口节点消失/出现自动判定断电复电")
    args = ap.parse_args(argv)
    if args.selftest:
        return selftest()

    global AUTO_DETECT
    AUTO_DETECT = args.auto
    con = Console(args.serial, args.baud)
    con.open(5.0)
    con.wait_ready(10.0)
    if args.external:
        before = con.snapshot()
        when, key = args.external.split(":")
        con.run(f"fence fault {when} {key}")
        print(f"before: set_ver={before.set_ver} vers={before.vers}\n现在从外部触发写入（如 MQTT fence.sync），等待停住 ...")
        out = con.read_until(lambda t: HALT in t, 300.0)
        if HALT not in out:
            print("FAIL: no halt within 300 s")
            return 1
        power_cycle(con, f"[{args.external}] 已停在注入点")
        after = con.snapshot()
        print(json.dumps({"before": before.__dict__, "after": after.__dict__}, ensure_ascii=False, indent=1))
        return 0

    results = []
    for _ in range(args.rounds):
        for op in args.ops.split(","):
            for point in args.points.split(","):
                res = one_round(con, point, op, args.slot)
                print(f"{res['result']} {point} {op} {res['errors']}")
                results.append(res)
    failed = [r for r in results if r["result"] != "PASS"]
    print(f"\n{len(results) - len(failed)}/{len(results)} PASS")
    if args.json_out and BOOT_LOGS:
        with open(args.json_out + ".boot.log", "w", encoding="utf-8") as f:
            f.write("\n==== BOOT ====\n".join(BOOT_LOGS))
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(results, f, ensure_ascii=False, indent=1)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
