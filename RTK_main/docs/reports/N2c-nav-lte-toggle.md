# N2c — Nav LTE 运行期开关与 NTRIP 拉表

工作树为 `feat/n2-ntrip`。行为基线为 `835058c`，门禁基线为 `60b2218`。目标为 P2 v1.41、ESP32 Xtensa、EC600U 与 ESP-IDF 6.1。

## 实现与兼容

- `BootBuffers` 在蜂窝板的蓝牙模式启动时预留 kNet 栈和运行块，串口缓冲也在启动时分配。空白 NVS 默认关闭。关闭时 PWREN 保持低电平，FSM 等待启用，不发拨号 AT。
- `PhoneCompatService`、`BtLinkModule` 与 `StorageModule` 将 0x09 映射到设置事务。SET 字节 92 为 0 时先保存关闭，忽略同帧 APN 及鉴权字段。kNet 关闭 NTRIP 和占用的槽位，发 `QIDEACT` 后断电。运行期关停沿用 2 秒截止，AT 不可用或超时时直接断电。SET 字节 92 为 1 时先原子保存 APN 组并应答，kNet 异步拨号。查询回显运行期请求值，关闭时 SIM、PDP 与 CSQ 字节为零。
- 网页、控制台与 Nav 共用运行期开关。启用请求保留在 RAM，只有 kNet 报告该请求对应的配置已进入 PDP Ready，StorageModule 才写入 `net.enable=1`。APN 变更和撤销启用使旧拨号事件失效。拨号失败沿用现有退避。NVS 写入失败每 5 秒重试，未确认的请求在重启时失效。
- 字节 89 和 `net.auth` 使用 0–3，直接传给 `AT+QICSGP`。网页与控制台可读写，在线变更沿用 1 秒合并和重拨。新记录为 `net/apn_v2`，兼容 `apn_v1` 和旧独立键。旧记录有用户名时沿用 PAP，否则用 NONE。SET 的全零密码保留原值。查询与控制台只显示密码是否设置或回零，DEV 抓包日志改为只记鉴权和开关值。
- `LinkFsm` 在已打开的槽位收到远端 closed 后继续发 QIRD，直到读空或读取失败，之后报告断开并清理槽位。只有读到 `ENDSOURCETABLE` 才视为成功，缺少结束行的断开为 `link`。打印实际有效 STR 数量，失败时在停止会话前记录错误名。
- 0x11 与流共用槽 0，重复请求共用当前拉表。等待时释放会话的单个 SPP 应答额度，结束后重新申请并逐条应答。kNet 从接手起最多等待 30 秒，包含上网、开槽与接收的时间。失败或超时返回四字节空表，后续按配置恢复流。0x12 查询同时回填 IPv4 文本和四字节地址。

## 待裁决

- 配网页只在 Wi-Fi 配置模式可用，已有无线模式约束禁止此时给 LTE 上电。网页仍可立即保存关闭和修改 APN 等参数。网页开启走相同的待确认路径，在 Wi-Fi 中没有 PDP 确认，重启不会保留该请求。需要在蓝牙模式经 Nav 或控制台开启。若 Nav 从初始关闭页按当前 App 逻辑因 SIM 不可用跳过 SET，可先经控制台开启完成首轮拨号。
- 0x11 的既有 256 B payload 上限只容纳 15 个挂载点。固件按 caster 顺序返回前 15 项，日志记录全部有效 STR 数量。HIL caster 的 `Office` 在源表中的顺序待现场确认。若超出前 15 项，需要裁决分页、筛选或协议容量。
- 为让 kNet 和 UART 在运行期启用时无需堆分配，关闭态也预留其资源。下表的实际启动分配比卡上只算 NetBlock 的约 3.8 KB 估算更大。P2 启动堆余量需在 HIL 回填。

## 资源

默认 ESP32 配置和相同 ESP-IDF 6.1 工具链。基线取 N2b 对应固件留存的 `idf.py size`，NetBlock 以各自 ELF 的 DWARF 读取，单位 B。本次尺寸记录为 `builds/n2c-size-final.log`。

| 项目 | 835058c | N2c | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,205,556 | 1,207,828 | +2,272 |
| Flash Data | 284,492 | 284,620 | +128 |
| 镜像总大小 | 1,661,246 | 1,663,710 | +2,464 |
| 静态 DRAM | 100,611 | 100,675 | +64 |
| NetBlock | 3,796 | 3,808 | +12 |
| IRAM | 116,139 | 116,139 | 0 |
| RTC SLOW | 96 | 96 | 0 |

蜂窝已启用时，静态 DRAM 加 NetBlock 的增量为 76 B，低于 512 B。原本关闭的蜂窝板增加 NetBlock 3,808 B 和 kNet 栈 4,096 B，UART 驱动另有 2,048 B 接收环、512 B FIFO 暂存、事件队列和同步对象。合计约增加 11 KiB，若关闭态基线为 45 KiB，估计启动剩余约 34 KiB。非蜂窝板和 Wi-Fi 配置模式不分配 NetBlock、kNet 栈和蜂窝 UART。启动 free/min 与任务栈高水位为 NOT_RUN。

## 验证

- 基线 FAIL。蜂窝测试确认远端 closed 提前使拉表丢失、关闭缺少 QIDEACT、IPv4 文本为空。0x09 主机测试确认基线先写入启用值、鉴权字节不回显。服务测试确认基线 0x11 同步应答。日志为 `builds/n2c-red-cellular.log`、`builds/n2c-red-main.log` 和 `builds/n2c-red-services.log`。
- 蜂窝主机回归 PASS。AT 替身在 63 条 STR 的完整源表仍待读取时先报 closed，验证先多次 QIRD、完成解析，再 QICLOSE。覆盖关闭时释放承载、再次启用与 QICSGP 鉴权参数。
- 应用主机回归 PASS。覆盖空白 NVS、启用确认时机、重启丢弃未确认请求、拒绝旧确认、0x09 写入及回读、保留密码与落盘失败。两种蓝牙策略均覆盖首次拉表、重复刷新、失败日志、超时和回包。启动分配测试覆盖关闭的蜂窝板与非蜂窝板。
- CI 使用 `~/.espressif/python_env/idf6.1_py3.14_env`，加载 `~/esp/esp-idf/export.sh` 后执行 `tools/ci/run_gates.sh --prefix n2c --base 60b2218`。最终为 **44 PASS / 1 FAIL**，仅 G1 因下列三项已纳入清单的冻结文件追加而失败。普通与 ASan/UBSan 主机测试、九种目标构建、clang-format、函数文档、clang-tidy、运行期堆符号和 NONE 档 CLI 依赖检查全部通过。默认沙箱内的 LeakSanitizer 因 ptrace 限制失败，最终复跑在获准解除该限制后执行，保留全部 sanitizer。G6 使用本机缓存的 lizard。汇总为 `builds/n2c-gates.log`，分项日志位于 `builds/n2c-logs/`。

## 冻结追加

- `docs/protocol/phone_protocol.md` 追加 0x09、0x11 和 0x12 的 N2c 语义。
- `components/link_core/include/core/Reply.hpp` 追加长查询可暂时释放应答额度的标志。
- `components/settings/include/settings/Types.hpp` 在既有枚举尾部追加 `kNetAuth`。
- `components/cellular/include/cellular/LinkFsm.hpp` 和 `NtripClient.hpp` 追加配置就绪查询、关闭状态和源表计数。当前冻结哈希未收录这两个蜂窝头。

## HIL 步骤

HIL 为 NOT_RUN。由验收方在 P2 v1.41 上经 `/dev/ttyACM1` 和手机 adb 执行。

1. 在蜂窝已连接的蓝牙模式打开 Nav LTE 页。点 Reconfigure 并确认，核对 0x09 SET 后 Status 变 off、表单可编辑、PWREN 降低。保存 PAP 并点 Next，核对应答立即返回、重新拨号成功且回显 PAP。验证整个流程无需重启。
2. 在先关闭的状态下用无效 APN 或拔 SIM 测试首次启用失败，观察重试并重启，确认关机前的启用请求没有落盘。恢复有效设置并成功拨号后重启，确认已启用。
3. 在 NTRIP 页确认 IP 栏显示 `47.103.96.216`。首次刷新等待回包，核对源表日志的条目数和 App 的挂载点列表。记录 `Office` 的顺序，选择它并保存，确认 Streaming、RTCM 计数增加且 GNSS 收到数据。
4. 执行 `freset` 后重启，确认默认关闭、无拨号 AT 并记录启动 free/min、kNet 栈高水位。分别记录启用及禁用工况。
