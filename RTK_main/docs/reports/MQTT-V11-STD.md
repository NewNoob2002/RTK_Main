# MQTT 标准模式清理与 v1.1 扩展实现报告

日期：2026-12-09
分支：`feat/mqtt-v11-std`（基于 `main` `c959f80`）

## 1. 变更摘要

1. **彻底移除 ThingsBoard (TB) 适配**
   - 删除 `mqtt.tb` 配置项（Registry、SettingsBackend、StorageModule、MqttSettings、ConfigCmds、NetDef、NetModule、NetCmds、MqttProto、MqttClient）。
   - 删除 `v1/devices/me/*` 主题订阅/遥测、TB RPC 信封兼容、`decodeGenAlarm`、`decodeWarning` 与 `autoTb`/`tbLearned` 持久化逻辑；固件仅使用标准 MQTT 主题 `p2/<SN>/*`（唯一订阅 `p2/<SN>/req` QoS 1）。
2. **显式 60 s Keep Alive**
   - 在 `MqttClient` 建链阶段增加 `Action::kKeepAlive`，固定下发 `AT+QMTCFG="keepalive",2,60`，避免 EC600U 默认 120 s 导致掉线感知过慢。
3. **可靠事件投递与离线缓存**
   - `FenceModule::MqttMailbox` 使用独立 8 槽紧凑报警环（`AlarmEntry`, 32 B/项）与独立变更槽（`ChangedEntry`, 24 B），在离线与重连期间保留最近 8 条 `fence.alarm` 事件；满环覆盖最旧条目。
   - `snapshotMqtt` 仅 peek 不出队；仅在收到 QoS 1 PUBACK 后经 `ackAlarmMqtt(seq)` / `ackMqtt(ver)` 清除对应事件。
   - `Action::kBoot` 仅在 PUBACK 成功后置 `bootSent_ = true`。
4. **身份字段扩展至 63 B + NVS 平滑迁移**
   - `kMqttIdentityMaxBytes`、`mqtt::kIdentityBytes` 扩至 63 B（含 NUL 64 B）。
   - `MqttSettings.cpp` 将 `mqtt_v1` 二进制记录从 166 B 扩至 262 B，启动读取自动兼容旧版 166 B 记录（并忽略已废弃的 `kTbFlag` bit 2）。
   - `AtEngine` 保持 `kCmdBytes = 128` 槽位不变，新增 `borrowedText`（上限 `kMaxBorrowedCmdBytes = 224`），`Action::kConnect` 借用空闲 TX 缓冲提交最长 206 B 的 `AT+QMTCONN`，避免扩大 3 槽队列静态 RAM。
   - 蓝牙 `0x33` 查询对超过 16 B 的 `client_id`/`user` 返回全零，与 `mqtt.host` 规则一致。
   - `MqttClient` 以 64 位 FNV-1a 摘要替代成员副本并复用栈上遥测主题缓冲，确保 `NetBlock + FenceModule` 严格满足 `NetBlock.hpp:28` 原有静态内存预算（未放宽）。
5. **向后兼容的 MQTT v1.1 协议扩展（冻结文件零改动）**
   - 新增结构化遥测主题 `p2/<SN>/telemetry`（QoS 0）：`v, fix, alarm, set_ver, profile_rev` 及可选 `net_rtk, lat, lon, alt_m, sats, soc, charging, csq, gga`。
   - `dev.status` 新增可选运维字段：`soc, charging, csq, uptime_s, net_rtk, remote_alarm`。
   - 新增操作 `alarm.profile.list`（单 RTT 返回全部 16 项档案，载荷 < 1024 B）。
   - 新增操作 `alarm.remote`（`args:{active:0|1}` → `data:{active:0|1}`，接入 8 槽幂等缓存，驱动 `ServerWarning`）。
   - `dev.caps.ops` 完整声明 17 个操作（12 基础 + 2 v1.1 + 3 CA3）。
6. **协议规范、校验器、客户对接文档与 WebUI 同步**
   - 新增 `docs/protocol/mqtt/v1_1/{README.md,v1_1.json,vectors.json}`（25 条正/反例向量），并集成进 `tools/mqtt_spec_check/check_spec.py`。
   - 统一更新 `docs/handoff/sw-2026-12-08/P2-software-handoff.md`、`docs/handoff/wp-fence-srv/{MQTT-API-REFERENCE,PLATFORM-GUIDE,GAPS-AND-TODO}.md` 与 `docs/web/ws-protocol.md`（同步修正已过时的 CA3 说明）。
   - 更新 `main/web/app/src/schema/settings.ts` 及单测 `tests/unit/{settings,p4b-pages}.test.ts`（`mqtt.client_id`/`mqtt.user` 上限 63 B）。

## 2. 修改与新增文件清单

- **固件核心**：
  - `components/cellular/include/cellular/AtEngine.hpp`, `components/cellular/src/AtEngine.cpp`
  - `components/settings/include/settings/MqttKeys.hpp`, `components/settings/src/Registry.cpp`
  - `main/app/SettingsBackend.cpp`, `main/def/NetDef.hpp`, `main/def/StorageDef.hpp`
  - `main/modules/bt_link/BtLinkModule.cpp`
  - `main/modules/fence/FenceModule.hpp`, `main/modules/fence/FenceModule.cpp`
  - `main/modules/net/MqttClient.hpp`, `main/modules/net/MqttClient.cpp`
  - `main/modules/net/MqttFence.hpp`, `main/modules/net/MqttFence.cpp`
  - `main/modules/net/MqttProto.hpp`, `main/modules/net/MqttProto.cpp`
  - `main/modules/net/NetCmds.cpp`, `main/modules/net/NetModule.hpp`, `main/modules/net/NetModule.cpp`
  - `main/modules/storage/ConfigCmds.cpp`, `main/modules/storage/MqttSettings.cpp`, `main/modules/storage/StorageModule.hpp`, `main/modules/storage/StorageModule.cpp`
- **测试与校验器**：
  - `test/cellular/TestMqtt.cpp`, `test/settings/TestSettingsRegistry.cpp`, `test/settings/TestSettingsService.cpp`
  - `tools/main_host_check/FenceCheck.cpp`, `tools/main_host_check/MainHostCheck.cpp`, `tools/main_host_check/NetLogicCheck.cpp`, `tools/main_host_check/WebServerCheck.cpp`
  - `tools/mqtt_spec_check/check_spec.py`
- **WebUI 源码、单测与内嵌产物**：
  - `main/web/app/src/schema/settings.ts`, `main/web/app/tests/unit/settings.test.ts`, `main/web/app/tests/unit/p4b-pages.test.ts`
  - `main/web/ui/app.js`, `main/web/ui/index.html.gz`（77,947 B / 98,304 B 预算内）
- **规范与文档**：
  - 新增：`docs/protocol/mqtt/v1_1/README.md`, `docs/protocol/mqtt/v1_1/v1_1.json`, `docs/protocol/mqtt/v1_1/vectors.json`
  - 更新：`docs/handoff/sw-2026-12-08/P2-software-handoff.md`, `docs/handoff/wp-fence-srv/MQTT-API-REFERENCE.md`, `docs/handoff/wp-fence-srv/PLATFORM-GUIDE.md`, `docs/handoff/wp-fence-srv/GAPS-AND-TODO.md`, `docs/web/ws-protocol.md`

## 3. 验证结果

| 项目 | 命令 | 结果 | 备注 |
|---|---|---|---|
| ESP-IDF 主构建 | `idf.py -B builds/mqtt-v11-idf -DSDKCONFIG="$PWD/builds/mqtt-v11-idf/sdkconfig" build` | **PASS** | 0 warnings；`rtk_main.bin` = `0x1a7ee0` B（剩余 12%）；`NetBlock.hpp:28` 通过 |
| ESP-IDF 体积统计 | `idf.py -B builds/mqtt-v11-idf ... size` | **PASS** | DRAM 101921/124580 B (81.81%)，IRAM 115399/131072 B (88.04%) |
| ESP-IDF Trace-Off 构建 | `idf.py -B builds/mqtt-v11-trace-off ... (CONFIG_RTK_TRACE_ENABLE=n) build` | **PASS** | 0 warnings；`rtk_main.bin` = `0x1a3510` B（剩余 13%） |
| 堆/异常门禁 G7b | `python3 -I tools/g7b_check/g7b_check.py --build builds/mqtt-v11-idf` | **PASS** | 0 新增堆符号，0 `__cxa_guard`，6/6 白名单 ELF 符号 |
| sdkconfig 新鲜度 | `python3 -I tools/ci/check_sdkconfig_fresh.py --sdkconfig builds/mqtt-v11-idf/sdkconfig` | **PASS** | 66 项 defaults 已吸收 |
| 冻结文件完整性 | `sha256sum -c --quiet docs/frozen.sha256` | **PASS** | 0 个冻结文件被修改 |
| MQTT 协议与向量检查 | `/home/gtc/zephyrproject/.venv/bin/python3 -I tools/mqtt_spec_check/check_spec.py` | **PASS** | 5 Draft-07 Schema、12 基础操作、10 CA3、25 v1.1 向量全通过 |
| Cellular 单测（普通 + ASan/UBSan） | `ctest --test-dir builds/mqtt-v11-cellular` & `builds/mqtt-v11-cellular-asan` | **PASS** | 6/6 + 6/6（含 29 项 MQTT 专项用例，含 `testRemoteAlarmFlag` 与 2 s 退避重传） |
| Settings 单测（普通 + ASan/UBSan） | `ctest --test-dir builds/mqtt-v11-settings` & `builds/mqtt-v11-settings-asan` | **PASS** | 2/2 + 2/2 |
| Main Host Check（普通 + ASan/UBSan） | `ctest --test-dir builds/mqtt-v11-main` & `builds/mqtt-v11-main_host_check-asan` | **PASS** | 259/259 + 259/259（含 `testPositionRange` 经纬度边界守卫） |
| 代码格式与 Diff 检查 | `clang-format --style=file --dry-run --Werror` & `git diff --check` | **PASS** | 全部改动 C++ 文件合规，无尾随空格 |
| WebUI 类型检查、打包、单测与前端门禁 | `npm run typecheck && npm run test && npm run build:ui && npm run lint && npm run lint:css && npm run check:cycles && npm run check:contrast && npm run check:dist && npm run check:fm` | **PASS** | 21/21 文件、194/194 用例全过；`index.html.gz` 77,947 B / 98,304 B；独立构建与 `main/web/ui` 逐字节一致 |
| Doxygen/复杂度门禁 `doc_check.py` | `python3 -I tools/doc_check/doc_check.py --base HEAD` | **PASS** | 改动函数 65 个，不合格 0 个（已安装 `lizard 1.26.1` 至 `~/.local/bin` 与 `uv` 缓存） |
| 实机 HIL 验证 | — | **NOT_RUN** | 未烧录硬件（遵循不操作串口与设备约束） |

## 4. 实机联调待确认项

1. EC600U 在 `AT+QMTCFG="keepalive",2,60` 下的实际心跳周期与断网检测耗时。
2. 63 B `client_id` / `user` / `pass` 组合（206 B `AT+QMTCONN`）在真实模组上的握手与重连。
3. 断网期间连续触发多次围栏进出后，重连补发 8 条以内 `fence.alarm` 及 QoS 1 PUBACK 确认。
4. `p2/<SN>/telemetry` 结构化载荷与 `alarm.profile.list` / `alarm.remote` 真机往返。
