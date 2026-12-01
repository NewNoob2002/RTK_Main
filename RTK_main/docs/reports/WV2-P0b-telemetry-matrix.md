# WV2-P0b 遥测数据矩阵

基线为 `c3bb3c37ba1ef2023891b2ea7b3a57514506f266`。AVAILABLE 表示已通过 WS 发送，DERIVABLE 表示现有固件已有对应值或足够的原始状态，REQUIRES BACKEND 表示要增加解析、采样或计数，UNSUPPORTED 表示当前硬件或模式没有相应数据源。可用性受板型、接收机、输出设置和定位状态限制。

## WV2-P5 遥测契约与网页可用性

| 视图 | 字段 | P5 分类 | 来源与显示规则 |
| --- | --- | --- | --- |
| 卫星天空图与表格 | 星座、PRN、仰角、方位、Used | AVAILABLE（P5 固件） | `sats` 整表替换，星座和 PRN 共同标识卫星。仰角与方位同为 0 时位置未知，仍保留表格行。 |
| 卫星信号强度 | C/N₀、跟踪数、参与解算数、在视数 | AVAILABLE（P5 固件） | C/N₀ 为 dB-Hz，0 表示未跟踪。参与解算来自 Used 标志，在视数为表内卫星数。筛选后按选中星座计数。 |
| 卫星信号强度 | 频点 / Signal ID 过滤 | REQUIRES BACKEND | GSV 当前按星座和 PRN 汇总，固件须保留并传输每颗卫星的逐频点数据。 |
| 定位与 ENU | 经纬度、MSL、geoid、椭球高 | AVAILABLE（P5 固件） | `pos.lat/lon` 为九位小数的十进制度；`alt_mm/geoid_mm` 为毫米，网页将两者相加得到椭球高。ENU 原点使用历史中首个具有完整坐标的有效定位。 |
| 定位质量与历史 | HACC、HDOP、PDOP、VDOP、参与卫星数 | AVAILABLE（P5 固件） | HACC 为毫米，DOP 为 ×100，卫星数取 `pos.sats`。趋势按浏览器收到样本的单调时间绘制。 |
| 定位质量 | VACC | REQUIRES BACKEND | 设备缺少可靠的垂向精度来源，页面显示 Unavailable。 |
| 定位详情 | UTC、差分龄期、基站 ID、速度、航向 | AVAILABLE（P5 固件） | UTC 为 `hh:mm:ss.sss`；各可选量缺省时显示 Unavailable。差分龄期来自定位解。 |
| 快照元数据 | `age_ms` | AVAILABLE（P5 固件） | 表或定位解的设备侧龄期，收包时校验。历史趋势使用浏览器取样时间。 |

WS v1 通过 `hello.caps.tele` 广告 `sats` 和 `pos`，订阅成功后以约 1 Hz 发送。卫星帧每星 6 字节，以小写十六进制编码，最多 63 行、每帧小于 830 B。定位独立成帧，两帧均受 1024 B 上限约束。协议细节见 [WV2-P5 任务卡 §2](../tasks/WV2-P5-telemetry.md)。

## P0b 归档字段、来源与编码量

字节为紧凑 ASCII JSON 上界。卫星列为 63 行的该列数字加分隔符预算，行括号与帧头计入分页实算。其余字段为含字段名及一个逗号的增量。

| 视图 | 字段 | 分类 | 来源与有效性 | 草案字节（B） |
| --- | --- | --- | --- | ---: |
| Skyplot | SVID | DERIVABLE | `SatInfo.prn`，GSV 的 8 位编号，与星座成对。 `components/gnss/include/gnss/Types.hpp:125–142`，`components/gnss/src/NmeaParserSatellites.cpp:81–90,115–135` | ≤252 |
| Skyplot | 星座 | DERIVABLE | `SatInfo.system`，由 talker 推断，可能为 Other。 `components/gnss/include/gnss/Types.hpp:112–135`，`components/gnss/src/NmeaParserSatellites.cpp:293–302` | ≤126 |
| Skyplot | 方位 | DERIVABLE | `SatInfo.azimDeg`，0–359°；空字段解析为 0，无法与正北区分。 `components/gnss/src/NmeaParserSatellites.cpp:91–101` | ≤252 |
| Skyplot | 仰角 | DERIVABLE | `SatInfo.elevDeg`，结构允许 −90…90°；当前 GSV 解析用无符号值并限制上限，空值为 0。 `components/gnss/include/gnss/Types.hpp:129–135`，`components/gnss/src/NmeaParserSatellites.cpp:91–101` | ≤252 |
| Skyplot | 卫星快照时间 | DERIVABLE | `SatTable.updateMs`，可用当前单调时钟的 uint32 回绕差算龄期。 `components/gnss/src/NmeaParser.cpp:69–94`，`main/modules/gnss/GnssModuleFrames.cpp:274–279` | ≤20（`age_ms`） |
| 信号强度 | SVID | DERIVABLE | 复用 Skyplot 的星座和 `prn`。 | 0 额外 |
| 信号强度 | 频点 / Signal ID | REQUIRES BACKEND | 现有 GSV 路径忽略 Signal ID，按系统与 PRN 合并，须保留逐频点数据并按星座映射。 `components/gnss/src/NmeaParserSatellites.cpp:115–135,280–302` | — |
| 信号强度 | C/N₀（每星） | DERIVABLE | `SatInfo.snrDbhz`，dB-Hz，同星保留最强，0 表示未跟踪。逐频点强度需新增解析/存储。 `components/gnss/include/gnss/Types.hpp:129–135`，`components/gnss/src/NmeaParserSatellites.cpp:91–101,123–128` | ≤252 |
| 信号强度 | Used（每星） | DERIVABLE | `SatInfo.used` 通过 GSA 的系统、PRN 匹配。无匹配（含无 GSA）为 false。逐频点 Used 无对应 GSA 字段。 `components/gnss/src/NmeaParserSatellites.cpp:234–256`，`components/gnss/src/NmeaParser.cpp:78–94` | ≤126 |
| 精度趋势 | HACC | AVAILABLE | `status.gnss.hacc_mm`，BESTPOSB 优先、GST 回退，未知省略。 `main/modules/gnss/GnssModuleFrames.cpp:54–64`，`main/modules/web/WebModule.cpp:162–175`，`main/modules/web/WebLogic.cpp:100–107` | 同采样镜像 ≤21 |
| 精度趋势 | VACC | REQUIRES BACKEND | `GnssFix`、`GnssAccuracy` 只保留横向。GST 当前提取纬、经误差，BESTPOSB 路径只使用 `hAccMm`。需读取、校验、保存并发布垂向误差。 `main/data/GnssFix.hpp:13–25`，`components/gnss/src/NmeaParserPosition.cpp:333–375`，`main/modules/gnss/GnssModuleFrames.cpp:249–272` | — |
| 精度趋势 | 单调时间戳 | DERIVABLE | `Fix.updateMs` 是最近 GGA 到达的本地 ms。HACC 可由其他语句更新，若要求精度源的实际同历元采样需额外时间对齐。 `components/gnss/include/gnss/Types.hpp:108`，`main/modules/gnss/GnssModuleFrames.cpp:249–279` | ≤26 |
| 精度趋势 | UTC 时间戳 | DERIVABLE | `Fix.utc` 日期来自 RMC，时间来自 GGA/RMC。无完整 UTC 时用单调时标。 `components/gnss/include/gnss/Types.hpp:75–82,92–108` | ≤31 |
| DOP | HDOP | DERIVABLE | `Fix.hdopX100`，GGA/GSA 来源，0xFFFF 未知。 `components/gnss/include/gnss/Types.hpp:101–103`，`components/gnss/src/NmeaParserPosition.cpp:247–266`，`components/gnss/src/NmeaParserSatellites.cpp:240–255` | ≤18 |
| DOP | VDOP | DERIVABLE | `Fix.vdopX100`，GSA 来源，0xFFFF 未知。 `components/gnss/include/gnss/Types.hpp:103`，`components/gnss/src/NmeaParserSatellites.cpp:240–255` | ≤18 |
| DOP | PDOP | DERIVABLE | `Fix.pdopX100`，GSA 来源，0xFFFF 未知。 `components/gnss/include/gnss/Types.hpp:102`，`components/gnss/src/NmeaParserSatellites.cpp:240–255` | ≤18 |
| 位置散点 | 纬度 | DERIVABLE | `Fix.latE9`，有效定位时读取，草案舍入为 E7。 `components/gnss/include/gnss/Types.hpp:87–99`，`main/modules/gnss/GnssModuleFrames.cpp:54–64` | ≤20 |
| 位置散点 | 经度 | DERIVABLE | `Fix.lonE9`，有效定位时读取，草案舍入为 E7。 `components/gnss/include/gnss/Types.hpp:87–99`，`main/modules/gnss/GnssModuleFrames.cpp:54–64` | ≤21 |
| 位置散点 | 高程 | DERIVABLE | `Fix.altMm`，MSL 海拔，mm。 `components/gnss/include/gnss/Types.hpp:96–99`，`components/gnss/src/NmeaParserPosition.cpp:247–266` | ≤21 |
| NTRIP 统计 | 网络数据龄期 | DERIVABLE | `NtripStatus.lastDataMs` 收到正文后更新，按当前时间差，未接收过时省略。 `main/def/NetDef.hpp:94–104`，`main/modules/net/NetModule.cpp:261–287`，`main/modules/net/NetCmds.cpp:320–338` | ≤28 |
| NTRIP 统计 | 定位解差分龄期 | DERIVABLE | `Fix.diffAgeDs` 来自 GGA，0.1 s；无法归因于当前 NTRIP 流。 `components/gnss/include/gnss/Types.hpp:100–105`，`components/gnss/src/NmeaParserPosition.cpp:247–266` | ≤20 |
| NTRIP 统计 | RX 字节 | DERIVABLE | `NtripStatus.bytes` 取 `NtripClient.streamBytes()`，只计流正文。 `main/def/NetDef.hpp:95–99`，`main/modules/net/NetModule.cpp:1037–1051`，`components/cellular/src/NtripClient.cpp:350–365` | ≤22 |
| NTRIP 统计 | 接收块数 | DERIVABLE | `NtripStatus.blocks` 随非空网络数据块递增，拆包和粘包影响块数。 `main/def/NetDef.hpp:95–99`，`components/cellular/src/NtripClient.cpp:350–365` | ≤23 |
| NTRIP 统计 | 完整 RTCM 报文数 | REQUIRES BACKEND | 已接纳数据有 CRC 合格的帧判断，目前只记录最大帧长，需增加计数。 `main/modules/net/NetModule.cpp:269–280`，`main/modules/net/NtripRtcmPeak.hpp:43–78` | — |
| 网络统计 | 4G CSQ | AVAILABLE | `status.cellular.csq`，0–31，99 未知。 `main/modules/web/WebModule.cpp:110–122`，`main/modules/web/WebLogic.cpp:428–441`，`docs/web/ws-protocol.md:91` | — |
| 网络统计 | 4G RSSI | DERIVABLE | `LinkSnapshot.csq` 可供显示名义 `-113+2*CSQ` dBm，0/31 为饱和边界，99 省略。更细的射频测量需要另采。 `components/cellular/include/cellular/Types.hpp:89–106`，`components/cellular/include/cellular/AtParse.hpp:63–70` | ≤16 |
| 网络统计 | SoftAP 客户端 RSSI | REQUIRES BACKEND | 当前 Web 状态只利用关联/终端数量，尚未采样每站信号。当前模式没有 STA 上游，STA RSSI 为 UNSUPPORTED。 `main/modules/web/WebServer.cpp:419–447`，`docs/adr/ADR-0017-wifi-web-config.md:61–73,142–146` | — |
| 网络统计 | 总 RX / 总 TX 字节 | REQUIRES BACKEND | 快照有 CSQ、恢复与丢 URC 等。NTRIP 正文 RX 可复用上表，接口级收发计数需另外采集。 `components/cellular/include/cellular/Types.hpp:89–106`，`main/modules/net/NetModule.cpp:261–307` | — |
| 网络统计 | 恢复动作次数 | DERIVABLE | `LinkSnapshot.recoveryCount`，启动以来的恢复动作累计，uint16。 `components/cellular/include/cellular/Types.hpp:94–102`，`components/cellular/src/LinkFsm.cpp:755,798,1860` | ≤23 |
| 网络统计 | 成功重连次数 | REQUIRES BACKEND | 现有 per-slot 连续失败数、状态及恢复动作合计，需新增成功重连计数。 `components/cellular/include/cellular/Types.hpp:79–102` | — |
| 电池 | 电量百分比 | DERIVABLE | `PowerSnapshot.batteryPct`，0–100；未知 sentinel 省略。 `main/def/SystemDef.hpp:84–96`，`main/modules/power/PowerModule.cpp:420–435,1483–1488` | ≤10 |
| 电池 | 电压 | DERIVABLE | `PowerSnapshot.batteryMv`，毫伏，ADC 读失效或模拟电量时为 0，应省略。 `main/modules/power/PowerModule.cpp:420–435,478–482`，`main/def/SystemDef.hpp:91–96` | ≤16 |
| 电池 | 充电状态 | DERIVABLE | `PowerSnapshot.charging`；结合 `chargerPresent/chargerOk` 判断是否有效。 `main/def/SystemDef.hpp:88–96` | ≤13 |
| 电池 | USB 在位 / 来源 | DERIVABLE | `PowerSnapshot.usbPresent/usbSource`；板型与电源探测决定有效性。 `main/def/SystemDef.hpp:84–93` | ≤8 / ≤15 |
| 电池 | 电流 / 温度 / 循环数 / SoH | UNSUPPORTED | 当前快照与 ADC、充电探测路径无这些计量数据。 `main/def/SystemDef.hpp:84–108`，`docs/reports/B3-charger-usb-battery.md:5–30` | — |

## P0b 归档增量帧草案

卫星分页每轮读取一次 `data.gnssSats`，各页使用同一 `seq`，`page` 从 0 开始。每页至多 32 行，同一序号收齐时整体替换，遇到更新序号或超时丢弃未完成组，空快照发一页空数组。以系统与 SVID 标识同一星。星座整数固定在线上映射，发送沿用控制帧槽位保留策略。满表 63 星按所示整数宽度为 791 + 769 = 1,560 B，两帧分别余 233 与 255 B；单帧 63 行需 1,473 B。

```json
{"t":"sat","seq":81,"page":0,"pages":1,"count":2,"age_ms":125,"rows":[[0,7,22,135,38,1],[3,14,9,185,28,0]]}
```

行内顺序为 `[system,svid,elev_deg,azim_deg,cn0_dbhz,used]`，信号图复用。V1 UI 忽略未知 `t`。二维整数数组超出现行狭义 v1 文档与 Writer 数组接口，需把新增设备出站形状写入协议并增加有界编码。设备入站请求仍按当前 v1 解析。 `main/web/ui/app.js:1232–1234`，`docs/web/ws-protocol.md:10–13,28–31`，`components/web_proto/src/Writer.cpp:102–132`。

位置和其他快照按组完整替换，可各自发帧。组内只发有据的字段，需清除旧值时发空组。纬经 E7（赤道等效一步约 11 mm），高程 mm，DOP ×100。整数维持 int32。无损 uint32 用 `[hi16,lo16]`，重构为 `hi*65536+lo`。UTC 顺序 `[year,month,day,hour,minute,ms_in_minute]`。位置组 216 B、NTRIP 统计组 117 B、网络增量组 61 B、电源组 86 B，均为完整独立帧上界。V1 UI 只读取四个既有组，忽略新增组。 `main/web/ui/app.js:1202–1205`。

```json
{"t":"status","pos":{"lat_e7":375123456,"lon_e7":1269876543,"alt_mm":31500,"gga_rx_ms":[1,1158],"utc":[2026,11,30,10,30,5310],"hdop_x100":85,"vdop_x100":120,"pdop_x100":147,"hacc_mm":16}}
{"t":"status","ntrip":{"data_age_ms":[0,320],"bytes":[17,125],"blocks":[0,1580],"diff_age_ds":8}}
{"t":"status","net":{"rssi_dbm":-83,"recovery_count":2}}
{"t":"status","power":{"pct":68,"mv":3950,"charging":1,"usb":1,"usb_source":1}}
```

## 命令与结果

| 结果 | 命令与证据 |
| --- | --- |
| PASS | `git rev-parse HEAD`；`nl -ba components/gnss/include/gnss/Types.hpp`、`nl -ba main/data/GnssFix.hpp`、`nl -ba main/def/NetDef.hpp`、`nl -ba main/def/SystemDef.hpp`；用 `rg -n` 分目录追查生产者与 WS 消费者。 |
| PASS | `python3 builds/web-artifacts/telemetry-sizes.py`，逐帧验证紧凑 UTF-8 长度。见 `builds/web-artifacts/telemetry-sizes.log`。 |
| NOT_RUN | 设备 WebSocket 和遥测增量 HIL。矩阵来自当前代码，草案尺寸来自序列化计算。 |

WV2-P0b FINISHED
