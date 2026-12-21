# 任务卡 SPK2 — 外置喇叭本地提示音（开关机、配对、连接、电量）

状态：待执行（方案由用户 2026-12-21 确认）
分支：`feat/spk-prompts`（独立 worktree）

## 目标

ExternalSpeak 在开机、关机、等待配对、配对成功或失败、连接、断开、解绑、低电、充电等事件时播放一次性短提示音。提示音只是本机体验，**不影响报警业务**：

- 报警（RTK 0x40 level>0）、试响（0xB4、控制台或 DBG1 试听）和断链本地报警的行为、时延和音量全部保持不变。
- 不改报警器协议（`alarm_protocol.md` 的 0x40/0x41/0xB1–0xB6 线路格式与语义都不变），P2（RTK_main）侧代码不改。
- 0x41 心跳的 `local_state` 不因提示音变化。

## 授权

- 跨工程：**授权修改 `ExternalSpeak/`**（`main/`、`test/host/`、`CMakeLists.txt`），范围限本卡。
- RTK_main：只允许改文档（ADR-0027、本卡）。**不改** `RTK_main/components/`，包括与 ExternalSpeak 共享的 `device_proto`、`stream_demux`、`app_fw`、`bt_reconnect`，也不改冻结文件。
- 上板/串口/烧录：未授权（HIL 另行申请）。
- 外部账户、测试服务器、第三方依赖、预算阈值、版本号：未授权。
- 上位机（`Tools/DeviceTool` 仓库）：不在本卡范围；新增的 DBG1 配置键在报告里列出，供上位机后续适配。

## 范围与设计

### 1. 优先级（必须满足）

从高到低：RTK 报警（0x40 level>0）> 试响（0xB4 / 控制台 / DBG1 `TEST_TONE`）> 断链本地报警 > 提示音。

- 高优先级出现时，正在播放的提示音**立即中止**，队列中的提示音全部丢弃；高优先级结束后不补播。
- 有高优先级音型时，新提示音入队即丢弃，`shutdown` 除外：关机流程本身先停报警，见 §5。
- 音频任务每块（128 帧，约 2.9 ms）检查命令，报警打断提示音的时延不得超过现状。

### 2. 新增纯 C 模块 `main/Prompt.c/.h`（参照 `AlarmLogic.c`，无平台依赖，可主机测试）

- `prompt_id_t` 枚举，覆盖 §4 事件表。
- `prompt_state_t`：调用者独占，零初始化即可用；固定容量环形队列（4 项），**不用堆**。
- `prompt_post(state, id, now_ms)`：去重与限频，同一 id 在各自最小间隔内只入队一次；队满时丢最旧的非关机项。
- `prompt_poll(state, busy_tone, now_ms, done_seq)` → 输出 `{prompt_id, seq}`：
  - `busy_tone != ALARM_TONE_SILENT` 时清空队列并输出“无提示”；
  - 音频回报 `done_seq` 后出队下一项；
  - 时钟允许 `uint32_t` 回绕。
- **状态型提示**（无目标、等待配对、低电）：`prompt_set_state(state, kind, active, now_ms)` 按间隔重复入队，并设总时长上限，上限到了就停；状态解除后立即停止。
- 全局开关与音量上限：关闭时 `prompt_post` 忽略除关机以外的所有提示。

### 3. 音频引擎扩展（`main/Audio.c/.h`）

- 新增常量提示音表：每条为 `{频率 Hz, 时长 ms}` 段序列（0 Hz 为停顿），总时长 ≤ 1000 ms，放在 `.rodata`。
- 提示音频率用 500–1500 Hz 的乐音，与报警音（1.6–2.5 kHz）区分；不同提示音的节奏和音高要能分辨。
- **命令通道**：`audio_command_t` 增加 `prompt_id`、`prompt_seq`、`prompt_volume`。控制任务每轮照旧投递完整状态（单槽覆盖不变），音频任务在 `prompt_seq` 变化时开始播放该提示。
  - 有报警或试响音型时，音频任务只播音型，不播提示（双保险）。
  - 播完或被中止后，把 `done_seq` 写入原子变量（`stdatomic` 或 FreeRTOS 原子 API），控制任务读取。
- 把“音型/提示音 → 某采样时刻频率”的计算抽成纯函数（可放进 `Prompt.c` 或新的纯 C 文件），并做主机测试。
- 升压与功放沿用现有时序（`BOOST_MS`、`IDLE_MS`），不改报警路径的电源行为。

### 4. 事件表（音效为建议，实现可微调，但须在报告中列出最终参数）

| id | 事件 | 触发点（现有代码） | 音效建议 | 限频 / 状态 |
|---|---|---|---|---|
| `BOOT` | 开机 | 正常模式下 `audio_start` 与 `link_init` 之后 | 上行三音 523/659/784 Hz，各 120 ms | 一次 |
| `SHUTDOWN` | 关机 | `switch_off()`、U3 关断确认路径，在 `audio_shutdown()` 之前 | 下行三音 784/659/523 Hz | 见 §5 |
| `NO_TARGET` | 无配对目标 | 正常模式且 `has_target == false` | 单声 660 Hz 150 ms | 状态型：每 30 s，最多 5 min |
| `PAIRING` | 等待配对 | 设置新目标后，到首次 accepted 或失败之前（含 SSP 确认、认证） | 短音 880 Hz 80 ms | 状态型：每 3 s，最多 60 s |
| `PAIR_OK` | 配对成功 | 该目标首次收到 HELLO accepted=1（NVS 记“已配对过”） | 上行双音 660→990 Hz | 一次 |
| `PAIR_FAIL` | 配对被拒或失败 | accepted=0、`EVENT_AUTH_CMPL` 失败、认证超时 | 低音双响 400 Hz ×2 | 10 s |
| `CONNECTED` | 重连成功 | 已配对过的目标再次 accepted=1 | 短促双响 990 Hz ×2 | 5 s |
| `DISCONNECTED` | 断开 | SPP CLOSE（非 0xB5 事件 1/2 引起的） | 单声下行 880→660 Hz | 10 s |
| `UNPAIRED` | 解绑 | 0xB5 事件 3、控制台 `unpair`、DBG1 `BT_UNPAIR` | 长下行 990→440 Hz | 一次 |
| `RTK_PAIR_WIN` | P2 打开配对窗口 | 0xB5 事件 4（仅本地映射，不改协议） | 单声 1320 Hz 60 ms | 10 s |
| `LOW_BATT` | 低电 | 电量 ≤ 15%，且不在充电 | 三声 440 Hz 短音 | 状态型：每 5 min，充电或电量回升到 ≥ 20% 时解除 |
| `CHARGE_IN` / `CHARGE_FULL` | 充电接入 / 充满 | 充电标志上升沿 / 充满 | 单声 / 双声 784 Hz | 30 s |

- 0xB5 事件 1/2（P2 关机或重启）**不**播提示，也不播 `DISCONNECTED`。
- `PAIR_OK` 与 `CONNECTED` 用 NVS 中“该目标已配对过”标志区分。换目标或解绑后清除；标志存在 `extspk` 命名空间，键名在报告中写明。

### 5. 关机提示

- 关机流程：先 `link_stop()`，再停止报警音型；然后投递 `SHUTDOWN`，等待 `done_seq` 最多 800 ms，再 `audio_shutdown()`。超时就直接关断，不得卡住关机。
- U3 拨到关后供电还能维持多久，目前是 **UNKNOWN**，需要 HIL 实测（本卡不做）。实现时保证提示音来不及播完也不影响正常关断。
- 仅充电模式（`MODE_CHARGE`）不播开机和关机提示。

### 6. 配置（喇叭本机，经上位机 DBG1）

- 新增 DBG1 配置键，复用 `CONFIG_LIST/GET/SET/RESET`，不新增命令：
  - `DBG1_CONFIG_KEY_PROMPT_ENABLE = 2`：u8 0/1，默认 1；
  - `DBG1_CONFIG_KEY_PROMPT_VOLUME = 3`：u8 0–100，默认 40；生效音量取 `min(本键, 当前音量)`，0 等同关闭。
- 存在喇叭 NVS（`Store.c`，`extspk` 命名空间），`CONFIG_RESET` 恢复默认。
- **不进 0xB3**：P2 不下发、不覆盖提示音设置。
- 控制台增加 `prompt [on|off|vol <0-100>|play <id>]`；`play` 只用于调试试听，同样遵守 §1 的优先级。

## 验收

- 门禁：`RTK_main/tools/ci/run_gates.sh` 全量（重点 G2-external_speak、G2b-external_speak-asan、G3b-external_speak 0 warning），用独立 `--prefix`。
- 主机测试（`ExternalSpeak/test/host/`，新增 `PromptTest.c` 并登记到 CMake）：
  1. 报警、试响、断链报警出现时，正在播的提示中止、队列清空，结束后不补播；
  2. 有高优先级时新提示被丢弃；
  3. 去重与限频（含 `uint32_t` 回绕）；
  4. 队满时丢最旧的非关机项；
  5. 状态型提示按间隔重复、到上限停止、解除后立即停止；
  6. 全局关闭时只放行 `SHUTDOWN`；
  7. `done_seq` 推进出队；
  8. 提示音表每条总时长 ≤ 1000 ms，频率在 500–1500 Hz（停顿段除外）；
  9. 频率计算纯函数与现有报警音型逐采样一致（回归：报警音型不变）；
  10. DBG1 新配置键的编解码、范围检查、RESET。
- 静态检查：按 `ExternalSpeak/AGENTS.md` 人工遵守（无堆、无 goto、`clang-format --style=file:../RTK_main/.clang-format`、中文 doxygen 注释）。
- HIL（另行授权，本卡不做）：
  - 双板逐个触发 §4 事件，确认音效；
  - 报警中触发提示，确认报警不被打断、时延不变；
  - U3 关机提示是否能播完；
  - 待机功耗对比。

## 文档影响

- `RTK_main/docs/adr/ADR-0027-external-speaker.md`：新增“本地提示音”一节（优先级、事件表、配置键、关机时序）及修订记录；DBG1 配置键同步写入（ExternalSpeak/AGENTS.md 要求 DBG1 改动同步 ADR-0027）。
- `RTK_main/docs/protocol/alarm_protocol.md`：**不改**。若实现中发现必须改协议，停止并上报。
- 本卡：完成后补“实施记录”（最终音效参数、NVS 键名、偏离点）。

## 实施记录

- 状态：代码与文档已完成（HIL `NOT_RUN`）
- 新增模块：`ExternalSpeak/main/Prompt.h`、`ExternalSpeak/main/Prompt.c`、`ExternalSpeak/test/host/PromptTest.c`
- 新增 NVS 键（`extspk` 命名空间）：
  - `paired`（u8，默认 0）：当前目标首次收到 HELLO `accepted=1` 时置 1，换目标或解绑清 0。
  - `prompt_en`（u8，0/1，默认 1）：对应 DBG1 键 2 `prompt.enable`。
  - `prompt_vol`（u8，0–100，默认 40）：对应 DBG1 键 3 `prompt.volume`。
- 新增 DBG1 配置键（不进 0xB3，供上位机后续适配）：
  - `DBG1_CONFIG_KEY_PROMPT_ENABLE = 2`（`prompt.enable`，ValueI32，0–1，默认 1）
  - `DBG1_CONFIG_KEY_PROMPT_VOLUME = 3`（`prompt.volume`，ValueI32，0–100，默认 40）
- 最终音效参数与限频/上限（非停顿段均在 500–1500 Hz，总时长 ≤ 1000 ms）：
  - `BOOT`：`{523,120},{0,20},{659,120},{0,20},{784,120}`（400 ms，一次）
  - `SHUTDOWN`：`{784,120},{0,20},{659,120},{0,20},{523,160}`（440 ms，一次）
  - `NO_TARGET`：`{660,150}`（150 ms，状态型：每 30 s，上限 5 min）
  - `PAIRING`：`{880,80}`（80 ms，状态型：每 3 s，上限 60 s）
  - `PAIR_OK`：`{660,100},{0,20},{990,140}`（260 ms，一次）
  - `PAIR_FAIL`：`{520,120},{0,80},{520,120}`（320 ms，10 s 限频）
  - `CONNECTED`：`{990,80},{0,60},{990,80}`（220 ms，5 s 限频）
  - `DISCONNECTED`：`{880,100},{0,20},{660,140}`（260 ms，10 s 限频）
  - `UNPAIRED`：`{990,150},{0,20},{740,150},{0,20},{520,220}`（560 ms，一次）
  - `RTK_PAIR_WIN`：`{1320,60}`（60 ms，10 s 限频）
  - `LOW_BATT`：`{500,90},{0,70},{500,90},{0,70},{500,90}`（410 ms，状态型：每 5 min，上限 30 min）
  - `CHARGE_IN`：`{784,100}`（100 ms，30 s 限频）
  - `CHARGE_FULL`：`{784,90},{0,60},{784,90}`（240 ms，30 s 限频）
- 偏离点说明：
  1. 任务卡 §4 建议 `PAIR_FAIL` 400 Hz、`UNPAIRED`/`LOW_BATT` 440 Hz，但 §3 与验收用例 8 要求非停顿段严格落在 500–1500 Hz；实现分别微调为 520 Hz 与 500 Hz。
  2. 任务卡 §4 未显式给出 `LOW_BATT` 总时长上限，实现取 30 min（`1800000 ms`），避免低电静置时无限周期鸣响。
  3. 关机时 `PROMPT_SHUTDOWN` 会主动抢占队列及在播的非关机提示，确保 800 ms 等待窗口内优先播放关机三音；若 `effective_prompt_volume() == 0` 则跳过等待直接关断。
  4. `CHARGE_FULL` 按 SGM41513 行为判定为“USB 在位且 `charging` 由 true→false 下降沿”；首次开机采样只建立基准，避免插电开机误响 `CHARGE_IN`。
  5. `PAIRING` 仅在设置新目标（`link_set_target` 且非 NULL）后激活，直到首次 `accepted=1`、失败/超时或解绑/关机时退出。
  6. `DISCONNECTED` 在已接受会话意外断开（`process_close` 或 `0x40` 接收超时）且非 0xB5 事件 1/2、非关机、非主动解绑/换绑时触发，避免在 `PAIR_FAIL`/`UNPAIRED` 后重复播报。
