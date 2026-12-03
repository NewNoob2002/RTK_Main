# F3b（网页电子围栏 + 报警档案 + 浏览器校时）真机 HIL 联调报告

- **日期**：2026-12-03
- **设备**：P2 v1.41（SN `1826M0056`，ESP32 + CM680 + EC600U），串口 `/dev/ttyACM0`（2 Mbaud）
- **对端**：Wi-Fi SoftAP `192.168.10.12`（`GET /` + `ws://192.168.10.12/ws`）+ 同步在线 VPS `https://34.150.68.236` / `mqtts://34.150.68.236:8883`
- **被测镜像**（`hil/f3b`，含 `F3b-fw` + `F3b-ui` + HIL 栈加固）：
  - `builds/f3b-hil/rtk_main.bin`：1,666,128 B（`0x196c50`，OTA 分区余 15% / 299,952 B），SHA-256 `e38abd1e9b841c15647d953c0a4e6ce84009139488e8ed3ee6b3126bb3fd8053`
  - 静态 DRAM `100,305 B`（+0 B）、IRAM `115,399 B`（+0 B）、`G7b PASS`、`index.html.gz = 65,494 B / 65,536 B`

## 1. HIL 发现的问题与修复

- **Wi-Fi 模式 `kLink` 余栈压低至 `416 B`（已修复并复测回升至 `1,312 B`）**
  - **现象**：初版 `hil/f3b`（`31af9037...`）跑完全部 8 条 F3b WS 命令后，实测 Wi-Fi 模式 `kLink stack_hwm = 416 B`（基线为 `1,312 B`）。
  - **根因**：① `WebFence.cpp` 在栈上构造 `web::JsonWriter`（~1,040 B）和 16 条 `LogEntry` 数组（192 B）；② `WebModule::handleFenceCmd` → `submitEdit` → `FenceModule::submit` → `nvs_commit` 的 8 层同步调用链在 `kLink` 上叠加约 544 B 栈帧。
  - **修复**：① 将 `fenceWriter` 与 `fenceLogEntries` 移入 Wi-Fi 专属 `WebModule::Runtime`（蓝牙模式 +0 B）；② 将 `AppContext::kWifiLinkStackBytes` 从 `4,096 B` 扩至 `5,120 B`（仅 Wi-Fi 模式 BootArena，蓝牙模式 +0 B）。
  - **复测**：`main_host_check` 242/242 PASS、`doc_check` 54/54 PASS、`G7b PASS`；真机重刷后跑完完整 F3b 测试，Wi-Fi 模式 **`kLink stack_hwm = 1,312 B`**，`sys heap min = 49,032 B`（PASS）。

## 2. 功能与跨通道实测结果

| 项 | 结果 | 实测证据 |
| --- | --- | --- |
| Wi-Fi OTA 与自动确认 | **PASS** | `{"ok":true,"ver":"V3.1.0","reboot_ms":1500}`，`31.708 s` `[SYS] <ota> confirmed running image` |
| WebUI 静态资源 `GET /` | **PASS** | `HTTP 200`、`Content-Encoding: gzip`、`Content-Length: 65494`（解压后 217,419 B 含围栏页） |
| `hello` / `caps.fence` / `status.fence` | **PASS** | `hello` 569 B、`caps` 622 B、`config` 639 B、`status` 634 B（均 ≤ 1,024 B）；`caps.fence = {"slots":10,"max_points":40,"types":16,"sounds":1}` |
| `cmd time.sync` | **PASS** | 浏览器下发 Unix 毫秒返回 `{"t":"ack","ok":true,"ts_src":"browser"}`，后续 MQTT `fence.changed` 事件与 `fence.log` 均携带真实 2026 时间戳（`ts_src="browser"`） |
| `cmd fence.list`（2 页） | **PASS** | `page 0` 526 B + `page 1` 526 B，完整列出 10 槽（含现有 8 个已占槽与 2 个空槽） |
| MQTT → WS 实时推送 + 40 点 `fence.get`（3 页） | **PASS** | VPS MQTT 写入 40 点围栏 `F3B40`（`slot=9, set_ver=67`）后，WS `status.fence` 实时推送 `set_ver=67`；WS 3 页 `fence.get`（437 / 437 / 253 B，16+16+8 点）40 顶点与写入坐标误差 `<1e-6°` |
| `cmd fence.patch` + 重名拦截 + Web → MQTT → VPS 跨通道同步 | **PASS** | 重名 `HIL1` 严格返回 `err:"dup_name"`；修改 `slot=9` 为 `WebEdit`（`en=0, warn=2, type=5, led=1, beep=0, motor=1`）成功（`ver=23, set_ver=68`），设备自动发 MQTT `fence.changed`（`src="web"`），VPS ~2.5 s 自动拉取对账一致 |
| `cmd alarm.profile.get` / `set` | **PASS** | 16 类型单帧返回 222 B；改 `type=15` 为 `[3,0,500,0]` 后 `rev` 递增并回读一致，随后恢复原值 |
| `cmd fence.del` + 空槽拦截 | **PASS** | 删 `slot=9` 返回 `ver=24, set_ver=69`；再删返回 `err:"not_found"` |
| `cmd fence.log`（单帧） | **PASS** | 单帧 258 B 返回最新 5 条，完整记录 `mqtt/put` 与 `web/patch/profile/del`（含 `browser` 时间源与结果码 `0`） |

## 3. 堆与任务栈实测水位

| 模式 | `sys heap`（free / min / largest） | 关键任务 `stack_hwm` | MQTT 状态 |
| --- | --- | --- | --- |
| **Wi-Fi 模式（含 4G NTRIP + MQTT TLS + WS 全流程后）** | **69,968 / 49,032 / 65,536 B**（PASS ≥ 40,960） | **`link=1,312 B`**、`net=752 B`、`io=864 B`、`trace_out=704 B`、`console=1,532 B`、`oled=480 B` | `online`, `err=0`, `pub_ok=52`, `rx_msgs=33`, `rx_dropped=0` |
| **蓝牙默认模式（OTA 自动确认后）** | **46,456 / 42,680 / 40,960 B**（PASS ≥ 40,960） | `link=2,352 B`、`net=752 B`、`io=864 B`、`spp_worker=1,568 B`、`trace_out=736 B`、`oled=480 B` | `online`, `err=0`, `pub_ok=19`, `rx_msgs=8`, `rx_dropped=0` |

## 4. 未在真机执行的项（NOT_RUN）

- **浏览器人工交互目视复检**：网页 `#/fence` 的真实浏览器 UI/SVG 渲染、中英文切换、浅/深主题及冲突横幅已在 Playwright 119/119（含视觉基线与 360 px 手机视口）与 `web_mock` 下验证；真机侧通过真实 HTTP/WS 协议与 65,494 B gzip 下发验证，未另在手机浏览器手动点击。
