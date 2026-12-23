# BSS1 实施报告 — `s_app` 移回 `.bss` 与回归门禁

分支 / 代码提交：`fix/app-context-bss` `112e91d9`；基线：`main@a421ca91`

实施：agy `gemini-4-neon-high`（代码与测试）。其额度用尽后，由 Claude 完成代码审查、门禁复跑与本报告。

## 改动

- `ecb44a7b`：`StorageModule::cfg_ticket_` 与 `phone_json_ext_` 改为全零静态初值。扩展配置从未设置时，由 `phoneJsonServerExt()` 补版本号；落盘记录改用该访问器组装，避免只写过 v0 配置的设备存入版本 0 的记录而在重启后被拒收。NVS 格式与对外行为不变。
- `14ac62ee`：G3d（`check_size_budget.py`）新增 `app::s_app` 落段检查。不在 `.dram0.bss` 或符号缺失均失败，并列出非零字节的偏移与值。
- `112e91d9`：主机测试 `phone_http_v0_readback` 与 G3d 判定逻辑单测。

## 体积

修复前后各用相同的 sdkconfig 构建。

| 档位 | 项 | 修复前 | 修复后 | 变化 |
| --- | --- | ---: | ---: | ---: |
| DEV | `rtk_main.bin` | 1,780,416 B | 1,749,968 B | −30,448 B |
| DEV | `.dram0.data` | 58,660 B | 28,196 B | −30,464 B |
| DEV | `.dram0.bss` | 48,432 B | 78,896 B | +30,464 B |
| PRODUCTION | `rtk_main.bin` | 1,747,136 B | 1,717,072 B | −30,064 B |
| PRODUCTION | `.dram0.data` | 58,260 B | 28,164 B | −30,096 B |
| PRODUCTION | `.dram0.bss` | 48,400 B | 78,496 B | +30,096 B |

两档的静态 DRAM 总量均不变。

## 验证

新门禁在修复前构建上的输出（退出码 1）：

```text
DEV:        FAIL: 符号 _ZN3app5s_appE 位于 .dram0.data（30,464 B），期望 .dram0.bss；非零字节: +22388=0xFF, +22630=0x01
PRODUCTION: FAIL: 符号 _ZN3app5s_appE 位于 .dram0.data（30,096 B），期望 .dram0.bss；非零字节: +22388=0xFF, +22630=0x01
```

修复后：

```text
DEV:        Symbol _ZN3app5s_appE: .dram0.bss (30,464 B)  G3d PASS
PRODUCTION: Symbol _ZN3app5s_appE: .dram0.bss (30,096 B)  G3d PASS
```

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 全量门禁 `run_gates.sh --base origin/main --prefix bss` | PASS，72 passed、0 failed（含 G5b） | `builds/bss-logs/` |
| CI | PASS，4/4 | PR #32，`c90fadc8` |
| HIL | PASS，7/7 | [HIL-BSS1.md](HIL-BSS1.md) |

首轮全量门禁仅 G6b 失败，原因是任务卡引用的本报告当时尚未创建。

## 白名单与预算变更

无。

## 文档影响

- `README.md`：门禁说明已补充 G3d 的落段检查。
- `storage` 映射：无影响，仅改静态初值，NVS 格式与行为不变。

## 未完成与风险

- HIL 未覆盖项见 [HIL-BSS1.md](HIL-BSS1.md)。
- `s_ntrip`、`s_bearer`、`s_mqtt_group` 仍在 `.data`，合计约 3 KB，按任务卡不处理。
