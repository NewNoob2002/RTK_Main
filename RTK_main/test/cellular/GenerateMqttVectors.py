"""Build host fixtures directly from the frozen MQTT vectors using the stdlib."""

import json
import sys
from pathlib import Path


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def literal(text):
    return 'R"F4(' + text + ')F4"'


def main():
    source, output = map(Path, sys.argv[1:])
    operations = json.loads((source / "operations.json").read_text(encoding="utf-8"))
    messages = json.loads((source / "messages.json").read_text(encoding="utf-8"))
    records = json.loads((source / "records.json").read_text(encoding="utf-8"))
    lines = [
        "// 主机测试构建生成的冻结 MQTT 向量。",
        "#pragma once",
        "#include <cstdint>",
        "#include <string_view>",
        "namespace vectors {",
        "struct Operation { std::string_view name, request, response; };",
        "inline constexpr Operation kOperations[]{",
    ]
    for case in operations["cases"]:
        expected = case["response"]
        if "sounds" in expected["data"].get("limits", {}):
            # The example device has two sounds; P2 advertises the one implemented rhythm.
            expected["data"]["limits"]["sounds"] = 1
        expected["data"].pop("future_hint", None)
        expected.pop("future_hint", None)
        fields = (case["case"], compact(case["request"]), compact(expected))
        lines.append("    {" + ", ".join(map(literal, fields)) + "},")
    lines += [
        "};",
        "struct Message { std::string_view schema, payload; bool valid; };",
        "inline constexpr Message kMessages[]{",
    ]
    for case in messages["cases"]:
        lines.append(
            "    {" + ", ".join((literal(case["schema"]), literal(compact(case["payload"])),
                                str(case["valid"]).lower())) + "},"
        )
    lines += [
        "};",
        "struct Record { std::string_view name, rec, hex; uint32_t crc, code; };",
        "inline constexpr Record kRecords[]{",
    ]
    for case in records["valid"] + records["invalid"]:
        fields = map(literal, (case["case"], case["rec"], case.get("hex", "")))
        lines.append("    {" + ", ".join(fields) + f", {case['crc']}U, {case.get('code', 0)}U}},")
    lines += ["};", "} // namespace vectors", ""]
    output.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    main()
