# N2 — 4G NTRIP、RTCM 来源仲裁与 IP 显示

基线为 60b2218。硬件目标为 P2 v1.41、ESP32 和 EC600U。实现及验证仅使用主机与 ESP-IDF 构建。

## 待裁决的约束与偏离

- 任务卡要求流请求使用 HTTP/1.0，同时指定冲突时按 ADR。ADR-0021 §2.6 的请求行明确给出 HTTP/1.1。实现采用 HTTP/1.1，兼容 Rev1 ICY 和 HTTP/1.x 响应，未改变 ADR。
- 0x11 与流复用 socket 槽 0。拉表暂时中断流，返回上次已收齐的表。拉取结束或失败后恢复流。最长 244 B，15 项，每项 16 B。
- NTRIP 在设置注册表归属 kNet。事务通过执行器送 kLink 上的 StorageModule 持久化，以便 Wi-Fi 模式与 4G 禁用时仍能配置。仅 kNet 持有运行会话。NTRIP 设置变更合并 1 s。N1 的 net.enable 和 APN 启动分配策略需重启生效。
- 电话查询沿用 112 B 布局并清零密码。网页回传空值和 set 标记。旧 ntrip_cfg 迁移成功后保留，后续组写提交单个 ntrip_v1 记录。
- 任务卡同时要求实现冻结文档和接口追加、由验收方重算哈希以及 G1 通过。验收方更新哈希前这些修改会触发 G1。冻结文件清单与最终门禁见后文。

## NTRIP 状态机

~~~mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Connecting: 配置启用或请求拉表
    Connecting --> Requesting: 槽位打开
    Requesting --> Streaming: ICY / HTTP 200
    Requesting --> FetchingTable: sourcetable / HTTP 200
    FetchingTable --> Idle: ENDSOURCETABLE
    FetchingTable --> Idle: 失败后保留旧缓存
    Streaming --> Error: 静默 30 s 或断开
    Requesting --> Error: 响应错误或超时
    Connecting --> Error: 打开失败
    Error --> Requesting: L1 退避后重开
    Error --> Idle: 配置变更或关闭
~~~

连续两次 401 时停止流重试，配置改变后解锁。kNet 将 RTCM 原始数据块交给仲裁器。短临界区完成来源判定和写者位保留，块拷贝在临界区外执行。kIo 保持单读。Q1 放行且处于 Streaming 时按设置周期发送 GGA。

## HIL 步骤

待用户在 P2 v1.41 和 /dev/ttyACM1 上执行。测试 caster 凭据由用户在现场输入。

1. 如 4G 尚未启用，先用网页保存 net.enable=1 并重启回蓝牙模式。蓝牙模式下用导航 App 发 0x12 写入 caster 并查询回读，记录开机至首块 RTCM 的时间，核对 Streaming。
2. 用 App 发 0x11，观察首次旧缓存或空结果与后续刷新，核对拉表完成后恢复流。
3. 在外场验证 RTK Fixed。短时断网或执行 net reset，验证 60 秒内恢复。
4. 并行提供 App RTCM 和 NTRIP RTCM，验证 auto 的 5 秒新鲜窗、3 秒去抖、强制来源与基准站两路拒绝。
5. 相同门控条件下分别设置 GGA 周期为 0 和 10 秒，验证门控阻断及恢复。观察 OLED 活动箭头。
6. 核对 net status 与 OLED 的 IP，断开后应清空。进入 Wi-Fi 配置，核对 4G 关闭、挂载点按钮置灰与最近蓝牙结果。
7. 网页改挂载点并保存，重启回蓝牙模式，确认使用新挂载点。记录启动 free/min 及 kNet、OLED 栈高水位。

## 资源与栈

使用本机 ESP-IDF v6.1 和同一 Xtensa 工具链，分别从基线归档及任务工作树执行 idf.py build size。均为默认 ESP32 配置，单位 B。

| 项目 | 60b2218 | N2 | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,183,180 | 1,201,964 | +18,784 |
| Flash Data | 281,628 | 284,284 | +2,656 |
| 镜像总大小 | 1,634,998 | 1,657,174 | +22,176 |
| 静态 DRAM | 99,451 | 100,339 | +888 |
| 启动分配 NetBlock | 3,264 | 3,872 | +608 |
| IRAM | 116,139 | 116,139 | 0 |
| RTC SLOW | 68 | 96 | +28 |

按静态 DRAM 和启用态启动分配计算，N2 增量为 1,496 B。沿用 N1 的 UART 和任务栈分配。4G 禁用或板型无 4G 时跳过 NetBlock、UART 和 kNet 启动，来源固定为手机。镜像仍包含设置、状态显示与仲裁所用的常驻数据。RTC SLOW 新增摘要只在软件重启后供配网状态读取。

N2 Flash Code + Data 增加 21,440 B，按任务卡 N1 约 29.9 KB 估算，累计约 51.3 KB，超过 40 KB 目标，待裁决。镜像占用已由 ESP-IDF 分区检查验证。

- kNet 栈保留 4,096 B。Xtensa GCC 的 -fstack-usage 给出 poll、pollNtrip、sendNtrip、makeNtripRequest 分别为 48、192、112、368 B。按 N1 实测高水位 2,368 B 减去新增请求调用链的 672 B，估计 N2 剩余约 1,696 B。
- OLED 的 refreshOnce 从 736 B 增至 752 B，renderPageInto 从 400 B 增至 416 B。基础采集和蜂窝采集在不重叠的调用栈帧运行。按现有渲染链增加 32 B，以 N1/OLED 高水位 560 B 估计剩余约 528 B。该估计覆盖普通渲染链，库调用、运行时高水位和最坏工况以 HIL 为准。
- 启动 free/min 待 HIL 回填。N1 历史启用态为 free 约 51.4 KB、min 48,828 B。链接器的 DRAM 剩余量与运行时空闲堆是不同口径。

## 主机与构建验证

- 蜂窝主机测试覆盖请求及 Basic（含空用户名）、各状态码、跨块响应、拉表截断及丢失结束行、静默 30 s、L1 退避与取消、认证锁、GGA 周期与门控、来源去抖、强制来源、基准站拒绝、0x12 编解码、0x11 上限及 IP 解析。
- main_host_check 的 219 项用例覆盖旧记录迁移、组写落盘失败和重启恢复、双来源并发写者、OLED IP、箭头与网页帧。服务层用例验证 0x12 短包回 01 00，设置层覆盖组写全字段校验、MQTT 锁定和网页 63 字节主机名。
- 最宽能力域主机夹具测得 4G caps 374 B、GNSS caps 808 B、hello 943 B。4G caps 独立发送，前端按组更新，单帧上限 1,024 B。
- 将新增 NTRIP 请求测试以 60b2218 的公开头进行语法编译，因基线缺少 NtripClient.hpp 失败。该项提供基线缺功能证据，N2 的行为由正常构建和测试验证。
- app.js 已通过 GJS 语法检查。导航 App、网页实际配置与 caster 互操作需执行 HIL。

任务卡指定的 ESP-IDF 路径和 Python 3.13 环境在本机缺失。原命令执行到 SDK 导出失败。使用现有的 ~/esp/esp-idf 和 idf6.1_py3.14_env 复跑相同的门禁脚本与基线。主机沙箱限制 LeakSanitizer 的 ptrace，因此复跑使用 ASAN_OPTIONS=detect_leaks=0，保留 AddressSanitizer 与 UBSan。G6 使用本机已缓存的 lizard。最终结果为 44 项通过、1 项失败。G1 因下列追加项的哈希待更新而失败。其余门禁包含普通与 ASan/UBSan 主机测试、九种目标构建、格式、文档、clang-tidy、运行期符号和 NONE 档 CLI 依赖检查。日志在 builds/n2-logs/。

## 冻结文件追加清单

G1 目前校验失败的四个条目，待验收方更新冻结哈希。

- docs/protocol/phone_protocol.md
- components/settings/include/settings/Registry.hpp
- components/settings/include/settings/Service.hpp
- components/settings/include/settings/Types.hpp

IP 提交 1a2ed74 的 CMake 已列出后续 NtripClient.cpp，该源文件在紧随的 8bb2144 中加入。当前分支头包含全部构建输入。

组件公共接口的其他追加位于 AtParse.hpp、LinkFsm.hpp 和 Types.hpp（均在 components/cellular/include/cellular/）。新增的公共头为同目录的 NtripClient.hpp、NtripTypes.hpp 和 RtcmArbiter.hpp。现有编号保持原值。ADR、PROGRESS 和 docs/frozen.sha256 保留基线内容。
