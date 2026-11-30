# N2f — Nav Reconfigure 后 4G 待机（上电读 SIM、不拨号）

- 分支：在 `feat/n2-ntrip` 上直接提交（工作树 /home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n2），基线 = 当前 HEAD。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix n2f`。冻结文件只追加；不改 frozen.sha256（调度方重算）、ADR、PROGRESS。
- 报告：docs/reports/N2f-lte-nav-standby.md，最后单独一行输出完成标记 N2f 加连字符加 FINISHED。

## 问题（HIL 2026-11-28，整机 + SingularNav）
Nav：Work mode → Reconfigure → 确认后 Nav 发 0x09 SET enable=0 → 设备 4G 断电（`net` 显示 enable=0 phase=off）。
随后 Nav LTE 页查 0x09：`BtLinkModule::onReadGsm`（main/modules/bt_link/BtLinkModule.cpp:231）只在 cfg.enable 时填 CSQ/SIM/PDP，
`phoneSimReady`（同文件:225）要求 enable && sim==kReady → 报 SIM=0（Nav 显示 NOT_INSERTED、信号 0）。
点 Next 时 Nav 弹 "SIM unavailable, LTE will not be changed"，不再发 enable=1 → **Nav 里关掉 4G 后无法重新打开**。

旧固件 P2_V3.1_IDF 对照：0x09 SET 只保存 GSM_Enable，从不据此关模块；SIM_status 是开机 EC600_init 读到的真实值；APN 下次开机才生效。

## 用户决定（2026-11-28）
Nav 的 Reconfigure（0x09 SET enable=0，来源=蓝牙 Nav）不断电，而是进入**待机**：模块上电、完成 SIM 检测与 CSQ 查询，但**不拨号**（不建 PDP）。
Nav 下发新的 APN/鉴权与 enable=1 后再按新参数拨号。
- 待机超时：进入待机后 5 分钟内未收到 enable=1，模块断电（与普通关闭一致）。
- 重启后：若 enable=0（已保存），Nav 查询 0x09 时临时上电读 SIM/CSQ（同样不拨号），同样受 5 分钟超时约束。
- 控制台 / 网页 / OLED / 0x09 以外途径的"关 4G"保持现行为：真正断电（省电）。
- 待机期间 0x09 查询回真实 SIM 状态与 CSQ；PDP=0；enable 字段回保存值 0。

## 要做
1. 先读 `cellular::LinkFsm`（components/cellular/include/cellular/LinkFsm.hpp、src/LinkFsm.cpp）、NetModule（main/modules/net/）、NetMailbox、BtLinkModule 0x09 路径，
   设计待机态：建议新增"仅检测"目标（如 Phase 在 kSimCheck/kRegister 停住、不进 kPdpUp），而不是复制状态机。说明 NTRIP、RtcmArbiter 在待机时的行为（NTRIP 不连、修正源回落手机/其它源）。
2. 区分 0x09 SET 来源：Nav SET enable=0 → 待机；其它来源 → 断电。跨任务通过既有邮箱/命令（遵守 ADR-0018 单写者），不直接改另一任务的状态。
3. 0x09 SET enable=1 携带新 APN/鉴权：从待机直接拨号，使用新参数（已有运行时 APN 应用逻辑，复用）。
4. 重启后 0x09 QUERY 且 enable=0 → 触发临时待机（限频：已在待机或断电冷却中不重复上电）。
5. `onReadGsm` / `phoneSimReady` / 0x02 设备信息里 4G 外设位（BtLinkModule.cpp:1146 附近）：待机时按真实 SIM 状态报告。
6. OLED 网络页 / 网页 4G 状态：待机显示为独立状态（如 "standby"），不要显示为已连接或已关闭。
7. 主机测试：Nav enable=0 → 待机不拨号；待机 + enable=1 → 用新 APN 拨号；待机 5 分钟超时 → 断电；控制台关 → 断电；重启后查询触发临时待机；超时边界用可注入时钟（注意 nowMs 有符号差，参见 10b1a04）。
8. 内存：蓝牙模式实测最低剩余 ~23.9 KB（M1 合入后），本任务不得新增常驻大缓冲；DRAM 增量写进报告。
9. phone_protocol.md 0x09 节追加待机语义说明（冻结文件追加）。

## 验收
- 门禁全绿（G1 除冻结追加）；新增主机测试通过。
- 报告给出 Flash/DRAM 变化与 HIL 步骤：Nav Reconfigure → LTE 页显示真实 SIM/信号 → Next 不再弹 SIM unavailable → 改 APN 后 Next → 设备拨号成功、NTRIP 恢复 streaming；
  不操作 5 分钟后 `net` 显示 phase=off；重启后进入 Nav LTE 页能读到 SIM。
