# WP-FENCE-SRV S2（F4 设备端 + VPS 测试服务）真机 HIL 联调报告

- **日期**：2026-12-03
- **设备**：P2 v1.41（SN `1826M0056`，ESP32 + CM680 + EC600U），串口 `/dev/ttyACM0`（2 Mbaud）
- **服务端**：VPS `https://34.150.68.236` / `mqtts://34.150.68.236:8883`（`fence-svc` + `mosquitto` TLS 1.2 + Caddy）
- **基线与被测构建**：
  - 首轮测试（`2d1573a`，HEX 接收 `dataformat=2,0,1`）：`builds/f4-hil/rtk_main.bin`（1,654,048 B，SHA-256 `fff496b5...`，内嵌 `vps-ca.pem`）
  - 修复后复测（原文接收 `dataformat=2,0,0` + `AtHeaderRawFn` + 2080 UTC 屏蔽）：`builds/f4-hil/rtk_main.bin`（1,653,936 B，SHA-256 `29b3aeab0d9b3d6d542347fd51df0f7ca1aa12a1556c3555cfa512bf0f2a1c0f`，内嵌 `vps-ca.pem`）

## 1. 联调发现的问题与修复

1. **EC600U HEX 模式 >471 B 下行静默截断（已修复并复测通过）**
   - **现象**：首轮测试中 ≤471 B 下行全部成功（261 ms），476 B 及 40 点 `fence.put`（~975 B）全部超时无回包；板端 `sys bufs` 显示 `uart.4g cap=1024 hwm=447 buffer_full=0`，而 `mqtt status` 计入 `rx_dropped=17`（与超限包数完全一致）。
   - **根因**：`AT+QMTCFG="dataformat",2,0,1`（HEX 接收）将载荷长度翻倍，471 B 载荷对应的 `+QMTRECV` 单行已达 ~986 B，476 B 达 ~996 B，撞上 EC600U 模组约 1,000 B 的 HEX 单行 AT 输出上限。
   - **修复**：`AtEngine` 新增 `AtHeaderRawFn` / `AtCommand::onHeaderRaw`，解析 `+QMTRECV: <idx>,<msgid>,"<topic>",<len>,"` 后直接切入 `State::kRaw` 按精确 `<len>` 流式读取；`MqttClient` 改用 `AT+QMTCFG="dataformat",2,0,0`（原文接收 + `recv/mode=2,1,1` 显式长度），并在 `onLine` 核对尾部闭合 `"`。完全兼容载荷内嵌引号、逗号、换行与 NUL，且串口带宽减半。
2. **CM680 室内冷启动默认年份 2080 污染事件时间戳（已修复并复测通过）**
   - **现象**：室内无星冷启动时 CM680 RMC 输出日期 `060180`（GPS week 0 → 2080 年），原 `gnssEpoch()` 允许 `<= 2099`，导致事件上报 `ts=3472093689440, ts_src="gnss"` 而未回退服务器时间。
   - **修复**：`FenceModule.cpp` 中 `gnssEpoch()` 拒收 `utc.year < 2024U || utc.year >= 2080U`，并补充 `FenceCheck` 回归断言（2080 保持 `kServer`，2026 升级为 `kGnss`）。
3. **VPS mosquitto ACL 语法错误（已修复）**
   - 排查确认 `/etc/mosquitto/acl` 中 `p2/+/\#` 转义符导致 `mosquitto` 重启失败，修正为 `p2/+/#` 并恢复 `mosquitto:mosquitto` 属主后 `https://34.150.68.236/healthz` 恢复 `{"ok":true,"mqtt":true}`。

## 2. 功能联调结果（全部 12 项 S0 操作）

| 类别 | 实测项目 | 结果 | 实测证据 |
| --- | --- | --- | --- |
| OTA 与迁移 | Wi-Fi OTA 刷写、30 s 自动确认、`meta` v1→v2 迁移 | **PASS** | `running app1 state=valid version=V3.1.0`；原有 9 槽围栏无损迁移（首轮 `set_ver=25`） |
| 上线与对账 | `dev.caps`、`dev.status`、`fence.list` 自动对账 | **PASS** | `max_down_bytes=1500, max_up_bytes=1024, slots=10, max_points=40, types=16, sounds=1, max_inflight=1`；12/12 ops 宣告一致 |
| 单槽 CRUD（常规） | 10 点 `fence.put`、`fence.get`、`fence.patch`、`fence.del` + tombstone | **PASS** | 首轮与复测全部 `schema_errors=[]`；删除后空槽版本递增且再查回 `code=32` |
| 40 点满长围栏 | 40 点 `fence.put`（~975 B 下行）+ 2 页 `fence.get`（664 B） | **PASS** | 复测 `slot=9` 写入成功（5.48 s，`ver=14, set_ver=59`）；`page 0`（572 ms，`pages=2`）+ `page 1`（272 ms，带 `if_ver=14`）重组 664 B，CRC32 `0x52fc3266` 精确匹配，40 顶点往返误差 `<1e-6°`；`page 1` 缺 `if_ver` 严格返回 `code=1`（470 ms） |
| 1,500 B 下行阶梯 | 600 / 1,000 / 1,200 / 1,300 / 1,400 / 1,460 / 1,480 / 1,495 / 1,500 B | **PASS** | 全梯级 `code=0, schema_errors=[]`；600 B 含转义 `"` `,` `\n` 用时 286 ms，**1,500 B 满额用时 262 ms** |
| 错误码与冲突 | 过期 `if_ver`（`code=9`）、重名（`code=33`）、空槽（`code=32`） | **PASS** | 全部按 S0 返回对应错误码与当前版本上下文 |
| 报警档案 | `alarm.profile.get` / `set` / 冲突 `code=9` / 恢复 | **PASS** | `profile_rev` 递增、冲突拦截与恢复均通过 |
| 批量原子事务 | `fence.sync.begin` / `abort` + 两轮完整 `commit`（`bank 0→1` 10 槽、`bank 1→0` 恢复 9 槽） | **PASS** | `set_ver=38` / `set_ver=48` 两次整套原子替换成功，触发 `fence.changed` |
| 事件与时间源 | `fence.changed` 推送与室内时间戳 | **PASS** | 复测 `fence.changed`（`set_ver=59, slot=9, ver=14`）时间戳为 `1796282431387`（2026-12-03 服务器时间），不再出现 2080 年 |
| 兼测 F3a WebUI | Wi-Fi 模式 `GET http://192.168.10.12/` | **PASS** | `HTTP 200`、`Content-Encoding: gzip`、`Content-Length: 59872` |

## 3. 堆内存、任务栈与缓冲实测

### 蓝牙默认模式（复测固件跑完 40 点 + 1,500 B 阶梯后，运行 ~16 min）

- `mqtt status`：`state=online`, `last_error=0`, `connects=1`, `pub_ok=337`, `pub_fail=0`, **`rx_msgs=132`**, **`rx_dropped=0`**
- `sys heap`：
  - `free = 46,204 B (45.1 KB)`
  - **`min = 42,660 B (41.6 KB)`**（预算 `>= 40,960 B` **PASS**）
  - **`largest = 40,960 B (40.0 KB)`**（预算 `>= 32,768 B` **PASS**）
  - 注：首轮测试期间用户手机 Nav SPP 建链曾复现既有的 `<50 ms` 瞬态堆尖峰（`boot_min=38,200 B`），属 `PROGRESS.md` 已登记的 F1/F2 遗留排查项，与 F4 无关。
- `sys tasks` 栈高水位（剩余字节）：
  - **`link = 944 B`**（首轮含 10 槽同步时 `704 B`）
  - **`net = 752 B`**（优于 JSON1 基线 `704 B`）
  - `io = 672 B`、`spp_worker = 1,440 B`、`trace_out = 736 B`、`console = 1,052 B`、`oled = 480 B`（既有）
- `sys bufs`：`uart.4g cap=1024 hwm=349 fifo_ovf=2 buffer_full=0`（2 次硬件 UART RX FIFO 瞬态溢出未导致任何 MQTT 丢包，`rx_dropped=0`）。

### Wi-Fi 模式（首轮 F4 固件实测）

- `sys heap`：`free = 72,200 B`、`min = 47,888 B`、`largest = 69,632 B`（**PASS**）
- `sys tasks`：`link = 1,312 B`、`net = 960 B`、`io = 864 B`、`httpd = 2,028 B`、`wifi = 1,044 B`（**PASS**）

## 4. 未在真机执行的项（NOT_RUN）

- **真机物理拔电 NVS 掉电恢复**：两阶段单槽写与双组批量切组断电恢复已在主机测试穷举覆盖，未做真机写 Flash 瞬间物理断电。
- **室外有星 `fence.alarm` 边界事件**：室内台架无有效 GNSS 定位，进出围栏事件与定位坐标上报待室外联调补测。
- **实机 LED 闪烁周期目视校准与声振联动**：已在主机测试验证 `blink_ms` 轨道计算与掩码交集，真机观感待外场确认。
