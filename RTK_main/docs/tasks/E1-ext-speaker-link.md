# 任务卡 E1 — 外置喇叭 v1 链路固件（ExternalSpeak）

- **日期**：2026-12-09
- **分支 / worktree**：`feat/ext-speaker-e1`，`/home/gtc/Desktop/workspace/ESP32_PROJ/wt-e1-ext-speaker`
- **上游**：`RTK_main/docs/adr/ADR-0027-external-speaker.md`（引脚、E0 实测、阶段划分）、
  `RTK_main/docs/protocol/alarm_protocol.md`（v1 部分：0x40 / 0x41、§5.3 断链）、
  `RTK_main/test_apps/rtk_spp_peer/`（SPP 客户端原型，本卡的起点）。
- **目标**：把 `ExternalSpeak/` 从 E0 板级测试固件改成可用的 v1 报警器固件：作为 SPP 客户端连上 P2 RTK，
  按 0x40 的 `level` 发声，每秒回 0x41 心跳；断链后重连，断链持续 10 s 本地报警。v2 报文（0xB1–0xB6）**不在本卡**（E2）。

## 0. 授权范围（覆盖 `RTK_main/AGENTS.md` §6 中“不得修改 ../ExternalSpeak”一条，仅限本卡）

- **允许修改/新增**：`ExternalSpeak/**`；新增 `RTK_main/docs/reports/E1-ext-speaker-link.md`（交付报告）。
- **只读引用**：`RTK_main/components/{stream_demux,app_fw,device_proto,bt_reconnect}`（经 `EXTRA_COMPONENT_DIRS` 复用，**不改**）、
  `RTK_main/test_apps/rtk_spp_peer/**`（可复制代码到 ExternalSpeak，不改原文件）、`RTK_main/main/board/Charger.cpp`（参考寄存器配置）。
- **禁止**：改 `RTK_main/` 下其他任何文件；`idf.py flash/monitor/erase-flash`、efuse、打开任何串口（`/dev/tty*`）；
  联网下载、安装软件包、组件管理器拉取；`git commit/push`（由 Architect 提交）。HIL 由 Architect 做。

## 1. 硬件（E0 已实测，见 ADR-0027）

| 信号 | GPIO | 说明 |
|---|---|---|
| I2S BCLK / LRCLK / DIN | 26 / 27 / 22 | MAX98357A，44.1 kHz 16 bit（沿用 E0 `main.c` 的 I2S 配置） |
| SD_MODE | 21 | 高 = 工作，低 = 关断 |
| HFP6291_EN（升压） | 23 | 开声：先升压 → 等 10 ms → SD_MODE 高；关声反序 |
| I2C SDA / SCL | 32 / 33 | SGM41513 @0x1A，100 kHz，外部上拉 |
| ON_OFF_ADC | 36（ADC1_CH0） | U3 OUT 经分压，换算 ×1.5，≥1500 mV 为“开机” |
| BAT_V_ADC | 39（ADC1_CH3） | ×2 |
| nPG / STAT | 34 / 35 | 低有效（USB 在位 / 充电中） |
| KEY_EMU | 16 | 拉高 ≥ 4 s → U3 软件关机 |

E0 的 `ExternalSpeak/main/main.c` 已验证上述所有驱动代码，可直接拆分复用。

## 2. 功能要求

### 2.1 启动与供电模式
1. 启动读 ON_OFF：**低**（USB 供电但 U3 关）→ “仅充电”模式：不初始化蓝牙、不出声，只配置充电芯片、每 2 s 打印/更新电源状态；
   之后 ON_OFF 变高（用户短按 S2 开机）→ `esp_restart()` 进入正常模式。**高** → 正常模式。
2. SGM41513：启动时写入本板充电配置并**关闭 I2C 看门狗**（E0 实测 REG09 WD=1、寄存器回默认）。寄存器取值与位定义以
   `RTK_main/main/board/Charger.cpp` 和数据手册为准（P2 用 REG02=0x34、REG03=0xAA）；查不到的字段写 `UNKNOWN` 并在报告中说明，不得猜。
   失败只记日志，不阻止其余功能。
3. 电池电量：BAT ADC 毫伏 → 百分比（单调分段表即可，注明来源/假设），心跳中上报；无效时 0xFF。

### 2.2 蓝牙链路（v1）
1. Bluedroid 经典 SPP，**客户端（master）**，主动连接目标 RTK；目标 MAC 存 NVS（命名空间 `extspk`，键 `target`）。
   无目标时不连接、不报警，控制台提示 `pair <MAC>`（v2 的扫描配对属 E2）。
2. 设备名 `P2SPK-XXXXXX`（本机 BT MAC 后 3 字节大写十六进制）。**不得用 `P2-` 前缀**（那是 RTK 的名称前缀，§5.2）。
3. 重连复用 `bt_reconnect`：复制 `rtk_spp_peer` 的 `ReconnectBridge.{h,cpp}` 思路（C 接口包 `reconnect::Reconnector`），
   保留启动推迟 5.5 s（RTK LSTO）、page timeout 4096 slots；SDP 找 SPP SCN 再连接。
4. 帧用 `device_proto`（`dev_proto_parser_*`、`dev_proto_frame_build`、`dev_proto_alarm_*`），sender = `DEV_PROTO_SENDER_ALARM`。
5. 连接成功后立即发一帧 0x41（v1 中首帧 0x41 即身份），之后每 1000 ms 一帧。0x41：`seq` 递增、电量、本地状态
   （0 空闲 / 1 鸣响 / 2 静音不用 / 3 试响不用）；`[4]` power_flags 可按 v2 定义填（bit0 充电中，bit1 USB 在位，bit3 低电 <15%），v1 RTK 忽略。
6. 接收 0x40：按 `len ≥ 16` 解码（v2 的 24 B 也要接受，多余字节忽略）。连接期间**只看 `level`** 决定发声。
7. 断链判定：已连接但 3000 ms 未收到有效 0x40，或 SPP close → 断链：立即停止 RTK 报警音，主动断开（若仍连着），进入重连。

### 2.3 发声
1. 音型（音量默认 60%，可经控制台改，存 NVS）：
   - level 1：慢间断（2 kHz，响 200 ms / 停 800 ms）
   - level 2：快间断（2.5 kHz，150 ms / 150 ms）
   - level 3：连续警笛（800↔1600 Hz 扫频，1 s 周期）
   - 断链本地报警：与以上可区分（如 1 kHz + 1.5 kHz 双音各 300 ms，然后停 2 s，循环）
2. 断链本地报警条件：本次上电后**至少成功收到过一次 0x40**，且断链持续 ≥ 10 s（常量，E2 由 0xB3 下发）；重新连上并收到首帧 0x40 后停止。
   `off` 命令关机前不报警（模拟 0xB5 的效果）。
3. 只在需要发声时给功放和升压上电；静音超过 2 s 后按反序关断（省电）。音频由单独的静态任务生成，不阻塞链路任务。

### 2.4 纯逻辑与 host 测试
- 把“输入（时间、连接/断开、收到 0x40 的 level、off 标志）→ 输出（当前音型、是否判断链、是否需要重连）”抽成**无平台依赖的纯 C 模块**
  （如 `main/AlarmLogic.{h,c}`，不含 IDF/FreeRTOS 头，时间用 `uint32_t` ms 并处理回绕）。
- 新建 `ExternalSpeak/test/host/`（CMake + ctest，gcc），覆盖：level 0–3 映射、3 s 超时断链、断链 10 s 后才报警、从未收到 0x40 时不报警、
  重连收首帧后停止、`off` 后不报警、时钟回绕、v2 24 B 帧解码。须跑普通 + ASan/UBSan 两种构建。

### 2.5 控制台（UART0 115200，沿用 E0 行读取方式）
`help`、`status`（模式、链路状态、目标 MAC、重连统计、最近 0x40、当前音型、电源）、`pair <AA:BB:CC:DD:EE:FF>`、`unpair`、
`vol <0-100>`、`test <1|2|3|lost|stop>`（本地试听）、`chg`（充电寄存器转储）、`pw`（电源 ADC）、`off`（停声 → 关功放/升压 → GPIO16 拉高 4 s）。
E0 的其余调试命令可删除。

## 3. 代码要求
- 语言 C（C11）+ 复制来的 `ReconnectBridge.cpp`（C++20，同 rtk_spp_peer）。按职责拆文件（如 `Audio.c`、`Link.c`、`Power.c`、`Store.c`、`Console.c`、
  `AlarmLogic.c`、`main.c`），文件名 PascalCase 或沿用现有风格，首行写用途、次行写线程约束。
- 任务全部静态创建并显式绑核（注释写理由）；蓝牙回调只投递队列，不阻塞、不解析、不打印数据内容；跨任务共享状态用队列或 `portMUX` 临界区。
- 所有 `esp_err_t` 检查返回值，不用 `ESP_ERROR_CHECK` 处理可恢复错误，不用 `(void)` 丢弃 `esp_err_t`；不用 `malloc/free`、`goto`；`switch` 必有 `default`。
- 可以用 `ESP_LOG*`（ExternalSpeak 是独立工程，同 rtk_spp_peer 例外）。注释用中文。
- `sdkconfig.defaults` 打开经典蓝牙 SPP（参考 `rtk_spp_peer/sdkconfig.defaults`，BLE 关闭），flash 大小按本板 4 MB（E0 用的值），必要时加分区表。
- 编译选项同 rtk_spp_peer：C `-Wall -Wextra -Werror -Wshadow -Wimplicit-fallthrough -Wstrict-prototypes`，C++ 对应一组，并调用
  `rtk_strict_warnings()`（`RTK_main/cmake/strict_warnings.cmake`，用相对路径 include）。
- 格式：`clang-format --style=file:../RTK_main/.clang-format`（或复制该文件到 ExternalSpeak）。

## 4. 验收门禁（实现方必跑，结果写报告）
1. `cd ExternalSpeak && idf.py -B build build`：0 warning，0 error（环境：`export IDF_PATH=$HOME/esp/esp-idf-v6.1 IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env; . $IDF_PATH/export.sh`）
2. `idf.py -B build size`：记录 DRAM/IRAM/flash 占用。
3. host 测试普通 + ASan/UBSan 全过（构建目录放 `ExternalSpeak/build-host*`，已被 .gitignore 忽略）。
4. `clang-format --dry-run --Werror` 对所有改动的 C/C++ 文件。
5. `cd RTK_main && sha256sum -c docs/frozen.sha256` 全 OK，`git status` 中 `RTK_main/` 除报告外无改动。
6. 报告 `RTK_main/docs/reports/E1-ext-speaker-link.md`：改动文件、命令与结果（PASS/FAIL/NOT_RUN）、资源占用、偏离与未决问题、建议的 HIL 步骤。

## 5. HIL（Architect 执行，供参考）
喇叭 `/dev/ttyUSB0`，P2 RTK `/dev/ttyACM0`。RTK 控制台 `bt pair open` → 喇叭 `pair <RTK MAC>` → 连接、RTK `alarm` 看到心跳 →
RTK 测试覆盖各 level → 喇叭发对应音型 → RTK 断电/远离 → 3 s 停声、10 s 后断链报警 → RTK 恢复 → 自动重连并停止断链报警 → `off` 关机。
