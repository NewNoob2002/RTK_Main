# N2d — Wi-Fi 配网模式下的 4G 和 NTRIP

本地实现提交为 `b69381e`、`d94c549` 和 `f82d6f8`。工作树为 `feat/n2-ntrip`。任务卡基线为 `338e0bc`，其父提交 `bebd372` 的固件和主机测试源码相同。门禁基线为 `60b2218`。构建目标为经典 ESP32，板级路径按 P2 v1.41 的 EC600U 配置验证。

## 实现

- `BootBuffers` 和 `BootFlow` 在蜂窝板正常启动时为两种射频模式分配 NetBlock 和 kNet 栈，并通过现有 NetModule 初始化安装蜂窝 UART。空白 NVS 的设备同样预分配，PWREN 保持低电平。关机门控要求断电。电量低于 10% 时禁止新上电，在线模块随 PW1 低电关机流程断电，回升到 15% 后解除新上电限制。
- 网页、Nav 和控制台共用设置事务。启用受理后发布当前开关和待落盘状态，kNet 只确认本次 APN 配置对应的 PDP Ready，kLink 上的 StorageModule 单写 NVS。关闭请求先保存关闭值，再由 kNet 停流、关槽、去激活并断电，沿用 N2c 的 2 秒截止。网页一次保存时先提交 APN、用户名、密码及鉴权的改动，再发起启用。已在线时继续使用 N2c 的 1 秒合并窗口重拨。
- `WebModule` 和 `WebLogic` 从 DataCenter 实时快照生成 4G phase、SIM、CSQ、IP 和 NTRIP 状态，移除了供网页读回旧蓝牙状态的 RTC 摘要。网页密码回读继续使用空值与 `set` 标记，状态和源表应答不携带凭据。
- 网页保存 caster 后可在 PDP Ready 时请求 `ntrip.table`，由 kNet 复用源表缓存和槽 0，按请求 ID 异步应答。网页可选取挂载点并经设置服务保存，等待源表期间也能保存或关闭 4G。源表查询完成后按 NTRIP 配置恢复流连接。启用 NTRIP 且配置有效时，Wi-Fi 配网模式使用相同的 RTCM 来源规则。auto 沿用 5 秒新鲜窗与 3 秒去抖，强制来源按 `rtcm.source`，基准站拒绝两路注入。
- kNet 保持 core 0、优先级 8、20 ms 轮次预算，并阻塞等待 UART 事件。SoftAP 与 LTE 并行运行沿用现有电源和调度规则。

## 待裁决

- 网页源表的并发和超时规格由实现选择。最多保留一个网页等待者，与已有拉表共享 kNet 序号，重复网页请求回 `busy`。设备侧应答预算为 31 秒，浏览器等待 33 秒。源表最多回 15 项，网页只列出可保存的挂载点名。
- ADR-0021 §2.1 和 Q4 仍记录 N1 的配网断电默认值。N2d 按本卡的用户决定开放配网 4G。并发射频的供电裕量、SoftAP 稳定性和真实空闲堆需由 HIL 裁决。

## 资源

从 N2c 留存的尺寸日志与 N2d 默认 ESP32 构建的 `idf.py -B builds/n2d-idf size` 读取，NetBlock 取各自 ELF 的 DWARF 类型大小。单位为 B。

| 项目 | N2c | N2d | 增量 |
| --- | ---: | ---: | ---: |
| 静态 DRAM | 100,675 | 100,691 | +16 |
| IRAM | 116,139 | 116,139 | 0 |
| RTC SLOW | 96 | 68 | −28 |
| Flash Code | 1,207,828 | 1,209,276 | +1,448 |
| Flash Data | 284,620 | 285,388 | +768 |
| 镜像大小 | 1,663,710 | 1,665,942 | +2,232 |
| NetBlock | 3,808 | 3,808 | 0 |

配网模式新增启动分配包含 3,808 B 的 NetBlock、4,096 B 的 kNet 栈和蜂窝 UART 驱动。驱动含 2,048 B RX 环、512 B FIFO 暂存、事件队列及同步对象，沿用 N2c 约 11 KiB 的合计估算。用 MW1 在同板型配网启动后 68 秒记录的 8-bit 堆 free 78,700 B、min 73,956 B 作参考，扣除 11 KiB 和静态 DRAM 增量，估计 N2d 配网启动后 free 约 67,400 B、min 约 62,700 B。该外推依赖相近的工作负载，HIL 需确认拨号、源表和 SoftAP 并发时的低水位。运行期继续使用固定容量快照、UART 和 Web 帧缓冲。

## 验证

- 基线 **FAIL**。在固件与 `bebd372` 相同的 `338e0bc` 上先编译回归用例。配网启动缺少 NetBlock，网页启用无法上电和达到 PDP Ready，网页读不到实时蜂窝信息。日志为 `builds/n2d-red-boot.log`、`builds/n2d-red-baseline.log` 和 `builds/n2d-red-web.log`。
- 主机回归 **PASS**。覆盖配网启动分配、非蜂窝板和待机跳过分配、关机与低电迟滞、网页调用者的启用确认和关闭、实时状态与异步源表的成功、超时及 busy。同时运行现有 Nav、APN 重拨、RTCM 仲裁和 NTRIP 测试。
- GJS 模拟 DOM 与 WebSocket **PASS**。覆盖 APN 先于启用发送、待确认状态、拉表中关闭 4G、选择及保存挂载点、密码掩码。日志为 `builds/n2d-ui-smoke.log`。
- 完整门禁使用 ESP-IDF 6.1 和本机 Python 3.14 环境，加载 `~/esp/esp-idf/export.sh` 后运行 `tools/ci/run_gates.sh --prefix n2d --base 60b2218`。最终 **44 PASS / 1 FAIL**，仅 G1 因允许的协议文档追加失败。主机普通和 ASan/UBSan 各通过 227 个应用回归用例，九种目标构建、格式、Doxygen、clang-tidy、运行期堆符号和 NONE 档 CLI 依赖检查全通过。clang-tidy 检查 172 个文件，发现 0 条。汇总见 `builds/n2d-gates.log`，分项见 `builds/n2d-logs/`。
- `idf.py size` **PASS**。静态 DRAM 增加 16 B，低于 512 B。IRAM 增量为 0。日志为 `builds/n2d-size.log`。

## 冻结追加

- `docs/protocol/phone_protocol.md` 追加配网模式与 4G 共用 N2c 语义的说明，是 G1 校验清单中的唯一变化。
- `docs/web/ws-protocol.md` 追加实时状态与网页源表协议，该文档当前未列入哈希清单。

## HIL

**NOT_RUN**。由用户在 P2 v1.41 上执行。

1. 以关闭状态启动 Wi-Fi 配网模式，确认状态区显示 Off。用网页开启 4G，观察 phase、SIM、CSQ 和 IPv4。等待 Ready 和 Enable pending 消失后重启到蓝牙模式，确认 4G 自动拨号。另用无效 APN 验证失败时重启仍为关闭。
2. 回到配网模式，通过网页修改 APN、用户名、密码或鉴权，保持 SoftAP 会话并观察在线重拨。关闭 4G，核对 PWREN 在现有截止时间内变低，重新启动验证关闭值。
3. 4G Ready 后保存 caster host/port，通过网页拉源表、选择挂载点并保存。打开 NTRIP 后检查流恢复和 RTCM 来源规则。
4. 在 P2 电池和 USB 供电下分别记录 EC600U 上电、注册、激活 PDP、Wi-Fi 流量叠加时的峰值电流与电源轨最低值。观察掉压、复位、SoftAP 掉线和 WebSocket 重连。记录 free/min、最大连续堆块、kNet 栈高水位、UART 溢出与 kNet 超预算计数。
