# ADR-0025 网络管理器与多源差分

- 状态：提议（用户 2026-12-01 已答复待定问题，见“用户决定”；暂缓实施，内存门槛未验证）
- 日期：2026-12-01
- 范围：网络承载调度（4G / Wi-Fi STA）、网络使用方（NTRIP、源表、MQTT、NTP、在线 OTA）、RTCM 来源仲裁扩展（NTRIP / 电台 / 手簿）、WebSocket v1 能力与状态、OLED

## 背景

当前固件（P2）的事实：

- 网络只有 4G。`main/modules/net/NetModule` 管理 EC600U（ADR-0021）：上电、`LinkFsm` 链路状态机、低电量门控（`NetPolicy.hpp`），以及 NTRIP 客户端（槽 0 码流、槽 1 源表）。TCP 走 EC600U 内部协议栈（`AT+QIOPEN/QISEND/QIRD/QICLOSE`），不经过 ESP32 的 lwIP。
- Wi-Fi 只有 SoftAP 配置模式，代码在 `main/modules/web/WebServer.cpp`。ADR-0017 规定蓝牙与 Wi-Fi 按启动互斥：进入 Wi-Fi 模式时释放 BT 控制器内存，所以 Wi-Fi 模式下手簿（BT SPP）不能提供差分。
- 差分来源只有两个：`ntrip`（承载 `cell`）和 `phone`（承载 `bt`），由 `components/cellular/src/RtcmArbiter.cpp` 仲裁：`auto` 模式下 NTRIP 在 5 s 内有数据就选 NTRIP，否则选手簿；切换需稳定 3 s；基准站模式全部拒收（ADR-0024）。
- 没有网络管理器。NTRIP 直接依赖 4G 模块；固件里没有 MQTT、NTP 或在线 OTA 的使用方。

后续要加 Wi-Fi STA（连路由器拉 NTRIP）和电台（UHF 直收 RTCM）。一台设备可能同时插着 SIM 卡、又在已配置路由器的覆盖范围内，需要明确：

1. 由谁决定用哪个网络，以及何时切换；
2. NTRIP 等使用方如何在两种不同的协议栈上工作；
3. 差分来源从 2 个扩到 3 个以上时怎么仲裁。

SparkFun RTK Everywhere 的做法可作参考：`NetworkManager` 统一管理以太网、Wi-Fi、蜂窝，按用户可调的优先级选默认网络；各使用方（NTRIP Client/Server、MQTT、NTP、OTA、TCP/UDP）向它登记需求，网络掉线时由它通知使用方重连。我们只借鉴这种结构，不复制代码。

## 决策

### 1. 分成两层，职责不交叉

| 层 | 管什么 | 不管什么 |
|---|---|---|
| 网络管理器 `NetManager` | 承载（`cell`、`wifi`）的上电、连接、健康判断、优先级与切换；按使用方的需求开关承载 | 不看 RTCM 内容，不决定差分来源 |
| 差分仲裁 `RtcmArbiter`（扩展） | 在 `ntrip`、`radio`、`phone` 之间选当前来源，保持现有单写者 `RtcmPipe` | 不关心 NTRIP 走的是哪个网络 |

NTRIP 无论走 4G 还是 Wi-Fi STA，来源都是 `ntrip`，只是 `link` 不同（`cell` / `wifi`），与 ADR-0024 一致。

### 2. 承载接口

每种承载实现同一组接口（名称为草案）：

```cpp
class INetBearer {
public:
    virtual BearerId id() const noexcept = 0;            // kCell / kWifi
    virtual BearerState state() const noexcept = 0;      // kOff / kStarting / kUp / kDegraded / kFault
    virtual void setWanted(bool wanted) noexcept = 0;    // 由 NetManager 调用，承载自己负责上电/连接
    virtual ISocketFactory& sockets() noexcept = 0;      // 打开 TCP 连接
};
```

- `cell`：包装现有 `NetModule` / `LinkFsm`，套接字仍是 EC600U 内部栈（AT 通道）。
- `wifi`：ESP32 Wi-Fi STA + lwIP 套接字。
- `ISocketFactory` 屏蔽两种协议栈的差异（connect / send / recv / close / 超时）。NTRIP 客户端改为依赖这个接口，而不是直接发 AT 命令。这是本 ADR 改动最大的部分：现有 `NtripClient` 与 AT 槽位绑定，需要拆开。

### 3. 使用方登记需求

使用方（NTRIP 码流、NTRIP 源表、今后的 MQTT / NTP / 在线 OTA）不直接操作承载，而是向 `NetManager` 登记：

```cpp
NetLease lease = netManager.request(NetUser::kNtripStream, NetNeed::kAny);
// lease.ready() / lease.bearer() / lease.sockets()；承载切换时收到 onBearerChanged 回调，自行重连
```

- 没有任何使用方时，`NetManager` 关闭所有承载（省电，保持现有“未启用 NTRIP 不开 4G”的行为）。
- 使用方可指定 `kAny`、`kCellOnly`、`kWifiOnly`（如以后计费敏感的大流量 OTA 只走 Wi-Fi）。
- 现有 EC600U 套接字槽位数（connectID 0–2）作为 `cell` 的容量上限，超出时 `request` 返回忙，不排无界队列。

### 4. 承载优先级与切换

- 默认优先级：`wifi` > `cell`（局域网免流量、通常延迟更低；SparkFun 默认也是 Wi-Fi 优先）。用户可在网页设置中调整，新增设置键 `net.priority`（取值 `wifi,cell` / `cell,wifi`），按现有 `set` / ACK 语义持久化。
- 判定“可用”：Wi-Fi 已关联并拿到 IP；4G 处于 ADR-0021 链路状态机的 Ready。只“有信号”不算可用。
- 故障转移：当前承载不可用持续 ≥ 5 s 才切到下一个可用承载；切换时通知所有使用方，NTRIP 在新承载上重连（重新发请求和 GGA）。
- 回切：高优先级承载恢复后需稳定 ≥ 30 s 才切回，避免在信号边缘来回跳。回切同样会让 NTRIP 断开重连一次，所以要设这个滞后。
- 4G 按需上电，不做热备：只有存在需要网络的使用方时才上电。使用方由保存的配置决定，例如关机前已启用 NTRIP / MQTT，下次开机读取保存的配置后登记需求，4G 随之上电；没有使用方则保持断电。（用户决定 2026-12-01）
- 低电量门控（`NetPowerGate`）继续只作用于 `cell`。

### 5. 差分来源仲裁扩展

来源扩为 `ntrip`、`radio`、`phone`，承载 `cell` / `wifi` / `radio` / `bt`。

- `rtcm.source` 取值扩为 `auto`、`ntrip`、`radio`、`phone`；旧取值语义不变。
- `auto` 模式：按 `rtcm.priority`（默认 `ntrip,radio,phone`）从高到低，选第一个在 5 s 内有新鲜数据的来源；切换仍需 3 s 稳定。默认 NTRIP 优先的理由：网络 NTRIP 通常来自 CORS / 网络 RTK，覆盖范围和可靠性较好；电台在野外无网时作为后备。用户可改。
- 固定模式（`ntrip` / `radio` / `phone`）：只收该来源，其余计入 `drop`，与现有行为一致。
- 基准站模式仍拒收所有输入。
- 不做多源 RTCM 合并：同一时刻只有一个来源写入 GNSS 模块，避免把不同基站的数据混在一起导致解算错误。

### 6. 与蓝牙 / Wi-Fi 互斥的关系（关键约束，未验证）

ADR-0017 §3 实测（P2 v1.41，2026-11-19）：BT 与 Wi-Fi 同时常驻时空闲堆只剩约 3.7 KB，远低于 40 KB 门槛，所以才规定按启动互斥。

Wi-Fi STA 拉 NTRIP 意味着：在**蓝牙模式**下也要开 Wi-Fi（否则手簿连不上、用户也看不到设备），这正是被 ADR-0017 否决过的组合。因此：

- 本 ADR 的 `wifi` 承载**在 P2 上默认不可用**，`corr.links` 不发布 `wifi`，网页显示为“不支持”（与当前链路卡一致）。
- 只有在下列任一条件满足后才能启用：
  1. 新板型使用内存更大的芯片（如带 PSRAM 的 ESP32 / ESP32-S3），并在该板型上实测 BT + Wi-Fi STA + NTRIP 运行时最小堆 ≥ 40 KB；或
  2. P2 上通过裁剪（例如蓝牙改为仅 BLE、缩小 Bluedroid / lwIP 缓冲）实测满足同一门槛。
- 在满足条件前，Wi-Fi 配置模式下（BT 已关）也不打算让 STA 拉 NTRIP 码流，因为该模式是临时配置用途，空闲会回落到蓝牙模式。

电台同理：P2 没有电台硬件（ADR-0023 的板级事实），`radio` 只对带电台的新板型发布。

### 7. 协议与界面（WebSocket v1 兼容扩展）

- `caps["corr.links"]` 继续只列已实现的承载，可新增 `"wifi"`、`"radio"`；旧网页忽略未知值。
- `status.corr.link` 可为 `wifi`、`radio`；`status.corr.rx` 增加 `radio` 计数。
- 新增可选状态组 `status.net`：`{bearer:"cell"|"wifi"|"none", wifi:{state,rssi,ip}, cell:{…沿用 cellular…}}`，只在支持多承载的固件发布；现有 `cellular` 组保持不变，保证旧网页可用。
- 新设置键：`net.priority`、`rtcm.priority`、`wifi.sta.ssid`、`wifi.sta.pass`（密码按现有 `clearBy:"ack"` 规则，只回报是否已设置）。
- 帧大小：新增字段需在 `tools/main_host_check/WebServerCheck.cpp` 的最坏情况检查中保持 status 帧 ≤ 1024 B（当前最坏 925 B，余量约 99 B，新增 `net` 组很可能超出，需要拆成独立的低频帧或精简字段名——实现前先算）。
- 网页：差分页现有四张链路卡（4G NTRIP / Wi-Fi STA NTRIP / 电台 / 手簿）直接对应；Network 页增加承载优先级与 Wi-Fi STA 配置。
- OLED：差分来源显示改为“来源 + 承载”，如 `NTRIP·4G`、`NTRIP·WiFi`、`Radio`、`App`，替代现在笼统的 “Ntrip”。

### 8. 不做的事

- 不做多网卡同时承载同一使用方（不做链路聚合）。
- 不做 NTRIP Server / 基站上传（另立 ADR）。
- 不做以太网承载。
- 不改变现有 4G 状态机的恢复策略（ADR-0021 §2.5）。
- 不在未满足 §6 内存门槛的板型上启用 Wi-Fi STA。

## 实施顺序（批准后）

| 步骤 | 内容 | 前置 | 验证 |
|---|---|---|---|
| NM0 | 内存可行性测量：P2 上 BT 模式 + Wi-Fi STA 最小化配置的堆；目标板型同测 | 无 | HIL 记录 min heap / largest block |
| NM1 | `ISocketFactory` + `cell` 承载包装，`NtripClient` 改用接口；行为与现在逐字节一致 | 无 | 主机测试 + 现有 cellular 测试 + HIL NTRIP 回归 |
| NM2 | `NetManager`（登记、开关承载、单承载时等价于现状） | NM1 | 主机测试：无使用方关 4G、使用方登记开 4G |
| NM3 | 差分仲裁扩为 3 源 + `rtcm.priority`（电台接口留空实现） | 无 | `test/cellular/TestRtcmArbiter.cpp` 扩展 |
| NM4 | `wifi` 承载 + 优先级 / 故障转移 / 回切滞后 | NM0 通过、NM2 | 主机测试状态机 + HIL 拔 SIM / 关路由器 |
| NM5 | WebSocket / 网页 / OLED 扩展 | NM3、NM4 | 协议主机检查（帧 ≤ 1024 B）、E2E、HIL |
| NM6 | 电台承载（新板型） | 硬件 | HIL |

NM1–NM3 在 P2 上即可完成且不改变用户可见行为，可先做；NM4 取决于 NM0 的内存结论。

## 用户决定（2026-12-01）

1. 后续板型会换内存更大的芯片（如带 PSRAM）。§6 的 Wi-Fi STA 在新板型上实测 min heap ≥ 40 KB 后启用；P2 维持不发布 `wifi`。
2. 默认优先级采纳：承载 `wifi` > `cell`；差分 `ntrip` > `radio` > `phone`。
3. 4G 只按需启动，不做热备：由保存的配置决定是否有使用方（NTRIP / MQTT 已启用 → 开机即上电），见 §4。
4. MQTT 与 NTRIP 同样按保存的配置启用：配置为启用时开机向 `NetManager` 登记，4G 随之上电。MQTT 客户端走 `ISocketFactory`，不再走 EC600U 的 `AT+QMT*`。

本 ADR 仍暂缓实施（用户 2026-12-01：“ADR 先放着”），排期另定。
