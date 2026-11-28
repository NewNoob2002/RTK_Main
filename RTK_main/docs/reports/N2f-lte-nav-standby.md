# N2f Nav 4G 待机

## 行为与实现

- 蓝牙链路以 0x09 帧头的 sender 识别 Nav。Nav SET 写入关闭时，Storage 先保存 `net.enable=0`，然后通过配置快照把待机请求交给 kNet。重启后保存值为 0 时，Nav QUERY 可通过 NetMailbox 唤醒检测。Survey、控制台、网页、OLED 等途径关闭时走普通断电。
- LinkFsm 复用上电与 AT 同步流程。进入 `standby` 时，已有 PDP 经 `QIDEACT` 释放并用 `QIACT?` 核对，随后周期查询 SIM 和 CSQ。若无法确认旧承载已释放，沿用 L3 断电恢复。待机期间不发 PDP 激活命令。Nav SET 写入启用后，复用已同步的模块，按新 APN 与鉴权拨号。
- 待机窗口用 kNet 注入的单调毫秒时钟计时，查询不会刷新 5 分钟截止时刻。继续收到间隔低于 5 秒的查询时，超时后保持断电。间隔至少 5 秒的新查询还须通过断电冷却及电源策略。首次检测可延迟 0x09 应答最多 5 秒，超时回当前快照。
- 0x09 返回实际 SIM 和 CSQ，待机时 PDP 与 enable 均为 0。0x02 外设位反映 SIM 是否就绪。OLED 和网页显示 `standby`。待机期间 kNet 停止 NTRIP 和源表请求，RtcmArbiter 回落手机修正，其他独立数据路径照常处理。重新拨号后按已有配置恢复 NTRIP 和 RTCM 来源选择。

生产改动涉及 cellular 的 `LinkFsm` 与状态快照、link_core 和 BtLink 的手机协议适配、Storage/Net 的配置槽和邮箱，以及 OLED 和网页共用的状态文本。主机用例位于 `test/cellular/TestLinkFsm.cpp` 和 `tools/main_host_check/MainHostCheck.cpp`。

冻结清单中仅手机协议有授权追加。追加前全文逐字节与基线相同，且 SHA-256 与 `docs/frozen.sha256` 相符。[手机协议](../protocol/phone_protocol.md#n2f-nav-蜂窝待机0x09)

## Flash 与 DRAM

以任务启动时的 `cf02711` 为基线，用同一 ESP-IDF 6.1 和同一 `sdkconfig` 构建默认 ESP32 固件。Flash、DRAM、IRAM 来自 `python -m esp_idf_size --format json2` 对链接 map 的汇总，`NetBlock` 大小来自 Xtensa 对象文件的 DWARF。

| 指标 | 基线 B | N2f B | 增量 B |
| --- | ---: | ---: | ---: |
| Flash Code + Flash Data | 1,497,840 | 1,499,700 | +1,860 |
| 固件镜像 | 1,666,752 | 1,668,624 | +1,872 |
| 静态 DRAM | 99,275 | 99,291 | +16 |
| IRAM | 116,139 | 116,139 | 0 |
| 蜂窝启动期 `NetBlock` | 3,808 | 3,820 | +12 |

蜂窝板链接静态数据与启动期运行块合计增加 28 B，无新增常驻大缓冲。任务卡的约 23.9 KB 蓝牙模式低水位来自既有实测。

## 验证

运行 `tools/ci/run_gates.sh --base 60b2218 --prefix n2f`，44 项通过，1 项为任务卡允许的冻结差异。主机消毒器组在允许 LeakSanitizer 使用 ptrace 的环境中运行。[门禁汇总](../../builds/n2f-gates.log)

| 检查 | 结果 |
| --- | --- |
| G1 冻结校验 | FAIL，仅手机协议因授权追加而产生差异 |
| G2 与 G2b 主机测试 | PASS，含全部普通和 ASan/UBSan 用例，组合根各通过 228 项 |
| G3 与 G3b 目标构建 | PASS，七种 ESP32 固件配置与纯组件 ESP32、ESP32-C3 构建通过 |
| G5 与 G5b 格式和静态检查 | PASS，clang-tidy 检查 173 个文件，发现 0 条 |
| G6 函数文档 | PASS |
| G7b 与 G7c 运行时资源和 CLI 依赖 | PASS |

主机测试通过真实 0x09 和 0x02 路由覆盖重启查询、待机读数、5 分钟跨时钟回绕边界、冷却限频、旧 PDP 释放、新 APN 鉴权拨号、控制台关闭和 Survey 关闭。纯 FSM 用例补充无 SIM 时的信号查询、等待在途 PDP 查询，以及确认释放失败后的 L3 退路。

## HIL 验收步骤

1. 在带 EC600U、有效 SIM 和正常 NTRIP 配置的 P2 上连接 SingularNav。确认 `net` 显示 PDP up，`ntrip status` 显示 streaming。
2. 在 Nav 选择 **Work mode → Reconfigure** 并确认，然后进入 LTE 页，核对 SIM 和信号。控制台 `net` 应显示 enable 为 0、phase 为 standby、PDP down。OLED 和网页分别在对应工作模式验证 `standby` 文本。点 Next，确认没有弹出 **SIM unavailable, LTE will not be changed**。
3. 填入已知有效的新 APN 和鉴权后点 Next。确认 4G 拨号成功，`net` 显示 ready，NTRIP 恢复 streaming。
4. 再做一次 Reconfigure，保持关闭且不提交启用。五分钟后等待关机序列收尾，再用 `net` 确认 phase 为 off。
5. 保持已保存的 4G 关闭状态并重启。进入 Nav LTE 页后核对 SIM 和信号，确认 4G 处于 standby、PDP down。实机同时确认 Nav 对首次延迟应答和后续查询的处理。

HIL 为 NOT_RUN，本次验证限于主机与目标构建。

N2f-FINISHED
