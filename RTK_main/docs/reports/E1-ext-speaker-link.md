# E1 外置喇叭 v1 链路固件

实施分支 `feat/ext-speaker-e1`，基线 `29c22e4`。完成经典 SPP 客户端、v1 报警和心跳、掉线重连及本地报警、音频和电源控制。实板 HIL 由 Architect 执行。

## 改动文件

| 路径 | 功能 |
| --- | --- |
| `ExternalSpeak/CMakeLists.txt`、`main/CMakeLists.txt`、`sdkconfig.defaults` | 最小组件构建。通过 `EXTRA_COMPONENT_DIRS` 复用 `stream_demux`、`app_fw`、`device_proto`、`bt_reconnect`。应用 C11、C++20 和严格告警。ESP32 4 MB flash，Bluedroid BR/EDR SPP 客户端，BLE 关闭。 |
| `ExternalSpeak/main/Link.{c,h}`、`ReconnectBridge.{cpp,h}` | 用本机 BT MAC 后三字节生成 `P2SPK-XXXXXX`。启动后等待 5500 ms，page timeout 为 4096 slots，先 SDP 查 SCN，再以 master 连接。建立连接后发送首个 0x41，随后每 1000 ms 发送心跳，包含递增序号、电量、音型状态和电源标志。回调复制事件到静态队列，控制任务解析字节流并推进重连。 |
| `ExternalSpeak/main/AlarmLogic.{c,h}` | CRC 校验通过后接收 RTK 0x40 状态，接受至少 16 B 的 payload（含 24 B 扩展）并使用 `level`。SPP close 或 3000 ms 未收到有效状态触发断链。曾收到有效状态且本次断链持续 10 s 后开始本地报警，直到重连收到首个有效状态、手动换绑或关机。 |
| `ExternalSpeak/main/Audio.{c,h}` | 静态音频任务，44.1 kHz、16 bit 双声道 I2S，两声道同样本。实现三级 RTK 音型和本地断链双音。升压先开，至少 10 ms 后启用功放。静音超过 2 s 或关机时先停功放，再关升压。 |
| `ExternalSpeak/main/Power.{c,h}`、`main.c` | 启动按 ON_OFF 1500 mV 门槛选择模式。仅充电模式保持音频电源关闭，无蓝牙初始化，每 2 s 打印电源状态。ON_OFF 升高后复位到正常模式。`off` 等待音频电源关断后将 KEY_EMU 拉高至少 4 s。控制和音频任务均静态创建，固定在核 1，音频优先级更高。 |
| `ExternalSpeak/main/Console.{c,h}`、`Store.{c,h}` | UART0 115200 行命令、回显和退格。提供 `help`、`status`、`pair`、`unpair`、`vol`、`test`、`chg`、`pw`、`off`。NVS `extspk/target` 存目标，`extspk/volume` 存音量，默认 60%。 |
| `ExternalSpeak/test/host/CMakeLists.txt`、`AlarmLogicTest.c` | GCC 主机测试覆盖 0–3 档、3 s 状态超时、10 s 断链门槛、首次有效状态前静默、重连首帧、关机抑制、32 位回绕及 CRC 正确的 24 B 扩展帧。 |

## §4 门禁

ESP-IDF v6.1，Xtensa GCC 15.2.0，主机 GCC 16.2.1，clang-format 23.1.5。IDF 命令使用以下环境，关闭组件管理器以执行离线构建。

```bash
export IDF_PATH="$HOME/esp/esp-idf-v6.1"
export IDF_PYTHON_ENV_PATH="$HOME/.espressif/python_env/idf6.1_py3.13_env"
export IDF_COMPONENT_MANAGER=0
. "$IDF_PATH/export.sh"
```

除表中特别标明的目录，命令均在 `ExternalSpeak/` 执行。

| 命令 | 结果 |
| --- | --- |
| `idf.py -B build fullclean`，随后 `idf.py -B build build` | **FAIL（零告警门禁）**。命令退出 0，成功生成镜像，编译器 0 warning、0 error。干净配置阶段出现 5 条 SDK CMake 告警。详见 `build-host/e1-final/build.log`。 |
| `idf.py -B build size` | **PASS**。退出 0，详见 `build-host/e1-final/size.log`。 |
| `cmake -S test/host -B build-host -DCMAKE_C_COMPILER=gcc`，`cmake --build build-host`，`ctest --test-dir build-host --output-on-failure` | **PASS**。1/1。 |
| `cmake -S test/host -B build-host-asan -DCMAKE_C_COMPILER=gcc -DENABLE_SANITIZERS=ON`，`cmake --build build-host-asan`，`ctest --test-dir build-host-asan --output-on-failure` | **PASS**。ASan/UBSan 1/1。 |
| `clang-format --style=file:../RTK_main/.clang-format --dry-run --Werror main/*.{c,h,cpp} test/host/AlarmLogicTest.c` | **PASS**。覆盖全部改动的 C/C++ 源文件和头文件。 |
| `cd RTK_main && sha256sum -c docs/frozen.sha256`（仓库根目录执行） | **PASS**。168/168。 |
| `git status --short --untracked-files=all`、`git diff --check`（仓库根目录执行） | **PASS**。本次改动位于 `ExternalSpeak/` 和本报告。起始状态已有 Architect 提供的未跟踪任务卡 `RTK_main/docs/tasks/E1-ext-speaker-link.md`，其内容保留原样。 |
| 实板 HIL | **NOT_RUN**。本次未烧录、未打开串口。 |

## 资源占用

| 项目 | 占用 |
| --- | ---: |
| DRAM | 62,099 / 124,580 B（49.85%） |
| IRAM | 91,531 / 131,072 B（69.83%） |
| Flash Code | 454,502 B |
| Flash Data | 129,100 B |
| `idf.py size` 镜像总量 | 695,944 B |
| `build/external_speak.bin` | 696,064 B（`0xA9F00`） |
| 应用分区 | 1,048,576 B，余 352,512 B（34%） |

DRAM/IRAM 为链接时统计。蓝牙运行时堆、I2S DMA 分配和任务栈余量待 HIL 确认。

## 偏离与未决问题

- **SDK CMake 告警**。`component_validation.cmake:106` 报告 `esp_wifi` 与 `wpa_supplicant` 互用对方的私有 include 目录。最小组件构建仍通过 BT/PHY 带入这些 SDK 依赖。离线配置验证中，ESP32 的无提示 Kconfig 项 `ESP_WIFI_ENABLED` 使用默认 `y`，在 defaults 中试设 `n` 未生效。SDK 和诊断保持原样。
- **充电字段**。依据 `RTK_main/main/board/Charger.cpp` 和本地 SGM41513 系列数据手册，`REG02[5:0] = 0x34`（1980 mA，保留高两位），`REG03 = 0xAA`（预充及终止电流各 120 mA），`REG05[5:4] = 00`（表 15，关闭看门狗，默认 160 s）。三项均按掩码回读。与本板电源设计有关的其他配置值为 `UNKNOWN`，保留芯片当前值。充电电流与电池规格的匹配待实板确认。
- **电量估计**。沿用 P2 `PowerLogic.cpp` 的 3340–4150 mV 电压点做单调线性分段估计。充电抬高端电压时电量会偏高。使用 ADC line fitting 校准，无校准句柄时沿用 E0 近似换算。电压无效时心跳上报 `0xFF`，低电标志为零。
- **链路和停机行为**。手动换绑开启新目标的监测周期。手动试听可在正常模式无目标时运行。SDK 的 SDP 结果不带对端 MAC，所以传输层等待上一操作的终止回调，再发起下一次。需在 HIL 中验证 RTK 反复离线时的 SDK 回调和重连节奏。USB 持续供电时，检测到 U3 关闭后复位进入仅充电模式。

## 建议的 HIL 步骤

1. Architect 使用喇叭 `/dev/ttyUSB0` 和 P2 RTK `/dev/ttyACM0`。从无目标启动验证 `status` 和静默。RTK 执行 `bt pair open`，喇叭执行 `pair <RTK MAC>`。核对喇叭启动日志中的蓝牙名称、启动延时、RTK `alarm` 的身份和心跳，以及 `vol`、目标重启后保留、`unpair` 清除。
2. 确认 RTK `level` 0–3 对应音型，用示波器或录音核对频率和节拍。测试 `test 1|2|3|lost|stop`。测量 GPIO23 比 GPIO21 先高至少 10 ms，静音超过 2 s 后 GPIO21 先低、GPIO23 后低。
3. 保持 SPP 连接并暂停有效 0x40，测量约 3000 ms 时停 RTK 音、主动断开，再验证从断链时刻起满 10 s 播放双音。另用 RTK 掉电或移出范围触发 SPP close，验证相同的断链计时。从未收到有效帧时保持静默。恢复链路，验证 SDP/连接成功后首个 0x41，及首个有效 0x40 清除本地断链音。
4. 核对 `chg` 的 REG02/03/05 读数，持续超过 160 s 后复查，电压和充电状态用表计核对 `pw` 和 RTK 心跳。USB 在位且 U3 关闭时每 2 s 打印，保持静音和蓝牙不启动。短按 S2 应复位进入正常模式。
5. 在报警时执行 `off`，测量先停功放和升压，再拉高 GPIO16 至少 4 s，确认不触发断链报警。有 USB 时确认返回仅充电模式。重复测试物理长按 S2、短按恢复和 RTK 自动重连。

## 验收（Architect，2026-12-09）

### 初审（pi deepseek-v4.1-flash）后的修复
- M1 `ExternalSpeak/main/Link.c` `request_close()`：`esp_spp_disconnect` 失败（链路已被协议栈丢弃）时直接回到 `TRANSPORT_IDLE`；
  另加 CLOSE 态 3 s 硬超时（`CLOSE_GIVEUP_MS`），防止永久卡在 CLOSE 不再重连。
- m2 心跳 `s_write_pending` 加 2 s 超时（`WRITE_TIMEOUT_MS`），WRITE_EVT 被丢弃后不再永久抑制 0x41。
- m3 `main.c`：启动时 ON_OFF ADC 读失败按正常模式（宁可耗电也不静默）。
- m4 `main.c`：正常模式下 ON_OFF 需连续 3 次采样（600 ms）低于阈值才切仅充电模式。
- m1 `Audio.c`：`IDLE_MS` 2000 → 3000，断链音型 2 s 静音段内不反复断开升压/功放（偏离卡 §2.3.3 的 2 s，已注释理由）。
- 未改：m5（off 失败后的恢复）、m6（看门狗位依据，已由 HIL 回读确认）、m7（NVS 恢复）、m8（控制台读速）、各 nit —— 留到 E2。
- §4.1 “0 warning”：5 条 CMake 告警来自 IDF `component_validation.cmake`（esp_wifi/wpa_supplicant 私有头），非本工程，接受为环境偏差。

### 门禁复跑
`idf.py -B build build` 0 编译告警；host 普通 1/1、ASan+UBSan 1/1；clang-format PASS；`frozen.sha256` OK；镜像 696,288 B（app 分区 66.4%）。

### HIL（喇叭 /dev/ttyUSB0 CH340X，BT MAC EC:C9:FF:FD:98:C6；P2 V3.1.3 /dev/ttyACM0，BT MAC 3C:8A:1F:C3:F5:12）
| 项 | 结果 |
|---|---|
| 启动：SGM41513 回读 REG05=0x8F（WD[5:4]=00 已关）、REG02=0xB4（ICHG[5:0]=0x34）、REG03=0xAA | PASS |
| `bt trust` + 喇叭 `pair <RTK MAC>` → 5.5 s 后 SDP+连接成功；RTK `bt` 显示 ALARM 会话，`alarm` 心跳 seq 递增、battery 100% | PASS |
| RTK `factory alarm-set 1 1/2/3` → 喇叭音型 slow / fast / siren；`alarm-clear` → silent | PASS（音型以 `status` 判定，听感待用户确认） |
| RTK `sys reboot`（约 4 s 断链）→ 3.3 s 判断链停声、RTK 起来后自动重连，未满 10 s 不响断链音 | PASS |
| RTK `bt untrust` + reboot（持续断链 >20 s）→ tone=lost；`bt trust` 后自动重连，首帧 0x40 后 tone=silent | PASS |
| 喇叭 `off` → GPIO16 4 s → U3 切断；USB 在位 → 重启进仅充电模式（ON_OFF 213 mV，无蓝牙）；RTK 会话 0/2，喇叭不响断链音 | PASS |
| 仅充电模式下短按 S2 开机 → 重启进正常模式 | NOT_RUN（需人工按键） |

### HIL 观察到的问题（E2 处理）
- RTK 拒绝未信任的报警器时，SPP 先 OPEN 再约 70 ms 后 CLOSE；`bt_reconnect` 把这算作连接成功，退避被重置，喇叭约每 1.3 s 重连一次。
  建议：连接后未收到首帧 0x40 即被关闭的会话按“连接失败”计入退避。
- 打开 CH340X 串口有时会复位喇叭板（硬件自动下载电路），HIL 脚本需单次打开端口。
