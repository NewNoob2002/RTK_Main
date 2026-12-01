# IND1 — LED / 马达 / 蜂鸣器驱动与节奏调度

状态：待实施。前置：N3b（围栏、warning 驱动报警）将调用本卡提供的接口。HIL 由 Architect 执行（需人工听/看/摸确认）。

## 1. 目标

为 P2 提供三路指示输出（LED、振动马达、蜂鸣器）的板级驱动和统一节奏调度器，让告警生产者（N3b 围栏、warning、精度丢失、低电）只提交“播放某节奏”请求，不直接碰 GPIO。本卡只接入开机/关机提示；其余告警源留给 N3b。

## 2. 硬件事实（以源码和文档为准，实施前复核）

| 输出 | GPIO | 有效电平 | 器件 | 来源 |
|---|---|---|---|---|
| 蜂鸣器 BEEP_POWER | 13 | 低有效（P-MOS SI2333DS 高边） | YS-SBZ9650DYB05，按自激蜂鸣器处理：只开/关，音调固定 | `docs/adr/ADR-0015-board-profiles.md` §引脚表、`docs/requirements/P2-nextgen-customer.md` 2026-11-26 行 |
| 马达 MOTOR_PWREN | 15 | 高有效 | — | ADR-0015、`docs/reports/P2-legacy-gap.md` |
| LED LED_POWER_ON | 23 | 高有效 | — | 同上 |

- 现状：`main/board/BoardProfile.cpp` 启动时把三脚置安全电平（13=H、15=L、23=L）；`Feature::kBeeper/kMotor/kLeds` 只登记。
- GPIO13/15 是 ESP32 启动绑定/JTAG 相关脚：驱动只在 `init()` 之后改电平，上电绑定窗口内不得翻转；关机、重启、OTA 重启、panic 前都要回到安全电平（复用现有安全 GPIO 关机参与者）。
- 非 P2 板（E1 DevKit）没有这些器件：板表不给引脚时整个调度器为空操作，接口照常返回成功（或明确的 `kUnsupported`，二选一并写明）。

## 3. 决策

- **D1 板表**：`BoardProfile` 新增 `IndicatorPins { int gpio = -1; bool activeHigh; }` ×3（led/motor/beeper），P2 填上表，其余板 -1；`Feature` 位和引脚保持一致（host check 断言）。
- **D2 只做开/关**：不引入 LEDC PWM 调音（器件按自激处理；REQ-022 音调一致性属硬件）。LED 亮度不调。若实施中确认蜂鸣器为无源器件，停下报告，不要自行改成 PWM。
- **D3 节奏模型**：纯 C++、无平台依赖、可主机测试的 `IndicatorEngine`：
  - 节奏 = 至多 8 段 `{onMs, offMs}` 步骤 + 重复周期 `periodMs` + 总时长 `durationMs`（0 = 直到停止）+ 输出掩码 `led|motor|beep`。
  - 每路输出独立仲裁：每个请求带 `Source`（来源 ID）与优先级；同一输出取最高优先级的活动请求，同优先级后到者覆盖；请求结束后自动恢复次高优先级。并发活动请求数有上限（建议 6，满则拒绝并计数），不得无界。
  - 安全上限：任一路单次持续导通不得超过常量上限（马达 2000 ms、蜂鸣器 3000 ms、LED 不限）；超过时引擎强制插入关断并计数 `capHits`。
- **D4 预置节奏**（用户 2026-11-26 批准的默认表，`P2-nextgen-customer.md`）：

| ID | 场景 | 输出 | 节奏 | 时长 |
|---|---|---|---|---|
| `kFenceEnter` | 进栏 | 声+光+振同步 | 100 on / 100 off | 30 s（`kAlarmFlashDurationMs`） |
| `kFenceExit` | 出栏 | 声+光+振同步 | 500 on / 500 off | 30 s |
| `kPrecisionLost` | 精度丢失 | 声：每 3 s 两短声；LED 常亮；无振动 | 声 100/100/100 后静到 3 s | 直到停止 |
| `kLowBattery` | 低电 <10% | 声：每 30 s 一短声 | 100 on | 直到停止 |
| `kBoot` | 开机 | 声一短 | 100 on | 一次 |
| `kShutdown` | 关机 | 声一长 | 800 on | 一次 |
| `kLocate` | 寻机/自检 | 声+光+振 | 200/200 ×3 | 一次 |

  “短/长”毫秒值为本卡建议值，写成常量并在报告列出，HIL 后可调。`main/def/OledAlarm.hpp` 的 OLED 闪烁周期（250/500 ms）与此表不同，本卡不改 OLED，只在报告里记录差异，由用户决定是否统一。
- **D5 定时**：节奏翻转不能依赖执行器轮询周期（link 执行器每轮时长不固定）。用一个 `esp_timer`（`ESP_TIMER_TASK` 派发，不新建 FreeRTOS 任务）按引擎给出的下一次翻转时刻单次触发，回调里只做 `gpio_set_level`，不做阻塞或日志。请求提交走无锁或短临界区邮箱，生产者可在任意任务调用；不得在 ISR 调用（写明）。测量并报告时序误差（目标 ±10 ms）。
- **D6 接口**：`main/def/IndicatorDef.hpp` 暴露 `PatternId`、`Source`、`play(Source, PatternId, mask 覆盖可选)`、`stop(Source)`、`stopAll()`、`snapshot()`；N3b 每围栏 `led/beep/motor` 开关用掩码与预置节奏取与（记录关闭的输出不因档案打开）。
- **D7 静音/关机**：关机流程中，先播放 `kShutdown`（受关机总时序约束，若超出现有 OLED 终帧停留时间则截短，不得延长关机），断电/重启前三路回安全电平。`stopAll()` 立即生效。开机提示在启动完成（console 就绪后）播放一次。
- **D8 控制台**：新命令 `ind`（注意登记到 `main/app/ConsoleRegistration.hpp` 白名单与 `tools/main_host_check/ConsoleProfileCheck.cpp`——N3a HIL 曾因漏登记失败）：
  - 所有档位：`ind status`（每路电平、活动请求、来源、capHits、拒绝计数）。
  - DEV：`ind play <pattern>`、`ind stop`、`ind test <led|motor|beep> <ms>`（单次导通，受 D3 上限）。
  - `cli::kMaxCmds = 24`，确认总数不超。
- **D9 不做**：Web/BT/MQTT 入口、设置键、NVS、围栏/warning/精度/低电告警接线（N3b）、按键静音。不改冻结文件（`docs/frozen.sha256` 所列）；若必须改，停下报告。

## 4. 约束

- 遵守 `AGENTS.md`、`docs/CODING-STYLE.md`：中文注释、Doxygen、clang-format、clang-tidy；构建目录放 `builds/<name>/`。
- 新模块按 `main/modules/_template/README.md` 接入（`ModuleKind` 末尾追加、`module_list.inc` 一行）。
- RAM：新增静态 DRAM ≤ 512 B，IRAM 0（esp_timer 回调不放 IRAM），不新建任务；报告前后 `idf.py size` 对比。
- 固件分区余量保持 ≥ 10%。

## 5. 验证（实施方）

- 主机测试（`tools/main_host_check` 或 `test/`，按现有结构）：节奏时间线逐毫秒断言（每个预置节奏）、优先级抢占与恢复、同优先级覆盖、请求上限、导通上限、掩码与、`stopAll`、无引脚板空操作、板表 Feature/引脚一致性、控制台白名单。normal + ASan 全部通过，并跑完整主机回归。
- 固件构建通过，报告尺寸。
- 不刷机（HIL 由 Architect 执行）。

## 6. 交付

- 代码 + 主机测试 + `docs/reports/IND1-indicators.md`（设计、常量表、尺寸、测试结果、OLED 节奏差异、未验证项、HIL 步骤建议：每个 `ind test`/`ind play` 的预期现象）。
- 按逻辑拆分提交到 `feat/ind1-indicators`，不合入 main、不推送。
