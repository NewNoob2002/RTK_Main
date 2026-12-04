# N5 GNSS 卫星详情与基站报文

## 实现

- UM980 和 UM982 的 `SATSINFOA` 默认为 3000 ms，`BASEINFOA` 默认为 5000 ms，沿用整秒周期档。N4 命令手册 V2 R1.6 §7.3.43 与 §7.3.7 确认适用型号、ASCII 输出语法与线协议 ID 2124 / 176。UM981 保留原有 `SATSINFOA` 目录和默认关闭状态。CM680 维持原目录与 BESTPOSB 配置。
- ZED-F9P 新增 `UBX-NAV-SAT`（`0x01 0x35`），默认 1000 ms。在 1、2、5 Hz 定位频率下分别每 1、2、5 个导航历元输出一次。CFG-VALSET 在接线 UART1 使用 `0x20910016`，UART2 使用 `0x20910017`。NVS 显式关闭时，启动配置也发送零值，以覆盖接收机端可能保存的输出。 [u-blox F9 HPG 1.51 Interface Description，§3.15.16 和 §6.9.11](https://content.u-blox.com/sites/default/files/documents/u-blox-F9-HPG-1.51_InterfaceDescription_UBXDOC-963802114-13124.pdf)
- 驱动完成报文归类后，`publishAppFrame` 按目录的 `kSinkApp | kSinkLog` 约定发布原始帧。BASEINFOA 与 NAV-SAT 的完整字节进入 `gnssLatest`，有对应类型订阅时也写入 `gnssAppRing`。GNSS 层只检查报文标识并复用分流校验，定位解、卫星表与手机消息继续走各自现有数据路径。
- Web 目录及输出设置键允许 `NAV-SAT` 的连字符，输出页仍从目录自动生成行。更新了内嵌 Web 产物与 mock，保留手机原有六条消息的路由与 `0x05` 行为。

## ID 与存储

- `OutputMsg` 保留原值 0–6，追加 `kBaseInfo = 7` 与 `kNavSat = 8`。目录 ID 使用 12 和 13，显式映射这两个类型。旧目录 ID 1–7 及 BESTPOSB、GLL、VTG、ZDA 的 8–11 都保留，RTCM 仍用线协议号。
- 输出计划按 App 类型下标写周期，配置应答按目录槽位置位。BESTPOSB 仍使用目录位 7。RTCM 的运行时目录槽向后移两位，基站 RTCM 列表的本地下标顺序保持原样。维护等待按完整非 RTCM 目录估时。
- `gnss/out` v2 的版本、稳定 ID、紧凑记录、CRC 与旧 v1 迁移逻辑沿用原格式。固定旧 v2 样例验证显式关闭的 SATSINFOA、BESTPOSB、GLL、VTG、ZDA 与 RTCM1005 能读回，并逐字节重新编码。新增两行仅扩大覆盖表容量。本项目测试升级按既定流程在升级前擦除非工厂配置分区。

## 帧长、缓冲和带宽

- SATSINFOA 保留 4096 B 分流上限。N4 §7.3.43 的 50 星示例拼接后含 CRLF 共 1842 B，重算 CRC 与手册一致。带宽预算采用任务卡的较高假设 3500 B/帧，3 s 约 1167 B/s。
- BASEINFOA 的 N4 §7.3.7 示例含 CRLF 为 114 B。按表 7-51 与 7-64，对 ASCII 头预留 70 B，对三个坐标各预留 32 B，其余状态、站 ID、保留字、分隔符及 CRC/CRLF 预留 44 B，合计 210 B，目录取 256 B。手册未给出固件 ASCII 浮点格式的硬上限，此值是固定字段的工程预算。按 150 B/帧估算为 30 B/s。
- NAV-SAT 的固定载荷头 8 B，每颗卫星 12 B，UBX 封装 8 B。手册将 `numSvs` 定义为 U1，按可编码上界 255 计算 `16 + 12 × 255 = 3076 B`。70 星为 856 B/s。该上界用于接收缓冲，当前板卡实际跟踪卫星数待 HIL 确认。 [u-blox F9 HPG 1.51 Interface Description，§3.15.16.1](https://content.u-blox.com/sites/default/files/documents/u-blox-F9-HPG-1.51_InterfaceDescription_UBXDOC-963802114-13124.pdf#page=156)
- App 环默认 4096 B，记录头占 3 B，单条载荷上限为 4093 B。两条新增类型的完整帧及估算的 3500 B SATSINFOA 都可放入环。4094–4096 B SATSINFOA 依现有整帧丢弃规则计入超长统计。旧手机查询保留 256 B 正文上限。新缓存槽增加 3332 B，App 环增加 1024 B，启动期共多分配 4356 B。
- UM982 在 115200 baud、8N1 下每方向可传约 11520 B/s。两条报文典型合计约 1197 B/s，占 RX 约 10.4%。按帧长上限估算约 1417 B/s，占 12.3%。若既有 NMEA 按每秒 6 条 GGA/GST/RMC、10 条 GSA、18 条 GSV，每条 100 B 估算，总量约 4597 B/s（39.9%），按新增帧长上限约 4817 B/s（41.8%）。在固件目标 460800 baud 下两种估算分别约 10.0% 与 10.5%。这是流动站周期输出估算，基站 RTCM、突发和实测峰值待 HIL。70% 门槛在 115200 baud 下为 8064 B/s。

## 验证结果

- **PASS 主机与 ASan/UBSan**。用 `tools/ci/run_gates.sh --base 0cb7425 --prefix n5-host --skip-idf --skip-tidy` 运行 15 组普通与 15 组 sanitizer 构建，各通过 385 个 CTest 用例。sanitizer 重跑使用 `ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1`，因为沙箱内 LeakSanitizer 无法检查线程。覆盖两种原始帧逐字节发布、NAV-SAT 最大长度、改周期及关闭后冷启动、旧 NVS 与手机 `0x05`。日志在 `builds/n5-host-logs/`。
- **PASS 目录黄金测试**。新增 `test/gnss/golden/GoldenCatalogN5.hpp` 锁定周期、帧长、路由标志和型号适用性。历史方言命令黄金向量按原有 7 类继续验证，新增命令用独立的 ASCII 和 UART1/UART2 VALSET 样例验证。
- **PASS Web**。`npm run typecheck`、`npm run build:ui`、Vitest 19 文件 / 177 用例、Playwright `p4b-pages.spec.ts` 22 用例均通过。Python Web mock 的默认和 `--caps-cm680` 两组 `--selftest` 均通过。内嵌 gzip 为 67720 B，低于 73728 B 上限。
- **PASS 双配置 ESP-IDF v6.1**。`idf.py -B builds/n5-idf -DSDKCONFIG=… build` 与 `idf.py -B builds/n5-idf-trace-off -DSDKCONFIG=… -DSDKCONFIG_DEFAULTS=… build` 成功，编译器告警均为 0。首次配置各有 10 条 CMake/IDF 配置告警，来自 CMP0225 和 SDK 组件私有头依赖检查。最终两次增量构建日志均为 0 告警。默认配置的 `idf.py size` 与 G7b 堆门禁通过。
- **PASS 格式及函数文档门禁**。`clang-format --style=file --dry-run --Werror` 与 `python3 -I tools/doc_check/doc_check.py --base 0cb7425` 均通过。
- **FAIL 冻结哈希**。`sha256sum -c docs/frozen.sha256` 的 168 项中 164 项匹配，四个任务所需的公共接口变更命中旧哈希。分别是 `components/gnss/include/gnss/` 下的 `Types.hpp`、`Catalog.hpp`、`Receiver.hpp` 与 `drivers/UbloxReceiver.hpp`。已对基线 0cb7425 核实这四项原始哈希匹配。保留清单原样，待架构验收后重算。

## HIL 待验

- **NOT_RUN**。待验证 UM982 与 ZED-F9P 上电实际输出、`gnss out` 调整和关闭、手机 `0x05`、真实 Web 输出页、UM982 串口占用及启动期内存、掉电重启后配置，以及 CM680 与 UM981 的实机回归。此任务仅运行本地构建、主机测试和 loopback Web 测试。

## 复审修复

- `GnssLatestCache::snapshot()` 按 `kGnssLatestTypeCount` 遍历。长度、峰值长度、更新次数、写入超限、查询超限与容量数组均为 9 项。`SystemBufferPeaks` 已核对，`sys bufs` 现在会为 BASEINFOA 和 NAV-SAT 输出 `latest_max`、`latest_oversize`、`query_oversize`。测试验证 6 号 GSV 槽拒绝读写，7、8 号槽完整读回各自的 256 B 和 3076 B 上限帧，超限写入保留原帧，短读缓冲返回超限，两项计数分别递增。
- Unicore 家族驱动直接查询 UM982 时走 UM980/UM982 共用目录，包含默认 3000 ms 的 SATSINFOA 和 5000 ms 的 BASEINFOA。`forModel(kUm982)` 选出的双天线目录仍提供 HEADINGA。两种入口都已加入测试。
- 新增 NAV-SAT 分类测试，覆盖短帧、16 B 零星帧、3077 B 超长帧、错误解码器及其他 UBX class/ID。另测 BASEINFOA 的解码器限制，以及 RTCM1005、RTCM1127 首末槽的非零周期写入和读回。修复前的主机测试分别复现了新增类型统计遗漏及 UM982 家族目录回退。
- **PASS 复跑验证**。普通主机与 ASan/UBSan 各通过 15 组构建和 385 个 CTest 用例，格式与函数文档门禁通过。ASan 沿用 `detect_leaks=0`，适配沙箱的 LeakSanitizer 限制。Web 类型检查、打包、177 项 Vitest、22 项 Playwright P4b 测试及默认/CM680 mock 自检均通过。ESP-IDF v6.1 的默认和关闭 trace 两次增量 `idf.py build` 日志均为 0 告警。
- **FAIL 冻结哈希**。`sha256sum -c docs/frozen.sha256` 仍为 164/168，只报原实现的四个公共头，复审修复未增加差异项。清单保留原样。**NOT_RUN** 实机 HIL。

### 堆预算修复

- NAV-SAT 与 SATSINFOA 共用一个 256 B 正文槽。写入时在同一把锁内使另一类型的当前长度归零，重探时使两个类型的旧长度失效，两类峰值和丢弃统计独立。NAV-SAT 从 257 B 到 3072 B 仅记录长度和统计，原始帧经 App 环交付。BASEINFOA 保留独立 256 B 正文槽。
- 核对 `BtLinkModule::onGnssQuery` 与 `GnssService::typeIndexOf`，手机只映射 `0x04`、`0x05`、`0x1F`、`0x21`、`0x22`、`0x23`。其中 `0x04` 为 GGA，`0x05` 为 SATSINFOA。NAV-SAT 和 BASEINFOA 没有手机查询路由。主机验证共享槽从 SATSINFOA 切至 NAV-SAT 及反向切换都无法跨类型读到旧正文。
- App 环默认恢复 3072 B，单条载荷为 3069 B。NAV-SAT 按 `16 + 12 × numSvs` 计，门槛内最大合法帧为 3064 B（254 星），可完整通过环。3072 B 分类边界和 3073 B 拒绝均有测试，超过门槛的已校验 NAV-SAT 帧按类型计入 `latest_oversize`，分流区上限以上由分流器的通用超限统计记录。
- **FAIL 常驻 RAM 约 300 B 目标**。相同 ESP-IDF v6.1 与台架配置重建后，`idf.py size` 的静态 DRAM 为 `f45ee02` 100377 B、合入 N3d 的 `ee6c65b` 100441 B、本镜像 100601 B。`rtk_main.map` 的 `app::s_app` 分别为 `0x6e30`、`0x6e70`、`0x6f10`，静态差异全部在该符号，`.bss` 均为 45296 B。启动时 App 环与 latest 从原 N5 的 4096 + 4868 B 降到 3072 + 1792 B，回收 4100 B。相对 `f45ee02`，启动缓冲多 256 B，静态多 224 B，合计 480 B。以 `ee6c65b` 隔离 N3d 后，N5 增量为 416 B，其中 160 B 是静态数据。此处为静态加显式启动缓冲的对比，运行期历史低水位见 HIL 报告。
- 从 ELF 调试类型对比 `ee6c65b` 与本镜像，`DataCenter` 增加 136 B，其中 App 环控制对象增加 76 B、latest 控制对象增加 48 B。其余静态增长为 `GnssModule` 16 B 和 `BtLinkModule` 8 B。
- **PASS 软件回归**。普通 CTest 与 ASan/UBSan 各 15 组、385 项通过，包含全 GNSS 驱动黄金目录、3064 B App 环整帧、3073 B 分流后丢弃和独立计数。沙箱内 ASan 沿用 `detect_leaks=0`。Web 类型检查、打包、179 项 Vitest、22 项 Playwright P4b 和两种 Web mock 自检通过。Playwright 首跑识别出合入 N3d 后两个同名 Username 输入，测试已将 4G 选择器限定在所属表单。默认与 trace-off 的 `idf.py build` 编译器告警均为 0，首次配置仍有现有的 CMake/SDK 配置告警。
- **FAIL 冻结哈希**。`ab78424` 基线为 168/168。本轮获 Architect 授权只修改冻结头 `components/gnss/include/gnss/Catalog.hpp` 中的 `kNavSatMaxFrame` 和对应注释，复验 167/168，仅该头哈希失配。`docs/frozen.sha256` 原样保留，待 Architect 验收后重算。
- **HIL 部分通过**。主台架 CM680 的 BT 空闲低水位为 41344 B，PHONE 采样后为 32992 B，距 40960 B 门槛差 7968 B。两次 OTA、CM680 BESTPOSB、PHONE 六类命令、GNSS UART、MQTT SN 和 8 条围栏恢复均完成。详见 [堆预算复测](HIL-n5.md#堆预算复测)。

FINISHED
