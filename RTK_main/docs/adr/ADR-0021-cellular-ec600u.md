# ADR-0021：P2 4G（EC600U）网络层：AT 驱动、链路管理、NTRIP 与 RTCM 来源仲裁

状态：**已批准**（2026-11-26，用户批准）。

维护控制台仅复用现有网络命令实现并增加运行期权限门控，不改变 EC600U 协议。
关联：ADR-0008（代码组织与堆分级）、ADR-0011（启动顺序与内存）、ADR-0015（P2 板级：4G UART 32/33、GPIO26 使能）、ADR-0016（控制台档位）、ADR-0018（设置服务；§2.6 4G 约束、Q3 预留 `kNet`）、ADR-0020（OLED 状态页）。
需求依据：`docs/requirements/P2-nextgen-customer.md`（REQ-006 断网自动恢复、REQ-017 无定位不发 GGA）；协议草案 `docs/protocol/mqtt_fence_protocol.md`（§9 待服务器/App 确认，§10 实现边界）。
硬件依据：`docs/hardware/P2/schematic/p2v1.41.pdf`（EC600U、`4G_PWREN`、`4G_UART_TX1/RX1` 1V8↔3V3 电平转换、备注“4G 峰值 2A”“去除多余的 4G 电路复位”）。
旧实现参考（只读）：`P2 V2.7/EC600.ino`、`GSM.ino`、`GSM_Task.ino`、`GSM_MQTT_EVENT.ino`；`文档类/Ntrip获取设置.txt`、`P2-4G优化调试表.xls`。

> 命名：N = Net（4G 网络层）。用户 2026-11-26 确认：模块为 **EC600U**，有可用 SIM 卡；第一期 = 驱动 + 链路 + NTRIP，MQTT 第二期；旧版 TCP JSON / ThingsBoard 上报**预留不急于实现**。

## 1 背景

- P2 v1.41 板载 EC600U（Cat.1），经电平转换接 ESP32 `GPIO32`(RX) / `GPIO33`(TX)，`GPIO26` 为 `4G_PWREN`（高有效）。当前固件把 GPIO26 作为安全输出置低（ADR-0015 §3），4G 从未工作。
- 手机 Nav 协议的 0x11 挂载点列表、0x12 NTRIP 配置、0x32 JSON 服务器、0x33 ThingsBoard 目前只是 RAM+NVS 存储占位（`components/link_core/services/PhoneCompatService.cpp:370-629`）。
- 旧固件（V2.7）问题：所有 AT 交互为 `delay(500)` 轮询 + `strstr`；NTRIP 用透传模式（`AT+QISWTMD=<id>,2`）占住 AT 通道，无法同时跑 MQTT；`GSM_NetState` 置位后从不复位，断网不恢复（REQ-006 缺口）；无定位也上传 GGA（REQ-017 缺口）。
- 内存约束：ESP32 无 PSRAM；链入 Wi-Fi 的镜像启动后最小空闲堆实测 58,624 B，门槛 40,960 B（ADR-0017 §3、HB 报告），余量约 17 KB。因此 TCP/TLS/MQTT 一律用 EC600U 内置协议栈，不在 ESP32 上跑 lwIP-PPP / esp-tls / esp-mqtt（`mqtt_fence_protocol.md` §10）。

## 2 决定

### 2.1 硬件事实与板级门控

| 项 | 值 | 来源 / 待确认 |
| --- | --- | --- |
| 模块 | EC600U（Quectel AT 指令集：`QICSGP/QIACT/QIOPEN/QIRD/QISEND/QMT*/QSSLCFG`） | 用户确认、原理图 |
| UART | ESP32 `UART_NUM_1`，RX=`GPIO32`、TX=`GPIO33`，8N1，无硬件流控；上电默认 115200，`AT+IPR` 切到 460800（旧固件同） | `GSM.ino:7-10`；UART0=控制台，UART2=GNSS（`CONFIG_RTK_GNSS_UART_NUM=2`） |
| 电源 | `GPIO26`=`4G_PWREN` 高有效；关机/USB 在位关机路径置低（ADR-0015 §2） | `GPIO.ino:24-27`、`P2_V2.7.ino:142` |
| PWRKEY / RESET_N / NET_STATUS / RI / DTR | 原理图出现在模块侧；旧固件 V2.7 与 V3.1 IDF 均只控制 `GSM_PWREN`=GPIO26，无任何 PWRKEY/RESET/NET_STATUS/RI/DTR 的 GPIO 定义或操作（Q1 已核对，见 §5） | **未接 ESP32（原理图确认）**：PWRKEY 经 R214 1 kΩ 接地自动开机，RESET_N/NET_STATUS/RI/DTR 悬空；唯一硬复位手段是 PWREN 断电重上 |
| 峰值电流 | 2 A（原理图备注） | 电池低电量 + 发射峰值可能引发掉压，N1 HIL 必测 |

- 使用已有的 `Feature::kCellular`（`main/board/BoardProfile.hpp:13`），仅 P2 v1.41 profile 带此特性。**无此特性的板型（E1 DevKit 把 GPIO26 用作电源保持，`main/board/products/E1DevKit.hpp`）绝不初始化 4G 模块、不触碰 GPIO26 与 UART1。**
- 射频模式：N1 初版默认 `RadioMode::kWifiConfig` 下 4G 断电；**后已由 F2 / ADR-0026 §8 放开**——`kWifiConfig` 下 4G、NTRIP 与 MQTT 均按配置正常运行（无模式门控），仅蓝牙关闭。

### 2.2 执行器 `kNet`

- 启用 ADR-0018 Q3 预留的第三个执行器：`name="net"`，**core 0，priority 8**（低于 kIo 9、kLink 10），`roundBudgetMs=20`，`watchdog=true`，静态栈（初值 4096 B，N1 用高水位实测定稿）。
- `kNet` 的 `wait` 阻塞在 UART1 事件队列（带超时），与 kIo 阻塞 GNSS UART 的模式一致；kNet 上的模块不得调用 `delay` 式忙等，所有超时用 tick 比较推进状态机。
- 只有 `Feature::kCellular` 且模块清单包含 Net 模块时才创建 kNet，其他板型零开销。
- `CONFIG_RTK_CELLULAR_ENABLE=n` 时，Net 模块及其缓冲、栈和 `net` / `ntrip` / `mqtt` / `http` 命令均不编入。网页省略蜂窝能力，Nav 挂载点查询返回既有空列表格式。按产品裁剪的线路行为见 [ADR-0032 §5](ADR-0032-product-provisioning.md#5-组件统一约定)。

### 2.3 代码组织（ADR-0008）

| 层 | 位置 | 职责 | 测试 |
| --- | --- | --- | --- |
| AT 引擎（纯逻辑） | `components/cellular/`：`AtEngine`（命令队列、行分帧、最终结果码 `OK/ERROR/+CME ERROR`、URC 分发、`>` 提示符与定长数据读） | 不含 IDF 依赖，输入字节 / 输出字节 | 主机测试 + 假 modem 脚本 |
| 链路状态机（纯逻辑） | `components/cellular/`：`LinkFsm`（§2.5） | 上电、注网、PDP、分级恢复决策 | 主机测试（时间注入） |
| 连接客户端（纯逻辑） | `components/cellular/`：`NtripClient`（N2）、`MqttClient`（N3 预留） | 基于 socket 抽象，不直接拼 AT 时序 | 主机测试 |
| 板级与模块胶水 | `main/modules/net/NetModule`：UART1 安装、GPIO26、执行器轮询、DataCenter 发布、设置/控制台/关机参与者 | 仅此处调 IDF | 门禁构建 + HIL |

- 运行期不分配堆：AT 收发缓冲、socket 读块、NTRIP 请求缓冲都是静态成员；`uart_driver_install` 在启动阶段一次性分配（计入 ADR-0011 启动预算）。

### 2.4 AT 通道规则

- **单通道复用，不用透传、不用 CMUX**：同一时刻只有一条 AT 命令在途；URC 随时可到，由行分帧器按前缀分发（`+QIURC`、`+QMTSTAT`、`+QMTRECV`、`+CEREG/+CREG`、`+CPIN`、`RDY`、`POWERED DOWN`）。
- socket 用**缓冲访问模式**（`AT+QIOPEN=...,<access_mode>=0`）：收到 `+QIURC: "recv",<id>` 后由 kNet 发 `AT+QIRD=<id>,1024` 分块取数，单块上限 1024 B，背压自然由读取节奏控制；这样 NTRIP 与后续 MQTT 能在同一 UART 上并存（旧固件透传模式做不到）。
- 发送用 `AT+QISEND=<id>,<len>` + `>` 提示 + 定长数据，单次 ≤ 512 B（NTRIP 请求、GGA 上行都小于此值）。
- 每条命令带独立超时（普通 300 ms～1 s；`QIACT` 150 s、`QIOPEN` 结果 URC 150 s，以 AT 手册为准，N1 卡列表）；连续 3 次无响应判定 AT 通道失效，交给 §2.5 L3 恢复。
- 开机同步：`AT` 连发直到 `OK`（≤ 10 s）→ `ATE0` → `AT+CMEE=2` → `AT+IPR=460800`（成功后本端切速，失败保持 115200 继续）→ `AT+GSN`（IMEI）→ `AT+QCCID`（ICCID）→ `AT+CPIN?`。

### 2.5 链路状态机与分级恢复（REQ-006）

```
Off ─(net.enable && 允许上电)→ PowerOn ─RDY/AT OK→ Sync ─→ SimCheck ─READY→ Register ─注册成功→ PdpUp ─QIACT OK→ Ready
 ↑                                                                                       │
 └──────────── L3：PWREN 断电 ≥ 2 s 重上（退避 30 s→60 s→120 s→300 s 封顶）◄── L2 失败 / AT 失效
```

| 级别 | 触发 | 动作 | 退避 |
| --- | --- | --- | --- |
| L1 连接级 | socket `closed` URC、NTRIP 有负载后静默 30 s、`QIOPEN` 失败 | 只重开该连接 | 2 s→4 s→…→60 s 封顶；连接打开成功后清零 |
| L2 承载级 | `+QIURC: "pdpdeact"`、L1 连续 5 次失败、注册丢失后恢复 | `QIDEACT`→`QIACT`，再重开所有已启用连接 | 10 s→…→120 s |
| L3 模块级 | AT 通道失效、SIM 异常后恢复、`QIACT` 连续 3 次失败、注册超时 180 s | 断电重启模块（PWREN 低 ≥ 2 s） | 30 s→…→300 s |
| SimCheck 无卡 | SimCheck 内 SIM 确认异常（非 READY、非 unknown：无卡/PIN/错误）持续 60 s | 整机断电重启（PWREN 低 ≥ 2 s，沿用 L3 断电路径与低电门控；不增 L3 计数、不锁存） | 60 s→120 s→240 s→300 s 封顶；见到 READY 清零；独立计数，不与 L1/L2/L3 混用 |

- **无卡恢复（HIL N1 step 5 失败后修订，2026-11-27 用户决定）**：EC600U 只在上电时探测 SIM，插回后不会自行重新读卡，故 SimCheck 不再无限等待：SIM 异常持续达到上表时长即整机断电重启，上电后读到 READY 则继续注册。该计时只在 SimCheck 内、`powerAllowed`/`startAllowed` 允许时有效（低电时模块本就被关断，不会被它拉起）。
- **L2 先查卡**：承载掉线进入 L2 后，重试前先即时发 `AT+CPIN?`（L2 退避留给其后的 `QIDEACT`）；非 READY 直接转 SimCheck，不做徒劳的 L2；掉线后快照的 SIM/注册置 unknown，重新查询前不得保持陈旧的 ready/home。
- 健康巡检：Ready 状态每 30 s 查 `AT+CSQ` 与 `AT+CEREG?`（顺带确认 AT 通道活着），结果发布到 DataCenter。
- APN：`net.apn` 为空时不发 `QICSGP`，用模块/运营商自动 APN；非空时 `AT+QICSGP=1,1,"apn","user","pass",<auth>`。
- 所有退避与超时常量集中在一个 `constexpr` 表，主机测试逐级覆盖。
- **Nav 待机与会话预热（N2f / N8）**：Nav 通过 0x09 SET 关闭 4G，或在重启后保存关闭且允许 Nav 探测（`navProbeAllowed=true`）时，4G 可进入最多 5 min 的 `standby`（释放原有 PDP、仅周期采样 SIM/CSQ，不激活 PDP）；待机不延长 5 min 窗口，断电冷却期与 `kNavProbeQuietMs = 5 s` 静默窗内拒绝重复唤醒；控制台/网页/OLED/Survey 主动关闭、`net power off` 或低电策略不允许时保持断电。N8 起，PHONE 会话收到满足门控的 Nav 帧（`appKindFromSender(sender) == AppKind::kNav`）即在 kLink 非阻塞投递一次 `requestNavProbe()` 预热待机（每会话门控通过后仅一次，4G 开启为空操作，断开重连按新会话受静默窗合并再触发；Survey/报警器不触发），同时 0x09 首查等待上限由 5000 ms 缩短至 2400 ms（短于 Nav 约 2.57 s 重发间隔），超时回快照；已知连上后约 6 s 内即打开 LTE 页首屏仍可能错一次，且 5 min 待机窗口自 Nav 会话首帧起算，连接后超过 5 min 才打开 LTE 页首屏仍为快照。

- G13 的空流等待位于 L1 之上。主动关闭并释放串流槽，G11 恢复不解除等待定位，也保留静默退避截止时间。其余连接仍按原恢复策略处理。

### 2.6 NTRIP 客户端（N2）

- NTRIP Rev1（HTTP/1.0 风格，`GET /<mount> HTTP/1.1` + `Authorization: Basic` + `User-Agent: NTRIP RTKMain/<ver>`），兼容旧 caster；响应接受 `ICY 200 OK` 与 `HTTP/1.x 200`；`SOURCETABLE 200 OK` 解析为挂载点列表（服务手机 0x11）。
- `ntrip.tls` 控制串流与源表共用的传输，默认 `0`（明文 TCP）。设为 `1` 时使用 EC600U 的 `QSSLOPEN/QSSLSEND/QSSLRECV/QSSLCLOSE`，PDP context 1，SSL context 1，缓冲模式。TLS 使用 `sslversion=3`（TLS 1.2）、SNI，并禁用会话缓存。`ntrip.ca_custom=1`（默认）时启用服务器证书认证及有效期和证书检查；`0` 时 `seclevel=0`，只加密不校验证书，也不上传 CA。命令和缓冲收包格式参见 [Quectel EC200U & EG91xU SSL Application Note V1.2 §2.2–2.3](https://www.quectel.com/content/uploads/2024/02/Quectel_EC200UEG91xU_Series_SSL_Application_Note_V1.2.pdf)。
- 严格校验（`ca_custom=1`）时，启用 TLS 前向 `ca/ntrip` 导入 caster 的 CA，并配置 caster 的 TLS 端口。设备将当前 CA 上传到模组 `UFS:ntrip.pem` 并校验上传结果。CA 缺失或不可用时保持断开，`ntrip status` 显示 `tls_ca_unavailable`。TLS 握手被拒（模组 `+QSSLOPEN` 结果 579：证书不受信、主机名不符或对端不是 TLS 服务）时显示 `tls_handshake`，并按连接恢复路径退避重试；TCP 不通（566 等）仍显示 `link`。模组不区分证书不受信与对端非 TLS，两者同为 `tls_handshake`。CA 变更触发会话重建，TLS 失败走连接恢复路径且保持 TLS。
- G13（REQ-021）：首次串流无需定位。进入 streaming 后静默 30 s 且本次无解码负载时，若请求至超时期间从未观察到通过 Q1、定位复核且不超过 5 s 的 GGA，则等待定位，首次有效帧即允许重开。判定独立于上行间隔。若有过有效帧，按连续空流次数等待 30、60、120、240、300 s（封顶）。任一串流负载字节清零计数，配置变更、手动启停及重启清除等待和计数。拉表独立，响应头超时、认证及传输错误沿用原处理。
- GGA 上行：取 **Q1 门控之后**的 GGA（ADR-0018 §2.6，满足 REQ-017），默认间隔 10 s，可配 0（不发）/1–60 s。
- 收到的 RTCM 按块交给 §2.7 仲裁，不在 kNet 内解析 RTCM 帧（帧完整性由 GNSS 侧容错，统计字节/块数）。
- 设置键（ADR-0018 注册表，归属 `Owner::kNet`）：`ntrip.enable`、`ntrip.host`、`ntrip.port`、`ntrip.mount`、`ntrip.user`、`ntrip.pass`（只写，读回打码）、`ntrip.gga_interval`。手机 0x12 的 112 B 报文映射到启用、主机、端口、挂载点和账号密码字段。0x11 返回最近一次 sourcetable。控制台与网页以单键方式读写 `ntrip.tls`、`ntrip.rev2`；配置存于 `ntrip/cfg` v3 记录（236 B，末字节 `ca_custom`，旧 235 B 记录读入时补为 `1`）。蓝牙 0x12 旧 112 B 写入保留 TLS、Rev2 和 CA 校验设置；124 B v1（phone_protocol.md N2h）可与基础字段在同一事务内写入 `tls`、`ca_custom`、`rev2`、GGA 周期和 RTCM 来源，`ca_custom` 目前只能经 0x12 v1 设置。
- N7：按源表顺序缓存前 32 个可用挂载点。名称最多 16 个 ASCII 字符，过长条目跳过并计数，源表总数仍包含这些条目和超出缓存容量的条目。Nav 0x11 每项固定 16 B，短名补零，满 16 字符时无结束符。含 4 B 前缀的最大负载为 516 B。Web 使用同一份源表缓存。
- MQTT 调用方（`Caller::kMqtt`）权限：初版对 `ntrip.*`/`net.*` 为 `locked`；**2026-12-15 起已由 ADR-0030（G6）修订**，在已验证证书的 TLS 会话下按白名单开放远程写（承载组走两段提交）。

### 2.7 RTCM 来源仲裁

- 来源：`kPhone`（蓝牙 App 转发，kLink）与 `kNtrip`（kNet）。同一时刻只有一个**活动来源**，非活动来源的数据丢弃并计数（新增丢弃原因 `kSource`）。基准站模式下两者都拒绝（沿用 `RtcmDropReason::kMode`）。
- 设置键 `rtcm.source = auto | phone | ntrip`，默认 `auto`：`ntrip.enable` 且 NTRIP 最近 5 s 内有数据 → NTRIP；否则手机。切换带 3 s 去抖，避免两路交替。
- `RtcmPipe` 目前是 kLink 单生产者流缓冲（`main/modules/gnss/RtcmPipe.hpp:20`）。N2 把写入端改为“仲裁后单写者”：活动来源判定与写入在同一把短锁内完成，保证任一时刻只有一个任务写入，消费者（kIo）不变。
- 仲裁状态与各来源计数发布到 DataCenter，供控制台、OLED（ADR-0020 COMM 页）、手机状态读取。

### 2.8 MQTT 与旧协议（N3a 修订，2026-12-01）

- N3a 使用 EC600U 的 `QMTCFG/QMTOPEN/QMTCONN/QMTSUB/QMTPUBEX/QMTRECV`，由 `QSSLCFG` 配置 TLS 1.2 及服务器认证。QMT 客户端与 SSL 上下文选用编号 2，PDP 复用 context 1，NTRIP 的 `QIOPEN/QSSLOPEN` 使用槽 0/1。
- kNet 在 `LinkFsm::configReady()` 后推进独立的 MQTT 会话，AT 阶段每次仅在共享引擎空闲时提交；先处理 LTE/NTRIP，再处理 MQTT。异步 QMT 结果不占 AT 队列。原有 QISEND 提示符数据上限保持 512 B。MQTT 定长发布与 CA 上传使用各自的限长，文件上传以整行 `CONNECT` 为提示符。QMT 失败独立按 1/2/4/8/16/30 s 退避（G11，封顶 30 s）；PDP 未就绪时清零计数，NTRIP 串流槽重开成功时唤醒退避中的 MQTT，注网和 PDP 恢复仍由 `LinkFsm` 负责。
- `QMTRECV`（F4 `e2ab1d3` 修订）：改用 `AT+QMTCFG="dataformat",2,0,0` 原文直收模式，应用下行/上行上限分别为 **1500 / 1024 B**（`MqttFence.hpp` `kRxBytes`），不再使用十六进制模式与 200 B 下行上限。关机为 MQTT 留最多 400 ms，随后执行 §2.9 的 LTE 收尾，沿用 PW1 的绝对 2 s 截止。
- 设置、遥测、上线与遗嘱、请求和事件遵循 [MQTT 协议 v1.0.1](../protocol/mqtt_fence_protocol.md) 及 [CA3](../protocol/mqtt/ca3/README.md) / [v1.1](../protocol/mqtt/v1_1/README.md) / [G6 `cfg.*`](../protocol/mqtt/cfg/README.md) 扩展（已移除旧版 ThingsBoard `v1/devices/*`）。`mqtt status` 发布会话与失败诊断，DEV 可暂停和恢复自动连接。
- 手机 `0x33` 已在 N3c / V3.1.2 接通 `mqtt.*`（v1–v3 扩展，最大 94 B，移除了 `tb_cfg` 占位），`0x32` 已接通 HTTP(S) 探测。围栏写操作、报警输出及存储已随 F1–F4 实施。

### 2.9 关机与电源

- Net 模块登记 PW1 关机参与者（`kQuiesce` 阶段）：依次 `QICLOSE` 各连接 → `AT+QPOWD=1`（等 `POWERED DOWN` ≤ 1.5 s）→ GPIO26 置低；总时长 ≤ 2 s，在 PW1 3 s 保存超时之内；AT 无响应时直接拉低 PWREN。
- USB 在位关机、低电关机路径同样关 4G（ADR-0015 §2 已规定）。
- 低电策略：电池 < 10%（`bat_pct`）时不再上电 4G；已在线则保持到低电关机流程，以免峰值电流叠加导致掉压（HIL 验证，见 §5 Q3）。

### 2.10 控制台（ADR-0016）与状态

- `net status`：状态机阶段、SIM/IMEI/ICCID（ICCID 部分打码）、CSQ、注册状态、PDP、各连接状态与重连计数、退避剩余时间（所有档位）。
- `net power on|off`、`net reset`（DEV 档）；`net at <cmd>`（仅 DEV 档，在 kNet 队列中排队执行，回显结果，禁止 `ATE1`/`AT+IPR`/`AT+QISWTMD` 等会破坏状态机的命令）。
- `ntrip status`、`ntrip connect|disconnect`（N2）。
- OLED COMM 页增加 4G 行（CSQ 格数 + 阶段缩写 + NTRIP 是否在收），具体排版随 N2 或 OL 后续卡。

## 3 内存与体积预算

| 项 | 预算 | 说明 |
| --- | --- | --- |
| kNet 静态栈 | 4,096 B（N1 实测高水位后定稿） | `.bss` |
| UART1 驱动 | RX 2,048 B + 事件队列 16 项，TX 0（同步写） | 启动阶段堆分配一次 |
| AT 行缓冲 / 发送缓冲 | 512 B + 512 B | 静态 |
| socket 读块 | 1,024 B | `QIRD` 单块上限 |
| NTRIP 请求 + 设置镜像 | ≤ 512 B | N2 |
| 状态快照、计数 | ≤ 256 B | DataCenter |
| **合计** | **≤ 9 KB DRAM（含 UART 驱动），IRAM 0** | 链入 Wi-Fi 的镜像最小空闲堆仍须 ≥ 40,960 B；关 Wi-Fi 构建门槛不变 |

- Flash 增量目标 ≤ 40 KB（N1+N2）。

## 4 分期

| 卡 | 内容 | 验收要点 |
| --- | --- | --- |
| N1 | P2 profile 打开 `Feature::kCellular`、kNet 执行器、UART1、GPIO26 上电/断电、`AtEngine`、`LinkFsm`（到 Ready + L1–L3 恢复框架）、`net.enable/apn/user/pass` 设置键、关机参与者、控制台 `net *`、DataCenter 快照 | 主机测试：AT 分帧/URC/超时、状态机全路径与退避；门禁全过；HIL：插 SIM 开机到 Ready、拔天线/飞行模式恢复、拔 SIM 后 L3、关机 ≤ 2 s、低电/峰值不掉压 |
| N2 | `NtripClient`（sourcetable、Basic 认证、门控 GGA）、`rtcm.source` 仲裁与 `RtcmPipe` 单写者改造、`ntrip.*` 设置键、手机 0x11/0x12 映射、OLED/控制台状态 | 主机测试：HTTP 响应解析、GGA 间隔、仲裁切换去抖；HIL：外场 4G NTRIP 到 RTK Fixed、断网 60 s 内恢复、手机/NTRIP 切换 |
| N3（预留） | EC600U MQTT/TLS、电子围栏协议、旧版 JSON/ThingsBoard 兼容 | 等 `mqtt_fence_protocol.md` §9 答复后另起卡 |

## 5 风险与待确认

1. **Q1 PWRKEY/RESET_N 是否接 ESP32 — 已核对旧固件（2026-11-26）**：V3.1 IDF（`P2_V3.1_IDF/main/user_include/user_ec600.h:8` `GSM_PWREN 26`；`user_src/user_gpio.c:18-28` 初始化置低、自检马达 500 ms 后置高；`user_src/user_gsm.c:10-19` `uart_init(UART_NUM_1,115200,…,TX=33,RX=32)` + RX 缓冲 4 KB、延时 1 s 后 `EC600_baudrate_init(460800)` 在 460800/9600/115200 间轮询发 `AT+IPR` 最多 40 次×100 ms）与 V2.7 一致，均无 PWRKEY/RESET 控制；关机路径的 `GSM_PWREN` 置低与 `AT+QPOWD` 在 `user_src/user_key.c:149-151` 被注释掉。结论：N1 按仅 PWREN 实现，L3 = 断电重上；上电到 AT 可用时间、断电最短保持时间在 HIL 实测；原理图 `p2v1.41.pdf` 第 8 页（U38A EC600U）已核对：pin 74 `PWRKEY` 经 R214 1 kΩ 直接接地（上电即自动开机），pin 75 `RESET_N`、pin 53 `NET_STATUS`、pin 40 `MAIN_RI`、pin 39 `MAIN_DTR` 均悬空未引出；pin 76 `VDD_EXT` 输出 `VCC_1V8` 给电平转换；VBAT 经 Q6 SI2333DS（P-MOS）+ Q7 2N7002 由 `4G_PWREN` 控制（高有效，R109 1 kΩ 下拉，ESP32 未上电时默认断电）。因此模块无法软开关机/硬复位，只能 `AT+QPOWD` 或断 PWREN。
2. **Q2 460800 波特率稳定性**：电平转换（1V8↔3V3）下高波特率误码需 HIL 统计；不稳则固定 115200（NTRIP 1 Hz RTCM 约 1–2 KB/s，115200 足够）。
3. **Q3 峰值 2 A 与掉压**：低电量 + 注网发射峰值可能触发 BOD 或 SGM41513 限流，N1 HIL 用 `simbat` 之外的真实低电量测试。
4. **Q4 Wi-Fi 配置模式下 4G 断电（已由 F2 / ADR-0026 §8 决断放开）**：经实测堆余量后已放开 Wi-Fi 模式下 4G/NTRIP/MQTT 正常运行。
5. **Q5 EC600U 固件版本与 TLS 密码套件（G4 已实测决断，2026-12-17）**：
   - 实机版本：`EC600UEUABR03A03M08_01.200.01.200`（P2 v1.41 SN `1825L0001`）。
   - **TLS 版本**：`AT+QSSLCFG=?` 返回 `"sslversion",(0-5),(0-4)`（`0=SSL3.0 / 1=TLS1.0 / 2=TLS1.1 / 3=TLS1.2 / 4=All`），**仅支持至 TLS 1.2，不支持 TLS 1.3**。固件经 `cellular::SslContextConfig` 对全部 SSL 上下文（NTRIP ctx 1 / MQTT ctx 2 / HTTPS ctx 3）强制配置 `sslversion=3`（仅 TLS 1.2）、`sni=1`、`session_cache=0`、`ignorelocaltime=0`、`ignorecertitem=0`。
   - **密码套件策略（决断：保留模组默认 `0xFFFF`）**：EC600U 的 `AT+QSSLCFG="ciphersuite",<ctx>,<value>` 仅支持锁定**单一**套件码或全开 `0xFFFF`，不支持配置多选白名单；锁定单套件会导致 RSA/ECDSA 证书或不同服务端（如 Mosquitto、PointPerfect Flex、HTTPS）互操作失败。2026-12-17 在 `34.150.68.236:8883` 实测抓包确认，模组在 `0xFFFF` 下发送的 TLS 1.2 `ClientHello`（`0x0303`）共宣告 85 个套件 + `0x00FF`（SCSV），且客户端偏好顺序将现代 PFS+AEAD 套件排在最前：
     - 首选序列：`0xCCA8`（`ECDHE-RSA-CHACHA20-POLY1305`）、`0xCCA9`（`ECDHE-ECDSA-CHACHA20-POLY1305`）、`0xCCAA`（`DHE-RSA-CHACHA20-POLY1305`）、`0xC02C`（`ECDHE-ECDSA-AES256-GCM-SHA384`）、`0xC030`（`ECDHE-RSA-AES256-GCM-SHA384`）、`0x009F`（`DHE-RSA-AES256-GCM-SHA384`）、`0xC02B`（`ECDHE-ECDSA-AES128-GCM-SHA256`）、`0xC02F`（`ECDHE-RSA-AES128-GCM-SHA256`）。
     - 椭圆曲线（Supported Groups）：含 `secp256r1 (0x0017)`、`secp384r1 (0x0018)`、`secp521r1 (0x0019)`、`x25519 (0x001D)`、`x448 (0x001E)` 等 13 组；签名算法涵盖 SHA-224/256/384/512 + ECDSA/RSA。
     - 与测试 broker 实测 `ServerHello` 实际选定 `0xC02C`（`TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384`）。
   - **服务端配置要求**：服务端须启用 TLS 1.2 并仅开放现代 PFS+AEAD 强套件（推荐 `ECDHE-ECDSA/RSA-AES128/256-GCM-SHA256/384` 或 `ECDHE-ECDSA/RSA-CHACHA20-POLY1305`），禁用 SSL3.0/TLS1.0/TLS1.1 及非 PFS/弱套件。
   - `QIRD` 单块上限与 `QMTPUB` 长度上限已随 N3a/F4 实测通过（1,500 B 下行无截断）。
6. **Q6 旧 App 兼容**：0x12 报文布局保持不变；旧 App 若依赖透传模式下的行为（如挂载点刷新时序），N2 HIL 用旧 App 验证。

## 6 备选方案与否决理由

| 方案 | 否决理由 |
| --- | --- |
| PPP + lwIP + esp-mqtt / esp-tls | 每条 TLS 会话数十 KB，Wi-Fi 镜像堆余量约 17 KB，放不下 |
| 透传模式（旧固件 `QISWTMD 2`） | 占住 AT 通道，NTRIP 与 MQTT 无法并存，URC 也收不到，断网检测只能靠超时 |
| CMUX 多路复用 | EC600U 支持，但实现复杂、需额外缓冲；单通道 + 缓冲访问模式已满足 2–3 路连接 |
| 放在 kLink 或 kIo 执行 | ADR-0018 §2.6 已否决：网络时延不可控，拖慢蓝牙链路与 GNSS 读 |

## 7 修订记录

- 2026-12-22（栈与缓冲余量加固）：`AppContext::kNetStackBytes` 由 4096 B 扩至 4608 B（应对 TLS/CA 与 1.5 KB MQTT 帧叠加峰值，原 HWM 最低 608 B），`NetModule::kUartRxBufBytes` 由 1024 B 扩至 1536 B。
