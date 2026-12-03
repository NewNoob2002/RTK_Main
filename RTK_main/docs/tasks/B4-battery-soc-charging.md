# 任务卡 B4 — 电池电量估算与充电防跳格优化（兼容有/无充电芯片板型）

- **日期**：2026-12-03
- **上游**：ADR-0015（板型配置）、B3（充电芯片探测与电池 ADC）、PW1（低电关机）、OL7（5 格电量与充电动画）。
- **痛点**：真机实测未插电时 OLED 显示 2 格，插上充电器瞬间直接跳成满格（5 格）。根因：
  1. 充电时端电压受 $I_{\text{chg}} \cdot R_{\text{int}}$ 抬升直接冲破 4,150 mV，`batteryPercent(mv)` 吐出 `100%`；
  2. `BatteryBars::update()` 将 `full_ = (in.pct >= 100)` 排在 `if (charging_)` 之前，覆盖了原本的冻结逻辑；
  3. `PowerModule` 在有 GPIO27 时运行期未持续轮询 SGM41513 `REG08[4:3]`（`CHRG_STAT`），且未区分“有 I2C 充电芯片 / 有可靠 STAT 脚 / 无充电芯片（仅 USB+ADC）”三种板型。

---

## 1. 三档硬件能力自适应（统一纯逻辑状态机）

在 `main/board/BoardProfile.hpp`（`PowerKey` 增加 `bool chgStatReliable = false;`，P2 v1.41 沿用 SGM41513 I2C 优先、无 I2C 时 STAT 悬空不可信，故为 `false`）与 `main/board/PowerLogic.hpp/.cpp` 新增纯 C++ 值类型 `BatteryEstimator`（零平台依赖、零堆分配、支持 `uint32_t` 时钟回绕）：

| 档位（`ChargeDetectKind`） | 判定条件 | 充电态与满电（`chargeFull`）判定 |
| --- | --- | --- |
| `kI2cCharger` | SGM41513 启动探测就绪（`charger::isReady()`） | `PowerModule` 运行期每 **2 s**（即使有 GPIO27 也轮询！）读 `REG08`：`CHRG_STAT == 1/2`（预充/快充）→ `charging=true, chargeFull=false`；**仅 `CHRG_STAT == 3`（硬件截止）**→ `chargeFull=true, charging=false`；`CHRG_STAT == 0` 且 `usbPresent` → `charging=false, chargeFull=false`。I2C 锁忙/单次读取失败沿用前值，不得瞬判满电。 |
| `kStatPin` | 无 I2C 芯片，且板表 `chgStatReliable == true` 且 `chgStatGpio >= 0` | `usbPresent && statActive` → `charging=true, chargeFull=false`；`usbPresent && !statActive` 连续去抖 ≥ **10 s** 且 `mv >= 4120` → `chargeFull=true`。 |
| `kUsbAdcOnly` | 无 I2C 芯片且无可靠 `STAT`（如新 F9P 板，仅 GPIO27 `usbPresent` + 电池 ADC） | ① 插电瞬间锁存插电前稳态电量 $P_{\text{pre}}$ 与电压 $V_{\text{pre}}$，前 **15 s** 捕获最大正向电压跃升 $\Delta V_{\text{jump}} \in [0, 500]\text{ mV}$（开机已带 USB 时采用保守默认偏置 `180 mV`）；② 充电期间扣除随电压爬升线性衰减的偏置，且**未达恒压判满条件前一律钳位 ≤ 99%**（`charging=true, chargeFull=false`）；③ 仅当连续保持 `mv >= 4180 mV` 达到自适应最小 CV 时长（$P_{\text{pre}} \ge 90\%$ 或开机带 USB 需 **15 min**；$60\% \le P_{\text{pre}} < 90\%$ 需 **25 min**；$P_{\text{pre}} < 60\%$ 需 **40 min**）才置 `chargeFull=true` 收敛至 `100%`。 |

## 2. 充/放电防跳变与低电安全底线

1. **充电态（`usbPresent && !chargeFull`）**：
   - 估算百分比严格钳位在 **`<= 99%`**，绝不因端电压 ≥ 4,150 mV 瞬间跳满；
   - 从 $P_{\text{pre}}$ 起**单调缓升**（每 **60 s** 最多上升 **1%**，充电期间不倒降），当 `chargeFull` 变为 `true` 时直接收敛到 `100%`。
2. **拔电与放电态（`!usbPresent`）**：
   - 拔掉 USB 后进入 **60 s 极化回落保持期**（保持拔电前估算值），60 s 期满后按真实带载 `batteryPercent(mv)` 重新对齐；
   - 正常放电期间**单调不升**（抑制 4G 脉冲发射结束的电压回弹），下降限速（例如每 **15 s** 最多降 **1%**，但若 `rawPct < 10%` 允许直接跟踪低电趋势，**严禁延迟 PW1 `LowBatteryTimer` 120 s 低电关机保护**：`LowBatteryTimer` 继续使用真实 `batteryPercent(mv)` 或无延迟低电输入，确保安全语义不变！）。
3. **`power simbat` 兼容**：
   - 模拟电池会话激活时直接透传 `sim.pct`（`sim.pct >= 100` 且 `usbPresent` 时允许 `chargeFull=true`），不破坏现有 PW1 / OL7 测试与 HIL 模拟注入。

## 3. `PowerSnapshot`、`BatteryBars`、OLED 与控制台同步

1. **`PowerSnapshot`（`main/data/AppData.hpp`）**：
   - 新增 `bool chargeFull = false;`、`board::ChargeDetectKind chargeDetectKind`（或紧凑枚举/字节，不膨胀 `Oled` 栈）。
2. **`BatteryBars`（`main/board/PowerLogic.hpp/.cpp`）**：
   - `BatteryBarsInput` 新增 `bool chargeFull = false;`。
   - 修正 `full_` 判定：`usbPresent` 时仅由 `in.chargeFull` 决定满电（绝不因 `in.pct >= 100` 抢占 `charging_`！）；未插电时沿用 `in.pct >= 100`。
   - 充电期间允许随估算百分比平滑升格（如 2 格慢慢升到 3 格、4 格，动画同步从当前格往上循环填充），直到 `chargeFull == true` 定格 5 格常亮。
3. **OLED 视图一致性（`main/modules/oled/OledModule.cpp`、`OledUi.hpp`、`OledRender.cpp`）**：
   - `ViewModel` 接入 `chargeFull`；`isEffectiveCharging(vm)` 与充电待机页 / 电源详情页的 `CHG`/`FULL` 判定统一改用 `vm.chargeFull`，与顶栏电池格 100% 一致；保持 `oled` 任务静态栈帧零增长。
4. **控制台诊断（`main/modules/power/PowerCmds.cpp`）**：
   - `power status` 增打估算诊断行（如 `battery_raw_pct`、`charge_detect=i2c|stat|usb_adc`、`chrg_stat`、`charge_full`、`chg_dv_mv`），便于实板采集充放电曲线。

## 4. 约束与验收门禁

- **禁止修改**：`docs/frozen.sha256` 清单内文件、`main/web/**`、`server/**`。
- **资源约束**：静态 DRAM 增量 ≤ 128 B、IRAM 增量 0 B、`oled` 任务单函数栈帧不增长。
- **必跑门禁**：
  - `clang-format --style=file --dry-run --Werror`
  - `python3 -I tools/doc_check/doc_check.py --base <base>`
  - `sha256sum -c docs/frozen.sha256`（168/168 PASS）
  - `tools/main_host_check` 常规 + ASan/UBSan 全过（重点新增 `BatteryEstimator` 三档单测：SGM41513 2 格插电电压飙 4,200 mV 仍保持 2 格动画直到 `CHRG_STAT==3`；`kStatPin` 去抖；`kUsbAdcOnly` 2 格插电捕获阶跃、≤99% 钳位、自适应 CV 时长判满、拔电 60 s 回落、放电防反弹、低电保护不延迟、`simbat` 兼容、时钟回绕）
  - `IDF_PATH=~/esp/esp-idf` 下 `idf.py -B builds/b4 build/size`（0 warning）+ `builds/b4-trace-off` + `g7b_check` PASS
  - 交付报告写入 `RTK_main/docs/reports/B4-battery-soc-charging.md`（记录资源增量、栈帧对比、门禁与待 HIL 项）。
