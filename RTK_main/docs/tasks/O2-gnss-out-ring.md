# O2：多读者 GNSS 输出环 + 蓝牙 worker 直接拉取 + 原帧输出（ADR-0023 G3–G6，ADR-0011 §13 R1）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-o2，分支 `feat/o2-gnss-ring`，基线 `docs/gnss-output-adr` c6e0f39 之后的卡片提交（含 M1d2 `ca0ac15`、M1d 的 `sys bufs`）。
- 依据：docs/adr/ADR-0023-gnss-output-layering.md §3.3–3.7、§4、§7；docs/adr/ADR-0011-data-path-memory.md §13（R1 已获用户批准，本卡即实施授权）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix o2`。
- **冻结文件**：R1 授权修改 `components/app_fw/include/fw/FanoutRing.hpp`、`components/spp_server/Kconfig`、`components/spp_server/include/SppServer.h`、`components/spp_server/include/spp/SppTransport.hpp`（按需）；改了哪个就在 `docs/frozen.sha256` 更新哪条，并在报告逐条列出改动理由。其他冻结文件只追加。不改 ADR、PROGRESS。
- 报告：docs/reports/O2-gnss-out-ring.md，最后单独一行输出完成标记 O2 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 由调度方执行。
- 构建用独立 sdkconfig：`idf.py -B builds/o2-idf -DSDKCONFIG=builds/o2-idf/sdkconfig build`（DEV 与 Production 各一次）。
- **范围边界**：并行的 O1 改 DeviceService/BoardProfile/ConfigService 0x0014/`setDeviceIdentity`。O2 不碰这些。报文目录与默认速率表（G1/G2）属于 O3，本卡不做；`OutputMsg` 与 `GnssOutConfig` 保持不变。

## 现状（关键位置）
- 写者：`GnssModule::publishAppFrame` `main/modules/gnss/GnssModuleFrames.cpp:159`，订阅掩码 + `push_gates_[typeIdx].due(now, period)` 写侧门控，写 `gnss.app_ring`（4096，FanoutRing typed 单读者）。
- 读者：link 任务 `drainGnssStream` `main/modules/bt_link/BtLinkGnss.cpp:~320` peek app_ring → `spp_server_stream_reserve/tx_commit` 拷进 `spp.tx.stream.phone`（4096）；link 执行器 `main/app/Executors.cpp:131` idleWaitMs=20 轮询，io 写环不通知。
- worker：`components/spp_server/SppServerTx.c:92` 选取 reply/stream 合并进 `merge_buf`(1024) → `esp_spp_write`，在途 4；`SppServerTxRing.c:203` `spp_server_tx_wake`；写完成 `SppServerWorker.c:207`。
- GST 改写：`CONFIG_RTK_GNSS_REWRITE_NAV_GST`（`main/Kconfig.projbuild:229`）、`BtLinkModule::rewriteNavGst` `BtLinkGnss.cpp:295`、`onGstRequest` `:275`、`nav_gst_subscription_`、`gnss::bestpos::rewriteGst` `components/gnss/src/BestPosGst.cpp`。

## 要做
1. **多读者环**（ADR-0023 §3.4/3.5）：在 FanoutRing（或其上的新模板，放 `components/`、不含产品头）实现 ≤4 读者：`attach(mask, notify, ctx) → readerId`、`detach`、每读者 tail/mask/lag/overwritten/skipped；写成功后锁外对命中掩码读者调 notify（不分配、不阻塞）；满环裁最慢读者到下一条记录边界并计 `overwritten`，保留现有“GGA 最后淘汰”规则；超过容量的记录写侧整条丢弃计 `oversizeDrop`。容量保持 4096，不承载二进制原始数据。
2. **写侧简化**：kIo 只按“任一读者掩码含该类型”决定写环；删除 `push_gates_` 与写侧每会话周期状态。
3. **读者侧 interval**（§3.6）：每读者每类型 `periodMs/lastMs`；`Ps == Pm` 直通，`Ps > Pm` 按 `lastMs + Ps - Pm/2` 跳过并计 `skipped`，`Ps < Pm` 订阅回 App `01 01` 按模块周期发；模块未开启/不支持仍回 `02 02`（现有逻辑保留）。GGA 质量门 `ggaAllowed()` 移到读者侧。`Pm` 取已应用 OutputPlan 的周期。
4. **worker 拉取，删 stream.phone**（§3.7）：`spp_server` 增 C 回调登记 `size_t (*pull)(void *ctx, uint8_t *dst, size_t cap)`（PHONE 会话）；worker 在 reply 空、在途未满时调用，回调在 C++ 侧 peek→过滤→memcpy 到 merge_buf→commit。单条 > cap 时分块且不发半条（不满足就取消租约下轮重来）。环写 notify 唤醒 worker（复用 `spp_server_tx_wake` 语义）。删除 `spp.tx.stream.phone` 分配、`spp_server_stream_reserve` 路径（若别处无用）、`drainGnssStream`；link 只管协议/订阅/RTCM。reply 优先、在途 ≤4、CLOSE 处理不变。回调无阻塞、无文本日志（trace 用 fw::trace）。
5. **原帧（G3）**：删除第“现状”列出的 GST 改写全部代码与 Kconfig 项（sdkconfig.defaults*、builds 配置里的该项一并清理）；0x21 回到 GnssService 默认路由。精度 Slot 改名中性（如 `gnssAccuracy`，含 source kBestPos/kGst），OLED 保持 BESTPOS 优先、GST 回退。
6. **可观测性**：`sys bufs` 去掉 stream.phone，增加 GNSS 环每读者 lag/overwritten/skipped/hwm，以及 worker pull 次数/字节/分块次数；heap.phases 不变。
7. **主机测试**：多读者裁剪（慢读者被裁、快读者不受影响、GGA 优先保留）；notify 只对命中掩码读者；读者侧 interval 三种情况与半周期容差；pull 回调分块不发半条；oversize 丢弃；GST 改写删除后 0x21 输出原句。
8. 栈：spp_worker 栈 2048（M1d 剩 1568）—回调进 worker 后按实测估算，必要时调整并在报告说明；link 栈可减量但本卡不减，报告给建议。

## 验收
- 门禁全绿（DEV + Production 构建）；报告给 ELF/BootArena 前后对比（预计 −4096 B stream.phone）、冻结文件更新清单、HIL 复测命令清单（同 docs/reports/M1d-buffer-peaks.md 的 A/B/C1/C2 + Nav 阶段：4G NTRIP + 卫星页 + 0x11）。
- HIL 门槛（调度方执行）：Survey 与 Nav 两场景最低内部堆 ≥ 40,960 B，drops/no_space 全 0，App 显示与订阅行为不回退。
