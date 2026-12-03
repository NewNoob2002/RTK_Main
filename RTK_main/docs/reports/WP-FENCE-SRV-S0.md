# WP-FENCE-SRV S0 交付报告

2026-12-03，经 Codex（`gpt-6.2-sol`）与 Architect 交叉审批修订后冻结并合入 `main`。协议状态：**已冻结（v1.0）**。

## 交付文件

- `docs/protocol/mqtt_fence_protocol.md`，v1.0 协议与编解码附录。
- `docs/protocol/mqtt/schema/{common,operations,messages}.json`，Draft-07 定义。
- `docs/protocol/mqtt/vectors/{operations,messages,records}.json`，协议和二进制向量。
- `tools/mqtt_spec_check/check_spec.py`，本地一致性检查。
- `docs/reports/WP-FENCE-SRV-S0.md`，本报告。

## 验证结果

| 项目 | 实际结果 |
| --- | --- |
| `git show hil/f1f2:RTK_main/docs/adr/ADR-0026-fence-store-multi-writer.md`、`FenceWire.cpp`、`FenceStore.cpp`、`FenceGeo.cpp` 和 `FenceCheck.cpp` | PASS。核对存储偏移、Nav 读回补点与清零、闭合点量化和固定 0x61 帧 CRC。 |
| `python -I RTK_main/tools/mqtt_spec_check/check_spec.py`（本机 Zephyr Python 3.12 虚拟环境，已安装 jsonschema） | PASS。3 个 Schema 和全部引用，12 个操作的 37 个向量，18 个事件及兼容向量，3 条二进制正例和 6 条反例。扩展 caps、255 点记录、分页重组、JSON 往返、CRC32 与 Nav 0x61 检查通过。 |
| `python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py`（默认 Python 3.14，缺少 jsonschema） | PASS。以状态 1 退出并明确提示缺少模块和 `uv run` 命令。 |
| `node /tmp/rtk-s0-ajv.cjs` 及线格式边界断言（本机 Ajv 8.20.0，严格模式） | PASS。编译所有 Schema 及定义，校验操作、事件、正向记录视图和线格式边界。独立计算分页空 `rec` 信封为 152 B。 |
| `node /tmp/rtk-s0-codec-review.ts`（从附录提取代码后实跑） | PASS。3 条记录和派生的 255 点记录往返匹配，含负零和 CRC，6 条反例均返回预期错误码。 |
| `sha256sum -c docs/frozen.sha256`（工程目录） | PASS。161 项全部匹配。 |
| `python3 -I tools/doc_check/doc_check.py --base HEAD`（工程目录）及协议文档相对链接核查 | PASS。改动的 C/C++ 函数为 0；相对链接均存在。 |
| EC600U VPS 接收上限与 F4 端到端验收 | 部分实测。[F1F2-HIL §2.4](F1F2-HIL.md) 已在 VPS 验证 EC600U 模组端可稳定接收 512／1024／1500 B（零断链）；F4 须在实现流式 HEX 解析后完成字节往返、峰值 RAM、批量原子持久化与告警 HIL。 |
| 规范交叉审批与冻结 | 2026-12-02 初稿复审（2 Medium / 1 Low）已清零；2026-12-03 冻结前交叉审批（Codex `gpt-6.2-sol` + Architect）提出 4 High / 5 Medium / 1 Low（能力协商守卫、事务设备侧会话边界、F1 遗留重复闭合点读回规范化、F1F2-HIL 1500 B 模组实测基线、Schema 与接收校验顺序、`fence.get` `msg:"ok"` 与首页 `if_ver:u32`、跨日界线说明、在线 `profile_rev` 遥测触发、broker 禁 retained 要求、`check_spec.py` 槽序/错误码断言），已全部消化并纳入 `docs/frozen.sha256` 冻结。 |

待审稿约定离线队列默认 TTL 5 分钟，事务 60 秒无进展失效，`fence.get` 以整记录 CRC 重组，v1.0 不启用基于 `ts` 的重放窗口。
