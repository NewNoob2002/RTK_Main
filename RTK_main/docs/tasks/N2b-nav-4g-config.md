# N2b — Nav 0x09 4G 信息/APN 设置 + APN 运行期生效 + N2 HIL 缺陷修复

- 分支/工作树：继续在 `feat/n2-ntrip`（`../RTK_Main-n2`），基线 = 本卡提交（父提交 66c46cf，N2 门禁 45/45 已过）。N2 与 N2b 一起做 HIL 后再合入 main。
- 门禁：`tools/ci/run_gates.sh --prefix n2b --base 60b2218`（ESP-IDF：`~/esp/esp-idf/export.sh`，Python env `~/.espressif/python_env/idf6.1_py3.14_env`；任务卡 N2 中的 `esp-idf-v6.1` / `py3.13` 路径已过时）。
- 报告：`docs/reports/N2b-nav-4g-config.md`；完成时最后一行单独输出 `N2B-FINISHED`。
- 冻结文件（`docs/frozen.sha256`）只允许追加；不要改 `frozen.sha256`，由我重算。不改 ADR、不改 PROGRESS。

## 背景（2026-11-27 HIL，P2 v1.41，固件 66c46cf）
- 4G 正常：`phase ready sim ready csq 16 reg home pdp up apn "ctnet"`。
- Nav App「工作模式 → 移动站 → 网络移动站」先进 LTE 页（0x09），后进 NTRIP 页（0x12/0x11）。新固件 0x09 查询回全 0（`components/link_core/services/PhoneCompatService.cpp:333` `handleGsmInfo`），App 显示 `SIM NOT_INSERTED / 信号 0 / Status off`，随后 **App 不再发送 0x11**（点刷新前后会话 `rx` 计数不变，设备 `conn0 idle`），提示 “No sources returned”；caster 本身正常（PC 直连回 `SOURCETABLE 200 OK`）。
- 0x12 SET 已到达设备（`ntrip.host/port` 已保存）。
- 控制台 `ntrip status` 报 `ERR unknown command`：`NetCmds.cpp` 的 `kNetCmds` 含 `ntrip`，但 `main/app/ConsoleSetup.cpp`（约 273/320 行的 net 组/名单）只放行了 `net`。
- 4G 状态切换日志为数字，难读：`NetModule.cpp:946` `net: phase %u->%u sim=%u reg=%u ...`。

## 旧固件 0x09 语义（`P2_V3.1_IDF/main/user_src/user_bt_message.c:975-1003` `query_4gInfo`，须兼容）
- 查询应答 96 B：`[1]` CSQ（0–31，未知 99 → 回 0）、`[2]` SIM 状态（1=可用）、`[3]` 网络状态（1=PDP 已激活）、`[16..47]` APN 32 B、`[52..67]` 用户名 16 B、`[72..87]` 密码 16 B、`[92]` 4G 使能；其余 0。字符串不足补 0、超长按字节截断。
- 设置：同偏移读 APN/用户名/密码/`[92]`，回 `01 01`。
- 旧固件 APN 生效方式：`AT+QIDEACT=1` → `AT+QICSGP=1,1,"apn","user","pass",3`（`user_ec600.c:126-160`）。
- 旧 0x02 设备状态：有 SIM 卡时 `[5]=0x81`（新固件 `docs/protocol/phone_protocol.md` 0x02 行为常量，`[5]=00`）。

## 范围
1. **0x09 查询**：按上表回真实值。数据来源 4G 快照（`sim ready`→1、`pdp up`→1、CSQ）与设置键 `net.apn/net.user`；**密码查询回全 0**（与 N2 的 0x12 一致）；`[92]` 回 `net.enable`。`net.enable=0` 或非蜂窝板型：回 SIM/网络 0、CSQ 0，APN 等仍回已保存值。
2. **0x09 设置**：APN/用户名/密码经设置事务（同 0x12 的组写与异步结果路径）写 `net.apn/net.user/net.pass`；密码字段全 0 表示“保持原值”（与 0x12 一致，报告注明）；校验/保存失败回 `01 00`，成功回 `01 01`。**`[92]` 在 SET 中忽略**（4G 默认开启，`net.enable` 语义不变，只能网页/控制台改）——报告注明。Nav LTE 页另有 “Authentication” 下拉，旧固件未解析其字节：在 DEV 档把 0x09 SET 原始 payload 以 hex 打到日志（`TraceCat` 现有类别），HIL 时由我抓包定位后再定；本卡不猜测其偏移。
3. **APN 运行期生效（用户已定）**：`net.apn/user/pass`（及鉴权方式若有）变更后**不需重启**：kNet 收到新配置 → 关闭 NTRIP 等占用槽位 → `AT+QIDEACT=1` → `AT+QICSGP` 新参数 → `AT+QIACT=1` → 回 Ready 后恢复 NTRIP（经现有 L1/槽位重开逻辑）。变更合并 1 s 去抖；SIM 未就绪时只更新配置、在下次 PDP 激活使用；PDP 激活失败沿用现有退避与 L2/L3 恢复。这些键不再置 `restartPending`（`StorageModule.cpp:1001`）；**`net.enable` 保持需重启**（用户：不改，默认开启）。`LinkFsm::setConfig` 现为启动期调用，需支持运行期再配置（纯逻辑，主机可测）。
4. **0x02 `[5]`**：SIM 可用时 `0x81`，否则 `0x00`；其余字节保持常量。
5. **控制台**：`ntrip` 命令在所有档位注册（`ntrip status`；DEV 档 `connect|disconnect|table`），修复上述名单遗漏；加回归检查（主机或 G7 类脚本均可，优先复用现有命令表检查）。
6. **日志可读性（用户要求）**：4G/NTRIP 状态切换日志一律用状态单词，不打枚举数字，例如 `net: phase sim_check->register sim=ready reg=searching L0 csq=99`；`sim`/`reg`/NTRIP 状态同理。复用 `net status` 已有的单词表（同一 `toString` 函数，不另建一套），确保两处用词一致。
7. **文档**：`docs/protocol/phone_protocol.md` 追加 0x09 与 0x02 `[5]` 说明（只追加）。

## 不做
- 不改 `net.enable` 启停模型（仍需重启），不做 0x09 外的新手机指令，不改 0x11 共用槽 0 的拉表方式（用户已接受），不做 Flash 优化（用户：功能完善后再统一优化）。

## 约束
- 运行期无堆；DRAM 增量 ≤ 512 B，IRAM 0；Flash 增量报告即可（不设上限，已获用户豁免）。kNet 不忙等，所有 AT 序列用 tick 推进，单轮不阻塞超过 roundBudget。
- 单写者/线程模型遵守 ADR-0018：设置由 StorageModule 持久化，kNet 只读快照再执行 AT。
- 密码不得出现在日志、控制台读回、0x09 查询中。

## 验收
- 门禁全绿（G1 除我重算前的冻结追加外）；主机测试新增用例在 66c46cf 上失败：0x09 查询布局（SIM/PDP/CSQ 99→0/APN 截断/密码清零/net.enable=0）、0x09 SET（写入、密码全 0 保持、`[92]` 忽略、失败回 01 00）、0x02 `[5]`、APN 运行期变更 AT 序列（PDP up / SIM 未就绪 / 激活失败退避 / 去抖合并）、NTRIP 在重拨后恢复、`ntrip` 命令注册、日志单词化（至少 phase/sim/reg 各一例）。
- 报告：资源前后（`idf.py size`）、对旧固件语义的偏离、HIL 步骤。
- HIL（由我与用户执行，串口 `/dev/ttyACM1`，手机经 adb）：Nav LTE 页显示真实 SIM/信号/APN；在 Nav 改 APN 后无需重启重新拨号成功；随后 NTRIP 页 0x11 拉到挂载点、选 `Office` 保存、进入 Streaming 并有 RTCM 进 GNSS；串口日志为单词。
