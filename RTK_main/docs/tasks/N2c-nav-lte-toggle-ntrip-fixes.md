# N2c — Nav LTE 开关/鉴权 + 0x11/0x12 HIL 缺陷修复

- 分支/工作树：继续在 `feat/n2-ntrip`（`../RTK_Main-n2`），基线 = 本卡提交（父提交 835058c，N2b 门禁 45/45 已过）。N2/N2b/N2c 一起 HIL 后再合入 main。
- 门禁：`tools/ci/run_gates.sh --prefix n2c --base 60b2218`（先 `. ~/esp/esp-idf/export.sh`，Python env `~/.espressif/python_env/idf6.1_py3.14_env`）。
- 报告：`docs/reports/N2c-nav-lte-toggle.md`；完成时最后一行单独输出 `N2C-FINISHED`。
- 冻结文件（`docs/frozen.sha256`）只允许追加；不要改 `frozen.sha256`，由我重算。不改 ADR、不改 PROGRESS。

## 背景（2026-11-27 HIL，固件 835058c，Nav 经 adb 实测）

### Nav LTE 页实际流程
- Status=on 时输入框只读；点 **Reconfigure** → 弹窗 “LTE must be disabled before reconfiguration” → 确认后 Nav 发 0x09 SET `[92]=0`，随后重新查询，**须回 `[92]=0`（Status off）页面才可编辑**。
- 编辑后点 Next → 弹窗 “Enable LTE and continue to the next step?” → 确认后发 0x09 SET `[92]=1` + APN/用户名/密码/鉴权。
- 查询回报 SIM 不可用时，Nav 弹 “SIM unavailable … LTE will not be changed; continue to the Ntrip settings?”，不发 SET，直接进 NTRIP 页。

### 抓包确认的 0x09 SET 字段（96 B，DEV 日志 `phone 0x09 SET`）
| Nav Authentication | `[89]` | `[92]` |
|---|---|---|
| NONE | 0 | 1 |
| PAP | 1 | 1 |
| CHAP | 2 | 1 |
| PAP_CHAP | 3 | 1 |
`[89]` 取值与 Quectel `AT+QICSGP` 的 `<authentication>` 参数一致（0 无/1 PAP/2 CHAP/3 PAP或CHAP）。

### 缺陷
1. N2b 忽略 0x09 SET `[92]`，查询仍回 `[92]=1` → Reconfigure 后页面永远只读。
2. 鉴权未保存/回报：选 PAP 保存后再进页面显示 NONE（查询 `[89]` 恒 0）。
3. 0x12 查询 IP 栏为空：`components/cellular/src/NtripTypes.cpp:231` `encodeNtripPhoneConfig` 对 IPv4 主机只写 `[40..43]`，域名字段 `[8..39]` 留空；Nav 的 “IP address or domain”（`serverDomainInput`）只读域名字段。旧固件（`P2_V3.1_IDF/main/user_src/user_bt_message.c:317-345`）两字段原样回填。
4. 0x11 “No sources returned”：
   - a) **远端关闭时丢弃未读数据**：caster 发完 6.8 KB 源表（63 个 STR，含 `Office`）后立即 FIN；模块上报 `+QIURC: "closed",0`，`components/cellular/src/LinkFsm.cpp:1861` 直接 `connLost`，模块缓冲中尚未 `AT+QIRD` 的数据丢失（设备侧 requesting→table→idle 仅 3–20 ms，PC 用同一请求可收全表）。Quectel 要求收到 closed 后先 QIRD 读空，再 QICLOSE。**此根因为代码 + 时序推断，请先用主机测试/日志确认**。
   - b) `main/modules/bt_link/BtLinkModule.cpp:344` `onNtripMounts` 触发拉表后**立即回当前缓存**（首次为空）。旧固件拉完才回。
   - c) `NetModule::logNtripStatus` 按轮采样，`tableActive && error` 时 `stopNtrip()` 抹掉错误，日志只显示 `table->idle error=--`，看不到真实错误。

## 用户已定（2026-11-27）
- **出厂（NVS 无 `net.enable`）默认关**：模块不上电、不拨号轮询。
- **0x09 `[92]` 运行期生效，无需重启**：
  - `[92]=0`：立即关闭 NTRIP/所有槽位、去激活、模块断电；持久化 `net.enable=0`。
  - `[92]=1`：APN/用户名/密码/鉴权先保存，SET 立即回 `01 01`；随后上电拨号。**首次拨号成功（PDP up/Ready）后才持久化 `net.enable=1`**；一直失败（无卡/APN 错）则按现有退避重试但不写 `net.enable`，重启后仍为关。
  - 开机：`net.enable=1` 才上电拨号，否则不上电。网页/控制台改 `net.enable` 也改为运行期生效（与 0x09 同一路径），不再 `restartPending`。
- **4G 运行时内存开机常驻预留**（约 3.8 KB，4G 关的板子也占；启动空闲堆约 45→41 KB 可接受）。运行期仍无堆分配。
- Nav 首页等处 4G 状态的主动查询由 App 同事另行处理，本卡不做。

## 范围
1. **运行期启停**：NetModule 运行时块开机常驻分配；kNet 支持 enable↔disable 转换（disable：关槽位、`AT+QIDEACT`、断电；enable：上电走现有 FSM）。`net.enable=0` 时 0x09 查询 SIM/PDP/CSQ 回 0，`[92]=0`。
2. **0x09 SET `[92]`**：按上面语义处理；`[92]=0` 的 SET 不要求 APN 等字段有效，也不得清空已存 APN/鉴权。“首次成功才保存 enable=1” 需有明确状态（如“待确认启用”），掉电/重启时丢弃未确认启用。
3. **鉴权 `[89]`**：新增设置键（如 `net.auth`，0–3，默认 0 或按现有“用户名非空→PAP”迁移策略，报告说明），0x09 SET 保存、查询回 `[89]`；`AT+QICSGP` 使用该值；网页/控制台可读写（若成本过高至少控制台）。变更走 N2b 的运行期重拨。
4. **0x12 查询**：主机文本始终写入域名字段 `[8..39]`；IPv4 时同时写 `[40..43]`（保持兼容）。
5. **0x11 拉表**：
   - 修 a)：closed URC 时若连接仍有未读数据（或总是）先 QIRD 读空再上报关闭；NtripClient 在收到 `ENDSOURCETABLE` 前被关闭仍按 kLink 失败。主机测试覆盖“closed URC 先于剩余数据被读出”的序列。
   - 修 b)：0x11 改为延迟应答——触发拉表，完成（成功/失败/超时，上限按现有 NTRIP 超时，报告给出数值）后回结果；复用 0x12/0x09 的 deferred 应答机制。拉表期间重复 0x11 不重复触发。
   - 修 c)：NTRIP 错误在 stop 前记录到日志（单词形式），拉表结束打印挂载点数量，如 `ntrip: table done mounts=63` / `ntrip: table failed error=link`。
6. **文档**：`docs/protocol/phone_protocol.md` 追加 0x09 `[89]`/`[92]` 运行期语义、0x11 延迟应答、0x12 域名字段回填（只追加）。

## 不做
- 不改 0x11 共用槽 0 的方式；不做 Flash 优化；不做 App 侧修改。

## 约束
- 运行期无堆；除 4G 运行时常驻预留外，DRAM 增量 ≤ 512 B，IRAM 0；Flash 增量报告即可。
- kNet 不忙等，AT 序列 tick 推进；ADR-0018 单写者：设置由 StorageModule 持久化，kNet 只读快照执行 AT；“拨号成功后持久化 enable” 由 kNet 发事件、StorageModule 写入。
- 密码不得出现在日志、控制台读回、0x09/0x12 查询中。

## 验收
- 门禁全绿（G1 除我重算前的冻结追加外）；新增主机测试在 835058c 上失败：0x09 `[92]=0/1` 运行期启停与持久化时机（成功后写、失败不写、重启丢弃未确认）、`[89]` 保存/回报/QICSGP 参数、出厂默认关不上电、0x12 IPv4 时域名字段回填、closed URC 后读空剩余数据并完成拉表、0x11 延迟应答（成功/失败/超时/重复请求）、NTRIP 错误日志可见。
- 报告：资源前后（`idf.py size`，含启动空闲堆变化估算）、偏离、待裁决、HIL 步骤。
- HIL（由我执行，串口 `/dev/ttyACM1`，手机 adb）：Reconfigure → 页面可编辑 → 选 PAP 保存后回显 PAP；Status off↔on 无需重启；NTRIP 页 IP 栏显示 `47.103.96.216`；首次刷新即列出含 `Office` 的挂载点；选 `Office` 进入 Streaming 且 RTCM 进 GNSS；`freset` 后开机 4G 不上电。
