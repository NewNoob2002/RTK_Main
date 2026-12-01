# IND1 指示输出驱动与数据驱动节奏

实现基线 `6909520`，契约采用任务卡修订 `9e561b7` 的 §3a。固件实现 `63c4f14`，主机回归 `b7069f2`。目标是经典 ESP32，使用 `~/esp/esp-idf` 的 ESP-IDF `v6.1`。

## 实现与文件

- `main/def/IndicatorDef.hpp` 定义 `PatternSpec`、`TrackSpec`、`PatternError`、`Source`、`defaultPattern`、`validate`、`applyMask` 和任务侧播放、停止、快照接口。描述符按值入队，供后续围栏生产者复用。
- `main/modules/indicator/IndicatorEngine.{hpp,cpp}` 实现三个独立轨道和六个并发来源。每路取最高优先级，同级取最近提交，获胜者的静默段照常占有该路。结束或停止后按其余请求的原起点恢复。更新同源请求替换原项。满表拒绝新来源并累加 `rejected`。`applyMask(spec, led, beep, motor)` 只关闭轨道。
- `main/board/BoardProfile.{hpp,cpp}` 给 P2 v1.41 配置 LED GPIO23 高有效、马达 GPIO15 高有效、蜂鸣器 GPIO13 低有效。启动安全表从相同配置生成关断电平 `23=L、15=L、13=H`。极性依据 ADR-0015 引脚表、`P2-legacy-gap.md` 和 `P2-nextgen-customer.md`。E1 与未知板没有这些引脚，初始化后的有效播放请求成功返回、无 GPIO 写入或定时器分配。
- `main/modules/indicator/IndicatorModule.{hpp,cpp}` 通过单个 `ESP_TIMER_TASK` 单次定时器驱动 GPIO。请求表是固定容量邮箱，调用任务在短临界区内提交并应用当前输出。活跃路径无分配、等待或日志，不可从 ISR 调用。定时器仅启动期创建一次。回调以绝对单调时间推进，迟来时跳到当前相位。GPIO 或定时器失败时清空请求、尝试关闭输出，并在 `ind status` 锁存 `fault`。
- `main/AppConfig.hpp`、`main/module_list.inc`、`main/app/BootFlow.cpp`、`main/modules/power/PowerModule.cpp` 和 `main/CMakeLists.txt` 接入启动、关机与复位。完整启动后播放一次开机提示，含 NONE 档。关机 Announce 用至多 300 ms 的长声替换活动请求，并拒绝新播放。原 `safe_gpio` 参与者进入 Quiesce 时立即关断，如提前到达则结束提示，不增加关机等待。`esp_restart` 入口覆盖正常及 OTA 软件重启。Panic 入口在 ESP32 端口恢复缓存并停住另一核后关断三路，再交回 IDF。Panic 路径不获取任务锁。
- `main/modules/indicator/IndicatorCmds.cpp`、`main/app/Console{Registration.hpp,Setup.cpp}` 登记 `ind status` 和 DEV 才可见的 `play`、`stop`、`test`、`custom`。Production 只登记 `status`，NONE 没有 REPL。DEV 在全部功能开启时有 19 个应用命令，加 `help` 共 20 个，低于 `cli::kMaxCmds=24`。降级到 console-only 时沿用现有顶层命令门控。
- `tools/main_host_check/{CMakeLists.txt,IndicatorEngineCheck.cpp,BoardProfileCheck.cpp,ConsoleProfileCheck.cpp,RadioModeCheck.cpp}` 覆盖节奏、校验、共享起点下的独立轨道、仲裁、重放和保护、容量、掩码、停止、无引脚板、板表一致性、档位白名单和装配清单。

## 节奏与保护

`onMs`、`offMs` 各可取 0 或 50–5000 ms，`burst` 取 1–8，`gapMs` 取 0–60000 ms，`durationMs` 取 0–600000 ms。周期为 `burst × (onMs + offMs) + gapMs`。`gapMs` 是每组最后一个 `offMs` 后附加的静默。开启的轨道可指定 `onMs=0` 来占有该路并保持关断，`offMs=0` 则保持导通到请求结束。马达和蜂鸣器的持续亮轨道要求有明确时限，分别不得超过 2000 和 3000 ms。连续导通历史按物理输出追踪，切换来源不重置。达到上限且仍需导通时插入 100 ms 关断窗并累加 `capHits`。LED 无连续导通上限。定时派发有延迟时，物理关断只能在调度回调实际执行后发生，见 HIL 项。

| 默认节奏 | 指示输出 | 周期或导通 | 总时长 | 优先级 |
| --- | --- | --- | --- | --- |
| `fence-enter` | LED、马达、蜂鸣器 | 100/100 ms | 30 s | 5 |
| `fence-exit` | LED、马达、蜂鸣器 | 500/500 ms | 30 s | 4 |
| `precision-lost` | LED 常亮，蜂鸣器两短声 | 蜂鸣器在 0 和 200 ms 启动各 100 ms，每 3 s 一组 | 直到停止 | 3 |
| `low-battery` | 蜂鸣器 | 每 30 s 启动一次 100 ms 短声 | 直到停止 | 2 |
| `boot` | 蜂鸣器 | 单次 100 ms | 100 ms | 1 |
| `shutdown` | 蜂鸣器 | 单次 800 ms，实际关机流程限至 300 ms | 800 ms | 6 |
| `locate` | LED、马达、蜂鸣器 | 200/200 ms，三次 | 1200 ms | 1 |

自检和自定义试听默认优先级 1。客户自定义档案可填写 `uint8_t` 优先级。蜂鸣器按 YS-SBZ9650DYB05 自激器件处理，使用开关节奏区分声音，音调取决于器件。OLED 现有围栏亮暗周期为 250 ms（125/125），其他告警为 500 ms（250/250）。其围栏周期与本次指示输出分别采用的 200 ms 和 1000 ms 有差异。本卡保留现有 OLED 行为和 30 s 告警时窗。

## 给 N3b 的档案容量估算

建议围栏记录继续保存 LED/声/振允许位和档案 ID，档案以稳定的围栏类型 ID 关联进栏、出栏、区内持续等事件的描述符。解码时校验描述符，应用记录允许位后提交。

建议按固定字段显式编码，每轨 `enabled:u8`、`onMs:u16`、`offMs:u16`、`burst:u8`、`gapMs:u16`，LED、马达、蜂鸣器三轨共 24 B。加 `durationMs:u32` 和 `priority:u8` 合计 **29 B/节奏**。所有多字节字段使用小端。固件对象可能含对齐填充。8 种围栏各保存进栏和出栏，节奏数据共 **464 B**，另计档案键、版本和事件索引。档案、存储、MQTT/BT 字段及设置入口由 N3b 定义。

## 验证与尺寸

| 检查 | 结果 | 证据 |
| --- | --- | --- |
| 基线与默认固件 | PASS | `. ~/esp/esp-idf/export.sh` 后，以 `IDF_COMPONENT_MANAGER=0 idf.py -B builds/IND1[-base] -DSDKCONFIG=<构建目录内的独立配置> build` 构建。`idf.py -B builds/IND1[-base] size` 比较。零编译器告警。基线干净配置和新配置均有 SDK/CMake 的配置提示，例如 CMP0225 与 Wi-Fi 私有头依赖。 |
| trace-off | PASS | `idf.py -B builds/IND1-trace-off` 使用 `sdkconfig.defaults` 加 `CONFIG_RTK_TRACE_ENABLE=n` 构建，零编译器告警。 |
| Production 与 NONE | PASS | 使用 `configs/production.defaults` 与 `configs/console-none.defaults` 分别构建到 `builds/IND1-production` 和 `builds/IND1-none`。ELF 核对 DEV 动词只在 DEV 链入。`python3 -I tools/ci/check_no_cli_deps.py --build builds/IND1-none` 通过。Production 构建使用仓库开发 CA，出现既有 CMake 提示。 |
| 尺寸、复位和配置核对 | PASS | `idf.py size`、`cpp_cost.py --prefix xtensa-esp32-elf- diff`、`xtensa-esp32-elf-objdump -d`、`rtk_main.map`。普通重启、OTA 和 IDF panic 均链接到安全关断入口。`python3 -I tools/ci/check_sdkconfig_fresh.py --sdkconfig builds/IND1/sdkconfig` 通过。 |
| 完整主机回归 | PASS | `ASAN_OPTIONS=detect_leaks=0 CMAKE_BUILD_PARALLEL_LEVEL=8 tools/ci/run_gates.sh --base 6909520 --prefix IND1-hostgates --skip-idf`，33 项门禁通过。普通与 ASan/UBSan 各 377 个 CTest，`main_host_check` 各 239 个。首次 LSan 在沙箱内遇到 ptrace 限制，复跑保留地址和未定义行为检查，关闭 LSan。 |
| 冻结、格式、空白、函数注释 | PASS | `sha256sum -c --quiet docs/frozen.sha256`，`clang-format --style=file --dry-run --Werror`，`git diff --check`，`python3 -I tools/doc_check/doc_check.py --base 6909520`。函数注释门禁由已有本机 lizard 1.26.1 缓存提供，55 个改动函数通过。 |
| 改动翻译单元 clang-tidy | PASS | 使用仓库 `tools/tidy_check/tidy_check.py` 的 ESP 编译数据库转换和分析入口检查 Indicator 三个 `.cpp`、`BoardProfile.cpp`、`BootFlow.cpp`、`ConsoleSetup.cpp`、`PowerModule.cpp`。检查范围是本卡改动的固件翻译单元。 |
| G7b 堆和异常 | PASS | `python3 -I tools/g7b_check/g7b_check.py --build builds/IND1`。启动期 `esp_timer_create` 的一次性分配由 IDF 管理，活跃任务及回调没有堆分配。 |
| 硬件、端到端响应及 ±10 ms | NOT_RUN | 本次只构建和主机验证。启动绑定窗口、实际关断电平、蜂鸣器音调和实际 GPIO 边沿偏差留给 P2 HIL。 |

默认档同配置比较如下，单位为 B。

| 项目 | `6909520` | IND1 | 增量 |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` | 1,765,952 | 1,769,376 | +3,424 |
| Flash Code | 1,254,684 | 1,255,876 | +1,192 |
| Flash Data | 337,100 | 338,860 | +1,760 |
| 静态 DRAM | 99,491 | 99,971 | +480 |
| IRAM | 119,711 | 119,711 | 0 |
| OTA 应用分区余量 | 200,128（10.1790%） | 196,704（10.0049%） | −3,424 |

每个 OTA 分区为 `0x1E0000` B。默认档以 **96 B** 的差额达到精确 10% 门槛。链接映射中指示驱动状态占 400 B，表中 +480 B 含装配、执行器表等增量。为满足分区预算，新的三份指示源文件及 `BootFlow.cpp`、`ConsoleSetup.cpp`、`Executors.cpp`、`BoardStartup.cpp`、`PowerModule.cpp` 单独使用 `-Os`。无新增任务。日志位于 `builds/IND1/` 和 `builds/IND1-hostgates-logs/`。

## P2 HIL 建议

1. 启动时用逻辑分析仪检查三路，确认启动引脚窗口内无软件翻转。控制台就绪后应听到一次约 100 ms 短声。空闲执行 `ind status` 应显示 `led level=0`、`motor level=0`、`beep level=1`，且 `active=0`。
2. 独立执行下表命令，命令之间用 `ind stop` 清空。LED 看、马达触摸、蜂鸣器听，逻辑分析仪记录三路实际边沿。

| 命令 | 预期现象 |
| --- | --- |
| `ind test led 500` | 仅 LED 亮约 500 ms。 |
| `ind test motor 2500` | 仅马达连续振动，单次请求截短至 2000 ms。 |
| `ind test beep 3500` | 仅蜂鸣器响，单次请求截短至 3000 ms。 |
| `ind play fence-enter` | 三路同步，亮、振、响各 100 ms，间隔 100 ms，持续 30 s。 |
| `ind play fence-exit` | 三路同步，亮、振、响各 500 ms，间隔 500 ms，持续 30 s。 |
| `ind play precision-lost` | LED 常亮，每 3 s 两短声，无振动，直至停止。 |
| `ind play low-battery` | 启动即响一次，每隔 30 s 再响 100 ms，LED 和马达关闭。 |
| `ind play boot` | 仅一声约 100 ms 的短声。 |
| `ind play shutdown` | 仅一声约 800 ms 的长声，试听不改变电源状态。 |
| `ind play locate` | 三路同步 200 ms 开、200 ms 关，重复三次。 |
| `ind custom led,beep 100 100 2 600 3000` | 声和光同步，两脉冲为一组，组周期 1000 ms，共三组，无振动。该命令为所选轨道应用相同参数。独立轨道见 `PatternSpec` 接口和主机测试。 |
| `ind custom motor 5000 500 1 0 5600` | 验证连续导通保护。约 2000 ms 后插入约 100 ms 关断窗，`capHits` 增加。 |
| `ind custom motor 100 0 1 0 2500` | 描述符校验失败，关断状态保持。 |

3. 在空闲及有代表性的 GNSS/4G 负载下重复采样进栏、出栏、自检与持续导通保护。用 GPIO 边沿比较实测宽度、相邻起点和同步偏差，目标 ±10 ms。同时记录 `ind status` 的 `maxTimerLateUs`。它表示回调取得锁时相对约定截止时刻的最大迟到量，实际边沿以逻辑分析仪为准。
4. 播放中执行正常关机、普通软件重启、OTA 重启，以及台架授权的 panic 验证。正常关机在开始阶段播放最长 300 ms 的提示，可随 Quiesce 提前结束。核对三脚在断电、软件复位或进入 panic 输出前回到安全态，并核对现有关机等待时序。E1 DevKit 执行同一组命令应为空操作，`ind status` 的三路均为 `absent`。

## HIL 结果（2026-12-01，Architect 执行，用户现场观察）

固件 `builds/IND1-hil/rtk_main.bin`（0x1afd80 B，分区余量 10%，CA 为测试 VPS CA），经 SoftAP `POST /ota` 升级，重启后回到蓝牙模式。用户现场听/看/触确认每一项。

| # | 操作 | 现象（用户确认） | 控制台 |
|---|---|---|---|
| 0 | 上电 | 开机一短声 | `ind status` 空闲：led0 motor0 beep level=1，active=0 |
| 1 | `ind test led 500` | LED 亮约 0.5 s | OK |
| 2 | `ind test motor 2500` | 振动约 2 s（按上限截断） | OK；命令层截断，capHits 不增 |
| 3 | `ind test beep 3500` | 鸣叫约 3 s（按上限截断） | OK |
| 4 | `ind play fence-enter` | 100/100 声光振同步，30 s 自动停 | 运行中三路 on=1 |
| 5 | `ind play fence-exit` | 500/500 声光振同步，30 s 自动停 | OK |
| 6 | `ind play precision-lost` | 每 3 s 两短声、LED 常亮、无振动；`ind stop` 后全关 | stop 后三路安全电平 |
| 7 | `ind play low-battery` | 立即一短声，之后每 30 s 一短声，无光无振 | OK |
| 8 | `ind play shutdown` / `locate` | 一长声 / 声光振 200/200 ×3 | OK |
| 9 | `ind custom led,beep 100 100 2 600 3000` | 每组两次光+声、组间 0.6 s，共 3 s，无振动 | OK |
| 10 | `ind custom motor 5000 500 1 0 5600` | 马达在 2 s、4.1 s 各短暂停 100 ms | capHits=2（5 s 导通被上限切两次，符合设计） |
| 10b | `ind custom motor 100 0 1 0 2500` | 马达不动 | `ERR invalid indicator pattern (6)` |
| 11 | 播放 fence-enter 中 `sys reboot` | 输出立即全停无残留，重启后再次开机短声 | 重启后三路安全电平，active=0 |

其它观测：最大定时器迟滞 `maxTimerLateUs` 57 µs（目标 ±10 ms）；测试结束 heap free 47,656 B、min 43,760 B、largest 43,008 B（internal_budget PASS）；link 栈 HWM 2,368 B，esp_timer 栈 HWM 2,576 B；4G `ready`，NTRIP 连接 conn0 open，测试期间出现一次 `QIRD cmd_error` 与一次 `app_retry`（fails=1，2 s 退避后恢复），与本卡无关，记录待 4G 稳定性跟踪。

未验证：电源键真实关机路径（`kShutdown` 截短为 300 ms 后断电）；OTA 重启与 panic 路径下的安全关断（仅 `sys reboot` 实测，`esp_restart` 封装覆盖 OTA 重启路径，panic 仅主机/代码审查）；时序未用逻辑分析仪测量。
