"""Send commands to one device from the command line."""

import argparse
import json
import os
import sys

import p2mqtt


def arguments():
    parser = argparse.ArgumentParser(prog="p2ctl", description=__doc__)
    parser.add_argument("sn")
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("caps", "status", "fences"):
        commands.add_parser(name)
    commands.add_parser("alarm").add_argument("state", choices=("on", "off"))
    commands.add_parser("fence-get").add_argument("slot", type=int)
    put = commands.add_parser("fence-put", help="reads the JSON view from standard input")
    put.add_argument("slot", type=int)
    delete = commands.add_parser("fence-del")
    delete.add_argument("slot", type=int)
    for command in (put, delete):
        command.add_argument("--if-ver", type=int, required=True,
                             help="current slot version, shown by 'fences'")
    call = commands.add_parser("call", help="any operation with raw JSON arguments")
    call.add_argument("op")
    call.add_argument("args", nargs="?", type=json.loads, default={})
    return parser.parse_args()


def run(link, a):
    caps = link.caps()
    supported = {entry["op"] for entry in caps["ops"]}

    def need(op):
        if op not in supported:
            raise SystemExit(f"device does not support {op}")

    def request(op, args=None):
        need(op)
        return link.request(op, args)

    if a.command == "caps":
        return caps
    if a.command == "status":
        return request("dev.status")
    if a.command == "fences":
        return request("fence.list")
    if a.command == "alarm":
        return request("alarm.remote", {"active": int(a.state == "on")})
    if a.command == "fence-get":
        need("fence.get")
        ver, view = link.fence_get(a.slot)
        return {"ver": ver, "fence": view}
    if a.command == "fence-put":
        need("fence.put")
        return link.fence_put(a.slot, json.load(sys.stdin), a.if_ver)
    if a.command == "fence-del":
        return request("fence.del", {"slot": a.slot, "if_ver": a.if_ver})
    return request(a.op, a.args)


def main():
    a = arguments()
    try:
        with p2mqtt.DeviceLink(a.sn, os.environ["DB_PATH"]) as link:
            print(json.dumps(run(link, a), indent=2, ensure_ascii=False))
    except (p2mqtt.DeviceError, p2mqtt.OutcomeUnknown, ValueError, OSError) as error:
        raise SystemExit(f"{type(error).__name__}: {error}") from error


if __name__ == "__main__":
    main()
