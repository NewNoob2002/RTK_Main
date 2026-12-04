# 开发进度与遗留事项

截至 2026-12-04（`main` `414866d`，另有未合入分支见末尾）。各系列的设计依据见 `docs/adr/`，验收标准见 `docs/acceptance.md`。

已完成卡片的任务卡与实施报告已清理出工作树（2026-11-23 一批，2026-11-25 B2–OL6 一批，2026-12-01 WV2 中间任务卡与代理报告一批，2026-12-01 M1/N2/N3/O1–O3 任务卡一批，2026-12-02 IND1/N3a 任务卡一批）。需要原文时用 `git log --all -- RTK_main/docs/tasks/<卡>.md`，
或 `git show d6db196:RTK_main/docs/reports/<卡>.md`（第一批）、`git show 24f5ffc:RTK_main/docs/reports/<卡>.md`（第二批）、`git show 4806305:RTK_main/docs/<tasks|reports>/WV2-<卡>.md`（WV2 批）、`git show 5363224:RTK_main/docs/tasks/<卡>.md`（M1/N2/O 批）、`git show aebb2a3:RTK_main/docs/tasks/<卡>.md`（IND1/N3a 批）取回。仍被 ADR、工具或验收引用的报告保留在 `docs/reports/`。

## 1. 已完成系列

| 系列 | 内容 | ADR | 关键提交 |
| --- | --- | --- | --- |
| T10–T16 | 工程骨架；手机/报警器帧协议（C 核心 + C++ 外观）；链路核心、OS 封装、NVS；经典蓝牙 SPP 多会话驱动与重连；应用框架与控制台 | 0002、0003 | `d1780c2`～`989c860` |
| G、H | 蓝牙字节流分流器：先 C 版（G1–G3），后按 ADR-0005 全部改写为 C++ `stream_demux` | 0004、0005 | `ca265a8` |
| I | 产品帧与 RTCM 走同一条蓝牙流 | 0006 | — |
| J | 执行器、数据中心、命令路由与服务拆分（旧 CommandDispatcher 退役，留作 golden 基准） | 0007 | — |
| R0–R8a | 代码组织：`main/` 分目录、模块类化、命名空间、doxygen、SPP 拆分、模块模板、组件改名、步骤表启动 | 0008 | `719580f`～`7850095` |
| T1a–T4、L0 | 追踪环、控制台 2 Mbaud 与命令分组、文本日志通道、组件日志级别 | 0009 | `bd613e5`、`ce8d3e6`、`27ceb60` |
| G-A、G-B | GNSS 组件（NMEA、Unicore/u-blox/ComNav 方言、控制器）与主程序集成 | 0010 | `6e2b27e`、`4ed9076` |
| K1–K5 | 数据通路与内存：typed FanoutRing、SPP 非阻塞发送、RTCM 直通、GNSS App 环、启动内存池 | 0011 | `5fa2861`～`1e03c15` |
| P3a–P3c | 接收机驱动类层次、输出计划闭环、型号子类、`$CONFIG` 回读 | 0012 | `c745093`～`90cff22` |
| Q1–Q4 | 编码技能符合性审计、修正、门禁覆盖扩大到全部自有源文件 | — | `52571fd`、`d436a2f` |
| S1–S5 | 可读性：lowerCamelCase 改名、函数 ≤ 60 行、拆分长文件、注释 | 0013 | `2bad7da`～`d0d3dff` |
| C1–C5a2 | 运行时配置：`nvs_fac` 出厂分区与 coredump、3 MB 应用槽、GNSS 配置持久化、早期配置与启动失败回退、`freset`/配对窗口、工作模式（流动站/基站自测/固定） | 0014 | `e400e74`～`abf1178` |
| B1、G-CM680 | 板型识别（GPIO35 ID 分压）与 P2 电源保持；CM680 接收机 | 0015、0012 | `a2deda2`、`9b405bf` |
| D1 | 控制台构建档位 DEV / PRODUCTION / NONE | 0016 | `b4d5488`、`3efe097` |
| N1、P1 | 设备名 `<产品>-<SN>`；旧手机协议兼容 | — | `61027b5`、`2729a52` |
| G-baud、G-optisens、Q1 门控 | 探测后切 460800；只在首次保存启动波特率；Optisens 家族；GGA 质量门控 | 0012 | `f07bee3`、`c94fcef` |
| W0–W8 | Wi-Fi 网页配置：按启动互斥的射频模式、SoftAP + httpd/WS、`web_proto`、网页前端与离线 mock、强制门户、页面重做 | 0017 | `4023131`～`f66389e` |
| H1、HB | 按构建计算堆预算，按官方文档调整 Wi-Fi/lwIP 内存 | 0017 | `37aafb4` |
| SV1–SV3 | 执行器异步命令总线；设置服务；手机与控制台改走设置服务；0x28 手机进入网页配置 | 0018 | `1105c35`、`a74bf94`、`5bd560f`、`489e2f7` |
| B2 | P2 电源键长按关机、关机序列（保存 → 静默 → 断电）、SGM41513 I2C USB 检测与充电待机；2026-11-23 P2 v1.41 主路径 HIL PASS（报告 `docs/reports/B2-power-key.md` §9） | 0015 | `612ff8a`、`65c2863`、合入 `00f73c2` |
| B3 | 充电芯片探测、GPIO27 USB 检测、电池 ADC、低电关机；P2 v1.41 HIL 通过（报告 `docs/reports/B3-charger-usb-battery.md` §8） | 0015 | 合入 `d2d4f44` |
| U1 | ZED-F9P 驱动：VALSET、NMEA 静默、星座/截止角、RTCM 帧边界下发；HIL 通过，RTK 固定解保持未测（报告 `docs/reports/U1-f9p-driver.md` §10） | 0012 | 合入 `56dd5ae` |
| U2 | F9P 1/2/5 Hz 定位频率与整数倍输出周期、NMEA 高精度（3 键 NAK 降级）；室内 HIL 通过（报告 `docs/reports/U2-ublox-rate.md` §8） | 0012 | 合入 `d3a3e3a` |
| T13F | 配对事件到达顺序修正（报告 `docs/reports/T13F-pairing-order.md`） | — | 合入 `ffc588b` |
| O1–O3 | 网页 OTA：固件侧、上传页与 mock、HIL 修正与 fence 分区；HIL 通过（升级 ~35 s、30 s 自动确认、并发 408、断 Wi-Fi、长按电源键中止） | 0019 | `04c2f12`、`33a7a09`、`0f18f66`、合入 `1b01eef` |
| OL1–OL6 | SH1106 OLED（共享 I2C0、WouoUI 子集）、开机自检/表盘/子页、真实关机进度、待机页、SDL2 模拟器、30 fps 节拍与局部刷新、两选项弹窗、COMM 页 SoftAP 信息；2026-11-25 P2 v1.41 + F9P HIL 通过（`oled bench 10` 30.0 fps / CPU 3.8% / i2c_errors 0；报告 `docs/reports/OL1-oled.md`、`OL2-oled-ui.md`） | 0020 | 合入 `2eb65ba`、`c2e9293` |
| PW1 | 关机参与者登记表（kSave/kQuiesce 外部登记）、保存超时 3 s、低电保持 120 s、`ShutdownReason::kWeb` 预留、电池/USB 终帧拆分、`power simbat` 低电 HIL 注入；DRAM +136 B / IRAM 0；2026-11-25 P2 v1.41 HIL 通过（长按/8 s 强制/控制台/低电 120 s/终帧插 USB/USB 在位关机；报告 `docs/reports/PW1-shutdown-participants.md` §4.1） | 0015、0020 | 合入 `7874dcd` |
| OL7 | 关机确认弹窗单选项（单击/双击确认、5 s 超时取消，Wi-Fi/配对仍两选项）、OLED 5 格电量（降 3 点/30 s、升 5 点/60 s 滞回、充电循环填充、拔 USB 保持 60 s、<10% 闪烁、simbat 立即重定格）；`PowerSnapshot` 增 `batterySimSession`；DRAM +8 B / IRAM 0；2026-11-26 P2 v1.41 HIL 通过（报告 `docs/reports/OL7-dialog-battery-bars.md`；滞回门限未经实测放电曲线校准） | 0020 | 合入 `a1a78e9` |
| MT1 | RU2-02 改频率 out 保存失败补偿写回旧 rate（补偿失败记 FW_LOGE、启动 F9P 对齐自愈）；t13 disconnect 测试同步修正（钩子原子安装，TSan 45/46，余 `t13_init_start_timeout` 既有 `s_spp` 竞争）；DRAM 0 / IRAM 0 / flash +288 B；2026-11-26 P2 v1.41 HIL：`gnss rate 5` 重启后保持 5 Hz、`gnss rate 1` 恢复（报告 `docs/reports/MT1-rate-save-t13-sync.md`） | 0014 | 合入 `b9a5ec4` |
| SP1 | SPP init 失败路径 `spp_server_objects_delete()` 会话/控制表复位移入 `s_spp_mux`，rx 流锁内摘下锁外删除；TSan t13 46/46 0 报告（基线 c349747 `t13_init_start_timeout` 失败）；DRAM 0（报告 `docs/reports/SP1-spp-init-fail-race.md`） | 0018 | 合入 `a9768f0` |
| MW1 | WiFi 模式堆诊断（`status.dev` 增 largest/internal；`diag`/`diag.tasks` 只读命令，单帧 ≤1024 B 超出截断标记）+ 回收（`esp_bt_mem_release` BTDM、web 帧池 16→10、UART TX 8192→2048；`rtcm.pipe` 保留供后续 4G/NTRIP/STA）；DRAM +48 B / IRAM 0；2026-11-26 整机 HIL：WiFi free 43,576→78,700 B（+35,124），min 25,524→73,956 B，largest 40,960→73,728 B（报告 `docs/reports/MW1-wifi-heap-diag.md`） | 0018 | 合入 `7e0765f` |
| N1 | EC600U 驱动 + 链路状态机（L1/L2/L3 恢复、无卡 60→300 s 退避上电、低电门控 <10% 不上电/≥15% 恢复、PW1 net_power 参与者 + log_drain 延后）；`net.*` 设置（默认关闭、改后重启生效）；4G 启用成本 ~10.9 KB 堆、min 48,636 B；2026-11-27 HIL PASS（步骤 3/5/6/7/9/10，1 h 堆 36 min 后持平）；待办：天线拔插（测试板天线座疑故障）、真实低电 ~15% 发射峰值（报告 `docs/reports/N1-cellular-link.md`） | 0018/0021 | 合入 `47772e5` |
| OL9 | OLED 网络 UI：状态栏固定槽位（4G 信号格+标识+上下行箭头预留、充电贴电池）、NET 入口与 4G/NTRIP/MQTT 详情、全屏告警层（4 类 24×24 图标、围栏 250 ms/其余 500 ms 闪烁 30 s 停闪）、定位页 RTCM 龄期/来源、设备页上次关机原因；DRAM +184 B / IRAM 0；oled stack_hwm 560 B（≥528）；2026-11-27 HIL PASS（报告 `docs/reports/OL9-oled-net-ui.md`） | 0018 | 合入 `a12cedb` |
| OL8 | OLED 打磨：Wi‑Fi 模式启动跳过 init 首帧、启动屏障后重置 UI（主机模型 Logo 最大间隔 175→66 ms）；网页 OTA 全屏进度/校验/成功/失败页（httpd 单写者快照，失败 3 s 回页，OTA 中按键屏蔽，PW1 关机页优先）；超框文本跑马灯（SSID/IP/设备名/SN/PN/版本）；DRAM +128 B / IRAM 0；2026-11-26 整机 HIL 目测 4 项通过，定量帧间隔/Wi‑Fi 耗时未测（报告 `docs/reports/OL8-oled-polish.md`） | 0020 | 合入 `eaa1904` |
| N2–N2i | NTRIP 客户端 + RTCM 来源仲裁（手机/NTRIP）、Nav 4G/NTRIP 配置页、LTE 开关与待机、Wi‑Fi 模式 LTE、GSV/0x0A、CM680 BESTPOSB 精度、GNSS 就绪前订阅；各卡报告 HIL 为 NOT_RUN，此后在 P2 整机随 M1/O2 系列长期运行（4G + NTRIP 挂载点出流、Nav 配置）通过，未逐卡记录 | 0018/0021 | 合入 `7131787` |
| M1–M1d2 | 蓝牙模式堆收缩：BT 模式内存削减、HIL 缺口、RAM 审计、`sys bufs` 峰值计数与 heap.phases、按实测峰值定尺寸（SPP RX 2048、reply 1312、rtcm.pipe 2048、UART RX 1536/1024，省 9,152 B）；P2 整机 Nav 最低堆 40,480 B（未达 40,960，引出 O2） | 0011 | 合入 `7131787`（报告 `docs/reports/M1*.md`，抓取 `docs/reports/m1d-hil/`） |
| GNSS 输出分层 O1、O2（ADR-0023，非网页 OTA 的 O1–O3） | O1：板型 `kRadio`/`kSd` 能力位与 radioModel，P2 电台 `NONE`、0x0014 → 02 02；O2：单个 4 KiB 多读者 GNSS 输出环（逻辑游标环形、独立锁、最慢读者独占前缀淘汰）、spp_worker 直接拉取、删除 stream.phone 与 BESTPOSB→GST 改写、会话 epoch 重绑；agy Neon 复审 2 blocker/3 major 已修；2026-11-30 P2 整机 HIL 通过：Nav 卫星页 10 min 最低堆 43,264 B、同句柄重连恢复、电台 NONE 与不支持提示（报告 `docs/reports/O1-product-caps-radio.md`、`O2-gnss-out-ring.md`） | 0023、0011 §13 | 合入 `7131787` |
| GNSS 输出分层 O3 + N3 + UART ISR IRAM | O3：驱动消息目录、每型号默认输出表（参照 SparkFun）、NVS blob v2 迁移与回滚、控制台/网页按目录显示；N3：`ntrip table` 后串流重开（LinkFsm 关闭/打开计数修正 R1–R10）；`CONFIG_UART_ISR_IN_IRAM=y`（IRAM +3,572 B，三处 UART 安装显式传 `ESP_INTR_FLAG_IRAM`，否则 console 重装时 IDF 日志递归 panic）；HIL 中修复 `gnss out` console 栈溢出。2026-11-30 P2 整机 HIL 通过：`ntrip table` ×8 恢复串流 L0、设置写入 ×15 `fifo_ovf=0`、最低堆 48,648 B（报告 `docs/reports/N3-ntrip-table-reopen.md`、`O3-gnss-msg-catalog.md`） | 0023、0021 | 合入 `5b1eae1` |
| N3a MQTT | EC600U 内置 QMT/SSL（TLS 1.2/8883，CA 随固件、按内容哈希上传 UFS 复用）；username=clientid=SN；上线 retain + 遗嘱；旧版遥测 5 s（无定位省略 gga）与 warning 下行解码；请求应答框架 `dev.caps`/`dev.status`（幂等 id、UNSUPPORTED/BAD_REQUEST）；设置键 `mqtt.*`（NVS `rtk/mqtt_v1`）、网页设置、控制台 `mqtt`；固件 1,765,408 B（余 10%）。2026-12-01 P2 整机 HIL 通过：模块 `EC600UEUABR03A03M08_01.200.01.200`，NTRIP 并发、4G 硬复位后重连+遗嘱、堆 min 44,300 B、net 栈余 1,216 B；测试 broker 证书需 DNS SAN（报告 `docs/reports/N3a-HIL.md`、`N3a-mqtt.md`） | 0021 | 合入 `4381e3a` |
| IND1 指示输出 | LED/马达/蜂鸣器（GPIO23/15/13）板表驱动 + 数据驱动节奏调度（PatternSpec 每路独立轨道、校验、默认表、掩码与、优先级仲裁 ≤6、马达 2 s/蜂鸣 3 s 导通上限）；esp_timer 无新任务；开机/关机提示；控制台 `ind`；重启/panic 安全关断。HIL 通过 2026-12-01（`docs/reports/IND1-indicators.md`），合入 `0902211`。固件余量 10.0%，N3b/WP-FENCE 需留意 Flash | | |
| FLASH1 体积优化 | 全局 -Os，GNSS/stream_demux/RTCM/BT/Web/OLED 热路径保留 -O2；IDF 日志 WARN；关闭未用 mbedTLS/WiFi 企业功能。镜像 1,769,856→1,623,536 B，OTA 余量 10%→17.4%。HIL 通过 2026-12-02（`docs/reports/FLASH1-size-opt.md`），用户接受压力用例 sats/pos 每分钟多丢约 4 帧 |
| TXQ WS 发送邮箱 | `kTxMailboxCap` 4→8（+4,144 B，仅 Wi-Fi 模式）。HIL 2026-12-02：压力用例 sats/pos 53～55→57～58 帧/分，heap min 54.8 KB PASS（`docs/reports/FLASH1-size-opt.md` 追加节） |
| N3b 服务器 warning 报警 | MQTT 旧版 `warning` "1" → 指示器 `server-warning`（LED/马达/蜂鸣 500/500，优先级 4：高于精度/低电、低于围栏），重复 "1" 刷新，10 min 安全超时；"2"、MQTT 停用/断开、关机停止，断线期间的 "1" 不补播；`warn_status` 仍只反映本地。HIL 通过 2026-12-02（`docs/reports/N3b-server-warning.md`） | 0021 | 合入 `30b3c2b` |
| WV2 | 网页 V2：TypeScript + Vite 重写（`main/web/app`，构建产物 `main/web/ui` 入库，固件仍由 `pack.py` 打包，gzip 硬上限 65,536 B，现 63,115 B）；侧栏分 Monitor/Configure/System 共 13 页、手机底栏；浅/深/跟随系统主题、中英文；Satellites（天空图、C/N₀）与 Position 页经新增 `tele.on/off` + `sats`/`pos` 帧（`ws-protocol.md` §8，2026-12-01 签字）；Correction 页 `status.corr`；修复 WS 被 httpd LRU 淘汰、连接看门狗；Vitest/Playwright 门禁 + `web_mock.py --scenario`。HIL-1（V1/V2 性能堆对比、OTA 防护）与 HIL-2（遥测 1 Hz、20 页巡检、task.link 余 656 B、最低堆 67,284 B）通过（报告 `docs/reports/WV2-HIL-1-smoke.md`、`WV2-HIL-2-telemetry.md`） | 0017 §8、0024 | 合入 `a9992fc` |
| F1 + F1b + F2 + G7b | 本地电子围栏 10×40 点存储/判定/蓝牙 0x60/0x61/0x62 与度分导入兼容（F1/F1b）、Wi-Fi 模式 MQTT 全模式运行与网页 `status.mqtt` 卡片（F2）、`-Os` 下 `substr` 引出 `functexcept.o` 修复（`fix/g7b-substr` G7b PASS）、蓝牙堆回收 +4.3 KB 与 Wi-Fi `kLink` 栈加固（496→1,312 B）。2026-12-02 整机 HIL 通过 Wi-Fi OTA、F2 全 6 项（含 Wi-Fi `warning="1"/"2"` 报警）及室外码 1/2/4 打点/进出围栏报警（报告 `docs/reports/F1F2-HIL.md`、`WP-FENCE-F1.md`、`WP-FENCE-F1b.md`、`F2-mqtt-wifi.md`） | 0026 | 合入 `95993ff` |
| WP-FENCE-SRV S0 | MQTT 围栏通信协议 v1.0 正式规范（`docs/protocol/mqtt_fence_protocol.md`）、3 个 Draft-07 Schema（`docs/protocol/mqtt/schema/*.json`）、12 操作 37 向量 + 18 消息向量 + 9 二进制记录向量（`docs/protocol/mqtt/vectors/*.json`）与自检脚本（`tools/mqtt_spec_check/check_spec.py`）；经 Codex（`gpt-6.2-sol`）与 Architect 交叉审批修订并冻结纳入 `docs/frozen.sha256`（报告 `docs/reports/WP-FENCE-SRV-S0.md`） | 0026 | 合入 `51a9e49` |
| WP-FENCE-SRV S1 | `server/fence-test/`：TS 协议库（直载 S0 Schema）、S0 设备模拟器、双向一致性工具（测服 12/12、测设备 31/31）、`fence-svc`（REST/WS/SQLite/MQTT/单账户认证与打码）、Vite+Leaflet 前端（Playwright E2E 13/13）与 Docker+Caddy 自签 HTTPS 部署；2026-12-03 已部署至 VPS `https://34.150.68.236` 并通过真实 mosquitto TLS 1.2 + 真机 `1826M0056`（legacy-n3a）+ S0 模拟器 CRUD/WSS 闭环冒烟，容器内存 ~48 MiB（报告 `docs/reports/WP-FENCE-SRV-S1.md`） | 0026 | 合入 `27a7852` |
| JSON1 零分配 JSON 解析器 | `components/web_proto` 新增零分配 `JsonParser`（12 B token DOM + 流式 `scanFlatObject` + 容错 `scanTopLevelId`），迁移 WS `Request.cpp` 与 MQTT `MqttProto.cpp`（45 新增单测 + 全部主机普通/ASan + G7b PASS，Flash +1,388 B，静态 DRAM 0，NetBlock +384 B）；2026-12-03 P2 整机 HIL 通过：BT 堆 min 45,328 B、`kNet` 栈 HWM 704 B（实测 `dev.status`/`dev.caps`/未知 op），Wi-Fi 堆 min 69,364 B、`kLink` 栈 HWM 1,312 B（含转义/重复键/`\u`/793 B 稠密帧压测），详见 `docs/reports/JSON1-zero-alloc-json.md` | 0017、0026 | 合入 `a1b9133` |
| F3a WebUI 体积精简 | `main/web/app` 切 terser（`passes=3`）+ `@gfx/zopfli`（WASM，`numiterations=100`）生成确定性 `main/web/ui/index.html.gz`，`tools/web_mock/pack.py`（纯标准库）解压逐字节比对一致才复用否则告警回退 `gzip -9`；gzip **64,013 B → 59,872 B（−4,141 B）**，距 65,536 B 硬上限余 5,664 B；WebUI 全门禁（Vitest 163/163、Playwright E2E 115/115、check:dist 5/5）+ `idf.py` + `g7b_check` + `frozen.sha256` + 真机 `HTTP 200 / 59,872 B` 全过（报告 `docs/reports/F3a-webui-shrink.md`） | 0017、0026 | 合入 `376575c` |
| F4 + S2 MQTT 围栏与真机联调 | 设备端完整实现 S0 v1.0.1 全部 12 项围栏/档案/批量原子事务操作（双组 `s0..s9`/`t0..t9` 原子切组 `meta` v2、2 页 `fence.get`、8 槽结构化重放缓存、报警档案全表修订版与 LED 周期轨道、UTF-8 原字节查重与 tombstone）；HIL 排查修复 EC600U HEX 模式 >471 B 下行截断（改 `AT+QMTCFG="dataformat",2,0,0` + `AtHeaderRawFn`/`State::kRaw` 原文直收）与 CM680 室内冷启动 2080 年份污染；静态 DRAM + `NetBlock` 净增 2,584 B（≤2,800 B 目标）、IRAM 0、15 套主机常规/ASan + G7b PASS；2026-12-03 P2 v1.41（`1826M0056`）↔ VPS `34.150.68.236:8883` S2 真机 HIL 通过：12/12 ops、40 点 `fence.put`（~975 B）+ 2 页 `fence.get`（664 B / CRC32 精确一致）、600–1,500 B 下行阶梯（1,500 B 262 ms、`rx_dropped=0`）、两轮整套 `bank 0→1→0` 原子提交、室内 `fence.changed` 报 2026 服务器时间、BT 堆 `min=42,660 B` / `kNet=752 B` / `kLink=944 B`（报告 `docs/reports/F4-mqtt-fence.md`、`WP-FENCE-SRV-HIL.md`） | 0021、0026 | `2d1573a`、`e2ab1d3`、合入 `1a412fd` |
| F3b 网页围栏/档案/校时 | 签字冻结 `docs/web/ws-protocol.md` §10（`a16dd6a`）；固件侧（`3f7d6eb`）与前端 WebUI V2 + `web_mock`（`c4c7936`）双线并行落地：`caps.fence`、`status.fence`、`time.sync`、2 页 `fence.list`、3 页 40 点 `fence.get` 离线 SVG 预览、`fence.patch/del`（含 `dup_name`/`not_found` 与外部修改冲突横幅）、16 类型 `alarm.profile.get/set`、单帧 `fence.log`；`index.html.gz = 65,494 B / 65,536 B`（余 42 B，未调大上限）、Vitest 174/174、Playwright 119/119、主机常规/ASan 242/242、G7b PASS；2026-12-03 真机 HIL 实测全 8 条 WS 命令、Web↔MQTT 跨通道 ~2.5 s 自动同步、`ts_src="browser"` 时间戳及 `GET / 65,494 B` 通过；HIL 发现并修复 Wi-Fi 模式 `kLink` 余栈跌至 416 B（移出 `fenceWriter`/`fenceLogEntries` 至 `WebModule::Runtime` 并将仅 Wi-Fi 生效的 `kWifiLinkStackBytes` 扩至 5,120 B，蓝牙模式 +0 B），复测 Wi-Fi `kLink=1,312 B`、`heap min=49,032 B`、BT `heap min=42,680 B`（报告 `docs/reports/F3b-fw-web-fence.md`、`F3b-ui-web-fence.md`、`F3b-HIL.md`） | 0017、0026 | `a16dd6a`、`3f7d6eb`、`c4c7936`、`a42fd30`、合入 `420bf5a` |
| WP-FENCE-SRV S3 + OLED MQTT + WebUI 72 KiB / 坐标编辑 | ① **S3 平台交接包与测试服坐标编辑**（`89192f5`）：`server/fence-test/web/` 新增与 Leaflet 双向联动的坐标列表编辑器（手动输入单点、批量粘贴 `lat,lon`、逐点编辑/删改顺序 + Type 联动报警档案，单测 210/210 + E2E 15/15 + 一致性 12/12 & 31/31）并已重新部署至 VPS `https://34.150.68.236`（`healthz mqtt:true`）；`docs/handoff/wp-fence-srv/` 完成不含测试服源码的 4 份平台交接文档；② **OLED MQTT 真实状态接入 + 固件 WS `cmd fence.put`**（`d215b6c`）：修复 `NET -> MQTT` 6 行全为 `--` 占位问题（静态 `s_mqtt_view`，`oled stack_hwm=480 B` 零退化）并实现 1–3 页分片 `fence.put`（Wi-Fi 专属草稿 +676 B，蓝牙态 +0 B）；③ **WebUI 排版优化 + 72 KiB 上限 + 新建与编辑坐标**（`7801651`）：gzip 硬上限按 ADR-0026 提至 **73,728 B**（`index.html.gz = 67,687 B`，余 6,041 B），修复 `#/fence` 顶部三列指标条与 `#<n> · 档案模式` 展示、修复 `#/network` MQTT 三行成对对齐，新增新建围栏与逐点/批量坐标编辑（Playwright 120/120）；2026-12-03 真机 HIL 通过 67,687 B 下发、3 页 40 点 `fence.put`→VPS 自动对账、1 页 4 点编辑读回，Wi-Fi `kLink=1,552 B`、`oled=480 B`、BT 堆 `min=42,436 B`（报告 `docs/reports/WP-FENCE-SRV-S3.md`、`OLED-MQTT-F3c-fw.md`、`Web-Fence-Polish.md`） | 0017、0020、0026 | `b5535df`、`89192f5`、`7e5cc5e` |
| NW1 + N3c(一) + NW2 4G MQTT 优化与 Nav 接入 | ① **NW1 跨任务交接主动唤醒**（`08e706c`、`2827d77`）：`FenceModule::postMqtt` 投递后 `xTaskNotifyGive` 唤醒 kLink（Wi-Fi/4G 模式 kLink 空闲等待改 `ulTaskNotifyTake`），`serveMqtt` 完成后经 `NetModule::wake()` 唤醒 kNet，不改协议/QoS/AT 流程；Flash +224 B、DRAM +16 B、IRAM 0；2026-12-04 4G MQTT HIL 各 20 次 A/B，中位数 `fence.list` 326.7→250.5 ms、`fence.get` 309.4→238.9 ms、`fence.patch` 516.3→451.7 ms，P90 `fence.list` 666.5→279.9 ms（报告 `docs/reports/NW1-mqtt-handoff-wake.md`）。② **N3c 第一部分：蓝牙 0x33 Nav IoT 接通 `mqtt.*`**（`4e60196`、`8a6668a`）：保持旧 86 B 布局（host 32 B ≤31、pass 16 B ≤15、port u32 小端、全 0 保留原值、密码不回读），扩展 `@86 ext_ver=1`/`@87 ca_flags`/`@88 ca_state`（查询 `payload[0]=1` 回 89 B，设置接受 86/88/89 B，`ca_custom=1` 且无有效 CA 回 `02 02`）；组写经 `setNetGroup` 事务提交后延迟应答；`mqtt.{enable,host,port,pass}` 开放手机写，`tls`/`interval` 仍仅本地；移除 `tb_cfg` 占位；Flash +956 B、DRAM −80 B（报告 `docs/reports/N3c-nav-iot-mqtt.md`）。③ **NW2 MQTT 失败诊断**（`454de02`、`6eb468d`）：`mqtt status` 新增 `last_step`/`last_error`（按来源翻译，如 `open:5 network/TLS`、`conn:5 not authorized`）/`last_error_ms`/`fails`（6 封顶）/`backoff_ms`，`tls_error=n/a`（EC600U MQTT 手册无 QMTOPEN 握手错误查询）；状态机/退避/AT 顺序不变；Flash +1,764 B、静态 DRAM +0（对象 +8 B 被对齐吸收）、NetBlock +8 B（报告 `docs/reports/NW2-mqtt-status-diag.md`）。2026-12-04 N3c+NW2 联合 HIL（`hil/n3c-nw2`，omp gpt-6.2-sol 执行）：主机常规/ASan 各 385 项、两版构建 0 warning、frozen 168/168；错误 CA 实测 `+QMTOPEN: 2,5`→`open:5`、错误密码 `+QMTCONN: 2,0,5`→`conn:5`；0x33 86/89 B 查询与 86/88/89 B 设置、全 0 保留、CA 前置条件、非法帧、软件重启持久化均通过；围栏 list/get/patch 各 10 次全首发成功、`rx_dropped=0`、kNet 栈 HWM 最低 608 B（报告 `docs/reports/HIL-n3c-nw2.md`） | 0021、0026 | 合入 `ab12253`（NW1）、`67a519e`（N3c+NW2） |
| N3d + N5 + N6 + N7 | ① **N3d MQTT 设备身份**（`ee6c65b`）：Client ID/Username 可配置（空或等于 SN 回退 SN），并入 `mqtt_v1` 166 B 单次写；顺带修复配置防抖阻塞 QMTCLOSE 致 `recv/mode` ERROR 无限退避（`e1e59b7`）；已知限制：Mosquitto 2.0.18 + MQTT 3.1.1 对越权订阅仍授 QoS1 并静默丢弃（`docs/reports/HIL-n3d.md` ④）。② **N5 卫星/基站消息**（`1485f28`）：UM980/982 SATSINFOA 3 s、BASEINFOA 5 s，F9P NAV-SAT 1 s（上限 3072 B，与 SATSINFOA 共用 latest 槽）；bench 为 CM680，新消息真机未测。③ **N6 NVS 记录合并**（`e3d5366`）：`gnss/base_v1`、`gnss/cfg_v1`、`net/apn_v3`、`rtk/ntrip_v1` 单次写，删 `ntrip_cfg` 迁移（开发期不做旧格式兼容）。④ **N7 0x11 挂载点**（`414866d`）：上限 32、满 16 字符名、应答缓冲移出 kLink 栈（BT 路径栈帧 896→208 B）。 | 0021 | `ee6c65b`、`1485f28`、`e3d5366`、`414866d` |
| N8 Nav LTE 预热 | 4G 关闭且允许 Nav 探测时，PHONE 会话首个 Nav 帧即触发 4G 待机预热（每会话一次，与 0x09 同一门控）；首个 0x09 等待 5 s→2.4 s（早于 Nav ~2.6–3 s 重发）。出厂态连接 ≥10 s 后进 LTE 页首屏即 READY/26；已知限制：连接后 ≤3 s 立即进 LTE 页首屏仍为 NOT_INSERTED/0，重入正常。Survey 不触发未真机测（主机配对失败，主机测试替代）。`docs/reports/HIL-n8.md` | — | `727bc8b` |

## 2. 进行中与未开始

| 项 | 状态 |
| --- | --- |
| C5b smartBase | 用户 2026-11-18 暂停 |
| C5c 其他输出去向 | 未开始，等用户确定去向种类 |
| 网络管理与差分来源扩展 | ADR-0025（NetManager、Wi‑Fi STA 承载、电台/手簿来源）已起草，用户 2026-12-01 决定暂缓 |
| IRAM 优化 | UART ISR 入 IRAM 后当前剩余约 15.6 KB（`hil/f1f2` 实测 15,673 B），用户要求后续优化 |
| 4G | ADR-0021 已批准（2026-11-26）：N1 驱动+链路（`47772e5`）→ N2 NTRIP+RTCM 来源仲裁（`7131787`）→ N3a MQTT 链路（`4381e3a`）→ N3b 服务器 warning 报警（`30b3c2b`）→ F2 Wi-Fi 模式 MQTT（`95993ff`）→ NW1 交接唤醒（`ab12253`）→ N3c 第一部分（0x33 接通 `mqtt.*` + CA 扩展字段）与 NW2 失败诊断（`67a519e`）。N3c 第二部分（0x34 分包 CA 上传，ID 待 App 确认）待定协议细节；任务卡 `docs/tasks/N3c-nav-iot-mqtt.md` |
| F1/F2 合入后遗留排查（明日分派） | `hil/f1f2` 已合入 `main`（`95993ff`，详见 `docs/reports/F1F2-HIL.md`）。待排查三项实测现象：① 蓝牙 SPP 建链后 `<50 ms` 的 ~4.4 KB 瞬态堆尖峰（`boot_min=36,948 B`，稳态 `free=43,576 B`）；② 室外反复修改围栏后约 10 s Nav 无法交互（事后 `status link` 见 `cong=2`、`rx=tx=521`，待开实时串口/trace 复现定位）；③ 围栏告警全屏页下 `oled` 栈余 `416 B`。 |
| N5 合入后 PHONE 堆低点排查 | N5（`hil/n5`，`docs/reports/HIL-n5.md`）HIL 堆预算记为 PASS（附记录）：BT 空闲低水位 41,344 B 达标；PHONE 会话建立后（启动后 51,749 ms，`spp=1`，4G/NTRIP 已连接）瞬时低点 32,992 B。未插桩对照 main 33,452 B / N5 33,016 B，差 436 B ≈ N5 常驻增量 416 B，低点为 main 既有问题，疑与上一行 ① SPP 建链瞬态尖峰同源，分配者待定位。 |
| WP-FENCE-SRV 与下一阶段 | `docs/tasks/WP-FENCE-SRV.md` 全系列 **S0（`51a9e49`、`bc505fd`）→ S1（`27a7852`）→ JSON1（`a1b9133`）→ F3a（`376575c`）→ F4+S2（`1a412fd`）→ F3b（`420bf5a`）→ S3 交接包 + OLED MQTT + Web/Server 坐标编辑（`89192f5`、`7e5cc5e`）** 均已闭环合入 `main` → 下一步推进 **B4（电池电量估算与充电防跳格优化）** 与外场补测（室外 `fence.alarm` / LED 目视）。 |
| B4 电池电量与充电防跳格 | 已实现未合入、HIL 未做：本地分支 `feat/b4-battery-soc`（仅本地，`40fa065` 实现 + `48541d8` 评审修复，2026-12-03；工作树已于 2026-12-04 移除，续做时 `git worktree add ../RTK_Main-b4 feat/b4-battery-soc`）。目标：解决插上充电器端电压 IR 抬升 ≥4,150 mV 导致 OLED 从 2 格秒变满格问题；按硬件能力三档自适应：① 有 SGM41513 I2C 轮询 `REG08.CHRG_STAT`（仅 `3` 充饱判满）；② 有可靠 `CHG_STAT` 引脚去抖判满；③ 无充电芯片/悬空 `STAT`（如新 F9P 板）锁存插电前基线 + 扣除瞬间阶跃 + 恒压高电压时长判满 + 充电单调限速与放电防反弹。 |
| Req-014 / Req-015（TLS + CA 更新，明日分派） | 当前仅 MQTT 走 EC600U TLS 1.2 且 CA 经 `CONFIG_RTK_MQTT_CA_PEM` 编译期写死。待规划：① NTRIP over TLS（`QSSLOPEN` + `ntrip.tls`）。2026-12-04 探测现用 caster `47.103.96.216:8080`（`Server:Singular Point /1.0`，挂载点 `Office` 在源表内）：8080 只回明文 NTRIP 源表，TLS ClientHello 被以明文应答（`wrong version number`）；443/2101/2102/2105/8443 等端口 TCP 可连但不应答任何数据，判断为前端防火墙/负载均衡占位、无 TLS 服务。因此该 caster 目前不支持 TLS，此项须先由服务端提供 TLS 端口；② 运行期 CA 信任库上传/更新（优先 Wi-Fi 网页，按需补蓝牙/MQTT 通道，满足 Req-015）；③ 实测并文档化 EC600U 密码套件；④ 配合 N3c 在 Nav 增加 TLS 开关（`APP-07`）与失败原因展示（`APP-09`）。N3c 第一部分已在 0x33 预留 `ca_custom`/`ca_state`，固件侧 `ca_state` 暂恒为 0；NW2 已提供控制台失败步骤诊断。 |
| 分区统一与旧配置迁移 | ADR-0022。C6 已合并（02083f5），完成分区统一、双实例 NVS 与网页手动切槽。C7 按 2026-11-26 修订仅迁移 SN/PN，`tools/ci/run_gates.sh --prefix c7 --base fec6ce8` 门禁 43/43。C7 已合并（ce429a9），HIL 通过：Arduino bootloader + V3.1（2560 B 旧 blob）网页 OTA 后迁移 2 字段、二次启动与 `freset` 不再迁移，见 `docs/reports/C7-legacy-eeprom-migration.md`。已知旧固件问题（仅记录，暂不修）：V3.1 网页 OTA 进度条按时间推进，约 48 s 无条件重启，上传慢于约 33 KB/s 会截断（`P2_V3.1_IDF/main/user_src/user_oled.c:440-535`）。 |

## 3. 待补的硬件验证（HIL）

- C5a：外场基站自测与基站 RTCM → 手机（见 `docs/reports/C5a.md` 末尾）。
- G-CM680：RTCM 注入未测；所有 RTCM 共用最后一个周期、`nmea bad` 每 5 s 加 1 的原因未查明、`unlog com1` 返回 ERROR。
- W0：CM680 星座 MASK/UNMASK 未验证，`gnss.const.*` 暂不支持。
- B1：E1 强制档与未知 ID 路径未测。
- B3：REG02/REG03 写入需在 CM680 P2 v1.41（有 SGM41513）补测；<10% 低电关机已由 PW1 `simbat` 注入实测（真实 ADC 低电链路仍未测）；新 F9P 板 I2C 只见 0x3C，充电芯片位置待原理图确认。
- U1：室外 + 基站下，接收差分期间修改截止角/星座，确认 RTK Fixed 不中断（未测）；接入差分后计划外 NMEA 计数 `ign=4` 原文未抓。
- U2：室外有星时确认 GGA 经纬度 7 位小数；SVNUMBERING 下真实卫星 `nmea.bad=0`；5 Hz 四星座 RTK + RTCM 满载下 VALSET 不超时、SPP 吞吐正常（均未测）。RU2-02（MT1 已处理）：改频率时 rate/out 两键仍分开保存，但 out 保存失败会补偿写回旧 rate，补偿也失败则记 FW_LOGE 并靠启动时 F9P 输出对齐自愈；host 测试已覆盖；正常保存路径 2026-11-26 真机通过，故障注入路径真机不可测。
- 门禁：`G2b-t13_host_check-asan` 的 `t13_disconnect_reuse_across_slots` 在高负载下偶发失败（测试同步竞态：`fake_wait_disconnect_returns` 早于 worker `spp_server_ctrl_settle_locked` 结算，见 `docs/reports/T13F-pairing-order.md`），单独重跑通过；MT1 已修正测试同步（shim 把 disconnect “已返回”推迟到 worker 结算之后），修复前 300 次中 2 次失败，修复后 1000 次 0 失败。
- B2：固件卡死时 10 s 硬关断 NOT_RUN；3V3/GPIO4/U3 波形未用仪表测；SGM41513 REG00–REG0B 位核对、`senseOnMv` 与硬关断时长校准、注入类项（按键毛刺、U3 30 s 未掉电回退、BT 拥塞、NVS 错误）未测；BT 关机时 SPP CLOSE 日志晚于 `device powered down` 约 0.49 s。
- HB：关闭 Wi-Fi 的构建最小空闲堆 80,776 B，低于 81,920 B 预算，用户已接受（该构建不发布）。
- 多张实现卡（C1–C4、P1、N1、G-baud*、Q1 门控、W1）的报告只有实现方结论 NOT_RUN，此后的整机 HIL 没有逐卡单独记录。
- O2：Survey（手机网络 RTCM）场景按用户决定未在 P2 测（P2 少用 Survey，后续产品适配）；原遗留“订阅为空时 spp_worker 15 次/s 空拉取”已在 O3（`9e270b5` 改由源通知置位 `pull_pending`）修复，2026-12-02 HIL 复测 Nav 期间仅 29 次 / 779 B。Nav 在搜星质量差时主动取消订阅（mask=0x00），属 App 约定，待反馈 App 开发。PSRAM 构建（`CONFIG_SPIRAM=y`）在 app_fw `kAtomicUsable` static_assert 失败（既有问题；P2 无 PSRAM）。
- WV2：台架天线在室内，Satellites/Position 有星、有解时的真机显示未验证（仅 mock）；真实 Android/iOS 强制门户窗口未测；OTA 408 后浏览器重投风险未测；WebKit E2E 只在容器内手动跑过。
- N2：各子卡 HIL 步骤未逐项执行；Survey 断开后设备 NTRIP 未自动恢复的现象（疑 0x12 写入 `ntrip.enable=0`）未复核。
- F1/F1b/F2（已合入 `main` `95993ff`，详见 `docs/reports/F1F2-HIL.md`）：F2 全部 6 项台架 HIL（含 Wi-Fi 模式 `warning="1"/"2"` 报警与 WS 联动）及室外码 1/2/4 打点与进出报警均已通过；剩余未测项为码 1/2/4 原始帧字节抓取、40 点 `0x61` 度分满长导入与满 10 槽堆/栈复测、写槽后/`meta` 前断电恢复。
- NW1：蓝牙模式下的交接延迟与 40 点 `fence.put` 前后对比未测（仅 4G MQTT `fence.list/get/patch` A/B）。
- N3c/NW2（`docs/reports/HIL-n3c-nw2.md`）：0x33 设置后物理断电重启保持、真实 Nav App 2.0.0 物联网平台页显示已于 2026-12-04 由用户人工确认通过；现场 MQTT 密码超过 0x33 密码字段 15 B 上限，App 无法设置该密码，只能经 Web/控制台，需告知 App；NW1 旧镜像 `last_error=5` 历史根因只复现了候选机制（CA 不匹配→`open:5`），原镜像无法确证。

## 4. 未合入分支

- **活跃未合入**（2026-12-04 工作树已移除，分支保留）：
  - `feat/b4-battery-soc`：B4 电池 SOC 估算，仅本地分支，待 HIL（见 §2 B4 行）。
  - `fix/oled-chg-label`（`80560a4`，已推送 origin）：无 I2C 充电芯片板（RN9523）OLED Power 页 CHG 由 "NO IC" 改为 CHARGING/FULL/IDLE；host 246/246、构建 0 告警，待 RN9523 实板目视确认后合入。
- **历史存档分支**：
  - `feat/w8-ui-agy`、`feat/w8-ui-codex`：W8 网页重做的两版落选候选（选用方案合入 `e0a3001`），存档。
  - `spike/w0-wifi-budget`：W0 Wi-Fi 内存预算试验代码，存档。
  - `feat/w9-web-layout`：网页 W1（消息速率折叠区等）旧版页面改造，已被 WV2 取代，存档。
  - `feat/sys-coredump`：DEV 构建 flash coredump 控制台命令，未合入，仅存分支（工作树与未提交任务卡已于 2026-12-01 按用户要求删除）。
- **已合入 `main` 待清理的旧特性分支/工作树**：无（2026-12-03 清理 21 个；2026-12-04 清理 `hil/n3d`、`hil/n5`、`hil/n6`、`hil/n7` 工作树与本地分支，origin 分支保留）。
