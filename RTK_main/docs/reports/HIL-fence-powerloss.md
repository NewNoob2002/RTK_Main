# HIL 报告 — 围栏单槽写入物理断电恢复（REQ-004 剩余项，F1-PL）

- 日期：2026-12-18；任务卡（已归档）`git show efd558e:RTK_main/docs/tasks/F1-fence-powerloss-hil.md`；分支 `feat/fence-powerloss-hil`（基于 `main@892261d`，PR #13 合入 `efd558e`）。
- 设备：P2-1825L0001（SN `1825L0001`，P2 v1.41），固件 `V3.1.4 git=892261d-dirty elf=d794dea2`（DEV 档位），经软路由 Web OTA 写入 `app1`（`HTTP 200`，59.0 s）；USB 串口下载因板上无自动进下载电路失败（`Failed to connect to ESP32: No serial data received`）。
- 断电方式：人工同时拔电池与 USB，约 5 s 后复电开机（`reset reason power-on`）。
- 脚本：`python3 -I tools/hil/fence_powerloss_hil.py --serial /dev/serial/by-id/usb-1a86_USB_Single_Serial_5857010879-if00 --slot 9 --ops put --auto`。每轮先写旧值 `pl_old`，设注入点后写新值 `pl_new`，停住即断电；复电后比对目标槽、其他槽与 `set_ver`，再写 `pl_post` 并做第二次断电核对持久化。

## 1. 结果

| 注入点（单槽 put） | 期望 | 断电次数 | 结果 |
| --- | --- | ---: | --- |
| `before:pending` | 旧值，`set_ver` 不变 | 2 | PASS |
| `after:pending` | 旧值，`set_ver` 不变 | 2 | PASS |
| `before:slot` | 旧值，`set_ver` 不变 | 2 | PASS |
| `after:slot` | 新值，`set_ver` +1 | 2 | PASS |
| `before:meta` | 新值（按 `pending` 前滚），`set_ver` +1 | 2 | PASS |
| `after:meta` | 新值，`set_ver` +1 | 1 | PASS（用户 2026-12-18 判定，见下） |

- 另有调试轮两次 `before:meta` put 断电，均按 `pending` 前滚为 `pl_new`（`set_ver` 69→70、71→72，ver 8→9、10→11），未触及的 0 号槽 `test1` 不变。
- `after:meta`：首次断电后复电正常，脚本已继续写 `pl_post` 并提示第二次断电；此后脚本随会话中断被终止，本轮判定未打印。用户确认 6 轮/12 次已足够，决定不重跑、标记通过。终态：`set_ver=93`，9 号槽 `pl_post` ver 32，0 号槽不变。
- 全部有效轮次启动日志均无启动守卫计数，存储正常加载。

## 1.2 2026-12-19 补测：单槽 `del` 6 注入点（`main@b99c891`）

- 固件：`V3.1.4 git=b99c891 elf=23d89b20`（DEV 档位，`app0`），串口 `/dev/serial/by-id/usb-1a86_USB_Single_Serial_5857010879-if00` @ 2 Mbaud；0 号槽预置对照围栏 `keep0`（3 点，`ver=1`）。
- 脚本：`python3 -u -I tools/hil/fence_powerloss_hil.py --serial /dev/serial/by-id/usb-1a86_USB_Single_Serial_5857010879-if00 --slot 9 --ops del --auto`，耗时 11 m 53 s，共 6 点 × 2 次 = 12 次物理断电，**6/6 PASS**，全程零错误、无启动守卫计数。

| 注入点（单槽 del） | 期望 | `set_ver` 变化 | 断电次数 | 结果 |
| --- | --- | --- | ---: | --- |
| `before:pending` | 旧值保留，`set_ver` 不变 | 2 → 2 | 2 | **PASS** |
| `after:pending` | 旧值保留，`set_ver` 不变 | 4 → 4 | 2 | **PASS** |
| `before:slot` | 旧值保留，`set_ver` 不变 | 6 → 6 | 2 | **PASS** |
| `after:slot` | 槽 9 删除，`set_ver` +1 | 8 → 9 | 2 | **PASS** |
| `before:meta` | 槽 9 删除（按 `pending` 前滚），`set_ver` +1 | 11 → 12 | 2 | **PASS** |
| `after:meta` | 槽 9 删除，`set_ver` +1 | 14 → 15 | 2 | **PASS** |

- 终态：`set_ver=16`，0 号对照槽 `keep0`（`ver=1`）全程完好，9 号槽 `pl_post`（`ver=15`），`ca info` 两槽均 `valid`，`sys heap` `min=58,648 B`。

## 2. 发现：启动守卫与快速连续断电

- 首轮矩阵在 `after:pending` 第二次断电后 FAIL（`state changed across second power cycle`），原因不是围栏恢复：`BootConfig` 启动守卫把上电后未满 `CONFIG_RTK_BOOT_STABLE_S=30` s 的断电计为启动失败，满 3 次进入 `safeDefaults`（日志 `Boot failed 3 times, using default settings`），`StorageModule` 此时不初始化围栏（`fence list` 为 `set_ver=0`，`fence get` 为 `io-error`）；满 5 次会切换 OTA 槽。首次调试轮的“上电后存储未加载”也是同一原因。
- 等设备稳定后软复位，存储正常加载且数据完整。脚本已改为每次断电前等 uptime ≥35 s，并在启动日志出现 `Previous boot did not complete` 时立即中止。
- 这是既有设计行为；现场若用户在开机 30 s 内反复断电 3 次，围栏会暂不生效直到一次稳定启动后重启。是否需要让围栏在 `safeDefaults` 下仍加载，另行评估。

## 3. 未覆盖

| 项 | 状态 |
| --- | --- |
| 单槽 del 的 6 个注入点 | **PASS**（2026-12-19 补测 6/6，见 §1.2） |
| 任务卡原定每点 3 轮 | NOT_RUN（实际 put/del 各每点 1 轮） |
| MQTT 批量 `fence.sync` `before:meta`/`after:meta` 切组断电 | NOT_RUN |
