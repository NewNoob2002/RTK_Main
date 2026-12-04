# N5：接收机默认开启卫星详情与基站信息报文

## 目标

只配置接收机手册明确支持的报文，把原始帧交给下游组件（蓝牙 Nav/手机 App、Web、日志等），由各组件按自己的需要解析和使用。固件 GNSS 层不做推算、不拼凑缺失信息。

## 范围

| 型号 | 新增/调整 | 依据 |
|---|---|---|
| UM980、UM982 | `SATSINFOA` 默认周期 0 → 3000 ms | N4 命令手册 V2 R1.6 §7.3.43（ID 2124），适用 UM960/UM980/UM982 |
| UM980、UM982 | 新增目录项 `BASEINFOA`，默认 5000 ms，周期集 `kWholeSeconds` | 同手册 §7.3.7（ID 176），适用 UM960/UM980/UM982；`BASEINFOA 1` 语法 |
| UM981 | 不变（两条报文都不在手册适用型号中） | 同上 |
| CM680 | 不变（协议 V1.2.8 没有基站信息或卫星详情报文） | CM680 数据接口协议 V1.2.8 |
| ZED-F9P | 新增目录项 `NAV-SAT`（UBX 0x01 0x35），默认每 1 s | u-blox F9 HPG Interface Description；实现前必须用文档核对 CFG-MSGOUT-UBX_NAV_SAT_UART1 键值与帧长 |

不做：
- 不解析 BASEINFO/NAV-SAT 去填 0x29、gnss status、DataCenter 字段，也不改蓝牙/Web 的业务逻辑；这些由各组件后续按需求另立任务。
- 不从 RTCM 1005/1006、NAV-RELPOSNED 推算基站坐标；不解析 CM680 BESTPOS 的 stnid。
- 不引入 ONCHANGED 调度：目录只支持固定周期，BASEINFOA 按 5 s 周期输出。

## 下发路径

沿用现有目录 sink 机制（`components/gnss/include/gnss/Catalog.hpp` 的 `kSinkApp | kSinkLog`）：
`GnssModule::publishAppFrame`（`main/modules/gnss/GnssModuleFrames.cpp`）把原始帧写入 `gnssLatest` 与 `gnssAppRing`，订阅方自行取用。新报文需要新的 App 报文类型，使下游能按类型订阅。

## 实现约束

- `OutputMsg`（`components/gnss/include/gnss/Types.hpp`）只能追加。注意 `outputMsgId(index) = index + 1`（`Catalog.hpp:41`）与已分配 ID `kBestPosId = 8`、`kGllId = 9` 等冲突；`BestPos.hpp` 的 `kOutputBit = 1U << kOutputMsgCount`、`GnssAppRing` 槽数、`BtLinkModule` 的周期数组、`GnssCmdsMaintenance` 的步数都依赖 `kOutputMsgCount`。由实现者给出不冲突的方案（例如新类型使用新的目录 ID，而不是 `outputMsgId`），并补测试证明旧 ID 与 NVS 中的输出配置不变。
- 帧长：SATSINFOA 已是 4096 B；BASEINFOA 与 NAV-SAT 按手册计算上限（NAV-SAT = 8 + 12×numSvs + 8，按最大卫星数取上限），不得超过分流工作区 4096 B。
- UBX 帧要能被 `publishAppFrame` 识别为 NAV-SAT 类型（检查 Ublox 驱动的分类函数）。
- 蓝牙链路与 Web 收到未知/新类型时不得崩溃或误发；现有手机 0x05 卫星信息继续工作。
- 默认周期依据：SATSINFOA ASCII 约 2.2 KB（49 星，手册示例）到约 3.5 KB（60+ 星三频），3 s 约 1.2 KB/s；BASEINFOA 约 150 B 且内容只在换基站时变化；NAV-SAT 约 16 + 12×numSvs B（70 星约 850 B），1 s。GNSS 任务只分帧和复制，不解析这些报文字段。
- 带宽：记录 UM982 在 115200（或实际波特率）下开启后的串口占用估算，并在 HIL 中实测；若超过 70% 在报告中说明，由我决定是否改 SATSINFOB 或更长周期。
- Web “输出”页目录会显示新行（catalog 帧自动带出），检查 schema/mock/测试。
- 冻结文件 `docs/frozen.sha256` 不得改动。

## 验证

- 主机测试 + ASan；Web 测试；`idf.py build` 两种配置 0 告警；冻结检查。
- 目录黄金测试（`test/gnss/golden`）更新并说明差异。
- HIL（由我安排）：UM982 与 F9P 上电默认输出新报文、`gnss out` 可改周期/关闭、手机 0x05 正常、Web 输出页显示、串口占用、断电重启后配置保持；CM680 与 UM981 行为不变。

## 交付

分支 `hil/n5`，报告 `docs/reports/N5-gnss-sats-base-msgs.md`，列出改动、测试结果、未运行的 HIL 场景，最后一行 `FINISHED`。
