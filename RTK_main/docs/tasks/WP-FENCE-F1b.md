# WP-FENCE F1b — Nav App 围栏写入兼容（0x62 码 1/2/3/4、度分坐标）

分支 `feat/wp-fence`（本 worktree），在 F1 基础上增量提交。遵守 `AGENTS.md`：注释中文、构建放 `builds/<name>/`、报告放 `docs/reports/`。

## 背景（真机 + Nav App 2.0.0 实测）

- App 打开围栏页：0x60 列表 + 每个名称 0x61 查询，**已工作**。
- App 的修改（View→SET）发 0x62 Set_Code=4；删除先发 **0x62 码 4（enable=0 停用）**，成功后才发码 5；码 4 失败则删除中止。设备目前只实现码 5，其余回 `02 02`，导致修改、删除都失败。
- App 手动打点发 0x62 码 1（开始）/2（加点）/3（结束）。App 帧中字节 32–47 全为 0，**点坐标由设备取当前 GNSS 定位**（与旧固件一致：旧固件码 2 追加当前 GGA 位置）。
- App 文件导入 0x61 SET 的坐标是 NMEA 度分格式（ddmm.mmmm，如 3112.06 = 31°12.06′），旧固件全程用度分；本固件只收十进制度，`FenceGeo.cpp` quantize 拒绝 |lat|>90/|lon|>180 → 导入 `kInvalid`。App 读回十进制度也能正确显示（App 自行转换），查询应答保持十进制度不变。

## 0x62 帧（48 B，官方《P2本地电子围栏专用协议指令-20260707》）

| 偏移 | 字段 |
|---|---|
| 0–15 | 名称（UTF-8 定宽补零） |
| 16 | Enable 0/1 |
| 17 | Set_Code：0 无、1 开始创建、2 创建点、3 结束创建、4 修改设置、5 删除 |
| 18 | Warn_type 1 区域内 / 2 区域外 |
| 19 | LED 0/1 |
| 20 | Beep 0/1 |
| 21 | Motor 0/1 |
| 22–31 | 保留 |
| 32 / 40 | latitude / longitude double（App 发 0，忽略） |

注意 0x62 的 18–21 与 0x61 头（17 LED、18 蜂鸣、19 振动、20 报警类型）偏移不同。应答仍为 `01 01` 成功 / `02 02` 失败（失败码细分待 App 方反馈，本卡不做）。

## 要求

1. **码 4 修改**：按名称找槽，改 enable / warn_type / LED / 蜂鸣 / 振动，`Src::kBt`，走现有延迟写（与码 5 相同的 `navWritePayload_` + `finishNavWrite` + LinkService paused 路径）。
   - 在 `FenceStore::apply` 中让 `Op::kPatch` 也支持 `slot == kNoSlot` + `name` 按名查找（同 kDel 的块）；此时 `name` 作查找目标，**不做改名**。
   - outputs 位：bit0 LED、bit1 振动、bit2 蜂鸣（见 kPatch 现有代码），即 `p19 | p21<<1 | p20<<2`。
   - 字段越界（enable>1、warn∉{1,2}、开关>1）回失败；名称不存在回失败。
2. **码 1/2/3 手动打点**：FenceModule 内一个 RAM 草稿（名称 16 B + enable/warn/三开关 + 最多 `kMaxPoints` 个 `fence::Point` 定点 int32，**不要**存 double 记录以省 RAM，约 340 B），仅 kLink 访问。
   - 码 1：校验名称和字段，重置草稿；若名称不存在且无空槽，回失败。立即应答。
   - 码 2：无草稿、当前定位无效或超过 `kFixExpiryMs`、已满 40 点 → 失败；否则 quantize 当前位置追加（与上一个点完全相同则不重复追加但回成功）。立即应答。`RTK_GNSS_ENABLED=0` 构建下码 2 恒失败。
   - 码 3：草稿 ≥3 点，否则失败；按 0x61 记录格式（头 24 B + 点，十进制度）在 `workspace_` 中组装，`Op::kPut Src::kBt` 延迟写；同名则整槽替换（与 0x61 导入一致）。成功清草稿，失败保留草稿以便重试。码 3 的名称须与草稿一致，否则失败。
   - 码 1/2 不落盘，不需要延迟路径；码 3 需要，复用码 5 的延迟机制（注意组装记录与 `scratch()` 在 `workspace_` 中可能重叠，`apply` 的 kPut 先 inspect 再 memmove，需确认安全或改为不重叠的布局，并在主机测试覆盖）。
   - 码 0 及其他值回失败。
3. **0x61 导入接受度分坐标**：在 Nav 导入路径（只对 `Src::kBt` 的 0x61 SET）把载荷拷入可写缓冲后做单位归一：任一点 |lat|>90 或 |lon|>180 时，整条记录所有点按度分转十进制度：`deg = floor(|v|/100) + (|v| − 100·floor(|v|/100))/60`，保留符号；分 ≥60 或非有限值整条拒绝。否则按十进制度原样。转换函数放 `FenceWire`，纯函数，主机测试覆盖：纯度、纯度分、混合判定、南纬/西经负号、分=60 拒绝、0.x 度边界。
4. 文档：在 `docs/protocol/phone_protocol.md` 围栏小节补充码 1–4、度分规则、删除前码 4 流程（`docs/protocol` 是否冻结请先查 AGENTS.md；冻结则写到 `docs/reports/WP-FENCE-F1b.md` 并说明）。
5. 主机测试 `tools/main_host_check/FenceCheck.cpp` 增加：码 4 修改成功/名称不存在/字段越界；删除流程（码 4 enable=0 → 码 5）；码 1/2/3 完整流程（模拟 gnssFix）、无定位、超 40 点、<3 点结束、断开后草稿行为；度分导入；字节样例逐字节（至少一条码 4 请求帧 CRC）。现有断言 `deletion[17]=4 → !navName(...)` 按新语义调整。

## 约束

- 不改 BT 帧格式、0x60/0x61 行为、MQTT/网页路径；不扩大普通 `Reply` 尺寸。
- RAM：BT 模式最低堆需 ≥40,960 B（当前实测 41,844 B），新增静态内存尽量 ≤400 B，报告给出 `size` 前后对比。
- 栈：kLink 任务栈余量不得变差，给出新函数 `-fstack-usage`。
- 验证：`tools/main_host_check` 全量 normal + ASan 通过；固件构建 `IDF_COMPONENT_MANAGER=0 idf.py -B builds/F1b -DSDKCONFIG=builds/F1b/sdkconfig build`（先 `. ~/esp/esp-idf/export.sh`；sdkconfig 可从 builds 下已有 F1 构建复制），nognss 构建也通过；clang-format。
- 完成后提交到 `feat/wp-fence`（中文提交信息），写 `docs/reports/WP-FENCE-F1b.md`：改动、测试结果、RAM/栈数据、未做事项。不要 push、不要合并。
