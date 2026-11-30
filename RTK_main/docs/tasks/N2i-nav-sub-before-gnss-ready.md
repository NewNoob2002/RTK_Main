# N2i — 冷启动时 Nav 订阅 GNSS 报文丢失

- 工作树 /home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n2i，分支 `feat/n2i-nav-sub`，基线 `hil/n2-all`。
- 门禁 `tools/ci/run_gates.sh --base 60b2218 --prefix n2i`；冻结文件只追加。不要上板。报告 docs/reports/N2i-nav-sub-before-gnss-ready.md，最后单独一行 `N2i-FINISHED`。

## 现象（用户）
设备冷启动后 Nav 立即连接，Nav 调试终端没有 GNSS 报文或只有一条后不再更新；到室外搜星后才有输出。GGA 质量门禁为 off（gga_gate=off）。

## 怀疑根因（调度方阅读代码，需验证）
`GnssService::handleFrame`（components/link_core/services/GnssService.cpp）只在 `supported_mask_` 含该 bit 时记录订阅；`supported_mask_` 由 `BtLinkGnss.cpp:107` 在 GNSS 探测完成后才设置。冷启动 Nav 先订阅 → 返回失败且订阅丢弃，Nav 不重订 → 无流；interval=0 的查询只回一条。另需排查：订阅流是否另有"fix 有效/latest 更新"条件（sub[gga] latest、app_ring），与"搜星后才有"是否相关。

## 要求
1. 主机测试复现：GNSS 未就绪时 Nav 订阅 0x0004/0x0021/0x0022/0x0023，随后 supported mask 到达 → 应开始推送。
2. 修复：未就绪时记住请求的订阅（周期），就绪后按 supported mask 生效；对应答语义给出选择（建议未就绪回 OK 以免 Nav 放弃），对照旧固件 P2_V3.1_IDF 行为说明。
3. 检查无 fix（空 GGA）时订阅流照常输出；若有阻断条件，报告并修复（GGA 门禁仅针对服务器上传，不得影响蓝牙）。
