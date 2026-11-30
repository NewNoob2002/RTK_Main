# N2e — Nav 0x0A 卫星视图（整历元紧凑 GSV，1 KB 专用应答）

- 分支：在 `feat/n2-ntrip` 上直接提交（工作树 /home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n2），基线 = 当前 HEAD。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix n2e`。冻结文件只追加；不改 frozen.sha256（调度方重算）、ADR、PROGRESS。
- 报告：docs/reports/N2e-nav-gsv-0x0a.md，最后单独一行输出完成标记 N2e 加连字符加 FINISHED。

## 问题（HIL 2026-11-28，整机 CM680）
Nav 卫星页每 ~1.5 s 轮询 0x0A（GSV 查询），设备回 OK，但页面显示 "no satellite details"。
原因：`GnssModule::publishAppFrame`（main/modules/gnss/GnssModuleFrames.cpp:114）只把**最后一句** GSV 写进 `gnssLatestGsv`（≤256 B），
CM680 每历元最后一句是 `$GBGSV,1,1,00,B*05`（0 颗星），Nav 拿到空表。
旧固件 P2_V3.1_IDF（user_gnss.c:333 / user_bt_message.c:285）在两次 GGA 之间拼接**全部** GSV 原文（≤3 KB），一帧回给 0x0A。

## 用户决定（2026-11-28）
仅 0x0A 放大到 1 KB：保留通用 `proto::kMaxPayload=256` 不变，只给 0x0A 应答一个 ~1 KB 专用路径；
内容为按已发布卫星表（`NmeaParser::sats()`，已合并多频点、星座取 talker，见 commit 4cc5e12）**重建的紧凑 GSV**：
每星座一组 `$GxGSV,total,num,inview,(prn,elev,az,snr)×≤4*hh\r\n`，每星一条，talker 与星座对应（GP/GL/GA/GB/GQ/GI）。约 60 颗星以内装得下；超出时按星座截断并在报告说明。

## 要做
1. 先核实：帧头 msg_len 字段宽度与旧固件 >256 B 帧的编码方式（DevProtoFrame.c、phone_protocol.md），确认 Nav 能收 >256 B 的应答（旧固件实证可达 3 KB）。
2. 0x0A 应答路径：专用 1 KB 缓冲（静态或 BootArena，DRAM 增量 ≤1.2 KB，写进报告），复用现有 SPP credit/写出流程；其它消息仍走 256 B。
3. GSV 生成器：纯函数（输入 SatTable，输出字节），主机测试覆盖：空表、单星座、多星座、>4 颗分句、校验和、超容量截断。
4. 卫星表来源：链路任务读 GNSS 模块已发布的卫星表快照（遵守 ADR-0018 单写者，不跨任务直接访问解析器）。没有快照时回 02 02（现行为）。
5. 删除或保留 `gnssLatestGsv` 单句缓存：若无其它使用者则删除并回收 RAM。
6. phone_protocol.md 0x0A 节追加说明（冻结文件追加）。

## 验收
- 门禁全绿（G1 除冻结追加）；新增主机测试通过。
- 报告给出 Flash/DRAM 变化与 HIL 步骤：Nav 卫星页 Overview/List/Sky plot/SNR 显示各星座可见/使用数与设备 `gnss sats` 一致。
