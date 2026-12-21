# 任务卡 SPK3 — 外置喇叭产品信息（SN / PN / 硬件版本）：fctry 分区、上位机产测、P2 与 Nav 显示

状态：待执行（方案由用户 2026-12-21 确认）
分支：
- 固件：`feat/spk-factory-ident`（基线 = SPK1 `t3/implement-speaker-status-query` + SPK2 `t3/implement-spk2-audio-prompts` 合并，`8b89e64a`）。
- 上位机：DeviceTool 仓库新分支 `feat/extspeaker-provision`，从 `origin/master` 拉出。

## 目标

ExternalSpeak 支持写入并显示产品信息（SN、PN、硬件版本）：

1. 存在独立的 `fctry` NVS 分区，恢复出厂、解绑、`CONFIG_RESET`、擦用户 NVS 都不影响它。
2. 上位机（DeviceTool）新增 ExtSpeaker 的“产测”能力：只读展示加一次性写入。语义参照 SLAM/USBHost 的 FWUP `PRODUCT_CONFIG` 方案。
3. P2 通过扩展后的 0xB1 HELLO 拿到 PN 与硬件版本，SN 仍走 HELLO 的 `serial` 字段；Nav 0x45、网页 `status.spk`、控制台都显示这三项。

## 授权

- 跨工程：授权修改 `ExternalSpeak/`（`main/`、`test/host/`、`CMakeLists.txt`、`sdkconfig.defaults`、新增 `partitions.csv`，flash 大小改为 8 MB）。
- RTK_main：授权修改 `main/`（bt_link、def、web、`main/web/app` 及其生成的 `main/web/ui`）、`tools/main_host_check/`、`test/services/`、`components/link_core/services/PhoneCompatService.cpp` 与 `private_include/PhoneCompatService.hpp`，以及文档。
- **冻结文件**：授权修改 `RTK_main/docs/protocol/phone_protocol.md`（只限 0x45 v2 一节与 §5 表格行），并同步更新 `docs/frozen.sha256` 中该文件的哈希；提交说明写明“用户 2026-12-21 授权（SPK3 0x45 显示产品信息）”。其他冻结文件，包括 `DevProtoAlarmV2.h`，一律不改：HELLO 扩展字段在两端都用原始载荷读写。
- 协议：授权修改 `RTK_main/docs/protocol/alarm_protocol.md`（0xB1 扩展），两端同一提交系列完成。
- 上位机：授权在 DeviceTool 仓库建分支 `feat/extspeaker-provision` 并在其上提交；**不 push、不开 PR**。
- 上板、串口、烧录、擦片：未授权（HIL 另行申请）。版本号、预算阈值、白名单、第三方依赖：未授权。

## 设计

### 1. 字段与校验（两端与上位机一致）

| 字段 | 长度 | 字符集 | 说明 |
|---|---|---|---|
| SN | 1–16 | `[0-9A-Za-z]` | 上限 16，与 HELLO `serial`、0x45 @28 对齐（FWUP 是 32，此处按喇叭协议收紧） |
| PN | 1–16 | `[0-9A-Za-z.-]` | 文本料号或型号 |
| 硬件版本 | 1–16 | `[0-9A-Za-z.]` | 与 FWUP `HardwareVersion` 规则相同 |

### 2. 8 MB 分区表（ExternalSpeak，2026-12-21 用户确认：外置喇叭全部为 8 MB flash，允许整片擦除重新规划，预留 OTA 双槽）

- `sdkconfig.defaults`：`CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y`（替换 4MB）、`CONFIG_PARTITION_TABLE_CUSTOM=y`、`CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"`。确认 `G3b-external_speak`（用 `sdkconfig.defaults` 新建配置）生效。
- 新增 `ExternalSpeak/partitions.csv`：

| 名称 | 类型 | 子类型 | 偏移 | 大小 | 说明 |
|---|---|---|---|---|---|
| nvs | data | nvs | 0x9000 | 0x4000 | 用户配置（extspk：目标、音量、提示音等） |
| otadata | data | ota | 0xD000 | 0x2000 | |
| phy_init | data | phy | 0xF000 | 0x1000 | |
| ota_0 | app | ota_0 | 0x10000 | 0x300000 | **必须在 0x10000**：上位机纯 app 镜像固定写这里 |
| ota_1 | app | ota_1 | 0x310000 | 0x300000 | 预留，本卡不启用 OTA 逻辑 |
| fctry | data | nvs | 0x610000 | 0x6000 | 产品信息，独立分区 |
| coredump | data | coredump | 0x616000 | 0x10000 | 预留；本卡不改 coredump Kconfig |

  0x626000 之后约 1.8 MB 不建分区，留作后续。
- 本卡只用 ota_0：otadata 为空（0xFF）时 bootloader 从 ota_0 启动；不启用回滚和 OTA 写入。
- 这是破坏性布局变化：台架喇叭需要整片擦除后重刷（HIL 时用 esptool `erase_flash`，见验收）。用户 NVS 不保留。
- 新纯 C 模块 `main/Ident.c/.h`（校验与载荷编解码，可主机测试），平台层 `main/IdentStore.c`（`nvs_flash_init_partition("fctry")` + 命名空间 `ident`，键 `sn`、`pn`、`hw`、`prov`）。
- **分区缺失**：旧布局的板子只刷了新 app、没有刷新分区表时，没有 `fctry`。固件必须正常运行，产品信息报“不可配置”（GET 应答里带标志），HELLO 回退为 MAC 序列号，不得崩溃或反复重试。

### 3. 写入语义（参照 FWUP `PRODUCT_CONFIG`）

- **只写一次**：未配置时写入并置 `prov=1`；已配置时，三项完全一致回成功（幂等），任一不同回 `DBG1_STATUS_DEVICE_ERROR`（`CONFLICT`），设备值不变。
- 写入要整组原子：三项校验全部通过才写；写 NVS 失败回 `STORAGE_ERROR`，并保证不会出现“已置 prov、字段不全”的状态（最后再写 `prov`）。
- 只在 `MODE_NORMAL` 下可写；仅充电模式回 `DEVICE_ERROR`。
- 产线写错的恢复办法：整片擦除或擦除 `fctry` 分区后重写（esptool）。**固件不提供擦除命令**。

### 4. DBG1 命令（ExternalSpeak ↔ DeviceTool）

- 命令号放在产品段（`CmdProductMin 0x50`–`CmdProductMax 0x7f`，已占用 0x50–0x56）：`DBG1_CMD_PRODUCT_CONFIG_GET = 0x57`、`DBG1_CMD_PRODUCT_CONFIG_SET = 0x58`。
- 能力位：`DBG1_CAP_PRODUCT_CONFIG = 1 << 16`（DeviceTool core 已占用 bit0–bit8，其中 bit8 为 `CapReprobe`；bit16 留在产品段，避开 core 后续扩展。实现时在 DeviceTool `products/extspeaker` 中定义同名常量）。
- 载荷布局沿用 FWUP 格式 v3，末尾追加 PN（format 字节取 `0x83`，表示“ExtSpeaker 扩展”，避免与 FWUP v3 解析器混淆）：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | u8 | format = 0x83 |
| 1 | u8 | flags：bit0 provisioned，bit1 不可配置（fctry 缺失或打不开） |
| 2 | u8 | sn_len |
| 3 | u8 | hw_len |
| 4 | u16 | 保留 0（对应 FWUP `ApplicationPID`，ExtSpeaker 不用） |
| 6 | u8[sn_len] | SN |
| … | u8[hw_len] | 硬件版本 |
| … | u8 | pn_len |
| … | u8[pn_len] | PN |

- GET：请求空载荷，应答为上表。SET：请求为上表（flags 忽略），应答为写入后的上表或错误码。
- DBG1 HELLO 的产品标识保持 `"extspeaker"`，DeviceTool 按它识别产品，不改。
- telemetry 增加身份 TLV（标签号从 ExtSpeaker 产品段选，报告中写明），上位机连接后即可看到。

### 5. 设备侧使用

- HELLO `serial`：已配置时填 SN，否则回退为蓝牙 MAC 十六进制（保持现状）。
- 本地蓝牙名可选改为 `SPK-<SN>`：**本卡不做**，在报告中列为后续项。

### 6. 0xB1 HELLO 扩展（`alarm_protocol.md` §4.2）

- 报警器 → RTK 的 HELLO 由 36 B 扩为 **70 B**；前 36 B 不变，追加：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 36 | u8 | ext_ver = 1 |
| 37 | u8 | flags：bit0 provisioned |
| 38 | char[16] | PN，补 0 |
| 54 | char[16] | 硬件版本，补 0 |

- 兼容性：协议规定接收方忽略多余字节，旧 P2 仍按 36 B 解析；新 P2 在 payload ≥ 70 B 且 `ext_ver ≥ 1` 时读取扩展，否则视为未知。两端都**不改** `DevProtoAlarmV2.h`：ExternalSpeak 在 `spk_encode_hello` 之后手工追加字节，RTK 在 `main/modules/bt_link/SpeakerV2.hpp` `hello()` 中读原始 `frame.payload`。注意 ExternalSpeak 发送缓冲当前按 `SPK_HELLO_LEN` 定长，需要相应扩大。

### 7. P2 显示（RTK_main）

- `SpeakerSnapshot`（`main/def/LinkDef.hpp`）增加 `pn[16]`、`hw[16]`、`provisioned`；HELLO 扩展在 kLink 中保存，断链后保留。
- **Nav 0x45 v2**（`phone_protocol.md`，冻结文件已授权）：按 0x12/0x33 的版本协商惯例——QUERY 空或 `[00]`/`[01]` 回 64 B v1（不变）；`[02]` 及以上回 **96 B v2**（@0 版本 = 2；@0–@63 与 v1 相同；@64 PN[16]；@80 硬件版本[16]）。SN 的“已配置”状态由 HELLO 扩展的 flags 给出：放在 v2 的何处由实现者决定，可以利用 v1 的保留空间或在 96 B 内另设字段，并在文档中写明。App 按应答长度判断支持的版本。
- 网页 `status.spk` 增加 `pn`、`hw`、`provisioned`（未知时省略），沿用 SPK1 的单独成帧与节流规则；前端“外置报警器”卡片增加三行，补中英文 i18n，重新生成 `main/web/ui`。
- 控制台 `bt alarm` 的 ident 行增加 pn/hw/prov。
- 帧大小：`spk` 帧在最大取值下（PN、硬件版本都满长）必须仍 < 1 KiB，用测试覆盖。

### 8. 上位机（DeviceTool，`feat/extspeaker-provision`）

- `core/protocol/dbg1` 或 `products/extspeaker`：GET/SET 编解码与校验，校验规则同 §1，单元测试覆盖编解码、长度和字符集、flags。
- `products/extspeaker/descriptor.json`：增加 `{"page":"production","id":"identity","mode":"app","dbg1":65536}` 与 `{"page":"production","id":"provision","mode":"app","dbg1":65536}`。
- 产测页复用现有 ProvisionPanel 的交互：只读展示、格式实时校验、“已配置且一致”提示、冲突对比拦截、不可逆写入二次确认；增加 PN 字段；数据源从 FWUP 改为 ExtSpeaker 的 DBG1 后端（经产品插件分派，不改 SLAM/USBHost 的 FWUP 路径）。
- **8 MB 与 OTA 布局适配**：
  - `core/updater/esprom` 目前把 `FlashSize` 写死为 4 MB（`SPI_SET_PARAMS` 与越界检查都用它）。改为按产品给出 flash 大小（ExtSpeaker 为 8 MB，其他产品保持现状）；
  - ExtSpeaker 纯 app 镜像仍写到 0x10000（ota_0），写入时同时把 otadata（0xD000，0x2000 字节）写成 0xFF，保证从 ota_0 启动；合并镜像按原样写入；
  - 单元测试覆盖 8 MB 越界检查和 otadata 清空。
- CLI：`devtool provision` 对 extspeaker 支持 `--device-serial --hw-version --part-number`（或等价子命令），规则同上。
- 验证：`go test ./...`、`npm --prefix frontend test`、`npm --prefix frontend run build`。若需要重新生成 Wails 绑定（`task bindings`），把生成物一并提交。

## 验收

- 固件门禁：`RTK_main/tools/ci/run_gates.sh` 全量，用独立 `--prefix`（含 G1-frozen：新哈希、G2/G3b-external_speak、G2-webui、G5b-tidy、G7d）。
- 主机测试：
  - ExternalSpeak `test/host`：`Ident` 校验（长度、字符集、边界），GET/SET 载荷编解码，只写一次、同值幂等、冲突拒绝，分区缺失时报不可配置，HELLO 扩展编码（70 B，前 36 B 与原编码逐字节相同）。
  - RTK `main_host_check`：HELLO 扩展解析（70 B、36 B 旧格式、ext_ver=0、截断长度），快照字段保存与离线保留，0x45 v1 仍为 64 B 且不变、v2 为 97 B 字节级用例，`spk` 帧最大长度 < 1 KiB。
  - RTK `test/services`：0x45 请求版本协商（空 / `[00]` / `[01]` / `[02]` / `[03]`）。
  - Web 前端：协议解析与卡片读数单元测试。
- DeviceTool：上述 Go 与前端测试全部通过。
- HIL（另行授权，本卡不做）：
  - 双板上用 DeviceTool 写入，验证写入、重启保持、同值幂等、冲突拒绝；
  - P2 的 0x45 v2、网页、控制台显示一致；
  - 只刷 app 的旧布局板子正常运行并报不可配置；
  - 整片重刷后用户 NVS 保留。

## 文档影响

- `RTK_main/docs/protocol/alarm_protocol.md`：§4.2 HELLO 扩展、§4.9 指引更新、修订条目。
- `RTK_main/docs/protocol/phone_protocol.md`（冻结，已授权）：0x45 v2 与版本协商；更新 `docs/frozen.sha256`。
- `RTK_main/docs/web/ws-protocol.md` §11：`pn`、`hw`、`provisioned`。
- `RTK_main/docs/adr/ADR-0027-external-speaker.md`：产品信息一节（fctry 分区、DBG1 0x57/0x58、写一次语义、分区缺失行为），附修订记录；DBG1 改动按 ExternalSpeak/AGENTS.md 要求同步到此处。
- `RTK_main/docs/handoff/sw-2026-12-14/Nav-App-0x45-speaker-status.md`：v2 字段与协商方式。
- DeviceTool 仓库：`README.md` 产品表、产品插件指南 `product-plugin-guide.md`（ExtSpeaker 产测）。
- 本卡：完成后补“实施记录”。

## 实施记录（2026-12-21）

- ExternalSpeak：启用 8 MB flash 与自定义 OTA 预留分区表（`ExternalSpeak/partitions.csv`），新增 `Ident.c/.h`、`IdentStore.c/.h` 与 `IdentTest.c`；DBG1 新增 `0x57`/`0x58`、能力位 `1<<16`、遥测 TLV `0x76`；`0xB1` HELLO 扩为 70 B（不改 `DevProtoAlarmV2.h`）。
- RTK_main：解析 HELLO 70 B 扩展并断链保留；`0x45` 统一为首版固定 97 B（@0 = 1，空载荷或任意字节均返回 97 B，@64 `PN[16]`，@80 `HW[16]`，@96 bit0 为 `provisioned`，用户 2026-12-21 确认当前开发阶段不分报文版本，直接作为第一版输出）；控制台 `bt alarm` 同步显示；网页外置报警器状态卡片与 WS `status.spk` 因 Wi-Fi 模式下无蓝牙、无法更新喇叭数据，经用户 2026-12-21 确认已移除；同步文档并更新 `docs/frozen.sha256`。
- DeviceTool（`feat/extspeaker-provision`）：`esprom` 支持按产品指定 flash 大小（ExtSpeaker 8 MB）与额外扇区写（纯 app 同时清空 `otadata` `0xD000`/`0x2000`）；实现 `IdentityProvisioner`、CLI `--part-number` 与 `ProvisionPanel` DBG1 模式；已通过 `go test ./...`、`npm --prefix frontend test`、`npm --prefix frontend run check`、`npm --prefix frontend run build`。
- HIL：NOT_RUN（未授权上板、烧录、擦片、串口操作）。
