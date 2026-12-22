# WP-FENCE-SRV S3 平台交接

公司平台以冻结的 MQTT 围栏协议 **v1.0.1** 为接口契约。线路信封仍为 `v:1`。按 WP-FENCE-SRV 任务卡 §4 交付以下材料，保留仓库相对路径。`server/fence-test/` 的服务、前端及内部运维材料留在项目仓库。

> 交给外部客户自建服务时，用独立的英文资料包 [mqtt-self-hosting](../mqtt-self-hosting/README.md)，在 `RTK_main/` 执行 `python3 -I tools/mqtt_kit/pack.py` 生成 zip（含 Schema 与向量，不含内部材料）。

## 交接清单

| 材料 | 用途 |
| --- | --- |
| [MQTT 围栏协议 v1.0.1](../../protocol/mqtt_fence_protocol.md) | 线路契约。版本历史见 §10，附录 A/B 提供 TypeScript 和语言无关伪代码，用于围栏二进制记录与 JSON 视图互转。 |
| [MQTT-API-REFERENCE.md](MQTT-API-REFERENCE.md) | 面向后端对接的精简通信接口手册（12 项基础 + 2 项 v1.1 + 3 项 CA3，共 17 项操作/事件 JSON 示例；另有 G6 `cfg.*` 3 项见 `docs/protocol/mqtt/cfg/README.md`）。 |
| [common.json](../../protocol/mqtt/schema/common.json)、[operations.json](../../protocol/mqtt/schema/operations.json)、[messages.json](../../protocol/mqtt/schema/messages.json) | Draft-07 共有类型、操作信封与请求/应答、事件和兼容消息定义。按 `$id` 注册，离线解析 `$ref`。 |
| [records.json](../../protocol/mqtt/vectors/records.json)、[operations.json](../../protocol/mqtt/vectors/operations.json)、[messages.json](../../protocol/mqtt/vectors/messages.json) | 编解码、CRC、分页、业务正反例、事件和旧版兼容向量。 |
| [check_spec.py](../../../tools/mqtt_spec_check/check_spec.py) | 核对 Schema 与向量，检查记录编解码和分页重组。 |
| [PLATFORM-GUIDE.md](PLATFORM-GUIDE.md) | 公司平台最小实现步骤。 |
| [CONFORMANCE-GUIDE.md](CONFORMANCE-GUIDE.md) | Spec 自检、双向一致性测试和验收判据。独立 conformance 运行包可按需随附。 |
| [KNOWN-LIMITATIONS.md](KNOWN-LIMITATIONS.md) | S2/F3b HIL 实测范围和后续验收项。 |
| [P2-software-handoff.md](../sw-2026-12-08/P2-software-handoff.md) | 现行对外交付手册（V3.1.2 修订版，替代已归档的 2026-12-04 `P2-software-handoff-V3.1.0.md`，取回：`git show 2e7790a^:RTK_main/docs/handoff/sw-2026-12-04/P2-software-handoff-V3.1.0.md`）。 |
| [GAPS-AND-TODO.md](GAPS-AND-TODO.md) | 平台侧无法修改的部分、同事待完善/新增项、TLS 1.2 预留接口与上线自检清单。 |

## 导出与干净环境自检

交付方从仓库根目录用已验收的 S3 提交导出，以下示例取当前 `HEAD`。

```sh
git archive --format=tar.gz --output=wp-fence-srv-s3.tar.gz HEAD \
  RTK_main/docs/handoff/wp-fence-srv \
  RTK_main/docs/frozen.sha256 \
  RTK_main/docs/protocol/mqtt_fence_protocol.md RTK_main/docs/protocol/mqtt \
  RTK_main/tools/mqtt_spec_check/check_spec.py \
  RTK_main/docs/reports/WP-FENCE-SRV-HIL.md RTK_main/docs/reports/F3b-HIL.md
```

接收方解包至空目录并进入解包根目录。使用 Python 3.10+，在隔离环境准备 `jsonschema>=4.18` 与 `referencing`。以下步骤用冻结清单核对交接包中的 7 项线路契约，再运行检查器。

```sh
(
  cd RTK_main || exit 1
  awk '$2 == "docs/protocol/mqtt_fence_protocol.md" || $2 ~ /^docs\/protocol\/mqtt\/(schema|vectors)\//' \
    docs/frozen.sha256 | sha256sum -c -
) && python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py
```

通过标准为 7 项散列均 `OK`，检查器退出码 `0` 且打印 **8** 组 `PASS`（覆盖基础 3 份 + `ca3.json` + `v1_1.json` + `cfg.json` 共 6 份 Draft-07 Schema 与全部向量）。在完整项目工作树中执行 `(cd RTK_main && sha256sum -c docs/frozen.sha256)` 校验完整冻结清单（共 167 项）。设备联调另按一致性指南执行。
