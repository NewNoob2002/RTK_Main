#!/usr/bin/env python3
"""校验 MQTT v1 的 Draft-07 Schema、消息向量、分页与围栏记录。"""

import base64
import binascii
from collections import defaultdict
import json
import math
from pathlib import Path
from hashlib import sha256
import struct
import sys
import zlib

try:
    from jsonschema import Draft7Validator
    from referencing import Registry, Resource
except ModuleNotFoundError as error:
    print(f"缺少 Python 模块 {error.name}。请从仓库根目录使用已安装 jsonschema 和 referencing 的环境，"
          "或运行以下命令：\n"
          "uv run --with jsonschema --with referencing python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py",
          file=sys.stderr)
    sys.exit(1)


MQTT = Path(__file__).resolve().parents[2] / "docs/protocol/mqtt"
HEAD = 24
POINT = struct.Struct("<dd")
FLAGS = ("enable", "led_warn", "beep_warn", "motor_warn")
MAX_POINTS = 255
MAX_RECORD_BYTES = HEAD + MAX_POINTS * POINT.size
MAX_PAGES = (MAX_RECORD_BYTES + 2) // 3
PAGE_OVERHEAD = 152


def require(condition, context):
    if not condition:
        raise ValueError(context)


def unique_members(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"JSON 成员重复: {key}")
        result[key] = value
    return result


def invalid_constant(token):
    raise ValueError(f"非法 JSON 数值: {token}")


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_members,
                      parse_constant=invalid_constant)


def compact(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False,
                      allow_nan=False).encode("utf-8")


def schema_refs(node):
    if isinstance(node, dict):
        if "$ref" in node:
            yield node["$ref"]
        for value in node.values():
            yield from schema_refs(value)
    if isinstance(node, list):
        for value in node:
            yield from schema_refs(value)


def load_schemas():
    paths = sorted((MQTT / "schema").glob("*.json")) + [
        MQTT / "ca3/ca3.json",
        MQTT / "v1_1/v1_1.json",
        MQTT / "cfg/cfg.json",
    ]
    schemas = {path.stem: read_json(path) for path in paths}
    registry = Registry().with_resources(
        (schema["$id"], Resource.from_contents(schema)) for schema in schemas.values()
    )
    require(len(registry) == len(schemas), "Schema $id 重复")
    for schema in schemas.values():
        Draft7Validator.check_schema(schema)
        for ref in schema_refs(schema):
            registry.resolver(schema["$id"]).lookup(ref)
    return schemas, registry


def validate(schemas, registry, file, definition, payload, valid=True, case=""):
    target = schemas[file]["$id"]
    if definition:
        target += "#/definitions/" + definition
    validator = Draft7Validator({"$ref": target}, registry=registry)
    error = next(validator.iter_errors(payload), None)
    details = f" ({error.json_path}: {error.message})" if error is not None else ""
    require((error is None) == valid, f"{case} {file}/{definition}: 预期 valid={valid}{details}")


class RecordError(ValueError):
    """解码失败时携带规范规定的应答代码。"""

    def __init__(self, code, reason):
        super().__init__(reason)
        self.code = code


def record_require(condition, code, reason):
    if not condition:
        raise RecordError(code, reason)


def from_base64(encoded):
    try:
        raw = base64.b64decode(encoded, validate=True)
    except (ValueError, binascii.Error) as error:
        raise RecordError(1, "base64") from error
    record_require(base64.b64encode(raw).decode("ascii") == encoded, 1, "base64 规范形式")
    return raw


def quantize(value):
    # 与 FenceGeo::quantize 一致，F1 存储用该精度识别重复闭合点。
    return int(value * 10_000_000 + (-0.5 if value < 0 else 0.5))


def decode_record(raw, crc):
    record_require(len(raw) >= HEAD, 1, "记录头不完整")
    count = raw[21]
    record_require(len(raw) == HEAD + count * POINT.size, 1, "点数与长度不符")
    record_require(zlib.crc32(raw) == crc, 4, "CRC32 不符")
    record_require(3 <= count <= MAX_POINTS, 3, "点数越界")

    name_bytes = raw[:16].rstrip(b"\0")
    record_require(name_bytes and b"\0" not in name_bytes, 1, "名称为空或填充非法")
    try:
        name = name_bytes.decode("utf-8")
    except UnicodeDecodeError as error:
        raise RecordError(1, "名称 UTF-8 非法") from error
    record_require(raw[23] == 0, 1, "保留字节非零")
    record_require(max(raw[16:20]) <= 1 and raw[20] in (1, 2), 3, "标记越界")
    points = []
    for lat, lon in POINT.iter_unpack(raw[HEAD:]):
        record_require(abs(lat) <= 90 and abs(lon) <= 180, 3, "坐标越界或非有限")
        points.append({"lat": lat, "lon": lon})
    first, last = points[0], points[-1]
    record_require(any(quantize(first[key]) != quantize(last[key]) for key in first),
                   3, "重复闭合点")
    return {"name": name, **dict(zip(FLAGS, raw[16:20])), "warn_type": raw[20],
            "type": raw[22], "points": points}


def encode_record(view):
    name = view["name"].encode("utf-8")
    record_require(1 <= len(name) <= 16 and b"\0" not in name, 1, "名称长度或 NUL")
    header = bytes([*(view[key] for key in FLAGS), view["warn_type"], len(view["points"]),
                   view["type"], 0])
    raw = name.ljust(16, b"\0") + header + b"".join(
        POINT.pack(point["lat"], point["lon"]) for point in view["points"]
    )
    decode_record(raw, zlib.crc32(raw))
    return raw


def check_wire_bounds(schemas, registry, seed):
    view = decode_record(seed, zlib.crc32(seed))
    view["type"] = 255
    view["points"] = [{"lat": i / 10, "lon": i % 2} for i in range(MAX_POINTS)]
    validate(schemas, registry, "common", "record_view", view, case="线格式上限")
    raw = encode_record(view)
    rec = base64.b64encode(raw).decode("ascii")
    require(len(raw) == MAX_RECORD_BYTES and len(rec) == 5472, "线格式最大记录长度")
    require(decode_record(raw, zlib.crc32(raw)) == view, "最大记录往返")
    validate(schemas, registry, "common", "record_b64", rec, case="线格式上限")


def nav_frame_crc(payload, sender, kind):
    header = struct.pack("<4sH6xH2xBB2x", b"\xaa\x44\x18\x14", 0x61,
                         len(payload), sender, kind)
    return zlib.crc32(header + payload)


def check_records(vectors, schemas, registry):
    require(vectors["valid"] and vectors["invalid"], "缺少二进制正例或反例")
    records = {}
    for vector in vectors["valid"]:
        case = vector["case"]
        require(case not in records, f"{case}: 重复")
        validate(schemas, registry, "common", "record_b64", vector["rec"], case=case)
        validate(schemas, registry, "common", "record_view", vector["view"], case=case)
        raw = from_base64(vector["rec"])
        require(raw == bytes.fromhex(vector["hex"]), f"{case}: hex/base64 不符")
        view = decode_record(raw, vector["crc"])
        require(view == vector["view"] and encode_record(vector["view"]) == raw
                and encode_record(json.loads(compact(view))) == raw, f"{case}: JSON 往返")
        if "nav_detail_hex" in vector:
            nav = raw[:22] + b"\0\0" + raw[24:] + raw[24:40]
            require(nav == bytes.fromhex(vector["nav_detail_hex"]), f"{case}: Nav 0x61 读回")
        if "nav_set_frame_crc" in vector:
            require(nav_frame_crc(raw, 0, 2) == vector["nav_set_frame_crc"], f"{case}: 0x61 写入帧 CRC")
        if "nav_detail_frame_crc" in vector:
            require(nav_frame_crc(nav, 1, 1) == vector["nav_detail_frame_crc"], f"{case}: 0x61 读回帧 CRC")
        records[case] = raw
    for vector in vectors["invalid"]:
        try:
            decode_record(from_base64(vector["rec"]), vector["crc"])
        except RecordError as error:
            require(error.code == vector["code"], f"{vector['case']}: 结果码 {error.code}")
        else:
            raise ValueError(f"{vector['case']}: 意外接受非法记录")
    return records


def check_pages(vectors, by_case, records):
    paged_cases = set()
    for group in vectors:
        raw = records[group["record"]]
        cases = group["cases"]
        first = by_case[cases[0]]["response"]["data"]
        expected_keys = ("slot", "ver", "set_ver", "pages", "crc")
        rebuilt = bytearray()
        caps_case = by_case[group["caps_case"]]
        require(caps_case["request"]["op"] == "dev.caps" and caps_case["response"]["code"] == 0,
                f"{group['record']}: 分页能力样例")
        caps = caps_case["response"]["data"]
        limits = caps["limits"]
        require(any(entry["op"] == "fence.get" for entry in caps["ops"])
                and first["slot"] < limits["slots"] and raw[21] <= limits["max_points"]
                and raw[22] < limits["types"], f"{group['record']}: 超出分页设备能力")
        limit = limits["max_up_bytes"]
        chunk_size = 3 * ((limit - PAGE_OVERHEAD) // 4)
        require(chunk_size > 0 and first["pages"] == len(cases) == math.ceil(len(raw) / chunk_size),
                f"{group['record']}: 分页总数")
        for page, case in enumerate(cases):
            vector = by_case[case]
            args = vector["request"]["args"]
            data = vector["response"]["data"]
            require(case not in paged_cases and vector["record"] == group["record"]
                    and vector["response"]["code"] == 0 and vector["request"]["op"] == "fence.get",
                    f"{case}: 分页向量不一致")
            paged_cases.add(case)
            require(tuple(data[key] for key in expected_keys) == tuple(first[key] for key in expected_keys)
                    and data["page"] == args["page"] == page and data["slot"] == args["slot"]
                    and (page == 0 or args["if_ver"] == data["ver"]), f"{case}: 分页标识")
            require(vector["payload_limit"] == limit and len(compact(vector["response"])) <= limit,
                    f"{case}: 分页超包")
            start = page * chunk_size
            chunk = from_base64(data["rec"])
            require(chunk == raw[start:start + chunk_size], f"{case}: 分页字节边界")
            rebuilt.extend(chunk)
        decode_record(rebuilt, first["crc"])
        require(rebuilt == raw, f"{group['record']}: 分页重组")
    return paged_cases


ALLOWED_ERRORS = {
    "dev.caps": {1, 2, 7, 10},
    "dev.status": {1, 2, 7, 10},
    "fence.list": {1, 2, 6, 7, 10},
    "fence.get": {1, 2, 3, 6, 7, 9, 10, 32},
    "fence.put": {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 33, 34, 35},
    "fence.patch": {1, 2, 3, 5, 6, 7, 9, 10, 32, 33, 34},
    "fence.del": {1, 2, 3, 5, 6, 7, 9, 10, 32, 34},
    "fence.sync.begin": {1, 2, 3, 5, 7, 8, 9, 10},
    "fence.sync.commit": {1, 2, 5, 6, 7, 8, 9, 10, 33, 34, 35},
    "fence.sync.abort": {1, 2, 7, 8, 10},
    "alarm.profile.get": {1, 2, 3, 6, 7, 10},
    "alarm.profile.set": {1, 2, 3, 5, 6, 7, 9, 10, 34},
}


def check_operations(vectors, schemas, registry, records):
    coverage = defaultdict(set)
    definitions = schemas["operations"]["definitions"]
    operations = {key.removesuffix(".request") for key in definitions if key.endswith(".request")}
    require(operations == {key.removesuffix(".response") for key in definitions if key.endswith(".response")},
            "操作请求和成功应答定义不配对")
    by_case = {vector["case"]: vector for vector in vectors["cases"]}
    require(len(by_case) == len(vectors["cases"]), "操作向量名称重复")
    largest = {"v": 1, "id": 2**32 - 1, "code": 0, "msg": "ok", "data": {
        "slot": 255, "ver": 2**32 - 1, "set_ver": 2**32 - 1, "crc": 2**32 - 1,
        "rec": "", "page": MAX_PAGES - 1, "pages": MAX_PAGES,
    }}
    require(len(compact(largest)) == PAGE_OVERHEAD, "分页信封上界")
    largest["data"]["rec"] = "AAAA"
    validate(schemas, registry, "operations", "fence.get.response", largest, case="最大分页信封")
    paged_cases = check_pages(vectors["paged"], by_case, records)

    for case, vector in by_case.items():
        req, resp = vector["request"], vector["response"]
        op, code = req["op"], resp["code"]
        valid = vector["request_valid"]
        require(resp["id"] == req["id"], f"{case}: 请求与应答 id 不同")
        validate(schemas, registry, "operations", None, req, valid, case)
        if op in operations:
            validate(schemas, registry, "operations", op + ".request", req, valid, case)
            coverage[op].add(code == 0)
        require(valid or code in (1, 2, 3), f"{case}: 结构不合法的请求应失败")
        if code == 0:
            validate(schemas, registry, "operations", op + ".response", resp, case=case)
        else:
            validate(schemas, registry, "common", "error", resp, case=case)
            if op in ALLOWED_ERRORS:
                require(code in ALLOWED_ERRORS[op], f"{case}: {op} 不允许返回错误码 {code}")
        if code == 9:
            conflict = "profile" if op.startswith("alarm.") else "set" if op.startswith("fence.sync.") else "slot"
            validate(schemas, registry, "operations", "conflict." + conflict, resp, case=case)

        if op == "fence.list" and code == 0:
            slots = [item["slot"] for item in resp["data"]["items"]]
            require(slots == sorted(slots) and len(slots) == len(set(slots)),
                    f"{case}: fence.list 槽号须严格递增")
        if op == "fence.sync.commit" and code == 0:
            slots = [item["slot"] for item in resp["data"]["items"]]
            require(slots == sorted(slots) and len(slots) == len(set(slots)),
                    f"{case}: fence.sync.commit 槽号须严格递增")
        if op == "fence.put" and valid:
            args = req["args"]
            raw = from_base64(args["rec"])
            if code == 4:
                require(zlib.crc32(raw) != args["crc"], f"{case}: 应触发 CRC 错误")
            if code == 0:
                decode_record(raw, args["crc"])
                require(raw == records[vector["record"]], f"{case}: 写入记录")
                data = resp["data"]
                require(data["slot"] == args["slot"] and data.get("txn") == args.get("txn"),
                        f"{case}: 写入应答的槽或事务不符")
        if op == "fence.get" and code == 0:
            data = resp["data"]
            require(resp["msg"] == "ok" and 0 <= data["page"] < data["pages"],
                    f"{case}: fence.get 分页页号或 msg 不符")
        if op == "fence.get" and code == 0 and case not in paged_cases:
            data = resp["data"]
            raw = from_base64(data["rec"])
            decode_record(raw, data["crc"])
            require(data["slot"] == req["args"]["slot"] and data["page"] == 0 and data["pages"] == 1
                    and raw == records[vector["record"]], f"{case}: 单页记录")
        if op == "dev.caps" and code == 0:
            data = resp["data"]
            advertised = [entry["op"] for entry in data["ops"]]
            require({"dev.caps", "dev.status"} <= set(advertised) <= operations
                    and len(advertised) == len(set(advertised)), f"{case}: 样例 caps 操作")
            if "fence.get" in advertised:
                require("fence.list" in advertised, f"{case}: 宣告 fence.get 的样例应同时宣告 fence.list")
            if any(op.startswith("alarm.profile.") for op in advertised):
                require("sounds" in data["limits"], f"{case}: 档案缺少 sounds 能力")
            require(len(compact(resp)) <= data["limits"]["max_up_bytes"], f"{case}: caps 自身超包")
    require(set(coverage) == operations and all(outcomes == {True, False} for outcomes in coverage.values()),
            "每个操作均需成功与错误向量")
    return len(operations)


def check_messages(vectors, schemas, registry):
    coverage = defaultdict(set)
    for vector in vectors["cases"]:
        definition, valid = vector["schema"], vector["valid"]
        validate(schemas, registry, "messages", definition, vector["payload"], valid)
        if definition not in {"online", "legacy.telemetry", "legacy.warning"}:
            validate(schemas, registry, "messages", None, vector["payload"], valid)
        coverage[definition].add(valid)
    require(set(coverage) == set(schemas["messages"]["definitions"])
            and all(outcomes == {True, False} for outcomes in coverage.values()), "上行/兼容消息覆盖不全")


def check_ca3(schemas, registry):
    vectors = read_json(MQTT / "ca3/vectors.json")
    for vector in vectors["cases"]:
        case = vector["name"]
        request, response = vector["request"], vector["response"]
        valid = vector.get("valid_request", True)
        validate(schemas, registry, "ca3", "request", request, valid, case)
        require(request["id"] == response["id"], f"{case}: 应答 ID")
        require(len(compact(request)) <= 1500 and len(compact(response)) <= 1024, f"{case}: 超包")
        if valid and request["op"] == "cfg.ca.set":
            args = request["args"]
            raw = base64.b64decode(args["pem_b64"], validate=True)
            require(args["pages"] == (args["size"] + 767) // 768, f"{case}: 页数")
            require(args["page"] < args["pages"], f"{case}: 页号")
            require(len(raw) == min(768, args["size"] - 768 * args["page"]), f"{case}: 页长")
            require(base64.b64encode(raw).decode("ascii") == args["pem_b64"], f"{case}: 填充")
            if args["pages"] == 1:
                require(sha256(raw).hexdigest() == args["sha256"], f"{case}: 摘要")
        if response["code"] == 0:
            definition = request["op"].split(".")[-1] + "_response"
            validate(schemas, registry, "ca3", definition, response, case=case)
            require(response["data"]["target"] == request["args"]["target"], f"{case}: 目标")
        else:
            validate(schemas, registry, "common", "error", response, case=case)

    for vector in vectors["messages"]:
        payload = vector["payload"]
        validate(schemas, registry, "ca3", vector["schema"], payload, vector.get("valid", True))
        require(len(compact(payload)) <= 1024, "CA3 上行超包")
    return len(vectors["cases"]) + len(vectors["messages"])


V1_1_ALLOWED_ERRORS = {
    "alarm.profile.list": {1, 2, 6, 7, 10},
    "alarm.remote": {1, 2, 3, 5, 7, 10},
    "dev.status": {1, 2, 7, 10},
}


def check_v1_1(schemas, registry):
    vectors = read_json(MQTT / "v1_1/vectors.json")
    seen_cases = set()
    op_coverage = defaultdict(set)
    for vector in vectors["cases"]:
        case = vector["name"]
        require(case not in seen_cases, f"{case}: v1.1 向量名称重复")
        seen_cases.add(case)
        request, response = vector["request"], vector["response"]
        op, code = request["op"], response["code"]
        valid = vector.get("valid_request", True)
        if op == "dev.status":
            validate(schemas, registry, "operations", "dev.status.request", request, valid, case)
        else:
            validate(schemas, registry, "v1_1", "request", request, valid, case)
            validate(schemas, registry, "v1_1", op + ".request", request, valid, case)
        require(request["id"] == response["id"], f"{case}: 应答 ID")
        require(len(compact(request)) <= 1500 and len(compact(response)) <= 1024, f"{case}: 超包")
        require(valid or code in (1, 2, 3), f"{case}: 结构不合法的请求应失败")
        op_coverage[op].add(code == 0)
        if code == 0:
            validate(schemas, registry, "v1_1", op + ".response", response, case=case)
            if op == "dev.status":
                validate(schemas, registry, "operations", "dev.status.response", response, case=case)
            elif op == "alarm.profile.list":
                types = [item["type"] for item in response["data"]["items"]]
                require(types == list(range(len(types))), f"{case}: alarm.profile.list 类型须从 0 递增")
            elif op == "alarm.remote":
                require(response["data"]["active"] == request["args"]["active"],
                        f"{case}: alarm.remote 回显 active 不符")
        else:
            validate(schemas, registry, "common", "error", response, case=case)
            require(code in V1_1_ALLOWED_ERRORS[op], f"{case}: {op} 不允许返回错误码 {code}")

    require(op_coverage["alarm.profile.list"] == {True, False}
            and op_coverage["alarm.remote"] == {True, False}
            and True in op_coverage["dev.status"], "v1.1 操作正反例覆盖不全")

    msg_coverage = defaultdict(set)
    for vector in vectors["messages"]:
        case = vector.get("name", vector["schema"])
        definition = vector["schema"]
        valid = vector.get("valid", True)
        payload = vector["payload"]
        validate(schemas, registry, "v1_1", definition, payload, valid, case)
        if valid:
            require(len(compact(payload)) <= 1024, f"{case}: v1.1 上行超包")
        msg_coverage[definition].add(valid)

    require(msg_coverage["telemetry"] == {True, False}
            and False in msg_coverage["dev.status.response"], "v1.1 消息正反例覆盖不全")
    return len(vectors["cases"]) + len(vectors["messages"])


CFG_ALLOWED_ERRORS = {
    "cfg.keys": {1, 2, 3, 7, 10},
    "cfg.get": {1, 2, 3, 7, 10},
    "cfg.set": {1, 2, 3, 5, 6, 7, 9, 10, 67},
}


def check_cfg(schemas, registry):
    vectors = read_json(MQTT / "cfg/vectors.json")
    seen_cases = set()
    op_coverage = defaultdict(set)
    for vector in vectors["cases"]:
        case = vector["name"]
        require(case not in seen_cases, f"{case}: cfg 向量名称重复")
        seen_cases.add(case)
        request, response = vector["request"], vector["response"]
        op, code = request["op"], response["code"]
        valid = vector.get("valid_request", True)
        secure = vector.get("secure", True)
        validate(schemas, registry, "cfg", "request", request, valid, case)
        require(request["id"] == response["id"], f"{case}: 应答 ID")
        require(len(compact(request)) <= 1500 and len(compact(response)) <= 1024,
                f"{case}: 超包")
        require(valid or code in (1, 2, 3), f"{case}: 结构不合法的请求应失败")
        require(op in CFG_ALLOWED_ERRORS, f"{case}: 未知 op")
        op_coverage[op].add(code == 0)
        if code == 0:
            definition = {
                "cfg.keys": "keys_response",
                "cfg.get": "get_response",
                "cfg.set": "set_response",
            }[op]
            validate(schemas, registry, "cfg", definition, response, case=case)
            data = response["data"]
            if op == "cfg.keys":
                require(data["page"] == request["args"].get("page", 0),
                        f"{case}: 页号与请求不符")
                require(0 <= data["page"] < data["pages"], f"{case}: 页号越界")
                require(len(compact(response)) <= 1024, f"{case}: keys 页超包")
                for entry in data["keys"]:
                    require(isinstance(entry["k"], str) and entry["mode"] in ("rw", "staged", "ro"),
                            f"{case}: 键描述")
            elif op == "cfg.get":
                require(set(data["values"]) == set(request["args"]["keys"]),
                        f"{case}: get 返回键集合")
                for key in request["args"]["keys"]:
                    if key in ("ntrip.pass", "mqtt.pass", "net.pass"):
                        require(data["values"][key] in ("***", ""), f"{case}: 密钥掩码")
            else:
                if data.get("staged") is True:
                    require(data.get("applied") is False and isinstance(data.get("cfg_rev"), int),
                            f"{case}: staged set data")
                else:
                    require(data.get("applied") is True, f"{case}: set applied")
        else:
            validate(schemas, registry, "common", "error", response, case=case)
            require(code in CFG_ALLOWED_ERRORS[op], f"{case}: {op} 不允许错误码 {code}")
            data = response["data"]
            if (
                code in (3, 7)
                and not (op == "cfg.set" and code == 7 and not secure)
                and not (op == "cfg.keys" and code == 3)
            ):
                require(isinstance(data.get("key"), str) and data["key"], f"{case}: 错误 key")
            elif code == 9:
                require(isinstance(data.get("cfg_rev"), int), f"{case}: 冲突 cfg_rev")
            elif code == 67:
                require(isinstance(data.get("key"), str) and isinstance(data.get("owner"), str),
                        f"{case}: CFG_APPLY_FAIL data")
            else:
                require(data == {}, f"{case}: 一般错误 data 必须为空")

    require(all(outcomes == {True, False} for outcomes in op_coverage.values())
            and set(op_coverage) == set(CFG_ALLOWED_ERRORS), "cfg 操作正反例覆盖不全")

    msg_coverage = defaultdict(set)
    event_applied = set()
    set_staged = False
    for vector in vectors["messages"]:
        case = vector.get("name", vector["schema"])
        definition = vector["schema"]
        valid = vector.get("valid", True)
        payload = vector["payload"]
        validate(schemas, registry, "cfg", definition, payload, valid, case)
        require(len(compact(payload)) <= 1024, f"{case}: cfg 上行超包")
        if valid and definition == "keys_response":
            require(0 <= payload["data"]["page"] < payload["data"]["pages"],
                    f"{case}: 分页")
        if valid and definition == "set_response":
            set_staged |= payload["data"].get("staged") is True
        if valid and definition == "event" and "applied" in payload:
            event_applied.add(payload["applied"])
        msg_coverage[definition].add(valid)

    require(msg_coverage["event"] == {True, False}, "dev.cfg 事件正反例覆盖不全")
    require(event_applied == {True, False}, "dev.cfg applied 覆盖不全")
    require(set_staged, "cfg 暂存应答覆盖不全")
    require(True in msg_coverage["keys_response"] and True in msg_coverage["get_response"]
            and True in msg_coverage["set_response"], "cfg 应答消息覆盖不全")
    return len(vectors["cases"]) + len(vectors["messages"])


def main():
    schemas, registry = load_schemas()
    print(f"PASS {len(schemas)} Draft-07 Schema 及全部引用")
    vector_files = {path.stem: read_json(path) for path in sorted((MQTT / "vectors").glob("*.json"))}
    require(set(vector_files) == {"records", "operations", "messages"}, "向量文件清单有变化")

    records = check_records(vector_files["records"], schemas, registry)
    print(f"PASS {len(records)} 条二进制记录、{len(vector_files['records']['invalid'])} 个反例、JSON 往返、CRC32 与 Nav 0x61")
    check_wire_bounds(schemas, registry, records["f1-triangle"])
    print("PASS 255 点、类型 255 记录的线格式上限")
    operation_vectors = vector_files["operations"]
    operation_count = check_operations(operation_vectors, schemas, registry, records)
    print(f"PASS {operation_count} 个操作、{len(operation_vectors['cases'])} 个向量、分页重组")
    message_vectors = vector_files["messages"]
    check_messages(message_vectors, schemas, registry)
    print(f"PASS {len(message_vectors['cases'])} 个事件/在线状态/兼容消息向量")
    print(f"PASS {check_ca3(schemas, registry)} 个 CA3 扩展向量")
    print(f"PASS {check_v1_1(schemas, registry)} 个 v1.1 扩展向量")
    print(f"PASS {check_cfg(schemas, registry)} 个 G6 配置扩展向量")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, TypeError) as error:
        print(f"FAIL {error}", file=sys.stderr)
        sys.exit(1)
