#!/usr/bin/env python3
"""打包客户自建 MQTT 服务资料：docs/handoff/mqtt-self-hosting + 协议 Schema/向量。

Schema 与向量只从 docs/protocol/mqtt 取，不在交接目录另存副本，避免漂移。打包时去掉旧
ThingsBoard 兼容定义、手机帧校验字段和内部来源说明；残留非 ASCII 文字即失败。
只收 git 已跟踪的文件，本地生成的 .env、证书和数据库不会进包。

用法：python3 -I tools/mqtt_kit/pack.py [输出.zip]   默认 builds/mqtt-kit/p2-mqtt-self-hosting.zip
"""

import json
import re
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KIT = ROOT / "docs/handoff/mqtt-self-hosting"
MQTT = ROOT / "docs/protocol/mqtt"
TOP = "p2-mqtt-self-hosting"
# 包内路径 -> 源文件。
SPEC = {
    "common.json": "schema/common.json",
    "operations.json": "schema/operations.json",
    "messages.json": "schema/messages.json",
    "v1_1.json": "v1_1/v1_1.json",
    "cfg.json": "cfg/cfg.json",
    "ca3.json": "ca3/ca3.json",
    "vectors/records.json": "vectors/records.json",
    "vectors/operations.json": "vectors/operations.json",
    "vectors/messages.json": "vectors/messages.json",
    "vectors/v1_1.json": "v1_1/vectors.json",
    "vectors/cfg.json": "cfg/vectors.json",
    "vectors/ca3.json": "ca3/vectors.json",
}
INTERNAL_KEYS = {"source", "context", "nav_detail_hex", "nav_set_frame_crc", "nav_detail_frame_crc"}


def clean(name, value):
    if name == "messages.json":
        for key in [key for key in value["definitions"] if key.startswith("legacy.")]:
            del value["definitions"][key]
    if name == "vectors/messages.json":
        value["cases"] = [c for c in value["cases"] if not c["schema"].startswith("legacy.")]
    if name in ("vectors/records.json", "vectors/operations.json"):
        for cases in value.values():
            for case in cases:
                for key in INTERNAL_KEYS & case.keys():
                    del case[key]
    return value


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "builds/mqtt-kit" / f"{TOP}.zip"
    listed = subprocess.run(["git", "ls-files", "-z", "--", "."], cwd=KIT, check=True,
                            capture_output=True, text=True).stdout
    files = {name: (KIT / name).read_bytes() for name in listed.split("\0") if name}
    if "README.md" not in files:
        raise SystemExit(f"{KIT} 下没有 git 已跟踪的文件")
    for name, source in SPEC.items():
        value = clean(name, json.loads((MQTT / source).read_text(encoding="utf-8")))
        text = json.dumps(value, indent=2, ensure_ascii=False) + "\n"
        files[f"schemas/{name}"] = text.encode("utf-8")
    for name, data in files.items():
        found = re.search("[\u3400-\u9fff]+", data.decode("utf-8"))
        # 记录向量用中文名称覆盖 UTF-8 边界，属于协议数据。
        if found and name != "schemas/vectors/records.json":
            raise SystemExit(f"{name}: 残留中文 {found.group()}")
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()):
            info = zipfile.ZipInfo(f"{TOP}/{name}")
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o755 if name.endswith(".sh") else 0o644) << 16
            archive.writestr(info, data)
    print(f"{out} ({len(files)} files, {out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
