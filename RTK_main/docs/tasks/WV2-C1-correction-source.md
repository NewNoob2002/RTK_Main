# WV2-C1 差分源模型：来源 × 承载（固件 + OLED + 协议 + mock）

## 背景
用户反馈（2026-12-01）：OLED 定位页 `SRC` 只显示 `NTRIP`/`APP`，网页 NTRIP 页默认只有 4G 一种接入，表述过泛。
参考 SparkFun RTK Everywhere：差分源按“承载链路”区分（Cellular/WiFi NTRIP、Bluetooth 手簿、电台 …）。

已核实的事实（不要重复调研）：
- 配置键 `rtcm.source` = `auto|phone|ntrip`（`components/cellular/include/cellular/NtripTypes.hpp` RtcmSourceMode），保持不变。
- 仲裁器 `components/cellular/{include/cellular/RtcmArbiter.hpp,src/RtcmArbiter.cpp}`：auto 5 s 新鲜窗 + 3 s 去抖；快照只有 active/ntripFresh/计数，没有“上次收到时刻”。
- P2 上 NTRIP 只走 4G（EC600U 内置栈）；“phone” = 手簿 App 经蓝牙 SPP 转发 RTCM；无电台硬件，无 Wi-Fi STA。
- 手簿协议（docs/protocol/phone_protocol.md）**不告诉设备**手簿自己用的是网络还是电台，所以固件无法区分“手簿网络 / 手簿电台”，不得臆造。
- OLED：`main/modules/oled/OledUi.hpp:112` `DiffSource {kUnknown,kPhone,kNtrip}`；`OledModule.cpp:~532` 赋值；`OledRender.cpp:~1312` 显示 `APP`/`NTRIP`/`--`。
- WebSocket：`docs/web/ws-protocol.md` §7 蜂窝；`status.cellular` 有 `ntrip` 状态但没有 RTCM 来源/龄期/字节。

## 目标（本任务只做后端 + OLED + 协议 + mock；网页页面由后续 UI 改版完成）
1. 仲裁器快照新增每来源“最近接受时刻”有效标志与毫秒（不分配堆），据此可算龄期。
2. WebSocket `status` 新增组 `corr`（仅在本板有 RTCM 来源时发送；字段缺失表示不可用，遵守 status 组语义）：
   `{"mode":"auto|phone|ntrip","active":"ntrip|phone|none","link":"cell|bt|none","age_ms":<uint>|省略,"rx":{"ntrip":<bytes>,"phone":<bytes>},"drop":<uint>}`
   - `active="none"`：两个来源都超过新鲜窗（5 s）没有数据，或从未收到。
   - `link` 为当前承载：ntrip→`cell`（P2），phone→`bt`。
   - 1 Hz 随现有 status 下发，注意帧长预算（查清现有 status 帧上限并在报告里给出新增字节数）。
3. `caps` 新增 `"corr.links":["bt","cell"]`（无蜂窝板只有 `["bt"]`），为未来 `wifi`/`radio` 预留；不得声明本板不存在的承载。
4. OLED `SRC` 行显示承载 + 来源：`4G NTRIP` / `BT APP` / `--`（检查 128 px 行宽，放不下就用 `4G-NT`/`BT` 等并在报告说明）。逻辑改为基于新快照（新鲜度），不再仅依赖 diffAge。
5. 协议文档：`docs/web/ws-protocol.md` 增补 `corr` 组与 `corr.links` caps；新增 ADR `docs/adr/ADR-0024-correction-source-link.md`（来源×承载模型、为何不区分手簿网络/电台、未来 Wi-Fi STA/电台如何接入 caps）。
6. mock `tools/web_mock/web_mock.py`：所有场景按真实语义发 `corr`；新增场景 `corr-phone`（手簿蓝牙 RTCM 活动）与 `corr-none`（无差分），并更新 mock 自检。
7. 前端最小适配：`main/web/app` 的协议解码/类型能接受 `corr` 组与 `corr.links`，不报错、不丢弃（仅解码 + store + 单元测试，**不改页面**）。

## 约束
- 遵守 AGENTS.md：注释中文、Doxygen 英文函数注释风格按现有文件；构建目录 `builds/<name>/`；不改 NVS 格式、不改 `rtcm.source` 语义。
- 不改 RTOS 调度、不增加任务或定时器；快照读取沿用现有短锁。
- 不得把缺失数据填 0；没有数据就省略字段。

## 验证（全部要跑，报告写实际输出）
- 宿主检查：`cmake -S tools/main_host_check -B builds/WV2-C1-host -G Ninja && cmake --build builds/WV2-C1-host && ctest --test-dir builds/WV2-C1-host`；cellular 组件已有的宿主测试（找到并运行）；为新快照字段、corr JSON、OLED 文本各加用例。
- 固件：`. ~/esp/esp-idf/export.sh && idf.py -B builds/WV2-C1 build`，报告 bin 大小与剩余空间。
- 前端：在 `main/web/app`：`npm run typecheck lint check:cycles test`；`npm run build:ui && npm run check:dist`。
- mock 自检：`python3 tools/web_mock/web_mock.py --selftest`（或现有等价命令）。

## 交付
- 分支 `wv2/c1-corr`（当前 worktree），按逻辑拆分提交；报告 `docs/reports/WV2-C1-correction-source.md`，最后一行写 `FINISHED`。
- 不推送、不合并、不烧录设备。
