# OLED MQTT 与 WS 分片围栏写入

基线 `b5535df`，分支 `fix/oled-mqtt`。目标为经典 ESP32，工具链为 ESP-IDF v6.1 和 Xtensa GCC 15.2。

## 固件行为

- OLED 的 MQTT 详情显示会话状态、服务器地址、设备 SN、上次发送龄期和累计成功数、接收数和错误码、围栏版本。服务器长地址使用列表跑马灯。NET 的 MQTT 行在线时显示 `UP`，其余时显示当前会话状态。两页在静止时每秒采样一次。
- `OledModule.cpp`、`OledNet.hpp`、`OledRender.cpp`、`OledUi.cpp` 和 `AppData.hpp` 接入 DataCenter 快照和静态显示缓冲。`FenceModule.cpp/.hpp` 在现有 MQTT 快照的短临界区内发布并复制版本和可读性。可读的空围栏集合显示 `v0`，不可读时显示 `--`。
- `WebFence.cpp`、`WebModule.cpp/.hpp` 和 `WebServer.cpp` 按 WS 协议 §10.3 第 3 节接收 1–3 页顶点，每页 1–16 点，整槽 3–40 点。草稿绑定连接与代际、目标槽和页序。新首页、非法分片、断线和运行态重置使已有草稿失效。末页经 `FenceModule::submit` 以 `Src::kWeb` 持久化，入队 `fence.changed`，回复 `ver` 和 `set_ver`。
- `OledModuleCheck.cpp` 覆盖状态映射、SN、最大文本字段、计时回绕和同帧发布。`OledUiCheck.cpp` 覆盖 NET 摘要、六项详情和长地址跑马灯。`WebModuleCheck.cpp` 通过真实命令路径覆盖单页、16/16/8 三页、逐点持久化读回、重名、坐标与闭合端点、断线、错序、草稿替换、写入门控、NVS 失败及 MQTT 通知。

## 资源核对

使用 ESP-IDF 编译数据库中的相同参数，以 `-fstack-usage` 编译基线和当前源文件。数值为单函数静态帧。

| 项目 | 基线 | 本次 |
| --- | ---: | ---: |
| OLED `ViewModel` | 536 B | 536 B |
| OLED `refreshOnce` / `drawFrame` | 752 / 144 B | 752 / 144 B |
| OLED `renderUi` / `renderPageInto` | 160 / 416 B | 160 / 416 B |
| OLED `collectViewModel` / `collectBaseViewModel` | 32 / 704 B | 32 / 704 B |
| Wi-Fi `WebModule::Runtime` | 4,420 B | 5,096 B |
| 常驻 `WebModule` / `AppContext` | 8 / 28,272 B | 8 / 28,272 B |

服务器地址采集和 MQTT 状态采集使用两个顺序执行的 `[[gnu::noinline]]` 栈帧，分别为 384 B 和 304 B。格式化结果使用 136 B 的静态 `s_mqtt_view`。WS 草稿占 Wi-Fi BootArena 676 B，蓝牙模式为 WS 写入增加 0 B RAM。kLink 的 `handleFenceCmd` 静态帧从 256 B 到 288 B，`putFence` 为 160 B。

## 验证

| 门禁 | 结果 |
| --- | --- |
| `clang-format --style=file --dry-run --Werror`，全部变更 C++ 文件 | PASS |
| `python3 -I tools/doc_check/doc_check.py --base b5535df` | PASS，19 个变更函数 |
| `sha256sum -c docs/frozen.sha256` | PASS，168 项 |
| `tools/main_host_check` 普通 Ninja 构建及 CTest | PASS，242/242 |
| `tools/main_host_check` ASan/UBSan 构建及 CTest | PASS，242/242 |
| 项目要求的其他主机套件，常规及 ASan/UBSan | PASS，`host`、`app_fw`、`services`、`stream_demux`、`bt_reconnect`、`cli`、`gnss`（含全驱动）、`nvs_store`、`t13_host_check` |
| `IDF_PATH=~/esp/esp-idf` 下 `idf.py -B builds/oled-fw build` | PASS，0 warning |
| 同 SDK 下关闭 trace 的目标构建 | PASS，0 warning |
| `idf.py -B builds/oled-fw size` | PASS，`rtk_main.bin` 为 1,670,704 B，最小应用分区余 295,376 B（15%） |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/oled-fw` | PASS |
| 禁止目录相对基线差异检查及 `git diff --check` | PASS |

验证日志在 `builds/oled-fw-logs/`，Xtensa 栈报告在 `builds/oled-fw-stack/`。补充主机套件的 `test/host` 首次检查命名与 `main_host_check` 的构建目录冲突，使用独立的 `builds/oled-fw-frozen-host*` 复跑通过。

协议偏离为零。真机 OLED、4G MQTT 联调及任务高水位为 NOT_RUN。F3b 的 OLED 480 B 余栈来自此前的真机记录，本次栈结论来自同工具链的静态对比。
