# 任务卡 G6 — MQTT 远程配置 `cfg.*` 落地（ADR-0030）

设计依据：[ADR-0030](../adr/ADR-0030-mqtt-remote-config.md)（以其为准，本卡只定分工、顺序与验收）。开放范围见 [REQ-GAP-STATUS §5](../requirements/REQ-GAP-STATUS.md)。

## 0. 分支与流程

- 集成分支 `feat/g6-remote-config`（基于 `main` `b0eed8e`）。每张子卡在自己的工作树/分支完成，验收通过后由架构师（Claude）合入集成分支；全部子卡与 HIL 通过后再由用户决定合入 `main`。
- 顺序：**G6-1** → （**G6-2** ∥ **G6-4**）→ **G6-3** → **G6-5**（HIL）。
- 本卡授权执行者：在本子卡分支上 `git commit`（不得 push、不得改其它分支）；运行主机检查与全量门禁。**未授权**：`idf.py flash/monitor/erase-flash`、连接串口/HIL、引入第三方库、修改冻结文件（`docs/frozen.sha256`）、修改 `../ExternalSpeak`。
- 门禁环境：`export IDF_PATH=$HOME/esp/esp-idf-v6.1 IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env`，然后 `tools/ci/run_gates.sh`（全量）。报告逐项 `PASS/FAIL/NOT_RUN/BLOCKED`，`NOT_RUN` 照写。
- 遵守 `AGENTS.md`：kNet/链路任务每轮路径零堆；NVS 只新增键（改名/删除须写迁移）；KeyId 已发布数值不得移动，只能追加。

## G6-1 设置层：白名单、新键、`cfg_rev`

目标：设置服务层面完成 ADR-0030 §2/§6 的数据与权限，不涉及 MQTT 线路。

1. `KeySpec`（`components/settings/include/settings/Registry.hpp`）增加两项编译期元数据：
   - `CfgGroup group`：`kNone/kNtrip/kGnss/kReport/kNetLost/kSpk/kBearer`；
   - `MqttMode mqtt`：`kNone`（不开放）/`kRw`/`kStaged`（承载组两段提交）/`kRo`。
   按 ADR-0030 §2 表逐键填写；`access::kMqtt` 位与 `mqtt != kNone && mqtt != kRo` 保持一致（写权限），`kRo` 只允许 MQTT 读。加静态断言/主机测试保证二者一致。
2. 新键（KeyId 追加，不得移动已发布编号；参考 `NtripKeys.hpp`/`MqttKeys.hpp` 的追加方式）：
   - `ind.netlost.enable`（bool）、`ind.netlost.threshold_s`（10–3600）、`ind.netlost.beep`（bool）、`ind.netlost.mask`（1–7），`access = kStandardAll | kMqtt`，值域与 `main/def/NetLostConfig.hpp` `valid()` 一致，持久化复用 `StorageModule::saveNetLost` 与现有 `kNetLostKey` 记录（不新建记录格式）。
   - `spk.volume`、`spk.mute_s`、`spk.delay_s`、`spk.lost_volume`、`spk.lost_tone`、`spk.led`、`spk.vibrate`，`access = kLocalOnly | kMqtt`，值域取 `spk_params_t`/`DevProtoAlarmV2` 现有校验，持久化复用 `StorageModule::saveSpeaker`；喇叭在线时同步下发 v2 参数帧（复用手机路径 `BtLinkCmds` 的现有下发函数）。
   - 同组多字段写入必须一次落盘（同一记录整写），不允许半写。
3. 访问位修改：`ntrip.tls` 由 `kLocalOnly` 改为 `kStandardAll | kMqtt`；`mqtt.tls` 保持 `kStandardAll` 并加 `kMqtt`（staged）。网页/手机现有协议若因此新增可写键，同步更新 `docs/web/` 与相关前端常量（仅数据表，不做 UI）。
4. `cfg_rev`：u32，持久化（按 ADR-0029 选择命名空间，写明理由），**白名单键**任何来源提交成功后 +1；值未变化的写不增加。提供只读访问接口与"变更通知"钩子（供 G6-2 发 `dev.cfg`，本卡只需留接口和主机测试，记录 `group` 与 `src`=`mqtt/web/phone/console`）。
5. 控制台 `ind netlost set`（`main/modules/indicator/IndicatorCmds.cpp`）改为经设置服务提交（`Caller::kConsole`），行为与输出保持兼容。
6. 配对策略（`main/def/PairPolicy.hpp`）**不得**新增任何写入口。MQTT 只读的 `pair.phone_confirm`、`pair.factory_bypass` 留到 G6-2 以虚拟只读键实现，本卡不进注册表。

验收：
- 主机测试：每个新键 × `Caller{console,web,phone,mqtt}` × 合法/越界值的权限与校验矩阵；`group`/`mqtt` 元数据与 ADR-0030 §2 表一一对应（表驱动测试）；`cfg_rev` 递增/不变/掉电保持；netlost 与 spk 组整记录原子写；控制台命令回归。
- `tools/ci/run_gates.sh` 全量 PASS；ASan/UBSan 主机检查 PASS；零新增告警；Flash/DRAM 增量写入报告。

## G6-2 MQTT 协议：`cfg.keys/get/set` 与 `dev.cfg`（依赖 G6-1）

1. `main/modules/net/MqttProto.*` 增加三个操作（ADR-0030 §3），在 `dev.caps.ops` 宣告；解析/编码遵守 1500 B 下行、1024 B 上行、单在途与请求 ID 重放缓存。`cfg.keys` 分页使每页上行 ≤1024 B。
2. 执行顺序：白名单 → `mqtt` 模式 → 类型/范围 → 组合约束；任一失败整单拒绝。一单只允许同一 `group`；结果码按 ADR-0030 §3（含新码 `67 CFG_APPLY_FAIL`）。
3. 写操作仅在 `secure==true`（TLS 已校验证书）会话接受；明文会话 `cfg.keys/get` 正常，`cfg.set` 回 `7 NOT_AUTHORIZED`。
4. `if_rev` 冲突回 `9`；同值写不增 `cfg_rev`。`mqtt.tls`/`ntrip.tls` 切换必须同单带对应 `host` 与 `port`，否则 `1 BAD_REQUEST`。
5. 本卡 `bearer` 组一律回 `2 UNSUPPORTED`（`data={group:"bearer"}`），`cfg.keys` 中其 `mode` 报 `staged`，等 G6-3 打开。
6. 设置提交在 kNet 之外执行（沿用 CA3 的有界交接，不让 kNet 等待持久化）；`dev.cfg` 事件 QoS 1 非保留，任意来源白名单键变更都发。
7. 虚拟只读键 `pair.phone_confirm`、`pair.factory_bypass` 在 `cfg.get` 返回，不进注册表、无写路径。
8. 规格：新增 `docs/protocol/mqtt/cfg/`（`cfg.json` Schema + `vectors.json`，格式参照 `docs/protocol/mqtt/ca3/`），接入 `tools/mqtt_spec_check/check_spec.py`。

验收：主机测试覆盖 ADR-0030 §验收 1 的全部条目（白名单×模式矩阵、跨组、原子、`if_rev`、TLS 缺 host/port、明文会话只读、重放缓存、1500/1501 B、分页 ≤1024 B）；旧客户端兼容（旧操作与 `dev.caps` 不变）；`check_spec.py` PASS；全量门禁 PASS。

## G6-3 承载组两段提交（依赖 G6-2）

1. 从 CA3（`MqttClient` `settleCa/pollCaSettlement`、`NetModule` CA 绑定）抽出通用"暂存→旧链路 QoS1 应答→60 s 试连→提交/回滚"状态机，CA3 改为复用，行为与现有 CA3 主机测试保持一致（不得削弱）。
2. `bearer` 组（`net.apn/user/pass/auth`、`mqtt.host/port/user/pass/client_id/tls`）走 ADR-0030 §5：候选记录 `net/cfg_new`、`mqtt/cfg_new`（新键），上电清候选；试连期间本地与远程对承载组和 MQTT CA 写入回 `5 BUSY`。
3. 失败原因 `pdp/tls/mqtt/timeout/storage/aborted`，经 `dev.cfg` `applied=false` 上报。

验收：主机测试覆盖成功提交、错误 broker 回滚、超时边界、应答发布失败、提交写失败、掉电（暂存后/提交后）、并发本地写 BUSY、迟到完成代次核对；CA3 原有测试全绿；全量门禁 PASS。

## G6-4 本地入口：WebUI 断网告警卡片（依赖 G6-1，可与 G6-2 并行）

1. WebUI 系统设置页新增"断网告警"卡片：开关、阈值（秒，10–3600）、蜂鸣开关、PDP/NTRIP/MQTT 三个勾选框（至少选一个）。沿用 MD3 现有组件与保存状态（`main/web/app/src/ui/components/display.ts` `SaveStatus`），中英文文案齐全。
2. `ntrip.tls` 网页可写后的现有 NTRIP 页面开关行为核对（若页面已有开关只需放开，没有则不新增 UI）。
3. 更新 `docs/web/` 协议说明；补前端单元测试与现有 E2E 断言。

验收：前端 `npm` 单元测试与 E2E 通过；WebUI 打包体积增量写入报告；全量门禁 PASS。

## G6-5 HIL（架构师执行，需用户授权上板）

按 ADR-0030 §验收 3：`ntrip` 组远程切换 caster 并恢复串流；`netlost` 远程改阈值后 B8 复测；承载组错误 broker 60 s 内回滚、正确地址提交；TLS→明文 broker 切换后写拒绝、读正常；网页修改断网告警生效。

### G6-5 结果（2026-12-16，P2 v1.41 整机 SN 1825L0001，Wi-Fi OTA）

| 项 | 结果 |
|---|---|
| ntrip 远程切挂载点 RTK_TEST ↔ Office | PASS：applied，dev.cfg group=ntrip，恢复 streaming |
| netlost 远程阈值 10 s + B8 | PASS：断网 9.5 s 触发 net-lost，恢复 10.5 s 清除 |
| 承载组错误 broker（192.0.2.1） | PASS（修复后）：staged 应答，26 s 回滚，dev.cfg applied=false reason=tls |
| TLS→明文 broker 提交 | PASS（修复后）：dev.cfg applied=true；明文会话 cfg.set → 7 NOT_AUTHORIZED，cfg.get 正常；本地 console 恢复 TLS |
| 网页修改断网告警 | PASS：WS set 阈值 10 s/蜂鸣 ack ok，console 回读一致，B8 9.5 s 触发 |

发现并修复：① kLink 栈溢出（stageBearer 帧 1184 B）→ 承载组大对象移静态草稿区，setMqttGroupCmd/saveTo 同理；② kNet 栈溢出（TLS→明文试连峰值 3200 B > 3072 B）→ kNetStackBytes 恢复 4096。修复后峰值余栈 link 720 B、net 896 B。
备注：不可达 broker 的回滚 reason 为 `tls`（TLS 握手阶段失败），符合当前映射。

复审修复后回归（2026-12-16，固件 `4aa3dca`，Wi-Fi OTA）：错误 broker 192.0.2.1 暂存→21 s 回滚，dev.cfg applied=false reason=tls，cfg_rev 不变；TLS→明文提交 applied=true（cfg_rev+1），明文会话 cfg.set → 7、cfg.get 正常；APN+MQTT 双记录同单提交 applied=true，重启后两条正式记录保持、cfg_rev 未重复前滚（提交标记已清除）；本地 console 恢复 ctnet/8883/TLS。峰值余栈 link 576 B、net 912 B。试连期 BUSY 探测因提交过快（约 3 s）未命中窗口，由主机检查覆盖。

二轮复审加固（2026-12-16，`e1f6ae4`）：加固 `mqtt/cfg_cmt` 双写提交标记解析与回滚路径、补齐 `kIo` GNSS `if_rev` 复核防 TOCTOU，并同步更新 `docs/protocol/mqtt/cfg/vectors.json` 的 `gnss.out.*` 向量（`check_spec.py` 8/8 组 PASS）。
