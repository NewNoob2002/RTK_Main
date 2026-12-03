# F4 MQTT 围栏交付报告

基线为 `bc505fd`，分支为 `feat/f4-mqtt-fence`。实现采用 ESP32、ESP-IDF 6.1 和冻结的 S0 v1.0.1 协议。已完成主机、目标机构建、静态门禁与 S2 真机 HIL 联调（详见 `docs/reports/WP-FENCE-SRV-HIL.md`）。

## 实现

| 范围 | 变更 |
| --- | --- |
| `components/cellular` | 为 AT 命令增加按头前缀解析长度后直转 `State::kRaw` 的 `AtHeaderRawFn` / `AtCommand::onHeaderRaw` 回调，复用 512 B 行缓冲处理变长二进制安全下行，保持普通响应、URC 分发和 `OK/ERROR` 终结语义。 |
| `main/modules/fence` | 档案包含 `mode`、`sound`、`blink_ms`、`motor` 和表修订版。兼容旧控制台掩码形式，另支持完整字段。LED 周期 101 ms 对应 50 ms 点亮、51 ms 熄灭。设备宣告一个默认音型。`gnssEpoch` 拒收 `<2024` 与 `>=2080`（CM680 室内冷启动默认 GPS week 0 年份），确保室内未定位回退 `server` 时间源。 |
| `main/modules/fence` | UTF-8 原字节名称查重、三类版本饱和保护、删除 tombstone、逐槽迁移旧记录的所有尾随闭合点。迁移会更新记录 CRC、槽版本及整套版本。 |
| `main/modules/net` | 实现 12 个操作、GET 分页、8 槽终态重放、事务生命周期、严格 base64/CRC 与 JSON 校验。保留 N3b 旧版 `warning` 下行。兼容遥测附带 `fence_set_ver`、`profile_rev`、`net_rtk`。接收模式使用 `AT+QMTCFG="dataformat",2,0,0`（原文 + `recv/mode=2,1,1` 显式 `<len>`），经 `onHeaderRaw`/`onRaw` 直收最多 1,500 B，规避 EC600U HEX 模式单行约 1,000 B 上限（实测 >471 B 截断）。 |
| `main/modules/net`、`main/modules/fence` | 单个共享交换区把 NVS 操作移交给 kLink。kNet 使用异步完成标志，期间仍推进蜂窝链路。设备订阅后发布在线状态，并发送 `dev.boot`、`net`、`fence.changed`、`fence.alarm`。在线通知使用有界队列，掉线合并保留最新变更。 |
| `main/app`、`test/cellular`、`tools/main_host_check` | 启动装配绑定围栏端口，校验启动分配及目标机预算。主机测试覆盖 AT 原文直收分片、冻结向量、事务、掉电恢复与 2080/2026 时间源回归。 |

`+QMTRECV` 的 `<len>` 原文字节经 `AtEngine` 的 `onHeaderRaw`/`onRaw` 直写至 1,500 B 接收区，并在 `onLine` 核对尾部闭合 `"`。超包时可借用空闲的 1,024 B 发送区确认完整且唯一的顶层 ID。收到可信 ID 时回 10，无法确认时计入 `rx_dropped`。合法新请求的服务器 UTC 按接收时刻映射至单调时钟，有效 GNSS UTC 优先。重放沿用已经确定的结果和页数据，较早的 GET 按 S0 §3 从存储重建或重求值。

## 双组与恢复

- `meta` v2 复用旧 `s0..s9` 为组 0，`t0..t9` 为组 1。按字节序列化 132 B 元数据。v1 升级保留槽键、槽版本、全局版本及档案修订版，并映射旧声光振位。旧档案若只有振动位，保留 `motor=1`，S0 的 `mode=0` 会关闭该档案所有实际输出。
- 单槽写沿用持久化意图并附带活动组。批量 `put` 暂存到非激活组。事务维护 216 B RAM 元数据，共用工作区只容纳一条记录和紧凑的提交索引。提交检查整套基线、数量、名称和版本，再清除非激活组的残留键并复核暂存数据。
- 单次原子写入 `meta` 切换整组。写入前后重启分别恢复完整旧组和完整新组。若写入返回失败但结果不确定，本次开机暂停公开受影响的存储快照，保留介质供重启恢复。掉电测试覆盖两条暂存写、八次清理及 `meta` 写入边界，也模拟了 `meta` 已落盘但后端返回失败。
- 事务 60 秒无进展、设备侧断线或显式中止时释放。期间本地写照常按 kLink 顺序执行，整套版本变化会使原事务提交前提失效。

## ESP32 资源

同一工具链从 `43138bc` 归档重建历史基线，用 `idf.py size` 读取段占用，并从 ELF DWARF 读取类型大小。任务卡记录的历史 HIL 镜像为 1,642,592 B，本机重建的基线为 1,643,136 B，下表以本机复建结果计算增量。

| 项（B） | `43138bc` 复建 | F4（含 HIL 修复） | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,162,660 | 1,176,416 | +13,756 |
| Flash Data | 310,368 | 307,360 | −3,008 |
| IRAM | 115,399 | 115,399 | 0 |
| 静态 DRAM | 99,713 | 100,305 | +592 |
| `FenceModule`，已计入静态 DRAM | 2,192 | 2,792 | +600 |
| `NetBlock`，启动期分配 | 7,984 | 9,976 | +1,992 |
| 其中 `NetModule::Runtime` | 7,256 | 9,248 | +1,992 |
| `rtk_main.bin` | 1,643,136 | 1,654,480 | +11,344 |

F4 的静态 DRAM 与 `NetBlock` **合计净增 2,584 B**，低于 2,800 B 目标和 3,200 B 硬上限。`bc505fd` 的 `NetBlock` 和 `FenceModule` 与历史基线相同。按 HIL 基线最低堆 45,328 B 扣除该净增，预算估算为 42,744 B（真机实测空闲 BT 最低堆 42,660 B）。F4 OTA 槽余 311,600 B（16%），trace-off 镜像为 1,635,600 B（17% 空余），HIL（含 `vps-ca.pem`）镜像为 1,653,936 B。

- 8 槽结构化缓存为 **928 B**，最近 GET 页的 654 B 原文和 5 B 独立标识合计 659 B。缓存字段合计 **1,587 B**，GET 槽的页元信息已计入 928 B。基线 136 B 是单项 JSON 数组长度，连同 ID 和长度的实际旧数组为 1,152 B。解析保留原有 32 个 token，记录解码复用接收区，GET 重读复用接收或发送区。
- ESP32 编译器 `-fstack-usage` 实测单函数静态栈帧。复用 RX 采样 GGA 后，`NetModule::pollMqtt` 由 640 B 降至 368 B。`Client::poll` 为 208 B，`Client::onChunk` 为 112 B，`Requests::handle` 为 192 B。`FenceModule::serveMqtt` 为 112 B，`FenceStore::commit` 为 192 B。解析 token、记录、事务常驻状态和提交索引均由任务外供缓冲承载。栈帧结果用于估算，实际任务高水位需在 S2 测量。

## 验证

| 检查 | 结果 |
| --- | --- |
| 15 套普通主机构建及 CTest | PASS，381/381。含 `test/cellular` 6/6、`main_host_check` 242/242、GNSS 全驱动变体。 |
| 同 15 套 ASan/UBSan 主机构建及 CTest | PASS，381/381。沿用项目的 `-fno-sanitize=vptr` 配置。 |
| MQTT 冻结协议检查器 | PASS。离线缓存环境校验 3 份 Draft-07 Schema、37 个操作向量、18 个消息向量、3 条有效记录和 6 条反例。主机固件用例使用同一冻结输入，按 P2 的实际 caps 验证。冻结的 256 槽、344 B 上行模型由规范检查器验证五页重组，P2 主机验证槽 255 回 3，664 B 记录按 654 B 页容量分两页。出站消息反例由 Schema 验证。 |
| `idf.py -B builds/f4 build`、`idf.py -B builds/f4 size` | PASS，0 warning。 |
| `idf.py -B builds/f4-trace-off build`、`idf.py -B builds/f4-trace-off size` | PASS，0 warning。`CONFIG_RTK_TRACE_ENABLE=n`。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/f4` 及 trace-off | PASS。自有目标文件新增堆符号和 guard 引用为 0。ELF 仅含既有的 6 个白名单异常／RTTI 符号。 |
| `clang-format --style=file --dry-run --Werror` | PASS，22 个改动 C/C++ 文件。 |
| `python3 -I tools/doc_check/doc_check.py --base bc505fd` | PASS，114 个改动函数，0 不合格。 |
| `sha256sum -c docs/frozen.sha256` | PASS，168 项。 |
| `git diff --check` | PASS。 |

构建使用 `IDF_PATH=~/esp/esp-idf`。目标产物和栈帧数据位于 `builds/f4`、`builds/f4-trace-off`、`builds/stack-f4`。测试与构建日志位于 `/tmp/rtk-f4-*.log`。

`components/cellular/include/cellular/AtEngine.hpp` 按任务卡 §2 的授权扩展了 `AtHeaderRawFn`、`AtCommand::onHeaderRaw` 与对应状态，用于在 `+QMTRECV:` 头部解析出显式 `<len>` 后直转 `State::kRaw` 流式读取。基线清单未收录此头，清单内全部 168 项通过。此头的 SHA-256 从 `edf5d0d64e3559491dc0800bf05009f9083ad1c9de83589cd007687bf5669e9a` 变为 `cc57073ec444b82e6096954787b752f1899b75c978bd849e22554eb829bd40d6`。

## HIL 验收摘要（详见 `docs/reports/WP-FENCE-SRV-HIL.md`）

| 项 | 结果 |
| --- | --- |
| EC600U 对 40 点 `fence.put`（~975 B）、2 页 `fence.get`（664 B + CRC32）及 600–1,500 B 满额下行、TLS 1.2 / QoS 1 与兼容遥测 | **PASS**（600 B 含引号/逗号/换行 286 ms；1,500 B 262 ms；`rx_msgs=132`、`rx_dropped=0`） |
| 全部 12 项 S0 操作（含冲突 `code=9`、重名 `code=33`、空槽 `code=32`、缺 `if_ver` `code=1`、`alarm.profile.get/set`、两轮全量 `fence.sync.*` 原子切组 `bank 0→1→0`） | **PASS** |
| BT 模式最小堆、kNet / kLink 栈高水位、Wi-Fi 堆/栈与 F3a gzip 59,872 B 实测 | **PASS**（BT `free=46,204 B` / `min=42,660 B` / `largest=40,960 B`、`kNet=752 B`、`kLink=944 B`；Wi-Fi `min=47,888 B`、`kLink=1,312 B`、`kNet=960 B`） |
| `meta` v1→v2 迁移（9 槽无损保留）与室内 2080 冷启动 UTC 屏蔽 | **PASS**（`fence.changed` 报真实 2026 服务器时间） |
| 真机物理拔电 NVS 掉电原子性、室外有星 `fence.alarm` 边界事件、目视 LED 周期及声振联动 | **NOT_RUN**（NVS 掉电恢复与 LED 周期已在主机单测覆盖，真机物理断电/室外定位待外场补测） |
